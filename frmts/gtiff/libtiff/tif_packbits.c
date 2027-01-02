/*
 * Copyright (c) 1988-1997 Sam Leffler
 * Copyright (c) 1991-1997 Silicon Graphics, Inc.
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/**
 * @file tif_packbits.c
 * @brief Implement the PackBits byte-run codec.
 */

#include "tif_bytecursor.h"
#include "tiffiop.h"
#ifdef PACKBITS_SUPPORT
/*
 * TIFF Library.
 *
 * PackBits Compression Algorithm Support
 */
#include <stdio.h>

#ifndef PACKBITS_READ_ONLY

/**
 * @brief Allocate and cache the PackBits row byte extent.
 * @ingroup libtiff_private_basic_codecs
 *
 * Allocates a handle-owned tmsize_t slot, or reuses the one left by a strip
 * or tile that was not finished, and computes tile-row or scanline size. The
 * calculated size is not checked here; chunk encoding requires it positive.
 * No payload I/O.
 *
 * @param[in,out] tif Non-NULL live handle with matching validated geometry
 * and codec methods; serialise access.
 * @param[in] s Sample plane (ignored).
 * @return One once the slot exists even if row size is zero, zero on
 * allocation failure.
 */
static int PackBitsPreEncode(TIFF *tif, uint16_t s)
{
    (void)s;

    /* tif_postencode is not called after a failed write, so the slot of the
     * previous attempt can still be there. */
    if (tif->tif_data == NULL)
    {
        tif->tif_data = _TIFFmallocExt(tif, sizeof(tmsize_t));
        if (tif->tif_data == NULL)
        {
            return (0);
        }
    }
    /*
     * Calculate the scanline/tile-width size in bytes.
     */
    if (isTiled(tif))
    {
        *(tmsize_t *)tif->tif_data = TIFFTileRowSize(tif);
    }
    else
    {
        *(tmsize_t *)tif->tif_data = TIFFScanlineSize(tif);
    }
    return (1);
}

/**
 * @brief Release the PackBits cached row-size allocation.
 * @ingroup libtiff_private_basic_codecs
 *
 * Frees non-NULL tif_data using Ext allocation and clears the pointer, so
 * a repeated call is harmless. PackBitsEncodeChunk() also calls it when
 * encoding fails, because the caller then skips tif_postencode. No payload
 * flush, I/O or separate diagnostic status.
 *
 * @param[in,out] tif Non-NULL live handle whose tif_data allocation, if
 * any, is freed and reset to NULL; serialise access.
 * @return One unconditionally.
 */
static int PackBitsPostEncode(TIFF *tif)
{
    if (tif->tif_data)
    {
        _TIFFfreeExt(tif, tif->tif_data);
    }
    tif->tif_data = NULL;
    return (1);
}

/**
 * @brief Release PackBits state and restore default codec methods.
 * @ingroup libtiff_private_basic_codecs
 *
 * Frees the cached row size if a strip or tile was abandoned while it was
 * being written, as by TIFFCreateDirectory(), so that tif_postencode was not
 * called. Does not finish or flush pending payload or close the handle; no
 * status result.
 *
 * @param[in,out] tif Non-NULL live PackBits handle; its state is released and
 * its codec callbacks are reset. Serialise access.
 */
static void PackBitsCleanup(TIFF *tif)
{
    (void)PackBitsPostEncode(tif);
    _TIFFSetDefaultCompressionState(tif);
}

/*
 * Encode a run of pixels.
 */
/**
 * @brief Encode one byte run region using PackBits packets.
 * @ingroup libtiff_private_basic_codecs
 *
 * Requires nonnegative input length and an allocated raw output buffer.
 * Combines literal and repeated runs, caps packet lengths at 128, and
 * flushes preserving pending literals as needed. If the raw buffer still
 * lacks room for the next packet byte(s) after a flush, as can happen with
 * a small caller-supplied buffer, it records the bytes already encoded in
 * the raw cursor and count, emits an error and fails rather than overrun
 * the buffer. Does not modify caller input. Output/cursors and file bytes
 * can change before a failure; diagnostics follow I/O helpers. No returned
 * ownership.
 *
 * @param[in,out] tif Non-NULL live handle with an allocated raw buffer; the
 * raw cursor and count advance and TIFFFlushData1() can be called; serialise
 * access.
 * @param[in] buf Borrowed readable input covering the requested byte
 * extent.
 * @param[in] cc Nonnegative number of input bytes to encode.
 * @param[in] s Sample plane (ignored).
 * @return One after encoding, zero on flush failure or when the raw buffer
 * is too small.
 */
static int PackBitsEncode(TIFF *tif, uint8_t *buf, tmsize_t cc, uint16_t s)
{
    static const char module[] = "PackBitsEncode";
    unsigned char *bp = (unsigned char *)buf;
    uint8_t *op;
    uint8_t *ep;
    uint8_t *lastliteral;
    long n, slop;
    tmsize_t need;
    int b;
    enum
    {
        /** @brief Begin a new packet. */
        BASE,
        /** @brief Extend the current literal packet. */
        LITERAL,
        /** @brief Continue after a repeated-byte packet. */
        RUN,
        /** @brief Remember a literal followed by a run for possible merging. */
        LITERAL_RUN
    } state;

    (void)s;
    op = tif->tif_rawcp;
    ep = tif->tif_rawdata + tif->tif_rawdatasize;
    state = BASE;
    /*
     * lastliteral is set whenever the state becomes LITERAL, before it is
     * used in the LITERAL and LITERAL_RUN states.  Start it at the output
     * rather than NULL, because GCC's static analyser cannot follow that
     * and reports a NULL dereference.
     */
    lastliteral = op;
    while (cc > 0)
    {
        /*
         * Find the longest string of identical bytes.
         */
        b = *bp++;
        cc--;
        n = 1;
        for (; cc > 0 && b == *bp; cc--, bp++)
        {
            n++;
        }
    again:
        if (op + 2 >= ep)
        { /* insure space for new data */
            /*
             * Be careful about writing the last
             * literal.  Must write up to that point
             * and then copy the remainder to the
             * front of the buffer.
             */
            if (state == LITERAL || state == LITERAL_RUN)
            {
                slop = (long)(op - lastliteral);
                tif->tif_rawcc += (tmsize_t)(lastliteral - tif->tif_rawcp);
                if (!TIFFFlushData1(tif))
                {
                    return (0);
                }
                op = tif->tif_rawcp;
                while (slop-- > 0)
                {
                    *op++ = *lastliteral++;
                }
                lastliteral = tif->tif_rawcp;
            }
            else
            {
                tif->tif_rawcc += (tmsize_t)(op - tif->tif_rawcp);
                if (!TIFFFlushData1(tif))
                {
                    return (0);
                }
                op = tif->tif_rawcp;
            }
        }
        /*
         * The flush above does not guarantee room for the next unit when the
         * caller's raw buffer is small: a carried literal can fill it, and an
         * empty buffer may still be smaller than the two bytes written next.
         * Check the room the switch below needs and refuse rather than write
         * past the end of the buffer.  Extending a literal needs one byte;
         * LITERAL_RUN writes nothing and restarts the loop.
         */
        need =
            (state == LITERAL && n == 1) ? 1 : (state == LITERAL_RUN ? 0 : 2);
        if ((tmsize_t)(ep - op) < need)
        {
            tif->tif_rawcc += (tmsize_t)(op - tif->tif_rawcp);
            tif->tif_rawcp = op;
            TIFFErrorExtR(tif, module,
                          "Raw data buffer of %" TIFF_SSIZE_FORMAT
                          " bytes is too small for PackBits encoding",
                          tif->tif_rawdatasize);
            return (0);
        }
        switch (state)
        {
            case BASE: /* initial state, set run/literal */
                if (n > 1)
                {
                    state = RUN;
                    if (n > 128)
                    {
                        *op++ = (uint8_t)-127;
                        *op++ = (uint8_t)b;
                        n -= 128;
                        goto again;
                    }
                    *op++ = (uint8_t)(-(n - 1));
                    *op++ = (uint8_t)b;
                }
                else
                {
                    lastliteral = op;
                    *op++ = 0;
                    *op++ = (uint8_t)b;
                    state = LITERAL;
                }
                break;
            case LITERAL: /* last object was literal string */
                if (n > 1)
                {
                    state = LITERAL_RUN;
                    if (n > 128)
                    {
                        *op++ = (uint8_t)-127;
                        *op++ = (uint8_t)b;
                        n -= 128;
                        goto again;
                    }
                    *op++ = (uint8_t)(-(n - 1)); /* encode run */
                    *op++ = (uint8_t)b;
                }
                else
                { /* extend literal */
                    if (++(*lastliteral) == 127)
                    {
                        state = BASE;
                    }
                    *op++ = (uint8_t)b;
                }
                break;
            case RUN: /* last object was run */
                if (n > 1)
                {
                    if (n > 128)
                    {
                        *op++ = (uint8_t)-127;
                        *op++ = (uint8_t)b;
                        n -= 128;
                        goto again;
                    }
                    *op++ = (uint8_t)(-(n - 1));
                    *op++ = (uint8_t)b;
                }
                else
                {
                    lastliteral = op;
                    *op++ = 0;
                    *op++ = (uint8_t)b;
                    state = LITERAL;
                }
                break;
            case LITERAL_RUN: /* literal followed by a run */
                /*
                 * Check to see if previous run should
                 * be converted to a literal, in which
                 * case we convert literal-run-literal
                 * to a single literal.
                 */
                if (n == 1 && op[-2] == (uint8_t)-1 && *lastliteral < 126)
                {
                    state =
                        (((*lastliteral) = (uint8_t)(*lastliteral + 2)) == 127
                             ? BASE
                             : LITERAL);
                    op[-2] = op[-1]; /* replicate */
                }
                else
                {
                    state = RUN;
                }
                goto again;
            default:
                break;
        }
    }
    tif->tif_rawcc += (tmsize_t)(op - tif->tif_rawcp);
    tif->tif_rawcp = op;
    return (1);
}

/*
 * Encode a rectangular chunk of pixels.  We break it up
 * into row-sized pieces to insure that encoded runs do
 * not span rows.  Otherwise, there can be problems with
 * the decoder if data is read, for example, by scanlines
 * when it was encoded by strips.
 */
/**
 * @brief Split PackBits input into row-bounded encoding requests.
 * @ingroup libtiff_private_basic_codecs
 *
 * Requires positive cached rowsize and a nonnegative input extent. Breaks
 * at row boundaries, permitting a final partial row. Stops at the first
 * inner encoder failure and releases the preencode state with
 * PackBitsPostEncode(), since the caller then returns without calling
 * tif_postencode. Caller input remains borrowed; raw/file state can change.
 *
 * @param[in,out] tif Non-NULL live handle whose tif_data holds the cached
 * row size from PackBitsPreEncode(); serialise access.
 * @param[in] bp Borrowed readable input of cc bytes.
 * @param[in] cc Nonnegative number of input bytes, split into row-sized
 * chunks.
 * @param[in] s Sample plane, forwarded unchanged to PackBitsEncode().
 * @return One after encoding all chunks, zero if PackBitsEncode() fails.
 */
static int PackBitsEncodeChunk(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    tmsize_t rowsize = *(tmsize_t *)tif->tif_data;

    while (cc > 0)
    {
        tmsize_t chunk = rowsize;

        if (cc < chunk)
        {
            chunk = cc;
        }

        if (!PackBitsEncode(tif, bp, chunk, s))
        {
            /*
             * The caller returns without calling tif_postencode, so release
             * the per-strip state that tif_preencode allocated here.
             */
            PackBitsPostEncode(tif);
            return (0);
        }
        bp += chunk;
        cc -= chunk;
    }
    return (1);
}

#endif

/**
 * @brief Expand PackBits packets into a bounded byte destination.
 * @ingroup libtiff_private_basic_codecs
 *
 * Consumes raw cached bytes, ignores -128 no-op packets and clips overlong
 * output runs with warnings. Short input warns, clears the unfilled output
 * tail, diagnoses and returns zero. Raw cursor/counts are updated even on
 * incomplete output. No allocation/client I/O or ownership transfer;
 * requires nonnegative output length and disjoint storage.
 *
 * @param[in,out] tif Non-NULL live handle whose raw cursor and count are
 * consumed and updated; serialise access.
 * @param[out] op Borrowed writable output of occ bytes.
 * @param[in] occ Nonnegative decoded output byte extent.
 * @param[in] s Sample plane (ignored).
 * @return One when output extent is filled, zero when input cannot fill it.
 */
static int PackBitsDecode(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s)
{
    static const char module[] = "PackBitsDecode";
    TIFFByteCursor in = {tif->tif_rawcp, tif->tif_rawcc};
    TIFFByteCursor out = {op, occ};
    uint8_t c = 0;
    long n;

    (void)s;
    while (in.left > 0 && out.left > 0)
    {
        (void)_TIFFByteCursorGetU8(&in, &c);
        n = (long)(int8_t)c;
        if (n < 0)
        {                  /* replicate next byte -n+1 times */
            if (n == -128) /* nop */
            {
                continue;
            }
            n = -n + 1;
            if (out.left < (tmsize_t)n)
            {
                TIFFWarningExtR(tif, module,
                                "Discarding %" TIFF_SSIZE_FORMAT
                                " bytes to avoid buffer overrun",
                                (tmsize_t)n - out.left);
                n = (long)out.left;
            }
            if (!_TIFFByteCursorGetU8(&in, &c))
            {
                TIFFWarningExtR(
                    tif, module,
                    "Terminating PackBitsDecode due to lack of data.");
                break;
            }
            if (!_TIFFByteCursorFill(&out, c, (tmsize_t)n))
            {
                break; /* unreachable: n was clamped to out.left above */
            }
        }
        else
        { /* copy next n+1 bytes literally */
            if (out.left < (tmsize_t)n + 1)
            {
                TIFFWarningExtR(tif, module,
                                "Discarding %" TIFF_SSIZE_FORMAT
                                " bytes to avoid buffer overrun",
                                (tmsize_t)n - out.left + 1);
                n = (long)out.left - 1;
            }
            if (in.left < (tmsize_t)n + 1)
            {
                TIFFWarningExtR(
                    tif, module,
                    "Terminating PackBitsDecode due to lack of data.");
                break;
            }
            if (!_TIFFByteCursorCopy(&out, &in, (tmsize_t)n + 1))
            {
                break; /* unreachable: both counts were checked above */
            }
        }
    }
    tif->tif_rawcp = in.p;
    tif->tif_rawcc = in.left;
    if (out.left > 0)
    {
        memset(out.p, 0, (size_t)out.left);
        TIFFErrorExtR(tif, module, "Not enough data for scanline %" PRIu32,
                      tif->tif_dir.td_row);
        return (0);
    }
    return (1);
}

/**
 * @brief Report the PackBits expansion heuristic.
 * @ingroup libtiff_private_basic_codecs
 *
 * Returns an empirical ratio without inspecting the handle, allocating,
 * mutating state or doing I/O; not a validity proof or universal bound.
 *
 * @param[in] tif Handle (ignored).
 * @return Sixty-four.
 */
static uint64_t PackBitsGetMaxCompressionRatio(TIFF *tif)
{
    (void)tif;

    /* See README_for_libtiff_developpers.md for raw data used to estimate
     * the maximum compression rate. */

    return 64;
}

int TIFFInitPackBits(TIFF *tif, int scheme)
{
    (void)scheme;
    tif->tif_decoderow = PackBitsDecode;
    tif->tif_decodestrip = PackBitsDecode;
    tif->tif_decodetile = PackBitsDecode;
#ifndef PACKBITS_READ_ONLY
    tif->tif_preencode = PackBitsPreEncode;
    tif->tif_postencode = PackBitsPostEncode;
    tif->tif_cleanup = PackBitsCleanup;
    /* The post-encode step only releases the strip size: rows can still
     * be encoded after it. */
    tif->tif_flags |= TIFF_RESUMABLEENCODE;
    tif->tif_encoderow = PackBitsEncode;
    tif->tif_encodestrip = PackBitsEncodeChunk;
    tif->tif_encodetile = PackBitsEncodeChunk;
#endif
    tif->tif_getmaxcompressionratio = PackBitsGetMaxCompressionRatio;

    return (1);
}
#endif /* PACKBITS_SUPPORT */
