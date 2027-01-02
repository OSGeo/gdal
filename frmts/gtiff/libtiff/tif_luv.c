/*
 * Copyright (c) 1997 Greg Ward Larson
 * Copyright (c) 1997 Silicon Graphics, Inc.
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler, Greg Larson and Silicon Graphics may not be used in any
 * advertising or publicity relating to the software without the specific,
 * prior written permission of Sam Leffler, Greg Larson and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER, GREG LARSON OR SILICON GRAPHICS BE LIABLE
 * FOR ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/**
 * @file tif_luv.c
 * @brief Implement SGILog luminance and LogLuv row compression and translation.
 */

#include "tiffiop.h"
#ifdef LOGLUV_SUPPORT

/*
 * TIFF Library.
 * LogLuv compression support for high dynamic range images.
 *
 * Contributed by Greg Larson.
 *
 * LogLuv image support uses the TIFF library to store 16 or 10-bit
 * log luminance values with 8 bits each of u and v or a 14-bit index.
 *
 * The codec can take as input and produce as output 32-bit IEEE float values
 * as well as 16-bit integer values.  A 16-bit luminance is interpreted
 * as a sign bit followed by a 15-bit integer that is converted
 * to and from a linear magnitude using the transformation:
 *
 *	L = 2^( (Le+.5)/256 - 64 )		# real from 15-bit
 *
 *	Le = floor( 256*(log2(L) + 64) )	# 15-bit from real
 *
 * The actual conversion to world luminance units in candelas per sq. meter
 * requires an additional multiplier, which is stored in the TIFFTAG_STONITS.
 * This value is usually set such that a reasonable exposure comes from
 * clamping decoded luminances above 1 to 1 in the displayed image.
 *
 * The 16-bit values for u and v may be converted to real values by dividing
 * each by 32768.  (This allows for negative values, which aren't useful as
 * far as we know, but are left in case of future improvements in human
 * color vision.)
 *
 * Conversion from (u,v), which is actually the CIE (u',v') system for
 * you color scientists, is accomplished by the following transformation:
 *
 *	u = 4*x / (-2*x + 12*y + 3)
 *	v = 9*y / (-2*x + 12*y + 3)
 *
 *	x = 9*u / (6*u - 16*v + 12)
 *	y = 4*v / (6*u - 16*v + 12)
 *
 * This process is greatly simplified by passing 32-bit IEEE floats
 * for each of three CIE XYZ coordinates.  The codec then takes care
 * of conversion to and from LogLuv, though the application is still
 * responsible for interpreting the TIFFTAG_STONITS calibration factor.
 *
 * By definition, a CIE XYZ vector of [1 1 1] corresponds to a neutral white
 * point of (x,y)=(1/3,1/3).  However, most color systems assume some other
 * white point, such as D65, and an absolute color conversion to XYZ then
 * to another color space with a different white point may introduce an
 * unwanted color cast to the image.  It is often desirable, therefore, to
 * perform a white point conversion that maps the input white to [1 1 1]
 * in XYZ, then record the original white point using the TIFFTAG_WHITEPOINT
 * tag value.  A decoder that demands absolute color calibration may use
 * this white point tag to get back the original colors, but usually it
 * will be ignored and the new white point will be used instead that
 * matches the output color space.
 *
 * Pixel information is compressed into one of two basic encodings, depending
 * on the setting of the compression tag, which is one of COMPRESSION_SGILOG
 * or COMPRESSION_SGILOG24.  For COMPRESSION_SGILOG, greyscale data is
 * stored as:
 *
 *	 1       15
 *	|-+---------------|
 *
 * COMPRESSION_SGILOG color data is stored as:
 *
 *	 1       15           8        8
 *	|-+---------------|--------+--------|
 *	 S       Le           ue       ve
 *
 * For the 24-bit COMPRESSION_SGILOG24 color format, the data is stored as:
 *
 *	     10           14
 *	|----------|--------------|
 *	     Le'          Ce
 *
 * There is no sign bit in the 24-bit case, and the (u,v) chromaticity is
 * encoded as an index for optimal color resolution.  The 10 log bits are
 * defined by the following conversions:
 *
 *	L = 2^((Le'+.5)/64 - 12)		# real from 10-bit
 *
 *	Le' = floor( 64*(log2(L) + 12) )	# 10-bit from real
 *
 * The 10 bits of the smaller format may be converted into the 15 bits of
 * the larger format by multiplying by 4 and adding 13314.  Obviously,
 * a smaller range of magnitudes is covered (about 5 orders of magnitude
 * instead of 38), and the lack of a sign bit means that negative luminances
 * are not allowed.  (Well, they aren't allowed in the real world, either,
 * but they are useful for certain types of image processing.)
 *
 * The desired user format is controlled by the setting the internal
 * pseudo tag TIFFTAG_SGILOGDATAFMT to one of:
 *  SGILOGDATAFMT_FLOAT       = IEEE 32-bit float XYZ values
 *  SGILOGDATAFMT_16BIT	      = 16-bit integer encodings of logL, u and v
 * Raw data i/o is also possible using:
 *  SGILOGDATAFMT_RAW         = 32-bit unsigned integer with encoded pixel
 * In addition, the following decoding is provided for ease of display:
 *  SGILOGDATAFMT_8BIT        = 8-bit default RGB gamma-corrected values
 *
 * For grayscale images, we provide the following data formats:
 *  SGILOGDATAFMT_FLOAT       = IEEE 32-bit float Y values
 *  SGILOGDATAFMT_16BIT       = 16-bit integer w/ encoded luminance
 *  SGILOGDATAFMT_8BIT        = 8-bit gray monitor values
 *
 * Note that the COMPRESSION_SGILOG applies a simple run-length encoding
 * scheme by separating the logL, u and v bytes for each row and applying
 * a PackBits type of compression.  Since the 24-bit encoding is not
 * adaptive, the 32-bit color format takes less space in many cases.
 *
 * Further control is provided over the conversion from higher-resolution
 * formats to final encoded values through the pseudo tag
 * TIFFTAG_SGILOGENCODE:
 *  SGILOGENCODE_NODITHER     = do not dither encoded values
 *  SGILOGENCODE_RANDITHER    = apply random dithering during encoding
 *
 * The default value of this tag is SGILOGENCODE_NODITHER for
 * COMPRESSION_SGILOG to maximize run-length encoding and
 * SGILOGENCODE_RANDITHER for COMPRESSION_SGILOG24 to turn
 * quantization errors into noise.
 */

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/*
 * State block for each open TIFF
 * file using LogLuv compression/decompression.
 */
/**
 * @brief Name the SGILog codec-owned translation state.
 * @ingroup libtiff_private_sgilog
 */
typedef struct logLuvState LogLuvState;

/**
 * @brief Own SGILog translation pixels and selected format conversion.
 * @ingroup libtiff_private_sgilog
 *
 * Keep state and saved callback code live until cleanup. tbuf belongs to
 * the codec; caller pixel buffers remain borrowed and are not retained.
 */
struct logLuvState
{
    /**
     * @brief One after successful encoder setup, controlling close-time
     * metadata changes.
     */
    int encoder_state;
    /**
     * @brief Nonzero if the last setup was for encoding, so that tfunc converts
     * from the application's format. Unlike encoder_state, a later decoder
     * setup clears it.
     */
    int encoding;
    /**
     * @brief Cached application format, initially UNKNOWN; rejected assignments
     * can remain cached.
     */
    int user_datafmt;
    /** @brief Nonzero if user_datafmt was guessed from the tags. */
    int datafmt_guessed;
    /** @brief BitsPerSample that user_datafmt was guessed from. */
    uint16_t guessed_bitspersample;
    /** @brief SampleFormat that user_datafmt was guessed from. */
    uint16_t guessed_sampleformat;
    /**
     * @brief Cached no-dither/random-dither mode; invalid attempts can remain
     * after rejection.
     */
    int encode_meth;
    /** @brief Positive bytes per application-facing pixel after setup. */
    int pixel_size;

    /**
     * @brief Owned Ext aligned translation storage, released during cleanup.
     */
    void *tbuf;
    /** @brief Translation capacity in pixels, not bytes. */
    tmsize_t tbuflen;
    /**
     * @brief Translate pixels between caller bytes and packed codec staging.
     * @ingroup libtiff_private_sgilog
     *
     * Invoked synchronously. First argument [in,out] is borrowed LogLuvState,
     * second [in,out] is borrowed caller pixel storage (input for encoding,
     * output for decoding), third [in] is a nonnegative pixel count within both
     * capacities. Wide caller bytes may be unaligned; tbuf is allocator
     * aligned. No pointer retention or ownership transfer. Encoding can mutate
     * shared dither/perimeter state; there is no return status. The selected
     * concrete converter states its representation and direction.
     */
    void (*tfunc)(LogLuvState *, uint8_t *, tmsize_t);

    /**
     * @brief Borrowed saved parent getter under the declared compatible method
     * type.
     */
    TIFFVSetMethod vgetparent;
    /** @brief Borrowed saved parent setter restored during cleanup. */
    TIFFVSetMethod vsetparent;
};

#define DecoderState(tif) ((LogLuvState *)(tif)->tif_data)
#define EncoderState(tif) ((LogLuvState *)(tif)->tif_data)

#define SGILOGDATAFMT_UNKNOWN (-1)

#define MINRUN 4 /* minimum run length */

/**
 * @brief Flush the raw data buffer when fewer than @p need bytes remain.
 * @ingroup libtiff_private_sgilog
 *
 * If the local remaining count (*occ) already satisfies @p need,
 * returns immediately with no I/O.  Otherwise publishes the local
 * cursor into tif->tif_rawcp / tif->tif_rawcc, calls
 * TIFFFlushData1(), and reloads *opp / *occ from the refreshed
 * handle state.  A successful flush can never provide more than
 * tif_rawdatasize bytes, so the caller must still verify capacity
 * via LogLuvFits() before writing.  On flush failure *opp and *occ
 * are not reloaded; diagnostics are emitted by TIFFFlushData1.
 * No allocation occurs; opp and occ are borrowed in/out pointers.
 *
 * @param[in,out] tif Live SGILog handle whose raw cursor and count
 * may change across the flush.
 * @param[in,out] opp Borrowed pointer to the encoder's local raw
 * output cursor; updated on successful flush.
 * @param[in,out] occ Borrowed pointer to the local remaining byte
 * count; updated on successful flush.
 * @param[in] need Minimum bytes the caller requires before writing.
 * @return One if *occ already provided @p need bytes or the flush
 * succeeded (a successful flush still does not guarantee @p need
 * bytes; the caller must re-check, e.g. via LogLuvFits()); zero if
 * TIFFFlushData1() failed.
 */
static int LogLuvReserve(TIFF *tif, uint8_t **opp, tmsize_t *occ, tmsize_t need)
{
    if (*occ >= need)
    {
        return (1);
    }
    tif->tif_rawcp = *opp;
    tif->tif_rawcc = tif->tif_rawdatasize - *occ;
    if (!TIFFFlushData1(tif))
    {
        return (0);
    }
    *opp = tif->tif_rawcp;
    *occ = tif->tif_rawdatasize - tif->tif_rawcc;
    return (1);
}

/**
 * @brief Verify that @p need bytes fit before the raw buffer end.
 * @ingroup libtiff_private_sgilog
 *
 * One loop iteration of the run-length encoders can emit a 128-byte
 * literal block followed by a 2-byte run; a raw data buffer smaller
 * than that used to be silently overrun.  This helper reports an
 * error via TIFFErrorExtR() and returns zero instead.  It does not
 * write to the raw buffer or modify any cursor.
 *
 * @param[in] tif Live SGILog handle; only tif_rawdata and
 * tif_rawdatasize are read.
 * @param[in] module Borrowed diagnostic prefix string.
 * @param[in] op Borrowed pointer to the current output cursor
 * within the raw buffer.
 * @param[in] need Number of bytes the next write unit requires.
 * @return One if @p need bytes fit between @p op and the buffer
 * end; zero otherwise (error already reported).
 */
static int LogLuvFits(TIFF *tif, const char *module, const uint8_t *op,
                      tmsize_t need)
{
    if (need <= (tmsize_t)(tif->tif_rawdata + tif->tif_rawdatasize - op))
    {
        return (1);
    }
    TIFFErrorExtR(tif, module,
                  "Raw data buffer of %" TIFF_SSIZE_FORMAT
                  " bytes is too small for SGILog encoding",
                  tif->tif_rawdatasize);
    return (0);
}

static void L16toL16(LogLuvState *sp, uint8_t *op, tmsize_t n);
static void L16fromL16(LogLuvState *sp, uint8_t *op, tmsize_t n);
static void LuvRawToRaw(LogLuvState *sp, uint8_t *op, tmsize_t n);
static void LuvRawFromRaw(LogLuvState *sp, uint8_t *op, tmsize_t n);
static void LogLuvForgetGuess(TIFF *tif, uint32_t tag);

/*
 * Decode a string of 16-bit gray pixels.
 */
/**
 * @brief Decode two compressed luminance byte planes and translate one row.
 * @ingroup libtiff_private_sgilog
 *
 * Requires successful setup, sample zero, positive pixel_size and a complete
 * nonnegative pixel extent; a translation buffer shorter than the row is
 * diagnosed and rejected. Reconstructs staging from two run-length coded
 * byte planes, then copies encoded values or invokes tfunc. Compressed runs
 * are clipped to the requested pixel count. Short input diagnoses, commits
 * consumed raw cursors and zeroes the occ caller bytes, as does a
 * too-short translation buffer; output conversion is deferred until staging
 * succeeds. State/tbuf/raw progress can
 * change on failure. No allocation, direct client I/O, shared-state access
 * or caller ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @param[out] op Caller output for occ/pixel_size pixels in the selected
 * user format.
 * @param[in] occ Nonnegative whole-pixel output byte count.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One after reconstructed output, zero on translation-capacity or
 * short-input rejection.
 */
static int LogL16Decode(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s)
{
    static const char module[] = "LogL16Decode";
    LogLuvState *sp = DecoderState(tif);
    int shft;
    tmsize_t i;
    tmsize_t npixels;
    unsigned char *bp;
    int16_t *tp;
    int16_t b;
    tmsize_t cc;
    int rc;

    (void)s;
    assert(s == 0);
    assert(sp != NULL);

    npixels = occ / sp->pixel_size;

    if (sp->tbuflen < npixels)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(op, 0, occ);
        TIFFErrorExtR(tif, module, "Translation buffer too short");
        return (0);
    }
    tp = (int16_t *)sp->tbuf;
    _TIFFmemset((void *)tp, 0, npixels * (tmsize_t)sizeof(tp[0]));

    bp = (unsigned char *)tif->tif_rawcp;
    cc = tif->tif_rawcc;
    /* get each byte string */
    for (shft = 8; shft >= 0; shft -= 8)
    {
        for (i = 0; i < npixels && cc > 0;)
        {
            if (*bp >= 128)
            { /* run */
                if (cc < 2)
                {
                    break;
                }
                rc = *bp++ + (2 - 128);
                b = (int16_t)(*bp++ << shft);
                cc -= 2;
                while (rc-- && i < npixels)
                {
                    tp[i] = (int16_t)(tp[i] | b);
                    i++;
                }
            }
            else
            {               /* non-run */
                rc = *bp++; /* nul is noop */
                while (--cc && rc-- && i < npixels)
                {
                    tp[i] = (int16_t)(tp[i] | (int16_t)(*bp++ << shft));
                    i++;
                }
            }
        }
        if (i != npixels)
        {
            /* Clear the part of the buffer that is not written. */
            _TIFFmemset(op, 0, occ);
            TIFFErrorExtR(tif, module,
                          "Not enough data at row %" PRIu32
                          " (short %" TIFF_SSIZE_FORMAT " pixels)",
                          tif->tif_dir.td_row, npixels - i);
            tif->tif_rawcp = (uint8_t *)bp;
            tif->tif_rawcc = cc;
            return (0);
        }
    }
    if (sp->user_datafmt == SGILOGDATAFMT_16BIT)
    {
        L16toL16(sp, op, npixels);
    }
    else
    {
        (*sp->tfunc)(sp, op, npixels);
    }
    tif->tif_rawcp = (uint8_t *)bp;
    tif->tif_rawcc = cc;
    return (1);
}

/*
 * Decode a string of 24-bit pixels.
 */
/**
 * @brief Decode three stored bytes per packed colour pixel and translate one
 * row.
 * @ingroup libtiff_private_sgilog
 *
 * Requires successful setup, sample zero, positive pixel_size and a complete
 * nonnegative pixel extent; a translation buffer shorter than the row is
 * diagnosed and rejected. Unpacks fixed three-byte pixels into staging
 * (there is no run coding), then copies raw values or invokes tfunc. Short
 * input diagnoses, commits consumed raw cursors and zeroes the occ caller
 * bytes, as does a too-short translation buffer. State/tbuf/raw progress can
 * change on failure. No allocation, direct client I/O, shared-state access or
 * caller ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @param[out] op Caller output for occ/pixel_size pixels in the selected
 * user format.
 * @param[in] occ Nonnegative whole-pixel output byte count.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One after reconstructed output, zero on translation-capacity or
 * short-input rejection.
 */
static int LogLuvDecode24(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s)
{
    static const char module[] = "LogLuvDecode24";
    LogLuvState *sp = DecoderState(tif);
    tmsize_t cc;
    tmsize_t i;
    tmsize_t npixels;
    unsigned char *bp;
    uint32_t *tp;

    (void)s;
    assert(s == 0);
    assert(sp != NULL);

    npixels = occ / sp->pixel_size;

    if (sp->tbuflen < npixels)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(op, 0, occ);
        TIFFErrorExtR(tif, module, "Translation buffer too short");
        return (0);
    }
    tp = (uint32_t *)sp->tbuf;
    /* copy to array of uint32_t */
    bp = (unsigned char *)tif->tif_rawcp;
    cc = tif->tif_rawcc;
    for (i = 0; i < npixels && cc >= 3; i++)
    {
        tp[i] = (uint32_t)bp[0] << 16 | (uint32_t)bp[1] << 8 | bp[2];
        bp += 3;
        cc -= 3;
    }
    tif->tif_rawcp = (uint8_t *)bp;
    tif->tif_rawcc = cc;
    if (i != npixels)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(op, 0, occ);
        TIFFErrorExtR(tif, module,
                      "Not enough data at row %" PRIu32
                      " (short %" TIFF_SSIZE_FORMAT " pixels)",
                      tif->tif_dir.td_row, npixels - i);
        return (0);
    }
    if (sp->user_datafmt == SGILOGDATAFMT_RAW)
    {
        LuvRawToRaw(sp, op, npixels);
    }
    else
    {
        (*sp->tfunc)(sp, op, npixels);
    }
    return (1);
}

/*
 * Decode a string of 32-bit pixels.
 */
/**
 * @brief Decode four compressed colour byte planes and translate one row.
 * @ingroup libtiff_private_sgilog
 *
 * Requires successful setup, sample zero, positive pixel_size and a complete
 * nonnegative pixel extent; a translation buffer shorter than the row is
 * diagnosed and rejected. Reconstructs staging from four run-length coded
 * byte planes, then copies raw values or invokes tfunc. Compressed runs are
 * clipped to the requested pixel count. Short input diagnoses, commits
 * consumed raw cursors and zeroes the occ caller bytes, as does a too-short
 * translation buffer; output conversion is deferred until staging succeeds.
 * State/tbuf/raw progress can change on failure. No allocation, direct client
 * I/O, shared-state access or caller ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @param[out] op Caller output for occ/pixel_size pixels in the selected
 * user format.
 * @param[in] occ Nonnegative whole-pixel output byte count.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One after reconstructed output, zero on translation-capacity or
 * short-input rejection.
 */
static int LogLuvDecode32(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s)
{
    static const char module[] = "LogLuvDecode32";
    LogLuvState *sp;
    int shft;
    tmsize_t i;
    tmsize_t npixels;
    unsigned char *bp;
    uint32_t *tp;
    uint32_t b;
    tmsize_t cc;
    int rc;

    (void)s;
    assert(s == 0);
    sp = DecoderState(tif);
    assert(sp != NULL);

    npixels = occ / sp->pixel_size;

    if (sp->tbuflen < npixels)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(op, 0, occ);
        TIFFErrorExtR(tif, module, "Translation buffer too short");
        return (0);
    }
    tp = (uint32_t *)sp->tbuf;
    _TIFFmemset((void *)tp, 0, npixels * (tmsize_t)sizeof(tp[0]));

    bp = (unsigned char *)tif->tif_rawcp;
    cc = tif->tif_rawcc;
    /* get each byte string */
    for (shft = 24; shft >= 0; shft -= 8)
    {
        for (i = 0; i < npixels && cc > 0;)
        {
            if (*bp >= 128)
            { /* run */
                if (cc < 2)
                {
                    break;
                }
                rc = *bp++ + (2 - 128);
                b = (uint32_t)*bp++ << shft;
                cc -= 2;
                while (rc-- && i < npixels)
                {
                    tp[i++] |= b;
                }
            }
            else
            {               /* non-run */
                rc = *bp++; /* nul is noop */
                while (--cc && rc-- && i < npixels)
                {
                    tp[i++] |= (uint32_t)*bp++ << shft;
                }
            }
        }
        if (i != npixels)
        {
            /* Clear the part of the buffer that is not written. */
            _TIFFmemset(op, 0, occ);
            TIFFErrorExtR(tif, module,
                          "Not enough data at row %" PRIu32
                          " (short %" TIFF_SSIZE_FORMAT " pixels)",
                          tif->tif_dir.td_row, npixels - i);
            tif->tif_rawcp = (uint8_t *)bp;
            tif->tif_rawcc = cc;
            return (0);
        }
    }
    if (sp->user_datafmt == SGILOGDATAFMT_RAW)
    {
        LuvRawToRaw(sp, op, npixels);
    }
    else
    {
        (*sp->tfunc)(sp, op, npixels);
    }
    tif->tif_rawcp = (uint8_t *)bp;
    tif->tif_rawcc = cc;
    return (1);
}

/*
 * Decode a strip of pixels.  We break it into rows to
 * maintain synchrony with the encode algorithm, which
 * is row by row.
 */
/**
 * @brief Decode complete SGILog strip rows through the selected row callback.
 * @ingroup libtiff_private_sgilog
 *
 * Queries the positive decoded scanline byte size, rejects fractional
 * requests and dispatches one row at a time. Requires nonnegative
 * complete-row extent and a selected callback. Continues for nonzero row
 * status; installed SGILog row decoders use zero/one. A zero row size or
 * fractional request zeroes all cc caller bytes; a row failure zeroes the
 * failed row and every later one. Earlier rows, raw state and codec/file
 * progress remain on failure. No result allocation or
 * ownership transfer; row decoder effects apply.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @param[out] bp Caller output of cc bytes.
 * @param[in] cc Byte count; a nonnegative multiple of TIFFScanlineSize.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One when all bytes processed, zero on zero-row-size, fractional
 * extent or row failure.
 */
static int LogLuvDecodeStrip(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    tmsize_t rowlen = TIFFScanlineSize(tif);

    if (rowlen == 0)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(bp, 0, cc);
        return 0;
    }

    if (cc % rowlen != 0)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(bp, 0, cc);
        TIFFErrorExtR(tif, "LogLuvDecodeStrip",
                      "Fractional scanline cannot be read");
        return 0;
    }
    while (cc && (*tif->tif_decoderow)(tif, bp, rowlen, s))
    {
        bp += rowlen;
        cc -= rowlen;
    }
    if (cc)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(bp, 0, cc);
        return (0);
    }
    return (1);
}

/*
 * Decode a tile of pixels.  We break it into rows to
 * maintain synchrony with the encode algorithm, which
 * is row by row.
 */
/**
 * @brief Decode complete SGILog tile rows through the selected row callback.
 * @ingroup libtiff_private_sgilog
 *
 * Queries the positive decoded tile-row byte size, rejects fractional
 * requests and dispatches one row at a time. Requires nonnegative
 * complete-row extent and a selected callback. Continues for nonzero row
 * status; installed SGILog row decoders use zero/one. A zero row size or
 * fractional request zeroes all cc caller bytes; a row failure zeroes the
 * failed row and every later one. Earlier rows, raw state and codec/file
 * progress remain on failure. No result allocation or
 * ownership transfer; row decoder effects apply.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @param[out] bp Caller output of cc bytes.
 * @param[in] cc Byte count; a nonnegative multiple of TIFFTileRowSize.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One when all bytes processed, zero on zero-row-size, fractional
 * extent or row failure.
 */
static int LogLuvDecodeTile(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    tmsize_t rowlen = TIFFTileRowSize(tif);

    if (rowlen == 0)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(bp, 0, cc);
        return 0;
    }

    if (cc % rowlen != 0)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(bp, 0, cc);
        TIFFErrorExtR(tif, "LogLuvDecodeTile",
                      "Fractional scanline cannot be read");
        return 0;
    }
    while (cc && (*tif->tif_decoderow)(tif, bp, rowlen, s))
    {
        bp += rowlen;
        cc -= rowlen;
    }
    if (cc)
    {
        /* Clear the part of the buffer that is not written. */
        _TIFFmemset(bp, 0, cc);
        return (0);
    }
    return (1);
}

/*
 * Encode a row of 16-bit pixels.
 */
/**
 * @brief Translate one input row and emit luminance byte-plane runs.
 * @ingroup libtiff_private_sgilog
 *
 * Requires successful setup, sample zero, positive pixel_size and complete
 * nonnegative pixel input; a translation buffer shorter than the row is
 * diagnosed and rejected. Copies native encoded/raw input or invokes tfunc,
 * then writes cached output and flushes as needed through LogLuvReserve().
 * Before each write, LogLuvFits() checks the space left in the raw buffer, so
 * a buffer too small for a literal packet (up to 128 bytes) or run is
 * diagnosed and rejected instead of overrun. Input remains caller-owned and
 * unchanged; translation may mutate shared dithering state, requiring
 * cross-thread serialisation. Flush errors diagnose where detected and can
 * leave partial stream/file progress. No rollback or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle and shared dithering operations.
 * @param[in] bp Caller input of cc bytes.
 * @param[in] cc Nonnegative byte count of whole user pixels.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One after row bytes buffered, zero on capacity validation or
 * flush failure.
 */
static int LogL16Encode(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    static const char module[] = "LogL16Encode";
    LogLuvState *sp = EncoderState(tif);
    int shft;
    tmsize_t i;
    tmsize_t j;
    tmsize_t npixels;
    uint8_t *op;
    int16_t *tp;
    int16_t b;
    tmsize_t occ;
    int rc = 0, mask;
    tmsize_t beg;

    (void)s;
    assert(s == 0);
    assert(sp != NULL);
    npixels = cc / sp->pixel_size;

    tp = (int16_t *)sp->tbuf;
    if (sp->tbuflen < npixels)
    {
        TIFFErrorExtR(tif, module, "Translation buffer too short");
        return (0);
    }
    if (sp->user_datafmt == SGILOGDATAFMT_16BIT)
    {
        L16fromL16(sp, bp, npixels);
    }
    else
    {
        (*sp->tfunc)(sp, bp, npixels);
    }
    /* compress each byte string */
    op = tif->tif_rawcp;
    occ = tif->tif_rawdatasize - tif->tif_rawcc;
    for (shft = 8; shft >= 0; shft -= 8)
    {
        for (i = 0; i < npixels; i += rc)
        {
            if (!LogLuvReserve(tif, &op, &occ, 4))
            {
                return (0);
            }
            mask = 0xff << shft; /* find next run */
            for (beg = i; beg < npixels; beg += rc)
            {
                b = (int16_t)(tp[beg] & mask);
                rc = 1;
                while (rc < 127 + 2 && beg + rc < npixels &&
                       (tp[beg + rc] & mask) == b)
                {
                    rc++;
                }
                if (rc >= MINRUN)
                {
                    break; /* long enough */
                }
            }
            if (beg - i > 1 && beg - i < MINRUN)
            {
                b = (int16_t)(tp[i] & mask); /*check short run */
                j = i + 1;
                while ((tp[j++] & mask) == b)
                {
                    if (j == beg)
                    {
                        if (!LogLuvFits(tif, module, op, 2))
                        {
                            return (0);
                        }
                        *op++ = (uint8_t)(128 - 2 + j - i);
                        *op++ = (uint8_t)(b >> shft);
                        occ -= 2;
                        i = beg;
                        break;
                    }
                }
            }
            while (i < beg)
            { /* write out non-run */
                j = beg - i;
                if (j > 127)
                {
                    j = 127;
                }
                if (!LogLuvReserve(tif, &op, &occ, j + 3))
                {
                    return (0);
                }
                if (!LogLuvFits(tif, module, op, j + 1))
                {
                    return (0);
                }
                *op++ = (uint8_t)j;
                occ--;
                while (j--)
                {
                    *op++ = (uint8_t)(tp[i++] >> shft & 0xff);
                    occ--;
                }
            }
            if (rc >= MINRUN)
            { /* write out run */
                if (!LogLuvFits(tif, module, op, 2))
                {
                    return (0);
                }
                *op++ = (uint8_t)(128 - 2 + rc);
                *op++ = (uint8_t)(tp[beg] >> shft & 0xff);
                occ -= 2;
            }
            else
            {
                rc = 0;
            }
        }
    }
    tif->tif_rawcp = op;
    tif->tif_rawcc = tif->tif_rawdatasize - occ;

    return (1);
}

/*
 * Encode a row of 24-bit pixels.
 */
/**
 * @brief Translate one input row and emit three-byte packed colour pixels.
 * @ingroup libtiff_private_sgilog
 *
 * Requires successful setup, sample zero, positive pixel_size and complete
 * nonnegative pixel input; a translation buffer shorter than the row is
 * diagnosed and rejected. Copies native encoded/raw input or invokes tfunc,
 * then writes cached output and flushes as needed. A raw buffer that cannot
 * hold three bytes after a flush is diagnosed and rejected instead of
 * overrun. Input remains caller-owned and unchanged;
 * translation may mutate the shared _TIFFRand dithering state and lazily fill
 * the shared oog_encode table, requiring cross-thread serialisation. Flush
 * errors diagnose where detected and can leave partial stream/file progress. No
 * rollback or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle and shared dithering operations.
 * @param[in] bp Caller input of cc bytes.
 * @param[in] cc Nonnegative byte count of whole user pixels.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One after row bytes buffered, zero on capacity validation or
 * flush failure.
 */
static int LogLuvEncode24(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    static const char module[] = "LogLuvEncode24";
    LogLuvState *sp = EncoderState(tif);
    tmsize_t i;
    tmsize_t npixels;
    tmsize_t occ;
    uint8_t *op;
    uint32_t *tp;

    (void)s;
    assert(s == 0);
    assert(sp != NULL);
    npixels = cc / sp->pixel_size;

    tp = (uint32_t *)sp->tbuf;
    if (sp->tbuflen < npixels)
    {
        TIFFErrorExtR(tif, module, "Translation buffer too short");
        return (0);
    }
    if (sp->user_datafmt == SGILOGDATAFMT_RAW)
    {
        LuvRawFromRaw(sp, bp, npixels);
    }
    else
    {
        (*sp->tfunc)(sp, bp, npixels);
    }
    /* write out encoded pixels */
    op = tif->tif_rawcp;
    occ = tif->tif_rawdatasize - tif->tif_rawcc;
    for (i = npixels; i--;)
    {
        if (!LogLuvReserve(tif, &op, &occ, 3))
        {
            return (0);
        }
        if (!LogLuvFits(tif, module, op, 3))
        {
            return (0);
        }
        *op++ = (uint8_t)(*tp >> 16);
        *op++ = (uint8_t)(*tp >> 8 & 0xff);
        *op++ = (uint8_t)(*tp++ & 0xff);
        occ -= 3;
    }
    tif->tif_rawcp = op;
    tif->tif_rawcc = tif->tif_rawdatasize - occ;

    return (1);
}

/*
 * Encode a row of 32-bit pixels.
 */
/**
 * @brief Translate one input row and emit colour byte-plane runs.
 * @ingroup libtiff_private_sgilog
 *
 * Requires successful setup, sample zero, positive pixel_size and complete
 * nonnegative pixel input; a translation buffer shorter than the row is
 * diagnosed and rejected. Copies native encoded/raw input or invokes tfunc,
 * then writes cached output and flushes as needed through LogLuvReserve().
 * Before each write, LogLuvFits() checks the space left in the raw buffer, so
 * a buffer too small for a literal packet (up to 128 bytes) or run is
 * diagnosed and rejected instead of overrun. Input remains caller-owned and
 * unchanged; translation may mutate shared dithering state, requiring
 * cross-thread serialisation. Flush errors diagnose where detected and can
 * leave partial stream/file progress. No rollback or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle and shared dithering operations.
 * @param[in] bp Caller input of cc bytes.
 * @param[in] cc Nonnegative byte count of whole user pixels.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One after row bytes buffered, zero on capacity validation or
 * flush failure.
 */
static int LogLuvEncode32(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    static const char module[] = "LogLuvEncode32";
    LogLuvState *sp = EncoderState(tif);
    int shft;
    tmsize_t i;
    tmsize_t j;
    tmsize_t npixels;
    uint8_t *op;
    uint32_t *tp;
    uint32_t b;
    tmsize_t occ;
    int rc = 0;
    tmsize_t beg;

    (void)s;
    assert(s == 0);
    assert(sp != NULL);

    npixels = cc / sp->pixel_size;

    tp = (uint32_t *)sp->tbuf;
    if (sp->tbuflen < npixels)
    {
        TIFFErrorExtR(tif, module, "Translation buffer too short");
        return (0);
    }
    if (sp->user_datafmt == SGILOGDATAFMT_RAW)
    {
        LuvRawFromRaw(sp, bp, npixels);
    }
    else
    {
        (*sp->tfunc)(sp, bp, npixels);
    }
    /* compress each byte string */
    op = tif->tif_rawcp;
    occ = tif->tif_rawdatasize - tif->tif_rawcc;
    for (shft = 24; shft >= 0; shft -= 8)
    {
        const uint32_t mask = 0xffU << shft; /* find next run */
        for (i = 0; i < npixels; i += rc)
        {
            if (!LogLuvReserve(tif, &op, &occ, 4))
            {
                return (0);
            }
            for (beg = i; beg < npixels; beg += rc)
            {
                b = tp[beg] & mask;
                rc = 1;
                while (rc < 127 + 2 && beg + rc < npixels &&
                       (tp[beg + rc] & mask) == b)
                {
                    rc++;
                }
                if (rc >= MINRUN)
                {
                    break; /* long enough */
                }
            }
            if (beg - i > 1 && beg - i < MINRUN)
            {
                b = tp[i] & mask; /* check short run */
                j = i + 1;
                while ((tp[j++] & mask) == b)
                {
                    if (j == beg)
                    {
                        if (!LogLuvFits(tif, module, op, 2))
                        {
                            return (0);
                        }
                        *op++ = (uint8_t)(128 - 2 + j - i);
                        *op++ = (uint8_t)(b >> shft);
                        occ -= 2;
                        i = beg;
                        break;
                    }
                }
            }
            while (i < beg)
            { /* write out non-run */
                j = beg - i;
                if (j > 127)
                {
                    j = 127;
                }
                if (!LogLuvReserve(tif, &op, &occ, j + 3))
                {
                    return (0);
                }
                if (!LogLuvFits(tif, module, op, j + 1))
                {
                    return (0);
                }
                *op++ = (uint8_t)j;
                occ--;
                while (j--)
                {
                    *op++ = (uint8_t)(tp[i++] >> shft & 0xff);
                    occ--;
                }
            }
            if (rc >= MINRUN)
            { /* write out run */
                if (!LogLuvFits(tif, module, op, 2))
                {
                    return (0);
                }
                *op++ = (uint8_t)(128 - 2 + rc);
                *op++ = (uint8_t)(tp[beg] >> shft & 0xff);
                occ -= 2;
            }
            else
            {
                rc = 0;
            }
        }
    }
    tif->tif_rawcp = op;
    tif->tif_rawcc = tif->tif_rawdatasize - occ;

    return (1);
}

/*
 * Encode a strip of pixels.  We break it into rows to
 * avoid encoding runs across row boundaries.
 */
/**
 * @brief Encode complete SGILog strip rows through the selected row callback.
 * @ingroup libtiff_private_sgilog
 *
 * Queries the positive decoded scanline byte size, rejects fractional
 * requests and dispatches one row at a time. Requires nonnegative
 * complete-row extent and a selected callback. Continues only for callback
 * status exactly one. Earlier rows, raw state and codec/file progress
 * remain on failure. No result allocation or ownership transfer; row
 * converter/dither/I/O effects apply.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle and shared dithering operations.
 * @param[in] bp Caller input of cc bytes.
 * @param[in] cc Byte count; a nonnegative multiple of TIFFScanlineSize.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One when all bytes processed, zero on zero-row-size, fractional
 * extent or row failure.
 */
static int LogLuvEncodeStrip(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    tmsize_t rowlen = TIFFScanlineSize(tif);

    if (rowlen == 0)
    {
        return 0;
    }

    if (cc % rowlen != 0)
    {
        TIFFErrorExtR(tif, "LogLuvEncodeStrip",
                      "Fractional scanline cannot be written");
        return 0;
    }
    while (cc && (*tif->tif_encoderow)(tif, bp, rowlen, s) == 1)
    {
        bp += rowlen;
        cc -= rowlen;
    }
    return (cc == 0);
}

/*
 * Encode a tile of pixels.  We break it into rows to
 * avoid encoding runs across row boundaries.
 */
/**
 * @brief Encode complete SGILog tile rows through the selected row callback.
 * @ingroup libtiff_private_sgilog
 *
 * Queries the positive decoded tile-row byte size, rejects fractional
 * requests and dispatches one row at a time. Requires nonnegative
 * complete-row extent and a selected callback. Continues only for callback
 * status exactly one. Earlier rows, raw state and codec/file progress
 * remain on failure. No result allocation or ownership transfer; row
 * converter/dither/I/O effects apply.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle and shared dithering operations.
 * @param[in] bp Caller input of cc bytes.
 * @param[in] cc Byte count; a nonnegative multiple of TIFFTileRowSize.
 * @param[in] s Sample zero; row methods assert this for contiguous/gray
 * coding.
 * @return One when all bytes processed, zero on zero-row-size, fractional
 * extent or row failure.
 */
static int LogLuvEncodeTile(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    tmsize_t rowlen = TIFFTileRowSize(tif);

    if (rowlen == 0)
    {
        return 0;
    }

    if (cc % rowlen != 0)
    {
        TIFFErrorExtR(tif, "LogLuvEncodeTile",
                      "Fractional scanline cannot be written");
        return 0;
    }
    while (cc && (*tif->tif_encoderow)(tif, bp, rowlen, s) == 1)
    {
        bp += rowlen;
        cc -= rowlen;
    }
    return (cc == 0);
}

/*
 * Encode/Decode functions for converting to and from user formats.
 */

#include "uvcode.h"

#ifndef UVSCALE
#define U_NEU 0.210526316
#define V_NEU 0.473684211
#define UVSCALE 410.
#endif

#ifndef M_LN2
#define M_LN2 0.69314718055994530942
#endif
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define TIFF_RAND_MAX 32767

// From POSIX.1-2001 as an example of an implementation of rand()
/**
 * @brief Advance the shared SGILog pseudo-random dither generator.
 * @ingroup libtiff_private_sgilog
 *
 * Seeds a static counter from time when zero, advances a fixed
 * linear-congruential recurrence and returns fifteen output bits. State is
 * process-global and unsynchronised; serialise all calls/dithered
 * conversions across threads. No heap allocation, TIFF diagnostics, client
 * I/O, returned storage or ownership transfer.
 *
 * @return Pseudo-random integer from zero through TIFF_RAND_MAX.
 */
static uint32_t _TIFFRand(void)
{
    static uint32_t nCounter = 0;
    if (!nCounter)
    {
        nCounter = (uint32_t)(time(NULL) & UINT32_MAX);
    }
    ++nCounter;
    uint32_t nCounterLocal =
        (uint32_t)(((uint64_t)(nCounter) * 1103515245U + 12345U) & UINT32_MAX);
    nCounter = nCounterLocal;
    return (nCounterLocal / 65536U) % (TIFF_RAND_MAX + 1);
}

/**
 * @brief Quantise a finite value with optional shared random dithering.
 * @ingroup libtiff_private_sgilog
 *
 * Requires the input and dithered result to fit int. NODITHER casts
 * directly, otherwise adds uniform approximate half-unit noise from
 * _TIFFRand before truncation. Serialise shared random-state access. No
 * heap allocation, client I/O, diagnostics or ownership transfer.
 *
 * @param[in] x Finite value whose quantisation and dithered result fit int.
 * @param[in] m NODITHER for direct truncation, otherwise shared random
 * dithering.
 * @return Truncated or dithered integer; no error sentinel.
 */
static int tiff_itrunc(double x, int m)
{
    if (m == SGILOGENCODE_NODITHER)
    {
        return (int)x;
    }
    return (int)(x + _TIFFRand() * (1. / TIFF_RAND_MAX) - .5);
}

#if !LOGLUV_PUBLIC
static
#endif
    double LogL16toY(int p16) /* compute luminance from 16-bit LogL */
{
    int Le = p16 & 0x7fff;
    double Y;

    if (!Le)
    {
        return (0.);
    }
    Y = exp(M_LN2 / 256. * (Le + .5) - M_LN2 * 64.);
    return (!(p16 & 0x8000) ? Y : -Y);
}

#if !LOGLUV_PUBLIC
static
#endif
    int LogL16fromY(double Y, int em) /* get 16-bit LogL from Y */
{
    if (Y >= 1.8371976e19)
    {
        return (0x7fff);
    }
    if (Y <= -1.8371976e19)
    {
        return (0xffff);
    }
    if (Y > 5.4136769e-20)
    {
        return tiff_itrunc(256. * (log2(Y) + 64.), em);
    }
    if (Y < -5.4136769e-20)
    {
        return (~0x7fff | tiff_itrunc(256. * (log2(-Y) + 64.), em));
    }
    return (0);
}

/*
 * SGILOGDATAFMT_* buffers are application-facing user data buffers in native
 * byte order.  The helpers below do not perform TIFF file byte-order
 * conversion; they only avoid unaligned typed access to public byte buffers.
 * Use fixed-size memcpy() calls directly so optimizing compilers can expand
 * them in these per-pixel paths.  _TIFFmemcpy() is an out-of-line wrapper in
 * non-LTO builds.
 */
/**
 * @brief Read one native-order float through unaligned bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Uses fixed-size memcpy on sufficient live byte storage. No byte-order
 * conversion, allocation, I/O, diagnostics, retained pointer or ownership
 * transfer.
 *
 * @param[in] cp Readable bytes for one native value; unaligned allowed.
 * @return Loaded native value.
 */
static float LogLuvLoadFloatNativeUnaligned(const uint8_t *cp)
{
    float v;
    memcpy(&v, cp, sizeof(v));
    return v;
}

/**
 * @brief Write one native-order float through unaligned bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Uses fixed-size memcpy on sufficient live byte storage. No byte-order
 * conversion, allocation, I/O, diagnostics, retained pointer or ownership
 * transfer.
 *
 * @param[out] cp Writable bytes for one native value; unaligned allowed.
 * @param[in] v Value to store.
 */
static void LogLuvStoreFloatNativeUnaligned(uint8_t *cp, float v)
{
    memcpy(cp, &v, sizeof(v));
}

/**
 * @brief Read one native-order signed sixteen-bit value through unaligned
 * bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Uses fixed-size memcpy on sufficient live byte storage. No byte-order
 * conversion, allocation, I/O, diagnostics, retained pointer or ownership
 * transfer.
 *
 * @param[in] cp Readable bytes for one native value; unaligned allowed.
 * @return Loaded native value.
 */
static int16_t LogLuvLoad16NativeUnaligned(const uint8_t *cp)
{
    int16_t v;
    memcpy(&v, cp, sizeof(v));
    return v;
}

/**
 * @brief Write one native-order signed sixteen-bit value through unaligned
 * bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Uses fixed-size memcpy on sufficient live byte storage. No byte-order
 * conversion, allocation, I/O, diagnostics, retained pointer or ownership
 * transfer.
 *
 * @param[out] cp Writable bytes for one native value; unaligned allowed.
 * @param[in] v Value to store.
 */
static void LogLuvStore16NativeUnaligned(uint8_t *cp, int16_t v)
{
    memcpy(cp, &v, sizeof(v));
}

/**
 * @brief Read one native-order unsigned thirty-two-bit value through unaligned
 * bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Uses fixed-size memcpy on sufficient live byte storage. No byte-order
 * conversion, allocation, I/O, diagnostics, retained pointer or ownership
 * transfer.
 *
 * @param[in] cp Readable bytes for one native value; unaligned allowed.
 * @return Loaded native value.
 */
static uint32_t LogLuvLoad32NativeUnaligned(const uint8_t *cp)
{
    uint32_t v;
    memcpy(&v, cp, sizeof(v));
    return v;
}

/**
 * @brief Write one native-order unsigned thirty-two-bit value through unaligned
 * bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Uses fixed-size memcpy on sufficient live byte storage. No byte-order
 * conversion, allocation, I/O, diagnostics, retained pointer or ownership
 * transfer.
 *
 * @param[out] cp Writable bytes for one native value; unaligned allowed.
 * @param[in] v Value to store.
 */
static void LogLuvStore32NativeUnaligned(uint8_t *cp, uint32_t v)
{
    memcpy(cp, &v, sizeof(v));
}

/**
 * @brief Copy encoded luminance words from staging to native caller bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Copies n native
 * int16_t words one at a time through the unaligned store helper; no
 * conversion, dithering or shared state. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void L16toL16(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    int16_t *l16 = (int16_t *)sp->tbuf;

    while (n-- > 0)
    {
        LogLuvStore16NativeUnaligned(op, *l16++);
        op += sizeof(int16_t);
    }
}

/**
 * @brief Copy native caller luminance words into staging.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Copies n native
 * int16_t words one at a time through the unaligned load helper; no
 * conversion, dithering or shared state. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in,out] sp Borrowed live codec state whose aligned translation
 * storage receives n staged pixels; encode_meth is not used.
 * @param[in] op Caller input of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void L16fromL16(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    int16_t *l16 = (int16_t *)sp->tbuf;

    while (n-- > 0)
    {
        *l16++ = LogLuvLoad16NativeUnaligned(op);
        op += sizeof(int16_t);
    }
}

/**
 * @brief Copy packed LogLuv words from staging to native caller bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Copies n native
 * uint32_t words one at a time through the unaligned store helper; no
 * conversion, dithering or shared state. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void LuvRawToRaw(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        LogLuvStore32NativeUnaligned(op, *luv++);
        op += sizeof(uint32_t);
    }
}

/**
 * @brief Copy native caller LogLuv words into staging.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Copies n native
 * uint32_t words one at a time through the unaligned load helper; no
 * conversion, dithering or shared state. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in,out] sp Borrowed live codec state whose aligned translation
 * storage receives n staged pixels; encode_meth is not used.
 * @param[in] op Caller input of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void LuvRawFromRaw(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        *luv++ = LogLuvLoad32NativeUnaligned(op);
        op += sizeof(uint32_t);
    }
}

/**
 * @brief Convert staged LogL16 values to native float luminance.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Decodes each code with
 * LogL16toY and stores one native float per pixel; unaligned output is
 * allowed. Touches no shared state. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void L16toY(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    int16_t *l16 = (int16_t *)sp->tbuf;

    while (n-- > 0)
    {
        LogLuvStoreFloatNativeUnaligned(op, (float)LogL16toY(*l16++));
        op += sizeof(float);
    }
}

/**
 * @brief Convert staged LogL16 values to clipped gamma-two grayscale bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Decodes each code with
 * LogL16toY and writes one byte per pixel as 256*sqrt(Y), clipped to 0..255.
 * Touches no shared state. No allocation, I/O, diagnostics or status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void L16toGry(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    int16_t *l16 = (int16_t *)sp->tbuf;
    uint8_t *gp = op;

    while (n-- > 0)
    {
        double Y = LogL16toY(*l16++);
        *gp++ = (uint8_t)((Y <= 0.)   ? 0
                          : (Y >= 1.) ? 255
                                      : (int)(256. * sqrt(Y)));
    }
}

/**
 * @brief Quantise native float luminance into staged LogL16 codes.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Encodes one native
 * float per pixel (unaligned input allowed) with LogL16fromY. When
 * encode_meth is SGILOGENCODE_RANDITHER, dithering advances the
 * process-global, unsynchronised _TIFFRand state; serialise such calls
 * across threads. No allocation, I/O, diagnostics or status result.
 *
 * @param[in,out] sp Borrowed live codec state whose aligned translation
 * storage receives n staged pixels; encode_meth selects truncation or
 * random dithering.
 * @param[in] op Caller input of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void L16fromY(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    int16_t *l16 = (int16_t *)sp->tbuf;

    while (n-- > 0)
    {
        *l16++ = (int16_t)(LogL16fromY(
            (double)LogLuvLoadFloatNativeUnaligned(op), sp->encode_meth));
        op += sizeof(float);
    }
}

#if !LOGLUV_PUBLIC
static
#endif
    void XYZtoRGB24(float *xyz, uint8_t *rgb)
{
    double r, g, b;
    /* assume CCIR-709 primaries */
    r = 2.690 * (double)xyz[0] + -1.276 * (double)xyz[1] +
        -0.414 * (double)xyz[2];
    g = -1.022 * (double)xyz[0] + 1.978 * (double)xyz[1] +
        0.044 * (double)xyz[2];
    b = 0.061 * (double)xyz[0] + -0.224 * (double)xyz[1] +
        1.163 * (double)xyz[2];
    /* assume 2.0 gamma for speed */
    /* could use integer sqrt approx., but this is probably faster */
    rgb[0] = (uint8_t)((r <= 0.) ? 0 : (r >= 1.) ? 255 : (int)(256. * sqrt(r)));
    rgb[1] = (uint8_t)((g <= 0.) ? 0 : (g >= 1.) ? 255 : (int)(256. * sqrt(g)));
    rgb[2] = (uint8_t)((b <= 0.) ? 0 : (b >= 1.) ? 255 : (int)(256. * sqrt(b)));
}

#if !LOGLUV_PUBLIC
static
#endif
    double LogL10toY(int p10) /* compute luminance from 10-bit LogL */
{
    if (p10 == 0)
    {
        return (0.);
    }
    return (exp(M_LN2 / 64. * (p10 + .5) - M_LN2 * 12.));
}

#if !LOGLUV_PUBLIC
static
#endif
    int LogL10fromY(double Y, int em) /* get 10-bit LogL from Y */
{
    if (Y >= 15.742)
    {
        return (0x3ff);
    }
    else if (!(Y > .00024283))
    {
        return (0);
    }
    else
    {
        return tiff_itrunc(64. * (log2(Y) + 12.), em);
    }
}

#define NANGLES 100
#define uv2ang(u, v)                                                           \
    ((NANGLES * .499999999 / M_PI) * atan2((v) - V_NEU, (u) - U_NEU) +         \
     .5 * NANGLES)

/**
 * @brief Map out-of-gamut chromaticity to a hue-matched boundary bin.
 * @ingroup libtiff_private_sgilog
 *
 * Requires coordinates that are not NaN; infinite ones give a finite hue
 * through atan2(). Lazily fills
 * a static perimeter lookup from immutable uv_row geometry and nearest
 * populated angles, then indexes it by atan2 hue. First-use initialisation
 * is unsynchronised and must be serialised across threads. No heap
 * allocation, I/O, diagnostics or ownership transfer.
 *
 * @param[in] u u-prime chromaticity coordinate, not NaN.
 * @param[in] v v-prime chromaticity coordinate, not NaN.
 * @return Selected chromaticity table index; no independent error status.
 */
static int oog_encode(double u, double v) /* encode out-of-gamut chroma */
{
    static int oog_table[NANGLES];
    static int initialized = 0;
    int i;

    if (!initialized)
    { /* set up perimeter table */
        double eps[NANGLES], ua, va, ang, epsa;
        int ui, vi, ustep;
        for (i = NANGLES; i--;)
        {
            eps[i] = 2.;
        }
        for (vi = UV_NVS; vi--;)
        {
            va = (double)UV_VSTART + ((double)vi + .5) * (double)UV_SQSIZ;
            ustep = uv_row[vi].nus - 1;
            if (vi == UV_NVS - 1 || vi == 0 || ustep <= 0)
            {
                ustep = 1;
            }
            for (ui = uv_row[vi].nus - 1; ui >= 0; ui -= ustep)
            {
                ua = (double)uv_row[vi].ustart +
                     ((double)ui + .5) * (double)UV_SQSIZ;
                ang = uv2ang(ua, va);
                i = (int)ang;
                epsa = fabs(ang - (i + .5));
                if (epsa < eps[i])
                {
                    oog_table[i] = uv_row[vi].ncum + ui;
                    eps[i] = epsa;
                }
            }
        }
        for (i = NANGLES; i--;) /* fill any holes */
        {
            if (eps[i] > 1.5)
            {
                int i1, i2;
                for (i1 = 1; i1 < NANGLES / 2; i1++)
                {
                    if (eps[(i + i1) % NANGLES] < 1.5)
                    {
                        break;
                    }
                }
                for (i2 = 1; i2 < NANGLES / 2; i2++)
                {
                    if (eps[(i + NANGLES - i2) % NANGLES] < 1.5)
                    {
                        break;
                    }
                }
                if (i1 < i2)
                {
                    oog_table[i] = oog_table[(i + i1) % NANGLES];
                }
                else
                {
                    oog_table[i] = oog_table[(i + NANGLES - i2) % NANGLES];
                }
            }
        }
        initialized = 1;
    }
    i = (int)uv2ang(u, v); /* look up hue angle */
    return (oog_table[i]);
}

#undef uv2ang
#undef NANGLES

#if !LOGLUV_PUBLIC
static
#endif
    int uv_encode(double u, double v, int em) /* encode (u',v') coordinates */
{
    unsigned int vi;
    int ui;

    /* check for NaN */
    if (isnan(u) || isnan(v))
    {
        u = U_NEU;
        v = V_NEU;
    }

    if (v < (double)UV_VSTART)
    {
        return oog_encode(u, v);
    }
    /* Check the row and column before converting them to int: a tiny
     * chromaticity denominator makes u or v huge, or infinite.  Dithering
     * in tiff_itrunc() moves a value by up to half a bin, so a value just
     * past the table can still select its last bin: allow one more bin
     * here, and let the checks after the conversion decide. */
    const double vs = (v - (double)UV_VSTART) * (1. / (double)UV_SQSIZ);
    if (!(vs < (double)UV_NVS + 1.))
    {
        return oog_encode(u, v);
    }
    vi = (unsigned int)tiff_itrunc(vs, em);
    if (vi >= UV_NVS)
    {
        return oog_encode(u, v);
    }
    if (u < (double)uv_row[vi].ustart)
    {
        return oog_encode(u, v);
    }
    const double us = (u - (double)uv_row[vi].ustart) * (1. / (double)UV_SQSIZ);
    if (!(us < (double)uv_row[vi].nus + 1.))
    {
        return oog_encode(u, v);
    }
    ui = tiff_itrunc(us, em);
    if (ui >= uv_row[vi].nus)
    {
        return oog_encode(u, v);
    }

    return (uv_row[vi].ncum + ui);
}

#if !LOGLUV_PUBLIC
static
#endif
    int uv_decode(double *up, double *vp, int c) /* decode (u',v') index */
{
    unsigned int upper, lower;
    int ui;
    unsigned int vi;

    if (c < 0 || c >= UV_NDIVS)
    {
        return (-1);
    }
    lower = 0; /* binary search */
    upper = UV_NVS;
    while (upper - lower > 1)
    {
        vi = (lower + upper) >> 1;
        ui = c - uv_row[vi].ncum;
        if (ui > 0)
        {
            lower = vi;
        }
        else if (ui < 0)
        {
            upper = vi;
        }
        else
        {
            lower = vi;
            break;
        }
    }
    vi = lower;
    ui = c - uv_row[vi].ncum;
    *up = (double)uv_row[vi].ustart + ((double)ui + .5) * (double)UV_SQSIZ;
    *vp = (double)UV_VSTART + ((double)vi + .5) * (double)UV_SQSIZ;
    return (0);
}

#if !LOGLUV_PUBLIC
static
#endif
    void LogLuv24toXYZ(uint32_t p, float *XYZ)
{
    int Ce;
    double L, u, v, s, x, y;
    /* decode luminance */
    L = LogL10toY((int)(p >> 14 & 0x3ff));
    if (L <= 0.)
    {
        XYZ[0] = XYZ[1] = XYZ[2] = 0.f;
        return;
    }
    /* decode color */
    Ce = (int)(p & 0x3fff);
    if (uv_decode(&u, &v, Ce) < 0)
    {
        u = U_NEU;
        v = V_NEU;
    }
    s = 1. / (6. * u - 16. * v + 12.);
    x = 9. * u * s;
    y = 4. * v * s;
    /* convert to XYZ */
    XYZ[0] = (float)(x / y * L);
    XYZ[1] = (float)L;
    XYZ[2] = (float)((1. - x - y) / y * L);
}

#if !LOGLUV_PUBLIC
static
#endif
    uint32_t LogLuv24fromXYZ(float *XYZ, int em)
{
    int Le, Ce;
    double u, v, s;
    /* encode luminance */
    Le = LogL10fromY((double)XYZ[1], em);
    /* encode color */
    s = (double)XYZ[0] + 15. * (double)XYZ[1] + 3. * (double)XYZ[2];
    if (!Le || !(s > 0.))
    {
        u = U_NEU;
        v = V_NEU;
    }
    else
    {
        u = 4. * (double)XYZ[0] / s;
        v = 9. * (double)XYZ[1] / s;
    }
    Ce = uv_encode(u, v, em);
    if (Ce < 0) /* never happens */
    {
        Ce = uv_encode(U_NEU, V_NEU, SGILOGENCODE_NODITHER);
    }
    /* combine encodings */
    return (uint32_t)Le << 14 | (uint32_t)Ce;
}

/**
 * @brief Convert staged LogLuv24 codes to native float XYZ triplets.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Decodes each code with
 * LogLuv24toXYZ and stores three native floats per pixel; unaligned output
 * is allowed. Invalid chromaticity indices decode as the neutral point.
 * Touches no shared state. No allocation, I/O, diagnostics or status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv24toXYZ(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        float xyz[3];
        LogLuv24toXYZ(*luv, xyz);
        LogLuvStoreFloatNativeUnaligned(op, xyz[0]);
        LogLuvStoreFloatNativeUnaligned(op + sizeof(float), xyz[1]);
        LogLuvStoreFloatNativeUnaligned(op + 2 * sizeof(float), xyz[2]);
        op += 3 * sizeof(float);
        luv++;
    }
}

/**
 * @brief Convert staged LogLuv24 codes to native signed Luv triplets.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Expands each code into
 * three native int16_t values: L as 4 * Le' + 13314 from the 10-bit log
 * luminance Le' alone (the chroma bits do not affect it), and u and v as u' and
 * v' scaled by 2^15. Invalid chromaticity indices decode as the neutral point.
 * Unaligned output is allowed. Touches no shared state. No allocation, I/O,
 * diagnostics or status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv24toLuv48(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        double u, v;
        int16_t luv0;
        int16_t luv1;
        int16_t luv2;

        luv0 = (int16_t)((*luv >> 12 & 0xffc) + 13314);
        if (uv_decode(&u, &v, (int)(*luv & 0x3fff)) < 0)
        {
            u = U_NEU;
            v = V_NEU;
        }
        luv1 = (int16_t)(u * (1 << 15));
        luv2 = (int16_t)(v * (1 << 15));
        LogLuvStore16NativeUnaligned(op, luv0);
        LogLuvStore16NativeUnaligned(op + sizeof(int16_t), luv1);
        LogLuvStore16NativeUnaligned(op + 2 * sizeof(int16_t), luv2);
        op += 3 * sizeof(int16_t);
        luv++;
    }
}

/**
 * @brief Convert staged LogLuv24 codes to clipped gamma-two RGB bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Decodes each code with
 * LogLuv24toXYZ and XYZtoRGB24, writing three bytes per pixel (CCIR-709
 * primaries, gamma 2, clipped to 0..255). Touches no shared state. No
 * allocation, I/O, diagnostics or status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv24toRGB(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;
    uint8_t *rgb = op;

    while (n-- > 0)
    {
        float xyz[3];

        LogLuv24toXYZ(*luv++, xyz);
        XYZtoRGB24(xyz, rgb);
        rgb += 3;
    }
}

/**
 * @brief Quantise native float XYZ triplets into LogLuv24 staging.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Encodes three native
 * floats per pixel (unaligned input allowed) with LogLuv24fromXYZ. When
 * encode_meth is SGILOGENCODE_RANDITHER, dithering advances the process-global,
 * unsynchronised _TIFFRand state. With either method, out-of-gamut chromaticity
 * may lazily initialise the process-global, unsynchronised oog_encode table.
 * Serialise such calls across threads. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in,out] sp Borrowed live codec state whose aligned translation
 * storage receives n staged pixels; encode_meth selects truncation or
 * random dithering.
 * @param[in] op Caller input of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv24fromXYZ(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        float xyz[3];
        xyz[0] = LogLuvLoadFloatNativeUnaligned(op);
        xyz[1] = LogLuvLoadFloatNativeUnaligned(op + sizeof(float));
        xyz[2] = LogLuvLoadFloatNativeUnaligned(op + 2 * sizeof(float));
        *luv++ = LogLuv24fromXYZ(xyz, sp->encode_meth);
        op += 3 * sizeof(float);
    }
}

/**
 * @brief Quantise native signed Luv triplets into LogLuv24 staging.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Encodes three native
 * int16_t values per pixel (unaligned input allowed): L is mapped to the
 * 10-bit Le' = (L - 13314) / 4, the inverse of Luv24toLuv48(), and clamped
 * to 0..1023 (so L below 13314 encodes as 0), and u, v (scaled by 2^15) are
 * encoded with uv_encode. When
 * encode_meth is SGILOGENCODE_RANDITHER, dithering advances the process-global,
 * unsynchronised _TIFFRand state. With either method, out-of-gamut chromaticity
 * may lazily initialise the process-global, unsynchronised oog_encode table.
 * Serialise such calls across threads. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in,out] sp Borrowed live codec state whose aligned translation
 * storage receives n staged pixels; encode_meth selects truncation or
 * random dithering.
 * @param[in] op Caller input of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv24fromLuv48(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        int Le, Ce;
        int16_t luv0 = LogLuvLoad16NativeUnaligned(op);
        int16_t luv1 = LogLuvLoad16NativeUnaligned(op + sizeof(int16_t));
        int16_t luv2 = LogLuvLoad16NativeUnaligned(op + 2 * sizeof(int16_t));

        /*
         * Le' = (L16 - 13314) / 4, the inverse of Luv24toLuv48() and of the
         * 4 * Le' + 13314 conversion documented at the top of this file.
         * Luminances below the 10-bit range clamp to 0 rather than letting
         * a negative Le' wrap in the 10-bit field.
         */
        if (luv0 <= 13314)
        {
            Le = 0;
        }
        else if (luv0 >= (1 << 12) + 13314)
        {
            Le = (1 << 10) - 1;
        }
        else if (sp->encode_meth == SGILOGENCODE_NODITHER)
        {
            Le = (luv0 - 13314) >> 2;
        }
        else
        {
            Le = tiff_itrunc(.25 * (luv0 - 13314.), sp->encode_meth);
            /* Dithering can round the top of the range up to 1 << 10. */
            if (Le > (1 << 10) - 1)
            {
                Le = (1 << 10) - 1;
            }
        }

        Ce = uv_encode((luv1 + .5) / (1 << 15), (luv2 + .5) / (1 << 15),
                       sp->encode_meth);
        if (Ce < 0) /* never happens */
        {
            Ce = uv_encode(U_NEU, V_NEU, SGILOGENCODE_NODITHER);
        }
        *luv++ = (uint32_t)Le << 14 | (uint32_t)Ce;
        op += 3 * sizeof(int16_t);
    }
}

#if !LOGLUV_PUBLIC
static
#endif
    void LogLuv32toXYZ(uint32_t p, float *XYZ)
{
    double L, u, v, s, x, y;
    /* decode luminance */
    L = LogL16toY((int)p >> 16);
    if (L <= 0.)
    {
        XYZ[0] = XYZ[1] = XYZ[2] = 0.f;
        return;
    }
    /* decode color */
    u = 1. / UVSCALE * ((p >> 8 & 0xff) + .5);
    v = 1. / UVSCALE * ((p & 0xff) + .5);
    s = 1. / (6. * u - 16. * v + 12.);
    x = 9. * u * s;
    y = 4. * v * s;
    /* convert to XYZ */
    XYZ[0] = (float)(x / y * L);
    XYZ[1] = (float)L;
    XYZ[2] = (float)((1. - x - y) / y * L);
}

#if !LOGLUV_PUBLIC
static
#endif
    uint32_t LogLuv32fromXYZ(float *XYZ, int em)
{
    unsigned int Le, ue, ve;
    double u, v, s;
    /* encode luminance: the 16-bit code, whose top bit is the sign (a
     * negative Y gives a negative int, with the sign bits set above it) */
    Le = (unsigned int)LogL16fromY((double)XYZ[1], em) & 0xffffU;
    /* encode color */
    s = (double)XYZ[0] + 15. * (double)XYZ[1] + 3. * (double)XYZ[2];
    if (!Le || !(s > 0.))
    {
        u = U_NEU;
        v = V_NEU;
    }
    else
    {
        u = 4. * (double)XYZ[0] / s;
        v = 9. * (double)XYZ[1] / s;
    }
    /* A tiny s makes u or v huge, or infinite: use the largest encoding
     * before converting to int. */
    if (!(u > 0.))
    {
        ue = 0;
    }
    else if (!(u < 256. / UVSCALE))
    {
        ue = 255;
    }
    else
    {
        ue = (unsigned int)tiff_itrunc(UVSCALE * u, em);
    }
    if (ue > 255)
    {
        ue = 255;
    }
    if (!(v > 0.))
    {
        ve = 0;
    }
    else if (!(v < 256. / UVSCALE))
    {
        ve = 255;
    }
    else
    {
        ve = (unsigned int)tiff_itrunc(UVSCALE * v, em);
    }
    if (ve > 255)
    {
        ve = 255;
    }
    /* combine encodings */
    return (Le << 16 | ue << 8 | ve);
}

/**
 * @brief Convert staged LogLuv32 codes to native float XYZ triplets.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Decodes each code with
 * LogLuv32toXYZ and stores three native floats per pixel; unaligned output
 * is allowed. Touches no shared state. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv32toXYZ(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        float xyz[3];
        LogLuv32toXYZ(*luv++, xyz);
        LogLuvStoreFloatNativeUnaligned(op, xyz[0]);
        LogLuvStoreFloatNativeUnaligned(op + sizeof(float), xyz[1]);
        LogLuvStoreFloatNativeUnaligned(op + 2 * sizeof(float), xyz[2]);
        op += 3 * sizeof(float);
    }
}

/**
 * @brief Convert staged LogLuv32 codes to native signed Luv triplets.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Splits each code into
 * three native int16_t values: L copied from the upper 16 bits, and u and v
 * rescaled from the 8-bit fields to u' and v' times 2^15. Unaligned output
 * is allowed. Touches no shared state. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv32toLuv48(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        double u, v;
        int16_t luv0 = (int16_t)(*luv >> 16);
        int16_t luv1;
        int16_t luv2;

        u = 1. / UVSCALE * ((*luv >> 8 & 0xff) + .5);
        v = 1. / UVSCALE * ((*luv & 0xff) + .5);
        luv1 = (int16_t)(u * (1 << 15));
        luv2 = (int16_t)(v * (1 << 15));
        LogLuvStore16NativeUnaligned(op, luv0);
        LogLuvStore16NativeUnaligned(op + sizeof(int16_t), luv1);
        LogLuvStore16NativeUnaligned(op + 2 * sizeof(int16_t), luv2);
        op += 3 * sizeof(int16_t);
        luv++;
    }
}

/**
 * @brief Convert staged LogLuv32 codes to clipped gamma-two RGB bytes.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Decodes each code with
 * LogLuv32toXYZ and XYZtoRGB24, writing three bytes per pixel (CCIR-709
 * primaries, gamma 2, clipped to 0..255). Touches no shared state. No
 * allocation, I/O, diagnostics or status result.
 *
 * @param[in] sp Borrowed live codec state whose aligned translation storage
 * holds n staged pixels; encode_meth is not used.
 * @param[out] op Caller output of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv32toRGB(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;
    uint8_t *rgb = op;

    while (n-- > 0)
    {
        float xyz[3];

        LogLuv32toXYZ(*luv++, xyz);
        XYZtoRGB24(xyz, rgb);
        rgb += 3;
    }
}

/**
 * @brief Quantise native float XYZ triplets into LogLuv32 staging.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Encodes three native
 * floats per pixel (unaligned input allowed) with LogLuv32fromXYZ; u and v
 * are clipped to 0..255. When encode_meth is SGILOGENCODE_RANDITHER,
 * dithering advances the process-global, unsynchronised _TIFFRand state;
 * serialise such calls across threads. No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in,out] sp Borrowed live codec state whose aligned translation
 * storage receives n staged pixels; encode_meth selects truncation or
 * random dithering.
 * @param[in] op Caller input of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv32fromXYZ(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    while (n-- > 0)
    {
        float xyz[3];
        xyz[0] = LogLuvLoadFloatNativeUnaligned(op);
        xyz[1] = LogLuvLoadFloatNativeUnaligned(op + sizeof(float));
        xyz[2] = LogLuvLoadFloatNativeUnaligned(op + 2 * sizeof(float));
        *luv++ = LogLuv32fromXYZ(xyz, sp->encode_meth);
        op += 3 * sizeof(float);
    }
}

/**
 * @brief Quantise native signed Luv triplets into LogLuv32 staging.
 * @ingroup libtiff_private_sgilog
 *
 * Requires n complete pixels of aligned codec staging and disjoint caller
 * storage for n pixels in the selected native format. Packs three native
 * int16_t values per pixel (unaligned input allowed): L is stored unchanged
 * in the upper 16 bits and u, v are rescaled by UVSCALE/2^15 and masked (not
 * clipped) to 8 bits. With SGILOGENCODE_NODITHER this uses integer
 * arithmetic; otherwise each component is dithered through the
 * process-global, unsynchronised _TIFFRand state, so serialise such calls
 * across threads. No allocation, I/O, diagnostics or status result.
 *
 * @param[in,out] sp Borrowed live codec state whose aligned translation
 * storage receives n staged pixels; encode_meth selects truncation or
 * random dithering.
 * @param[in] op Caller input of n pixels in the selected native format.
 * @param[in] n Nonnegative pixel count, not bytes, within translation
 * capacity.
 */
static void Luv32fromLuv48(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    uint32_t *luv = (uint32_t *)sp->tbuf;

    /*
     * Scale u and v in signed arithmetic, which cannot overflow, and mask
     * them to 8 bits after the conversion to unsigned.  A negative value,
     * which no valid colour has, then gives the same bits without unsigned
     * wrap-around.
     */
    if (sp->encode_meth == SGILOGENCODE_NODITHER)
    {
        while (n-- > 0)
        {
            int16_t luv0 = LogLuvLoad16NativeUnaligned(op);
            int16_t luv1 = LogLuvLoad16NativeUnaligned(op + sizeof(int16_t));
            int16_t luv2 =
                LogLuvLoad16NativeUnaligned(op + 2 * sizeof(int16_t));
            *luv++ =
                (uint32_t)(uint16_t)luv0 << 16 |
                ((uint32_t)(luv1 * (int32_t)(UVSCALE + .5)) >> 7 & 0xff00) |
                ((uint32_t)(luv2 * (int32_t)(UVSCALE + .5)) >> 15 & 0xff);
            op += 3 * sizeof(int16_t);
        }
        return;
    }
    while (n-- > 0)
    {
        int16_t luv0 = LogLuvLoad16NativeUnaligned(op);
        int16_t luv1 = LogLuvLoad16NativeUnaligned(op + sizeof(int16_t));
        int16_t luv2 = LogLuvLoad16NativeUnaligned(op + 2 * sizeof(int16_t));
        *luv++ = (uint32_t)(uint16_t)luv0 << 16 |
                 ((uint32_t)tiff_itrunc(luv1 * (UVSCALE / (1 << 15)),
                                        sp->encode_meth) &
                  0xff)
                     << 8 |
                 ((uint32_t)tiff_itrunc(luv2 * (UVSCALE / (1 << 15)),
                                        sp->encode_meth) &
                  0xff);
        op += 3 * sizeof(int16_t);
    }
}

/**
 * @brief Perform no SGILog pixel translation.
 * @ingroup libtiff_private_sgilog
 *
 * Ignores all arguments without touching buffers or state. Installed as the
 * default tfunc by TIFFInitSGILog; decode/encode setup replaces it with a
 * converter for any user format other than the native ones
 * (SGILOGDATAFMT_16BIT for LogL, SGILOGDATAFMT_RAW for LogLuv), which the
 * coders copy directly. No status result.
 *
 * @param[in] sp Unused codec state.
 * @param[in] op Unused caller pixel bytes.
 * @param[in] n Unused pixel count.
 */
static void _logLuvNop(LogLuvState *sp, uint8_t *op, tmsize_t n)
{
    (void)sp;
    (void)op;
    (void)n;
}

/**
 * @brief Infer grayscale SGILog input format from directory fields.
 * @ingroup libtiff_private_sgilog
 *
 * Recognises one-sample native float32, sixteen-bit encoded luminance and
 * byte grayscale under the supported sample formats. Pure directory read
 * with no allocation, I/O, diagnostics, mutation or ownership transfer.
 *
 * @param[in] td Borrowed directory metadata.
 * @return SGILOGDATAFMT value or UNKNOWN for an unsupported combination.
 */
static int LogL16GuessDataFmt(TIFFDirectory *td)
{
#define PACK(s, b, f) (((b) << 6) | ((s) << 3) | (f))
    switch (
        PACK(td->td_samplesperpixel, td->td_bitspersample, td->td_sampleformat))
    {
        case PACK(1, 32, SAMPLEFORMAT_IEEEFP):
            return (SGILOGDATAFMT_FLOAT);
        case PACK(1, 16, SAMPLEFORMAT_VOID):
        case PACK(1, 16, SAMPLEFORMAT_INT):
        case PACK(1, 16, SAMPLEFORMAT_UINT):
            return (SGILOGDATAFMT_16BIT);
        case PACK(1, 8, SAMPLEFORMAT_VOID):
        case PACK(1, 8, SAMPLEFORMAT_UINT):
            return (SGILOGDATAFMT_8BIT);
        default:
            break;
    }
#undef PACK
    return (SGILOGDATAFMT_UNKNOWN);
}

#ifndef multiply_ms_defined

/** @brief prevents duplicated definition in CMake unity builds */
#define multiply_ms_defined

/* to make -Wunused-macros happy... */
#ifdef multiply_ms_defined
#endif

/**
 * @brief Multiply translation-buffer extents with signed-size checking.
 * @ingroup libtiff_private_sgilog
 *
 * Delegates to _TIFFMultiplySSize with the calling handle and label, so an
 * overflow is reported through the per-handle error handler instead of
 * returning a bare zero. No allocation, I/O, state or ownership effects.
 *
 * @param[in] tif Open TIFF handle used to report an overflow.
 * @param[in] module Name of the calling function, used as the message label.
 * @param[in] m1 Nonnegative first buffer extent.
 * @param[in] m2 Nonnegative second buffer extent.
 * @return Positive product, or zero for zero/rejected/overflowed operands.
 */
static tmsize_t multiply_ms(TIFF *tif, const char *module, tmsize_t m1,
                            tmsize_t m2)
{
    return _TIFFMultiplySSize(tif, m1, m2, module);
}

#endif /* multiply_ms_defined */

/**
 * @brief Validate grayscale SGILog format and allocate translation pixels.
 * @ingroup libtiff_private_sgilog
 *
 * Requires PHOTOMETRIC_LOGL and fresh/released translation storage.
 * Validates one sample, infers format if needed, sets pixel_size and
 * chooses tile or bounded-strip pixel capacity. Checked multiplication
 * guards allocation extent and reports an overflow once; Ext allocation becomes
 * codec-owned. Failure diagnoses after cached state can change. Repeated
 * success can overwrite an unreleased tbuf. No payload I/O or caller ownership
 * transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @return One after allocation, zero on format/geometry/allocation failure.
 */
static int LogL16InitState(TIFF *tif)
{
    static const char module[] = "LogL16InitState";
    TIFFDirectory *td = &tif->tif_dir;
    LogLuvState *sp = DecoderState(tif);

    assert(sp != NULL);
    assert(td->td_photometric == PHOTOMETRIC_LOGL);

    if (td->td_samplesperpixel != 1)
    {
        TIFFErrorExtR(tif, module,
                      "Sorry, can not handle LogL image with %s=%" PRIu16,
                      "Samples/pixel", td->td_samplesperpixel);
        return 0;
    }

    /* for some reason, we can't do this in TIFFInitLogL16 */
    if (sp->user_datafmt == SGILOGDATAFMT_UNKNOWN)
    {
        sp->user_datafmt = LogL16GuessDataFmt(td);
        sp->datafmt_guessed = 1;
        sp->guessed_bitspersample = td->td_bitspersample;
        sp->guessed_sampleformat = td->td_sampleformat;
    }
    switch (sp->user_datafmt)
    {
        case SGILOGDATAFMT_FLOAT:
            sp->pixel_size = sizeof(float);
            break;
        case SGILOGDATAFMT_16BIT:
            sp->pixel_size = sizeof(int16_t);
            break;
        case SGILOGDATAFMT_8BIT:
            sp->pixel_size = sizeof(uint8_t);
            break;
        default:
            TIFFErrorExtR(tif, module,
                          "No support for converting user data format to LogL");
            return (0);
    }
    if (isTiled(tif))
    {
        sp->tbuflen =
            multiply_ms(tif, module, td->td_tilewidth, td->td_tilelength);
    }
    else if (td->td_rowsperstrip < td->td_imagelength)
    {
        sp->tbuflen =
            multiply_ms(tif, module, td->td_imagewidth, td->td_rowsperstrip);
    }
    else
    {
        sp->tbuflen =
            multiply_ms(tif, module, td->td_imagewidth, td->td_imagelength);
    }
    if (sp->tbuflen == 0)
    {
        return (0); /* already reported by multiply_ms() */
    }
    _TIFFfreeExt(tif, sp->tbuf);
    sp->tbuf = NULL;
    if (multiply_ms(tif, module, sp->tbuflen, (tmsize_t)sizeof(int16_t)) != 0)
    {
        sp->tbuf = _TIFFmallocExt(tif, sp->tbuflen * (tmsize_t)sizeof(int16_t));
    }
    if (sp->tbuf == NULL)
    {
        TIFFErrorExtR(tif, module, "No space for SGILog translation buffer");
        return (0);
    }
    return (1);
}

/**
 * @brief Infer colour SGILog input format from directory fields.
 * @ingroup libtiff_private_sgilog
 *
 * Recognises float XYZ, sixteen-bit Luv triples, byte RGB or one-sample
 * packed raw words, checking the relevant sample-count combinations. Pure
 * directory read with no allocation, I/O, diagnostics, mutation or
 * ownership transfer.
 *
 * @param[in] td Borrowed directory metadata.
 * @return SGILOGDATAFMT value or UNKNOWN for an unsupported combination.
 */
static int LogLuvGuessDataFmt(TIFFDirectory *td)
{
    int guess;

    /*
     * If the user didn't tell us their datafmt,
     * take our best guess from the bitspersample.
     */
#define PACK(a, b) (((a) << 3) | (b))
    switch (PACK(td->td_bitspersample, td->td_sampleformat))
    {
        case PACK(32, SAMPLEFORMAT_IEEEFP):
            guess = SGILOGDATAFMT_FLOAT;
            break;
        case PACK(32, SAMPLEFORMAT_VOID):
        case PACK(32, SAMPLEFORMAT_UINT):
        case PACK(32, SAMPLEFORMAT_INT):
            guess = SGILOGDATAFMT_RAW;
            break;
        case PACK(16, SAMPLEFORMAT_VOID):
        case PACK(16, SAMPLEFORMAT_INT):
        case PACK(16, SAMPLEFORMAT_UINT):
            guess = SGILOGDATAFMT_16BIT;
            break;
        case PACK(8, SAMPLEFORMAT_VOID):
        case PACK(8, SAMPLEFORMAT_UINT):
            guess = SGILOGDATAFMT_8BIT;
            break;
        default:
            guess = SGILOGDATAFMT_UNKNOWN;
            break;
#undef PACK
    }
    /*
     * Double-check samples per pixel.
     */
    switch (td->td_samplesperpixel)
    {
        case 1:
            if (guess != SGILOGDATAFMT_RAW)
            {
                guess = SGILOGDATAFMT_UNKNOWN;
            }
            break;
        case 3:
            if (guess == SGILOGDATAFMT_RAW)
            {
                guess = SGILOGDATAFMT_UNKNOWN;
            }
            break;
        default:
            guess = SGILOGDATAFMT_UNKNOWN;
            break;
    }
    return (guess);
}

/**
 * @brief Validate contiguous LogLuv format and allocate packed translation
 * pixels.
 * @ingroup libtiff_private_sgilog
 *
 * Requires PHOTOMETRIC_LOGLUV, contiguous layout and fresh/released
 * translation storage. Infers supported XYZ/Luv48/raw/RGB format, caches
 * pixel bytes and allocates checked tile/bounded-strip uint32_t staging; an
 * extent overflow is reported once. Failure diagnoses after state can change;
 * repeated setup can overwrite unreleased storage. No payload I/O or caller
 * ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @return One after allocation, zero on layout/format/geometry/allocation
 * failure.
 */
static int LogLuvInitState(TIFF *tif)
{
    static const char module[] = "LogLuvInitState";
    TIFFDirectory *td = &tif->tif_dir;
    LogLuvState *sp = DecoderState(tif);

    assert(sp != NULL);
    assert(td->td_photometric == PHOTOMETRIC_LOGLUV);

    /* for some reason, we can't do this in TIFFInitLogLuv */
    if (td->td_planarconfig != PLANARCONFIG_CONTIG)
    {
        TIFFErrorExtR(tif, module,
                      "SGILog compression cannot handle non-contiguous data");
        return (0);
    }
    if (sp->user_datafmt == SGILOGDATAFMT_UNKNOWN)
    {
        sp->user_datafmt = LogLuvGuessDataFmt(td);
        sp->datafmt_guessed = 1;
        sp->guessed_bitspersample = td->td_bitspersample;
        sp->guessed_sampleformat = td->td_sampleformat;
    }
    switch (sp->user_datafmt)
    {
        case SGILOGDATAFMT_FLOAT:
            sp->pixel_size = 3 * sizeof(float);
            break;
        case SGILOGDATAFMT_16BIT:
            sp->pixel_size = 3 * sizeof(int16_t);
            break;
        case SGILOGDATAFMT_RAW:
            sp->pixel_size = sizeof(uint32_t);
            break;
        case SGILOGDATAFMT_8BIT:
            sp->pixel_size = 3 * sizeof(uint8_t);
            break;
        default:
            TIFFErrorExtR(
                tif, module,
                "No support for converting user data format to LogLuv");
            return (0);
    }
    if (isTiled(tif))
    {
        sp->tbuflen =
            multiply_ms(tif, module, td->td_tilewidth, td->td_tilelength);
    }
    else if (td->td_rowsperstrip < td->td_imagelength)
    {
        sp->tbuflen =
            multiply_ms(tif, module, td->td_imagewidth, td->td_rowsperstrip);
    }
    else
    {
        sp->tbuflen =
            multiply_ms(tif, module, td->td_imagewidth, td->td_imagelength);
    }
    if (sp->tbuflen == 0)
    {
        return (0); /* already reported by multiply_ms() */
    }
    _TIFFfreeExt(tif, sp->tbuf);
    sp->tbuf = NULL;
    if (multiply_ms(tif, module, sp->tbuflen, (tmsize_t)sizeof(uint32_t)) != 0)
    {
        sp->tbuf =
            _TIFFmallocExt(tif, sp->tbuflen * (tmsize_t)sizeof(uint32_t));
    }
    if (sp->tbuf == NULL)
    {
        TIFFErrorExtR(tif, module, "No space for SGILog translation buffer");
        return (0);
    }
    return (1);
}

/**
 * @brief Accept SGILog tag fixup without changes.
 * @ingroup libtiff_private_sgilog
 *
 * No allocation, I/O, diagnostics, state or ownership effects.
 *
 * @param[in] tif Unused SGILog handle.
 * @return One unconditionally.
 */
static int LogLuvFixupTags(TIFF *tif)
{
    (void)tif;
    return (1);
}

/**
 * @brief Select SGILog row decoding and application-format conversion.
 * @ingroup libtiff_private_sgilog
 *
 * Disables ordinary postdecode swapping, validates LogL/LogLuv photometric
 * and allocates translation state through its initialiser. Selects 16-bit
 * luminance, 24-bit raw-packed or 32-bit byte-plane row decoding and the
 * appropriate conversion callback. Disables row encoding, which an earlier
 * setup can have selected: it would call the conversion for decoding on the
 * caller's input. Raw/encoded-luminance paths use explicit copies; some
 * converter slots remain no-op. Failure can retain allocations and changed
 * methods/postdecode for cleanup. No pixel I/O or caller ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @return One after selection, zero on unsupported photometric or state
 * setup failure.
 */
static int LogLuvSetupDecode(TIFF *tif)
{
    static const char module[] = "LogLuvSetupDecode";
    LogLuvState *sp = DecoderState(tif);
    TIFFDirectory *td = &tif->tif_dir;

    tif->tif_postdecode = _TIFFNoPostDecode;
    /* tfunc is shared with the encoder, which must not use the decoder's. */
    sp->encoding = 0;
    tif->tif_encoderow = _TIFFNoRowEncode;
    switch (td->td_photometric)
    {
        case PHOTOMETRIC_LOGLUV:
            if (!LogLuvInitState(tif))
            {
                break;
            }
            if (td->td_compression == COMPRESSION_SGILOG24)
            {
                tif->tif_decoderow = LogLuvDecode24;
                switch (sp->user_datafmt)
                {
                    case SGILOGDATAFMT_FLOAT:
                        sp->tfunc = Luv24toXYZ;
                        break;
                    case SGILOGDATAFMT_16BIT:
                        sp->tfunc = Luv24toLuv48;
                        break;
                    case SGILOGDATAFMT_8BIT:
                        sp->tfunc = Luv24toRGB;
                        break;
                    default:
                        break;
                }
            }
            else
            {
                tif->tif_decoderow = LogLuvDecode32;
                switch (sp->user_datafmt)
                {
                    case SGILOGDATAFMT_FLOAT:
                        sp->tfunc = Luv32toXYZ;
                        break;
                    case SGILOGDATAFMT_16BIT:
                        sp->tfunc = Luv32toLuv48;
                        break;
                    case SGILOGDATAFMT_8BIT:
                        sp->tfunc = Luv32toRGB;
                        break;
                    default:
                        break;
                }
            }
            return (1);
        case PHOTOMETRIC_LOGL:
            if (!LogL16InitState(tif))
            {
                break;
            }
            tif->tif_decoderow = LogL16Decode;
            switch (sp->user_datafmt)
            {
                case SGILOGDATAFMT_FLOAT:
                    sp->tfunc = L16toY;
                    break;
                case SGILOGDATAFMT_8BIT:
                    sp->tfunc = L16toGry;
                    break;
                default:
                    break;
            }
            return (1);
        default:
            TIFFErrorExtR(tif, module,
                          "Inappropriate photometric interpretation %" PRIu16
                          " for SGILog compression; %s",
                          td->td_photometric, "must be either LogLUV or LogL");
            break;
    }
    return (0);
}

/**
 * @brief Select SGILog row encoding and input conversion.
 * @ingroup libtiff_private_sgilog
 *
 * Initialises LogL/LogLuv translation storage, chooses 16/24/32-bit row
 * coding and supported float/encoded/raw input conversion, then marks
 * encoder_state. Disables row decoding, which an earlier setup can have
 * selected and which needs the other conversion. Byte display input is not
 * encodable here. Disables the pre-encode byte swab (the write path's
 * tif_postdecode), because the application's buffers are in native byte order
 * and the SGILog codestream is byte-order independent; this also leaves the
 * caller's buffer unmodified. Failure can retain allocation/method changes;
 * diagnoses unsupported format/photometric. No pixel I/O or caller ownership
 * transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @return One after selection, zero on unsupported input or state setup
 * failure.
 */
static int LogLuvSetupEncode(TIFF *tif)
{
    static const char module[] = "LogLuvSetupEncode";
    LogLuvState *sp = EncoderState(tif);
    TIFFDirectory *td = &tif->tif_dir;

    /* User data is native-endian: override the pre-encode byte swabbing. */
    tif->tif_postdecode = _TIFFNoPostDecode;
    /* tfunc is shared with the decoder, which must not use the encoder's. */
    sp->encoding = 1;
    tif->tif_decoderow = _TIFFNoRowDecode;
    switch (td->td_photometric)
    {
        case PHOTOMETRIC_LOGLUV:
            if (!LogLuvInitState(tif))
            {
                return (0);
            }
            if (td->td_compression == COMPRESSION_SGILOG24)
            {
                tif->tif_encoderow = LogLuvEncode24;
                switch (sp->user_datafmt)
                {
                    case SGILOGDATAFMT_FLOAT:
                        sp->tfunc = Luv24fromXYZ;
                        break;
                    case SGILOGDATAFMT_16BIT:
                        sp->tfunc = Luv24fromLuv48;
                        break;
                    case SGILOGDATAFMT_RAW:
                        break;
                    default:
                        goto notsupported;
                }
            }
            else
            {
                tif->tif_encoderow = LogLuvEncode32;
                switch (sp->user_datafmt)
                {
                    case SGILOGDATAFMT_FLOAT:
                        sp->tfunc = Luv32fromXYZ;
                        break;
                    case SGILOGDATAFMT_16BIT:
                        sp->tfunc = Luv32fromLuv48;
                        break;
                    case SGILOGDATAFMT_RAW:
                        break;
                    default:
                        goto notsupported;
                }
            }
            break;
        case PHOTOMETRIC_LOGL:
            if (!LogL16InitState(tif))
            {
                return (0);
            }
            tif->tif_encoderow = LogL16Encode;
            switch (sp->user_datafmt)
            {
                case SGILOGDATAFMT_FLOAT:
                    sp->tfunc = L16fromY;
                    break;
                case SGILOGDATAFMT_16BIT:
                    break;
                default:
                    goto notsupported;
            }
            break;
        default:
            TIFFErrorExtR(tif, module,
                          "Inappropriate photometric interpretation %" PRIu16
                          " for SGILog compression; %s",
                          td->td_photometric, "must be either LogLUV or LogL");
            return (0);
    }
    sp->encoder_state = 1;
    return (1);
notsupported:
    TIFFErrorExtR(tif, module,
                  "SGILog compression supported only for %s, or raw data",
                  td->td_photometric == PHOTOMETRIC_LOGL ? "Y, L" : "XYZ, Luv");
    return (0);
}

/**
 * @brief Set the codec up for the direction of the next strip or tile, and
 * refuse one whose rows do not have the size that the data format needs.
 * @ingroup libtiff_private_sgilog
 *
 * The encoder and the decoder share tfunc, but TIFF_CODERSETUP does not tell
 * which of them is set up. If an update-mode handle was last used in the other
 * direction, this runs the setup for the new one. A guessed data format is
 * guessed again if its tags have changed, as for a handle that has not been
 * used before. A setup that fails has reported why, and leaves TIFF_CODERSETUP
 * clear.
 *
 * The row and strile sizes come from BitsPerSample and SamplesPerPixel, but
 * the row callbacks convert pixels of pixel_size bytes. Setting SGILOGDATAFMT
 * makes the two agree; tags changed afterwards, or a SamplesPerPixel in the
 * file that does not suit the format, can make them differ. The image would
 * then be stored or decoded wrongly, or read past the end of the caller's
 * buffer. Tags of the same size, such as another SampleFormat, are accepted.
 *
 * Called by both LogLuvPreEncode() and LogLuvPreDecode(), so it runs for every
 * strip and tile rather than once in the setup: after a flush the tags can
 * change while the encoder stays set up. On a mismatch it diagnoses and clears
 * TIFF_CODERSETUP, so that the next read or write sets the codec up again. A
 * read can then succeed once the tags are corrected. After a refused write
 * they cannot be, because TIFF_BEENWRITING is already set. A setup can replace
 * the translation storage; there is no I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle after a successful setup for
 * either direction; serialise handle operations.
 * @param[in] encoding One to encode the strip or tile, zero to decode it.
 * @return One if the codec is set up for the direction and the rows have the
 * size that the data format needs; zero if the setup fails, or if the rows have
 * another size or one that cannot be calculated.
 */
static int LogLuvPreCode(TIFF *tif, int encoding)
{
    static const char module[] = "LogLuvPreCode";
    const LogLuvState *sp = DecoderState(tif);
    const TIFFDirectory *td = &tif->tif_dir;

    if (sp->encoding != encoding)
    {
        tif->tif_flags &= ~TIFF_CODERSETUP;
        LogLuvForgetGuess(tif, TIFFTAG_BITSPERSAMPLE);
        LogLuvForgetGuess(tif, TIFFTAG_SAMPLEFORMAT);
        if (!(encoding ? LogLuvSetupEncode(tif) : LogLuvSetupDecode(tif)))
        {
            return (0);
        }
        tif->tif_flags |= TIFF_CODERSETUP;
    }

    const tmsize_t rowlen =
        isTiled(tif) ? TIFFTileRowSize(tif) : TIFFScanlineSize(tif);
    const uint64_t needed =
        (uint64_t)(isTiled(tif) ? td->td_tilewidth : td->td_imagewidth) *
        (uint64_t)sp->pixel_size;
    if (rowlen == 0)
    {
        return (0); /* already reported */
    }
    if ((uint64_t)rowlen != needed)
    {
        TIFFErrorExtR(tif, module,
                      "BitsPerSample %" PRIu16 " and SamplesPerPixel %" PRIu16
                      " do not match the SGILog data format: a row has "
                      "%" TIFF_SSIZE_FORMAT " bytes instead of %" PRIu64,
                      td->td_bitspersample, td->td_samplesperpixel, rowlen,
                      needed);
        tif->tif_flags &= ~TIFF_CODERSETUP;
        return (0);
    }
    return (1);
}

/**
 * @brief Prepare the codec to decode a strip or tile.
 * @ingroup libtiff_private_sgilog
 *
 * The tif_predecode hook. Sets the codec up again if it was last set up for
 * encoding, by a write on the same handle; see LogLuvPreCode().
 *
 * @param[in,out] tif Non-NULL live SGILog handle after a successful setup for
 * either direction; serialise handle operations.
 * @param[in] s Unused sample-plane argument.
 * @return One if the strip or tile can be decoded, zero after a failed setup or
 * a mismatched row size.
 */
static int LogLuvPreDecode(TIFF *tif, uint16_t s)
{
    (void)s;
    return (LogLuvPreCode(tif, 0));
}

/**
 * @brief Prepare the codec to encode a strip or tile.
 * @ingroup libtiff_private_sgilog
 *
 * The tif_preencode hook. Sets the codec up again if it was last set up for
 * decoding, by a read on the same handle; see LogLuvPreCode().
 *
 * @param[in,out] tif Non-NULL live SGILog handle after a successful setup for
 * either direction; serialise handle operations.
 * @param[in] s Unused sample-plane argument.
 * @return One if the strip or tile can be encoded, zero after a failed setup or
 * a mismatched row size.
 */
static int LogLuvPreEncode(TIFF *tif, uint16_t s)
{
    (void)s;
    return (LogLuvPreCode(tif, 1));
}

/**
 * @brief Normalise encoded SGILog directory sample metadata before writing.
 * @ingroup libtiff_private_sgilog
 *
 * If encoder_state is set, directly changes SamplesPerPixel to one for LogL
 * or three for LogLuv, BitsPerSample to sixteen and SampleFormat to signed.
 * This affects advertised directory representation regardless of user
 * format. When SamplesPerPixel or BitsPerSample actually changes, first
 * frees and unsets ColorMap, TransferFunction (clearing their recorded
 * lengths), SMinSampleValue and SMaxSampleValue, whose sizes depend on those
 * values, so the directory writer cannot read past them. Direct assignment
 * bypasses the TIFFSetField() checks that would refuse these changes once
 * writing has begun. If the directory write then fails, its caller restores
 * SamplesPerPixel, BitsPerSample and SampleFormat, but not the freed tags.
 * Does not free state, flush payload, close the handle or return status; no
 * ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 */
static void LogLuvClose(TIFF *tif)
{
    LogLuvState *sp = (LogLuvState *)tif->tif_data;
    TIFFDirectory *td = &tif->tif_dir;

    assert(sp != 0);
    /*
     * For consistency, we always want to write out the same
     * bitspersample and sampleformat for our TIFF file,
     * regardless of the data format being used by the application.
     * Since this routine is called after tags have been set but
     * before they have been recorded in the file, we reset them here.
     * Note: this is really a nasty approach. See PixarLogClose
     */
    if (sp->encoder_state)
    {
        uint16_t new_spp =
            (uint16_t)((td->td_photometric == PHOTOMETRIC_LOGL) ? 1 : 3);
        uint16_t new_bps = 16;

        /* Invalidate tags whose allocation size depends on BitsPerSample
         * or SamplesPerPixel before we change those values.  We must use
         * direct assignment here (not TIFFSetField) because
         * OkToChangeTag() rightfully blocks BPS/SPP changes after
         * TIFF_BEENWRITING is set.  See PixarLogClose / bugzilla 2604 for
         * the same class of issue. */
        if (new_bps != td->td_bitspersample ||
            new_spp != td->td_samplesperpixel)
        {
            for (int i = 0; i < 3; i++)
            {
                _TIFFfreeExt(tif, td->td_colormap[i]);
                td->td_colormap[i] = NULL;
                _TIFFfreeExt(tif, td->td_transferfunction[i]);
                td->td_transferfunction[i] = NULL;
            }
            td->td_colormap_count = 0;
            td->td_colormap_alloc = 0;
            td->td_transferfunction_count = 0;
            TIFFClrFieldBit(tif, FIELD_COLORMAP);
            TIFFClrFieldBit(tif, FIELD_TRANSFERFUNCTION);
            _TIFFfreeExt(tif, td->td_sminsamplevalue);
            td->td_sminsamplevalue = NULL;
            TIFFClrFieldBit(tif, FIELD_SMINSAMPLEVALUE);
            _TIFFfreeExt(tif, td->td_smaxsamplevalue);
            td->td_smaxsamplevalue = NULL;
            TIFFClrFieldBit(tif, FIELD_SMAXSAMPLEVALUE);
        }
        td->td_samplesperpixel = new_spp;
        td->td_bitspersample = new_bps;
        td->td_sampleformat = SAMPLEFORMAT_INT;
    }
}

/**
 * @brief Restore SGILog tag methods and release translation/codec state.
 * @ingroup libtiff_private_sgilog
 *
 * Frees owned tbuf and outer Ext allocation, clears tif_data, restores
 * saved tag hooks and installs default compression methods. Invalidates
 * codec-owned views. Does not normalise metadata, finish/flush payload,
 * close the handle or return status.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 */
static void LogLuvCleanup(TIFF *tif)
{
    LogLuvState *sp = (LogLuvState *)tif->tif_data;

    assert(sp != 0);

    tif->tif_tagmethods.vgetfield = sp->vgetparent;
    tif->tif_tagmethods.vsetfield = sp->vsetparent;

    if (sp->tbuf)
    {
        _TIFFfreeExt(tif, sp->tbuf);
    }
    _TIFFfreeExt(tif, sp);
    tif->tif_data = NULL;

    _TIFFSetDefaultCompressionState(tif);
}

/**
 * @brief Forget a guessed data format after a tag it was guessed from changed.
 * @ingroup libtiff_private_sgilog
 *
 * After a failed directory write the application can change BitsPerSample
 * and SampleFormat before the encoder is set up again. The next setup then
 * has to guess again. LogLuvPreCode() uses it in the same way when an
 * update-mode handle changes between reading and writing. Does nothing if the
 * application set the format itself, while the codec is set up, or if the tag
 * has the value the format was guessed from.
 *
 * @param[in,out] tif Non-NULL live SGILog handle; serialise handle
 * operations.
 * @param[in] tag TIFFTAG_BITSPERSAMPLE or TIFFTAG_SAMPLEFORMAT, already set.
 */
static void LogLuvForgetGuess(TIFF *tif, uint32_t tag)
{
    LogLuvState *sp = (LogLuvState *)tif->tif_data;
    const TIFFDirectory *td = &tif->tif_dir;

    if (!sp->datafmt_guessed || (tif->tif_flags & TIFF_CODERSETUP))
    {
        return;
    }
    if (tag == TIFFTAG_BITSPERSAMPLE
            ? td->td_bitspersample != sp->guessed_bitspersample
            : td->td_sampleformat != sp->guessed_sampleformat)
    {
        sp->user_datafmt = SGILOGDATAFMT_UNKNOWN;
        sp->datafmt_guessed = 0;
    }
}

/**
 * @brief Set SGILog user format or dithering and update representation
 * metadata.
 * @ingroup libtiff_private_sgilog
 *
 * SGILOGDATAFMT consumes int and validates it before storing; an unknown
 * value is rejected and leaves the stored format unchanged. Supported values
 * change depth/sample format through nested TIFFSetField calls, with RAW
 * additionally setting SamplesPerPixel one. The format is stored only after
 * every nested call succeeds, so the first nested failure returns zero with
 * the previous format still stored, although earlier nested metadata changes
 * remain. Recalculates tile/scanline caches. If the format changes while the
 * codec is set up, redoes a decoder setup, or drops an encoder setup for the
 * next strip or tile to redo. SGILOGENCODE consumes int and stores it only if
 * it is NODITHER or RANDITHER. Setting BitsPerSample or SampleFormat can also
 * drop a guessed data format, see LogLuvForgetGuess(). Other tags delegate. No
 * ownership transfer.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @param[in] tag Codec pseudo-tag or delegated identifier.
 * @param[in,out] ap Live tag-specific va_list, consumed synchronously
 * without retention.
 * @return One on supported pseudo-tag handling, zero on explicit validation
 * rejection, otherwise parent setter status.
 */
static int LogLuvVSetField(TIFF *tif, uint32_t tag, va_list ap)
{
    static const char module[] = "LogLuvVSetField";
    LogLuvState *sp = DecoderState(tif);
    int bps, fmt, datafmt, old_datafmt, encode_meth;

    switch (tag)
    {
        case TIFFTAG_SGILOGDATAFMT:
            old_datafmt = sp->user_datafmt;
            datafmt = (int)va_arg(ap, int);
            /*
             * Tweak the TIFF header so that the rest of libtiff knows what
             * size of data will be passed between app and library, and
             * assume that the app knows what it is doing and is not
             * confused by these header manipulations...
             *
             * The new format is stored only once it has been validated and
             * every nested TIFFSetField() call has succeeded, so that a
             * rejected call leaves the previous format in place.
             */
            switch (datafmt)
            {
                case SGILOGDATAFMT_FLOAT:
                    bps = 32;
                    fmt = SAMPLEFORMAT_IEEEFP;
                    break;
                case SGILOGDATAFMT_16BIT:
                    bps = 16;
                    fmt = SAMPLEFORMAT_INT;
                    break;
                case SGILOGDATAFMT_RAW:
                    bps = 32;
                    fmt = SAMPLEFORMAT_UINT;
                    if (!TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1))
                    {
                        return (0);
                    }
                    break;
                case SGILOGDATAFMT_8BIT:
                    bps = 8;
                    fmt = SAMPLEFORMAT_UINT;
                    break;
                default:
                    TIFFErrorExtR(
                        tif, module,
                        "%s: Unknown data format %d for LogLuv compression",
                        tif->tif_name, datafmt);
                    return (0);
            }
            /* Undo the samples/pixel change made for SGILOGDATAFMT_RAW. */
            if (old_datafmt == SGILOGDATAFMT_RAW &&
                datafmt != SGILOGDATAFMT_RAW &&
                tif->tif_dir.td_photometric == PHOTOMETRIC_LOGLUV)
            {
                if (!TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3))
                {
                    return (0);
                }
            }

            if (!TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps))
            {
                return (0);
            }
            if (!TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, fmt))
            {
                return (0);
            }
            sp->user_datafmt = datafmt;
            sp->datafmt_guessed = 0;
            /*
             * Must recalculate sizes should bits/sample change.
             */
            tif->tif_dir.td_tilesize =
                isTiled(tif) ? TIFFTileSize(tif) : (tmsize_t)-1;
            tif->tif_dir.td_scanlinesize = TIFFScanlineSize(tif);
            /*
             * pixel_size, tfunc and tbuf belong to the old data format.
             * After a flush in update mode, the codec can still be set up
             * for encoding.  Drop that setup: the next strip or tile sets
             * the codec up again, to write or to read.
             * Redo a decoder setup now, as the next row can be decoded
             * without starting the strip again.
             * If that fails, drop the setup and invalidate the current
             * strip and tile so the next read retries setup instead of
             * using the half-updated state.
             */
            if (sp->user_datafmt != old_datafmt &&
                (tif->tif_flags & TIFF_CODERSETUP))
            {
                if (sp->encoding)
                {
                    tif->tif_flags &= ~TIFF_CODERSETUP;
                }
                else if (!LogLuvSetupDecode(tif))
                {
                    tif->tif_flags &= ~TIFF_CODERSETUP;
                    tif->tif_dir.td_curstrip = NOSTRIP;
                    tif->tif_dir.td_curtile = NOTILE;
                    return (0);
                }
            }
            return (1);
        case TIFFTAG_SGILOGENCODE:
            encode_meth = (int)va_arg(ap, int);
            if (encode_meth != SGILOGENCODE_NODITHER &&
                encode_meth != SGILOGENCODE_RANDITHER)
            {
                TIFFErrorExtR(tif, module,
                              "Unknown encoding %d for LogLuv compression",
                              encode_meth);
                return (0);
            }
            sp->encode_meth = encode_meth;
            return (1);
        case TIFFTAG_BITSPERSAMPLE:
        case TIFFTAG_SAMPLEFORMAT:
            if (!(*sp->vsetparent)(tif, tag, ap))
            {
                return (0);
            }
            LogLuvForgetGuess(tif, tag);
            return (1);
        default:
            return (*sp->vsetparent)(tif, tag, ap);
    }
}

/**
 * @brief Retrieve SGILog user format or delegate another tag query.
 * @ingroup libtiff_private_sgilog
 *
 * SGILOGDATAFMT consumes non-NULL int* and writes the cached format.
 * SGILOGENCODE is not handled here and follows the parent getter contract,
 * which can reject it. No output allocation or ownership transfer for the
 * format.
 *
 * @param[in,out] tif Non-NULL live SGILog handle with valid current
 * geometry/state; serialise handle operations.
 * @param[in] tag Codec pseudo-tag or delegated identifier.
 * @param[in,out] ap Live tag-specific va_list, consumed synchronously
 * without retention.
 * @return One for format retrieval, otherwise parent getter status.
 */
static int LogLuvVGetField(TIFF *tif, uint32_t tag, va_list ap)
{
    LogLuvState *sp = (LogLuvState *)tif->tif_data;

    switch (tag)
    {
        case TIFFTAG_SGILOGDATAFMT:
            *va_arg(ap, int *) = sp->user_datafmt;
            return (1);
        default:
            return (*sp->vgetparent)(tif, tag, ap);
    }
}

/**
 * @brief Define SGILog user format and encoding-method pseudo-tags.
 * @ingroup libtiff_private_sgilog
 *
 * Immutable library-lifetime metadata merged into a handle; no caller
 * ownership transfer.
 */
static const TIFFField LogLuvFields[] = {
    {TIFFTAG_SGILOGDATAFMT, 0, 0, TIFF_SHORT, 0, TIFF_SETGET_INT, FIELD_PSEUDO,
     TRUE, FALSE, "SGILogDataFmt", NULL},
    {TIFFTAG_SGILOGENCODE, 0, 0, TIFF_SHORT, 0, TIFF_SETGET_INT, FIELD_PSEUDO,
     TRUE, FALSE, "SGILogEncode", NULL}};

int TIFFInitSGILog(TIFF *tif, int scheme)
{
    static const char module[] = "TIFFInitSGILog";
    LogLuvState *sp;

    assert(scheme == COMPRESSION_SGILOG24 || scheme == COMPRESSION_SGILOG);

    /*
     * Merge codec-specific tag information.
     */
    if (!_TIFFMergeFields(tif, LogLuvFields, TIFFArrayCount(LogLuvFields)))
    {
        TIFFErrorExtR(tif, module, "Merging SGILog codec-specific tags failed");
        return 0;
    }

    /*
     * Allocate state block so tag methods have storage to record values.
     */
    tif->tif_data = _TIFFmallocExt(tif, sizeof(LogLuvState));
    if (tif->tif_data == NULL)
    {
        goto bad;
    }
    sp = (LogLuvState *)tif->tif_data;
    _TIFFmemset((void *)sp, 0, sizeof(*sp));
    sp->user_datafmt = SGILOGDATAFMT_UNKNOWN;
    sp->encode_meth = (scheme == COMPRESSION_SGILOG24) ? SGILOGENCODE_RANDITHER
                                                       : SGILOGENCODE_NODITHER;
    sp->tfunc = _logLuvNop;

    /*
     * Install codec methods.
     * NB: tif_decoderow & tif_encoderow are filled
     *     in at setup time.
     */
    tif->tif_fixuptags = LogLuvFixupTags;
    tif->tif_setupdecode = LogLuvSetupDecode;
    tif->tif_predecode = LogLuvPreDecode;
    tif->tif_decodestrip = LogLuvDecodeStrip;
    tif->tif_decodetile = LogLuvDecodeTile;
    tif->tif_setupencode = LogLuvSetupEncode;
    tif->tif_preencode = LogLuvPreEncode;
    tif->tif_encodestrip = LogLuvEncodeStrip;
    tif->tif_encodetile = LogLuvEncodeTile;
    tif->tif_close = LogLuvClose;
    tif->tif_cleanup = LogLuvCleanup;

    /*
     * Override parent get/set field methods.
     */
    sp->vgetparent = tif->tif_tagmethods.vgetfield;
    tif->tif_tagmethods.vgetfield = LogLuvVGetField; /* hook for codec tags */
    sp->vsetparent = tif->tif_tagmethods.vsetfield;
    tif->tif_tagmethods.vsetfield = LogLuvVSetField; /* hook for codec tags */

    return (1);
bad:
    TIFFErrorExtR(tif, module, "%s: No space for LogLuv state block",
                  tif->tif_name);
    return (0);
}
#endif /* LOGLUV_SUPPORT */

/**
 * @def DecoderState(tif)
 * @brief Borrow handle-owned SGILog decode state.
 * @ingroup libtiff_private_sgilog
 *
 * Expands to a cast of tif->tif_data to LogLuvState *, evaluating tif once.
 * The state is not checked; it is valid only after TIFFInitSGILog.
 *
 * @param[in] tif TIFF handle whose codec state is borrowed.
 */

/**
 * @def EncoderState(tif)
 * @brief Borrow handle-owned SGILog encode state.
 * @ingroup libtiff_private_sgilog
 *
 * Expands to a cast of tif->tif_data to LogLuvState *, evaluating tif once.
 * The state is not checked; it is valid only after TIFFInitSGILog.
 *
 * @param[in] tif TIFF handle whose codec state is borrowed.
 */

/**
 * @def SGILOGDATAFMT_UNKNOWN
 * @brief Mark a user representation not yet inferred.
 * @ingroup libtiff_private_sgilog
 *
 * Value -1 in LogLuvState::user_datafmt. Set by TIFFInitSGILog and
 * returned by the format guessers; setup then infers the format from the
 * directory and fails if none matches.
 */

/**
 * @def MINRUN
 * @brief Choose four pixels as the minimum byte-plane run.
 * @ingroup libtiff_private_sgilog
 *
 * The run-length encoders emit a run code only for at least MINRUN (4)
 * equal bytes in a byte plane; shorter repeats are written as literals.
 */

/**
 * @def U_NEU
 * @brief Select neutral u-prime chromaticity.
 * @ingroup libtiff_private_sgilog
 *
 * Value 4/19 (0.210526316), the CIE 1976 u' of the equal-energy white
 * point. Substituted for chromaticity of zero-luminance or invalid input.
 * Defined here only if UVSCALE is not already defined by tiffio.h.
 */

/**
 * @def V_NEU
 * @brief Select neutral v-prime chromaticity.
 * @ingroup libtiff_private_sgilog
 *
 * Value 9/19 (0.473684211), the CIE 1976 v' of the equal-energy white
 * point. Substituted for chromaticity of zero-luminance or invalid input.
 * Defined here only if UVSCALE is not already defined by tiffio.h.
 */

/**
 * @def UVSCALE
 * @brief Scale uniform eight-bit chromaticity for LogLuv32.
 * @ingroup libtiff_private_sgilog
 *
 * Value 410: multiplies u' and v' into the 8-bit fields of a LogLuv32
 * pixel (u' and v' are below 0.62, so the product fits in 8 bits).
 * Defined here only if not already defined by tiffio.h.
 */

/**
 * @def M_LN2
 * @brief Supply the natural logarithm of two when absent.
 * @ingroup libtiff_private_sgilog
 *
 * Fallback definition of ln 2 for platforms whose <math.h> lacks it; used
 * by the log-luminance decoders.
 */

/**
 * @def M_PI
 * @brief Supply pi when absent.
 * @ingroup libtiff_private_sgilog
 *
 * Fallback definition of pi for platforms whose <math.h> lacks it; used by
 * uv2ang.
 */

/**
 * @def TIFF_RAND_MAX
 * @brief Limit SGILog pseudo-random output to fifteen bits.
 * @ingroup libtiff_private_sgilog
 *
 * Value 32767, the largest value returned by _TIFFRand; tiff_itrunc divides
 * by it to scale dither noise to one unit.
 */

/**
 * @def NANGLES
 * @brief Partition the gamut perimeter into one hundred hue angles.
 * @ingroup libtiff_private_sgilog
 *
 * Value 100: the number of hue bins in the static oog_encode lookup table.
 * Undefined again after oog_encode.
 */

/**
 * @def uv2ang(u, v)
 * @brief Map chromaticity that is not NaN to a bounded hue lookup angle.
 * @ingroup libtiff_private_sgilog
 *
 * Evaluates u and v once each and returns the atan2 hue around the neutral
 * point (U_NEU, V_NEU), scaled to a double in [0, NANGLES). Undefined
 * again after oog_encode.
 *
 * @param[in] u u-prime chromaticity coordinate, not NaN.
 * @param[in] v v-prime chromaticity coordinate, not NaN.
 */

/**
 * @def PACK
 * @brief Combine directory format fields for a local inference switch.
 * @ingroup libtiff_private_sgilog
 *
 * The grayscale three-argument form takes [in] s sample count, [in] b
 * bit depth, and [in] f sample format. The colour two-argument form takes
 * [in] a bit depth and [in] b sample format. These function-local macros
 * share a name; the reference displays the last parsed argument shape.
 * Each argument is evaluated once; each macro is undefined at the end of its
 * function.
 *
 * @return Integer switch key under the enclosing format-inference layout.
 */
