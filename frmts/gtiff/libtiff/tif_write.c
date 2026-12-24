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

/*
 * TIFF Library.
 *
 * Scanline-oriented Write Support
 */
/**
 * @file tif_write.c
 * @brief Transfer image bytes through raw buffers and codec methods.
 */

#include "tiffiop.h"

#include <assert.h>
#include <stdio.h>

/**
 * @brief Local repeat of the NOSTRIP sentinel defined in tif_dir.h.
 * @ingroup libtiff_private_image_transfers
 */
#define NOSTRIP ((uint32_t)(-1)) /* undefined state */

/**
 * @brief Reuse write preparation or check strip organisation.
 * @ingroup libtiff_private_image_transfers
 *
 * Short-circuits when TIFF_BEENWRITING is already set, so the organisation
 * is not checked again; otherwise calls TIFFWriteCheck() with tiles = 0,
 * which can allocate and change handle state. tif is evaluated up to twice.
 *
 * @param[in,out] tif Non-NULL live handle with matching current geometry
 * and codec methods; serialise access externally.
 * @param[in] module Diagnostic context evaluated only when preparation
 * runs.
 * @return Nonzero for prior been-writing state or successful preparation.
 */
#define WRITECHECKSTRIPS(tif, module)                                          \
    (((tif)->tif_flags & TIFF_BEENWRITING) || TIFFWriteCheck((tif), 0, module))
/**
 * @brief Reuse write preparation or check tile organisation.
 * @ingroup libtiff_private_image_transfers
 *
 * Short-circuits when TIFF_BEENWRITING is already set, so the organisation
 * is not checked again; otherwise calls TIFFWriteCheck() with tiles = 1,
 * which can allocate and change handle state. tif is evaluated up to twice.
 *
 * @param[in,out] tif Non-NULL live handle with matching current geometry
 * and codec methods; serialise access externally.
 * @param[in] module Diagnostic context evaluated only when preparation
 * runs.
 * @return Nonzero for prior been-writing state or successful preparation.
 */
#define WRITECHECKTILES(tif, module)                                           \
    (((tif)->tif_flags & TIFF_BEENWRITING) || TIFFWriteCheck((tif), 1, module))
/**
 * @brief Reuse an output buffer or allocate default encoding storage.
 * @ingroup libtiff_private_image_transfers
 *
 * Short-circuits when TIFF_BUFFERSETUP is set and tif_rawdata is non-NULL;
 * otherwise calls TIFFWriteBufferSetup() with a NULL buffer and default
 * size, which allocates a handle-owned buffer. tif is evaluated up to three
 * times.
 *
 * @param[in,out] tif Non-NULL live handle with matching current geometry
 * and codec methods; serialise access externally.
 * @return Nonzero for usable prior storage or successful setup.
 */
#define BUFFERCHECK(tif)                                                       \
    ((((tif)->tif_flags & TIFF_BUFFERSETUP) && (tif)->tif_rawdata) ||          \
     TIFFWriteBufferSetup((tif), NULL, (tmsize_t)(-1)))

static int TIFFGrowStrips(TIFF *tif, uint32_t delta, const char *module);
static int TIFFAppendToStrip(TIFF *tif, uint32_t strip, uint8_t *data,
                             tmsize_t cc);

/**
 * @brief Report an uncompressed scanline row that cannot be written next.
 * @ingroup libtiff_private_image_transfers
 *
 * Reports through TIFFErrorExtR() that row would leave a gap after the
 * rows written so far.  Changes nothing else.
 *
 * @param[in] tif Non-NULL live handle used for the diagnostic.
 * @param[in] strip The strip holding row.
 * @param[in] row Image row refused.
 * @param[in] module Diagnostic context.
 */
static void TIFFRefuseScanlineRow(TIFF *tif, uint32_t strip, uint32_t row,
                                  const char *module)
{
    TIFFErrorExtR(tif, module,
                  "%s: Cannot write row %" PRIu32 " of strip %" PRIu32
                  " next: only rows held in the write buffer, and the row "
                  "after them, can be written",
                  tif->tif_name, row, strip);
}

/**
 * @brief Move the scanline write position to another row of the open strip.
 * @ingroup libtiff_private_image_transfers
 *
 * Uncompressed rows have fixed offsets in the raw buffer, so a row the
 * buffer already holds can be written again, and so can the row after the
 * last one it holds.  This needs the buffer to hold the strip from its
 * first row: none of the strip can have been written to the file yet
 * (tif_curoff is zero).  The raw cursor moves to the row; the raw byte
 * count stays the extent of the rows held, which DumpModeEncode() only
 * grows.  A compressed strip cannot go back to a row its encoder has
 * already taken, or skip rows: no codec can skip rows while encoding, and
 * a codec's seek method, where it has one, only decodes.
 *
 * TIFFWriteScanline() calls this before it extends ImageLength or the
 * strip arrays, so a refused row leaves them unchanged.  Nothing changes
 * on failure.  The error is reported through TIFFErrorExtR(), or through
 * _TIFFNoSeek() for a skipped compressed row.
 *
 * @param[in,out] tif Non-NULL live handle whose current strip is strip, with
 * its encoder ready for rows and nonzero RowsPerStrip; serialise access
 * externally.
 * @param[in] strip The current strip, which holds row.
 * @param[in] row Image row to write next; differs from td_row.
 * @param[in] module Diagnostic context.
 * @return One with the raw cursor at row, zero if row cannot be written next.
 */
static int TIFFSeekScanlineWrite(TIFF *tif, uint32_t strip, uint32_t row,
                                 const char *module)
{
    TIFFDirectory *td = &tif->tif_dir;
    const tmsize_t scanline = td->td_scanlinesize;
    /* The strip's first row, in its plane. */
    const uint32_t first = row - row % td->td_rowsperstrip;

    if (td->td_compression != COMPRESSION_NONE)
    {
        if (row < td->td_row)
        {
            TIFFErrorExtR(tif, module,
                          "%s: Cannot go back to row %" PRIu32
                          " of strip %" PRIu32
                          ": the codec cannot write a row again",
                          tif->tif_name, row, strip);
            return (0);
        }
        /* No codec can skip rows while encoding; see TIFFWriteScanline(). */
        (void)_TIFFNoSeek(tif, row - td->td_row);
        return (0);
    }
    if (tif->tif_curoff != 0)
    {
        /* The buffer no longer starts at the strip's first row. */
        TIFFErrorExtR(tif, module,
                      "%s: Cannot write row %" PRIu32 " of strip %" PRIu32
                      " next: part of the strip has already been written to "
                      "the file, so only its next row, %" PRIu32
                      ", can be written",
                      tif->tif_name, row, strip, td->td_row);
        return (0);
    }
    if (scanline <= 0 ||
        (uint64_t)(row - first) > (uint64_t)(tif->tif_rawcc / scanline))
    {
        TIFFRefuseScanlineRow(tif, strip, row, module);
        return (0);
    }
    tif->tif_rawcp = tif->tif_rawdata + (tmsize_t)(row - first) * scanline;
    return (1);
}

/* Documented in tiffiop.h. */
int _TIFFIsPackedYCbCrScanline(TIFF *tif, uint16_t *vs)
{
    const TIFFDirectory *td = &tif->tif_dir;

    /* JPEG and JPEG 2000 encoders check the rows they are given against
     * their own units, and report them in their own terms. */
    if (td->td_planarconfig != PLANARCONFIG_CONTIG ||
        td->td_photometric != PHOTOMETRIC_YCBCR ||
        td->td_compression == COMPRESSION_JPEG ||
        td->td_compression == COMPRESSION_JP2000 ||
        td->td_compression == COMPRESSION_APERIO_JP2000_MIL ||
        td->td_compression == COMPRESSION_APERIO_JP2000_KAKADU ||
        td->td_compression == COMPRESSION_JP2000_BIOFORMATS ||
        isUpSampled(tif) ||
        (td->td_ycbcrsubsampling[0] <= 1 && td->td_ycbcrsubsampling[1] <= 1))
    {
        return 0;
    }
    *vs = td->td_ycbcrsubsampling[1] != 0 ? td->td_ycbcrsubsampling[1] : 1;
    return 1;
}

/**
 * @brief Refuse a scanline write of packed subsampled YCbCr that could not
 * fill its strip.
 * @ingroup libtiff_private_image_transfers
 *
 * Refuses the write when a row of data units is not a whole number of bytes
 * per scanline, or when the row starts a full strip whose RowsPerStrip is
 * not a multiple of the vertical factor (#1233).  An image can grow as it is
 * written, so the strip can turn out to be a full one only when the next is
 * started: the write is then refused if the strip it leaves does not end on
 * a whole row of data units, by _TIFFCheckYCbCrScanlineRows(), which also
 * checks the final strip when the directory is written.  Diagnoses refusal;
 * no other side effects.
 *
 * @param[in] tif Non-NULL live handle with a current directory.
 * @param[in] strip Strip of the row, for the diagnostic.
 * @param[in] row Row about to be written.
 * @param[in] length Image length once the row is written.
 * @param[in] module Borrowed diagnostic context string.
 * @return One if the write can go ahead, zero after an error.
 */
static int TIFFCheckYCbCrScanlineWrite(TIFF *tif, uint32_t strip, uint32_t row,
                                       uint32_t length, const char *module)
{
    const TIFFDirectory *td = &tif->tif_dir;
    uint16_t vs = 1;

    if (!_TIFFIsPackedYCbCrScanline(tif, &vs))
    {
        return 1;
    }
    /* One row of data units, which covers vs image rows. */
    const uint64_t unitrow = TIFFVStripSize64(tif, vs);
    if (unitrow == 0 || unitrow % vs != 0)
    {
        TIFFErrorExtR(
            tif, module,
            "%s: Cannot write YCbCr data subsampled %" PRIu16 "x%" PRIu16
            " by scanline: a row of data units is %" PRIu64
            " bytes, which is not a whole number of bytes for each "
            "of its %" PRIu16 " rows; write the image by strip",
            tif->tif_name, td->td_ycbcrsubsampling[0], vs, unitrow, vs);
        return 0;
    }
    if (row % td->td_rowsperstrip == 0 && td->td_rowsperstrip % vs != 0 &&
        (uint64_t)row + td->td_rowsperstrip <= length)
    {
        TIFFErrorExtR(tif, module,
                      "%s: Cannot write strip %" PRIu32
                      " of YCbCr data subsampled %" PRIu16 "x%" PRIu16
                      " by scanline: RowsPerStrip %" PRIu32
                      " is not a multiple of %" PRIu16
                      "; write the image by strip",
                      tif->tif_name, strip, td->td_ycbcrsubsampling[0], vs,
                      td->td_rowsperstrip, vs);
        return 0;
    }
    /* Starting another strip ends the one being written. */
    return strip == td->td_scanlinestrip || _TIFFCheckYCbCrScanlineRows(tif);
}

/**
 * @brief Forget the rows TIFFWriteScanline() wrote in a strip.
 * @ingroup libtiff_private_image_transfers
 *
 * For a strip that is written by another function, or whose rows were lost:
 * _TIFFCheckYCbCrScanlineRows() then no longer checks it.  The rows of any
 * other strip are kept.
 *
 * @param[in,out] tif Non-NULL live handle.
 * @param[in] strip Strip index.
 */
static void TIFFForgetScanlineRows(TIFF *tif, uint32_t strip)
{
    if (tif->tif_dir.td_scanlinestrip == strip)
    {
        tif->tif_dir.td_scanlinestrip = NOSTRIP;
    }
}

/**
 * @brief Do the work of TIFFWriteScanline(), which describes it.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in,out] tif Non-NULL live handle.
 * @param[in,out] buf Data to write, which can be modified.
 * @param[in] row Row to write.
 * @param[in] sample Sample plane, with separate planes.
 * @return As TIFFWriteScanline().
 */
static int TIFFPutScanline(TIFF *tif, void *buf, uint32_t row, uint16_t sample)
{
    static const char module[] = "TIFFWriteScanline";
    TIFFDirectory *td;
    int status;
    uint32_t strip;
    uint32_t newlength = 0; /* the extended ImageLength, or zero */

    if (!WRITECHECKSTRIPS(tif, module))
    {
        return (-1);
    }
    /*
     * A read made the current strip current: the raw buffer holds what was
     * read, partly consumed by the decoder, or points into the mapped file.
     * Rows written now must not be appended to that, nor encoded into the
     * mapping, so start the strip again from an empty write buffer: a
     * write that continues it from a later row is refused below (#1174).
     */
    if (tif->tif_flags & TIFF_STRIPREAD)
    {
        if (tif->tif_flags & TIFF_BUFFERMMAP)
        {
            tif->tif_rawdata = NULL;
            tif->tif_rawdatasize = 0;
            tif->tif_flags &= ~(TIFF_BUFFERMMAP | TIFF_BUFFERSETUP);
        }
        tif->tif_rawcp = tif->tif_rawdata;
        tif->tif_rawcc = 0;
        tif->tif_dir.td_curstrip = NOSTRIP;
        tif->tif_flags &= ~(TIFF_STRIPREAD | TIFF_SCANLINESTRIP);
    }
    /*
     * Handle delayed allocation of data buffer.  This
     * permits it to be sized more intelligently (using
     * directory information).
     */
    if (!BUFFERCHECK(tif))
    {
        return (-1);
    }
    tif->tif_flags |= TIFF_BUF4WRITE; /* not strictly sure this is right*/

    td = &tif->tif_dir;
    /*
     * Extend image length if needed
     * (but only for PlanarConfig=1).
     */
    if (row >= td->td_imagelength)
    { /* extend image */
        if (td->td_planarconfig == PLANARCONFIG_SEPARATE)
        {
            TIFFErrorExtR(
                tif, module,
                "Can not change \"ImageLength\" when using separate planes");
            return (-1);
        }
        if (row == UINT32_MAX)
        {
            TIFFErrorExtR(tif, module, "%" PRIu32 ": Row out of range", row);
            return (-1);
        }
        /* Set below, once the strip arrays have grown to hold the row. */
        newlength = row + 1;
    }
    /*
     * Calculate strip and check for crossings.
     */
    if (td->td_rowsperstrip == 0)
    {
        TIFFErrorExtR(tif, module,
                      "Cannot compute strip: RowsPerStrip is zero");
        return (-1);
    }
    if (td->td_planarconfig == PLANARCONFIG_SEPARATE)
    {
        uint64_t sample_offset;
        uint64_t strip64;
        if (sample >= td->td_samplesperpixel)
        {
            TIFFErrorExtR(tif, module, "%lu: Sample out of range, max %lu",
                          (unsigned long)sample,
                          (unsigned long)td->td_samplesperpixel);
            return (-1);
        }
        sample_offset =
            _TIFFMultiply64(tif, sample, td->td_stripsperimage, module);
        if (sample_offset == 0 && sample != 0 && td->td_stripsperimage != 0)
        {
            return (-1);
        }
        strip64 =
            _TIFFAdd64(tif, sample_offset, row / td->td_rowsperstrip, module);
        if (strip64 == 0 &&
            (sample_offset != 0 || (row / td->td_rowsperstrip) != 0))
        {
            return (-1);
        }
        strip = _TIFFCastUInt64ToUInt32(tif, strip64, module);
        if (strip == 0 && strip64 != 0)
        {
            return (-1);
        }
    }
    else
    {
        strip = row / td->td_rowsperstrip;
        /* The sample argument is only meaningful for separate planes. */
        sample = 0;
    }
    /*
     * Watch out for a growing image.  The value of strips/image will
     * initially be 1 (since it can't be deduced until the imagelength is
     * known), and the application may have extended ImageLength itself
     * with TIFFSetField().  Separate planes cannot grow.  Worked out here,
     * and set below with ImageLength once the row is known to be writable.
     */
    uint32_t stripsperimage = td->td_stripsperimage;
    if (td->td_planarconfig == PLANARCONFIG_CONTIG && strip >= stripsperimage)
    {
        stripsperimage =
            TIFFhowmany_32(newlength != 0 ? newlength : td->td_imagelength,
                           td->td_rowsperstrip);
    }
    if (stripsperimage == 0)
    {
        TIFFErrorExtR(tif, module, "Zero strips per image");
        return (-1);
    }
    /*
     * td_curstrip == strip does not guarantee that the encoder is ready for
     * tif_encoderow(): TIFFWriteRawStrip(), TIFFWriteEncodedStrip() and the
     * read functions set td_curstrip too, without tif_setupencode() or after
     * tif_postencode(), and TIFFFlushData() ends the stream of most codecs.
     * TIFF_SCANLINESTRIP tells that this function started the strip and its
     * encoder can take more rows. Uncompressed data has no encoder state,
     * and keeps being appended to what those functions wrote.
     */
    const int encoderready =
        td->td_compression == COMPRESSION_NONE ||
        (tif->tif_flags & (TIFF_CODERSETUP | TIFF_SCANLINESTRIP)) ==
            (TIFF_CODERSETUP | TIFF_SCANLINESTRIP);
    if (strip == tif->tif_dir.td_curstrip && !encoderready &&
        row % td->td_rowsperstrip != 0)
    {
        /*
         * Starting the strip again here would discard the rows it already
         * holds, and the codec cannot seek to this row.  Only its first row
         * starts it again (rewriting it).
         */
        TIFFErrorExtR(tif, module,
                      "%s: Cannot continue strip %" PRIu32 " at row %" PRIu32
                      ": its encoder was finished; write the strip again from "
                      "its first row",
                      tif->tif_name, strip, row);
        return (-1);
    }
    if (!TIFFCheckYCbCrScanlineWrite(
            tif, strip, row, newlength != 0 ? newlength : td->td_imagelength,
            module))
    {
        return (-1);
    }
    /*
     * Check that the row can be written next before growing the strip
     * arrays and ImageLength, so that a refused row leaves the image as it
     * was.  A strip started below begins at its first row: uncompressed data
     * cannot leave a gap, and most codecs cannot seek.  Within the current
     * strip, move to the row now.
     */
    const int startstrip = strip != tif->tif_dir.td_curstrip || !encoderready;
    if (startstrip)
    {
        const uint32_t skip = row % td->td_rowsperstrip;
        if (skip != 0 && td->td_compression == COMPRESSION_NONE)
        {
            TIFFRefuseScanlineRow(tif, strip, row, module);
            return (-1);
        }
        /* No codec can skip rows while encoding. A codec's tif_seek, where
         * it has one, only decodes, and a handle opened for reading keeps
         * it when TIFFSetMode() switches it to writing. */
        if (skip != 0)
        {
            (void)_TIFFNoSeek(tif, skip);
            return (-1);
        }
    }
    else if (row != tif->tif_dir.td_row)
    {
        if (!TIFFSeekScanlineWrite(tif, strip, row, module))
        {
            return (-1);
        }
        tif->tif_dir.td_row = row;
    }
    /*
     * Check strip array to make sure there's space. We don't support
     * dynamically growing files that have data organized in separate
     * bitplanes because it's too painful.  In that case we require that
     * the imagelength be set properly before the first write (so that the
     * strips array will be fully allocated above).
     */
    if (strip >= td->td_nstrips &&
        !TIFFGrowStrips(tif, strip - td->td_nstrips + 1, module))
    {
        return (-1);
    }
    if (newlength != 0)
    {
        td->td_imagelength = newlength;
    }
    td->td_stripsperimage = stripsperimage;
    if (startstrip)
    {
        tif->tif_flags &= ~TIFF_SCANLINESTRIP;
        /*
         * Changing strips -- flush any data present.
         */
        if (!TIFFFlushData(tif))
        {
            return (-1);
        }
        tif->tif_dir.td_curstrip = strip;
        if (td->td_stripsperimage == 0)
        {
            TIFFErrorExtR(tif, module, "Zero strips per image");
            return (-1);
        }
        if (TIFFSafeModMul32(tif, module, strip, td->td_stripsperimage,
                             td->td_rowsperstrip, &tif->tif_dir.td_row))
        {
            return (-1);
        }
        tif->tif_dir.td_scanlinestrip = strip;
        tif->tif_dir.td_scanlinerowend = tif->tif_dir.td_row;
        if ((tif->tif_flags & TIFF_CODERSETUP) == 0)
        {
            if (!(*tif->tif_setupencode)(tif))
            {
                return (-1);
            }
            tif->tif_flags |= TIFF_CODERSETUP;
        }

        tif->tif_rawcc = 0;
        tif->tif_rawcp = tif->tif_rawdata;

        /* this informs TIFFAppendToStrip() we have changed strip */
        tif->tif_curoff = 0;

        if (!(*tif->tif_preencode)(tif, sample))
        {
            return (-1);
        }
        tif->tif_flags |= TIFF_POSTENCODE | TIFF_SCANLINESTRIP;
    }
    /*
     * A strip is started only at its first row, which td_row now holds: no
     * codec can skip rows while encoding, and uncompressed data cannot
     * leave a gap, so a later row was refused above.  A row of the current
     * strip was moved to above.  So row is td_row here; this only guards
     * that.
     */
    if (row != tif->tif_dir.td_row)
    {
        if (!TIFFSeekScanlineWrite(tif, strip, row, module))
        {
            return (-1);
        }
        tif->tif_dir.td_row = row;
    }

    /* swab if needed - note that source buffer will be altered */
    if (!_TIFFCheckPostDecodeLength(tif, tif->tif_postdecode,
                                    tif->tif_dir.td_scanlinesize, module))
    {
        return (-1);
    }
    tif->tif_postdecode(tif, (uint8_t *)buf, tif->tif_dir.td_scanlinesize);
    if (needImageBitRev(tif))
    {
        TIFFReverseBits((uint8_t *)buf, tif->tif_dir.td_scanlinesize);
    }

    /*
     * The strip has rows whose encoding the codec's post-encode step must
     * finish.  TIFFFlushData() clears this when it runs the step; a codec
     * whose step does not end the stream (TIFF_RESUMABLEENCODE) can then
     * take more rows, and the step must run again for them, or the last
     * bits (CCITT Group 3) are never written.
     */
    tif->tif_flags |= TIFF_POSTENCODE;
    status = (*tif->tif_encoderow)(tif, (uint8_t *)buf,
                                   tif->tif_dir.td_scanlinesize, sample);

    /* we are now poised at the beginning of the next row */
    tif->tif_dir.td_row = row + 1;
    if (tif->tif_dir.td_scanlinestrip == strip &&
        tif->tif_dir.td_scanlinerowend < row + 1)
    {
        tif->tif_dir.td_scanlinerowend = row + 1;
    }
    /* Report every encoder failure as -1, like the earlier checks. */
    return (status > 0 ? 1 : -1);
}
/**
 * @brief Reserve raw output capacity for a possible strile rewrite.
 * @ingroup libtiff_private_image_transfers
 *
 * Requires a valid count array/index. Can replace output buffering with a
 * rounded owned allocation larger than the previous stored count plus
 * safety margin, even if a borrowed buffer was attached.
 * Byte-count-plus-margin and casts rely on representable metadata; not
 * general overflow validation. Old raw contents can be lost. The only
 * effects are TIFFWriteBufferSetup() replacing the raw buffer and
 * diagnostics; no client I/O. If that allocation fails, the previous raw
 * buffer has already been released and tif_rawdata is NULL. See
 * @ref image_transfers.
 *
 * @param[in,out] tif Non-NULL live handle with matching current geometry
 * and codec methods; serialise access externally.
 * @param[in] strip_or_tile Valid logical strile index for this operation.
 * @return One after adequate capacity/no growth, zero on invalid
 * metadata/index or allocation failure.
 */

/* Make sure that at the first attempt of rewriting a tile/strip, we will have
 */
/* more bytes available in the output buffer than the previous byte count, */
/* so that TIFFAppendToStrip() will detect the overflow when it is called the
 * first */
/* time if the new compressed tile is bigger than the older one. (GDAL #4771) */
static int _TIFFReserveLargeEnoughWriteBuffer(TIFF *tif, uint32_t strip_or_tile)
{
    static const char module[] = "_TIFFReserveLargeEnoughWriteBuffer";
    TIFFDirectory *td = &tif->tif_dir;

    if (td->td_stripbytecount_p == NULL)
    {
        TIFFErrorExtR(tif, module, "Strip bytecount array pointer is NULL");
        return 0;
    }

    if (strip_or_tile == NOSTRIP || strip_or_tile >= td->td_nstrips)
    {
        TIFFErrorExtR(tif, module, "Strip/tile number not valid");
        return 0;
    }

    if (td->td_stripbytecount_p[strip_or_tile] > 0)
    {
        /* The +1 is to ensure at least one extra bytes */
        /* The +4 is because the LZW encoder flushes 4 bytes before the limit */
        uint64_t safe_buffer_size =
            td->td_stripbytecount_p[strip_or_tile] + 1 + 4;
        if (tif->tif_rawdatasize <= (tmsize_t)safe_buffer_size &&
            !(TIFFWriteBufferSetup(
                tif, NULL, (tmsize_t)TIFFroundup_64(safe_buffer_size, 1024))))
        {
            return 0;
        }
    }
    return 1;
}

/**
 * @brief Refuse a strip index that the strip arrays cannot hold or grow to.
 * @ingroup libtiff_private_image_transfers
 *
 * TIFFWriteEncodedStrip() and TIFFWriteRawStrip() extend the arrays by
 * exactly one entry, so only the index immediately past the end can be added,
 * and only to a contiguous image: files with data organised in separate
 * bitplanes cannot grow, and need ImageLength set before the first write.
 * Diagnoses refusal; no other side effects, so that a strip in progress is
 * left as it was.
 *
 * @param[in] tif Non-NULL live handle prepared by TIFFWriteCheck().
 * @param[in] strip Zero-based strip index including separate sample planes.
 * @param[in] module Borrowed diagnostic context string.
 * @return One if the strip exists or can be added, zero after an error.
 */
static int TIFFCheckStripIndex(TIFF *tif, uint32_t strip, const char *module)
{
    const TIFFDirectory *td = &tif->tif_dir;

    if (strip < td->td_nstrips)
    {
        return (1);
    }
    if (td->td_planarconfig == PLANARCONFIG_SEPARATE)
    {
        TIFFErrorExtR(
            tif, module,
            "Can not grow image by strips when using separate planes");
        return (0);
    }
    if (strip > td->td_nstrips)
    {
        TIFFErrorExtR(tif, module, "%lu: Strip out of range, max %lu",
                      (unsigned long)strip, (unsigned long)td->td_nstrips);
        return (0);
    }
    return (1);
}

/**
 * @brief Find the first row of a strip to encode, and check that it is in the
 * image.
 * @ingroup libtiff_private_image_transfers
 *
 * ImageLength can change after the strip arrays are allocated, in either
 * direction.  A strip must still start within the image, or the codecs' count
 * of its rows wraps (#1186).  Row 0 is always accepted, as the first strip
 * can be written before ImageLength is set.  Diagnoses refusal; no other side
 * effects, so that a strip in progress is left as it was.
 *
 * @param[in] tif Non-NULL live handle prepared by TIFFWriteCheck().
 * @param[in] strip Index accepted by TIFFCheckStripIndex().
 * @param[out] row First row of the strip within its plane; set on success.
 * @param[out] stripsperimage Strips per image or plane for the current
 * ImageLength, to be stored once the arrays hold the strip; set on success.
 * @param[in] module Borrowed diagnostic context string.
 * @return One if the strip starts within the image, zero after an error.
 */
static int TIFFFindStripRow(TIFF *tif, uint32_t strip, uint32_t *row,
                            uint32_t *stripsperimage, const char *module)
{
    const TIFFDirectory *td = &tif->tif_dir;
    const int separate = td->td_planarconfig == PLANARCONFIG_SEPARATE;
    uint32_t perimage = td->td_stripsperimage;

    /* Watch out for a growing image, as in TIFFWriteScanline(). */
    if (!separate && strip >= perimage)
    {
        perimage = TIFFhowmany_32(td->td_imagelength, td->td_rowsperstrip);
    }
    if (perimage == 0)
    {
        TIFFErrorExtR(tif, module, "Zero strips per image");
        return (0);
    }
    /* Only separate planes start again at row 0.  A contiguous strip past
     * the strips per image is past the end of the image. */
    const uint64_t first =
        (uint64_t)(separate ? strip % perimage : strip) * td->td_rowsperstrip;
    if (first != 0 && first >= td->td_imagelength)
    {
        TIFFErrorExtR(tif, module,
                      "Strip %" PRIu32 " starts at row %" PRIu64
                      ", past the image length of %" PRIu32 " rows",
                      strip, first, td->td_imagelength);
        return (0);
    }
    *row = (uint32_t)first;
    *stripsperimage = perimage;
    return (1);
}

/**
 * @brief Do the work of TIFFWriteEncodedStrip(), which describes it.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in,out] tif Non-NULL live handle.
 * @param[in] strip Strip index.
 * @param[in,out] data Data to write, which can be modified.
 * @param[in] cc Size of the data in bytes.
 * @return As TIFFWriteEncodedStrip().
 */
static tmsize_t TIFFPutEncodedStrip(TIFF *tif, uint32_t strip, void *data,
                                    tmsize_t cc)
{
    static const char module[] = "TIFFWriteEncodedStrip";
    TIFFDirectory *td = &tif->tif_dir;
    uint16_t sample;
    uint32_t row = 0;
    uint32_t stripsperimage = 0;

    if (cc < 0)
    {
        TIFFErrorExtR(tif, module, "Invalid data size %" TIFF_SSIZE_FORMAT, cc);
        return ((tmsize_t)-1);
    }
    if (!WRITECHECKSTRIPS(tif, module))
    {
        return ((tmsize_t)-1);
    }
    /* Refuse the strip before anything is changed: a strip that
     * TIFFWriteScanline() is writing can then still be continued. */
    if (!TIFFCheckStripIndex(tif, strip, module) ||
        !TIFFFindStripRow(tif, strip, &row, &stripsperimage, module))
    {
        return ((tmsize_t)-1);
    }
    /*
     * Finish a strip that TIFFWriteScanline() left pending while it is still
     * the current strip: switching first would drop its encoded data or
     * write it to the new strip, and a pending strip keeps the raw buffer
     * from being replaced below.
     */
    if (!TIFFFlushData(tif))
    {
        return ((tmsize_t)-1);
    }
    /* TIFFCheckStripIndex() allows only the strip after the last one. */
    if (strip >= td->td_nstrips && !TIFFGrowStrips(tif, 1, module))
    {
        return ((tmsize_t)-1);
    }
    td->td_stripsperimage = stripsperimage;
    /*
     * Handle delayed allocation of data buffer.  This
     * permits it to be sized according to the directory
     * info.
     */
    if (!BUFFERCHECK(tif))
    {
        return ((tmsize_t)-1);
    }

    tif->tif_flags |= TIFF_BUF4WRITE;

    tif->tif_dir.td_curstrip = strip;
    TIFFForgetScanlineRows(tif, strip);
    tif->tif_flags &= ~(TIFF_SCANLINESTRIP | TIFF_STRIPREAD);

    /* this informs TIFFAppendToStrip() we have changed or reset strip */
    tif->tif_curoff = 0;

    if (!_TIFFReserveLargeEnoughWriteBuffer(tif, strip))
    {
        return ((tmsize_t)(-1));
    }

    tif->tif_rawcc = 0;
    tif->tif_rawcp = tif->tif_rawdata;

    td->td_row = row;
    if ((tif->tif_flags & TIFF_CODERSETUP) == 0)
    {
        if (!(*tif->tif_setupencode)(tif))
        {
            return ((tmsize_t)-1);
        }
        tif->tif_flags |= TIFF_CODERSETUP;
    }

    tif->tif_flags &= ~TIFF_POSTENCODE;

    /* shortcut to avoid an extra memcpy() */
    if (td->td_compression == COMPRESSION_NONE)
    {
        /* swab if needed - note that source buffer will be altered */
        if (!_TIFFCheckPostDecodeLength(tif, tif->tif_postdecode, cc, module))
        {
            return ((tmsize_t)(-1));
        }
        tif->tif_postdecode(tif, (uint8_t *)data, cc);

        if (needRawBitRev(tif))
        {
            TIFFReverseBits((uint8_t *)data, cc);
        }

        if (cc > 0 && !TIFFAppendToStrip(tif, strip, (uint8_t *)data, cc))
        {
            return ((tmsize_t)-1);
        }
        return (cc);
    }

    /* The sample is only meaningful for separate planes. */
    sample = td->td_planarconfig == PLANARCONFIG_SEPARATE
                 ? (uint16_t)(strip / td->td_stripsperimage)
                 : 0;
    if (!(*tif->tif_preencode)(tif, sample))
    {
        return ((tmsize_t)-1);
    }

    /* swab if needed - note that source buffer will be altered */
    if (!_TIFFCheckPostDecodeLength(tif, tif->tif_postdecode, cc, module))
    {
        return ((tmsize_t)(-1));
    }
    tif->tif_postdecode(tif, (uint8_t *)data, cc);
    if (needImageBitRev(tif))
    {
        TIFFReverseBits((uint8_t *)data, cc);
    }

    /* Encoders return 1 on success and 0 on failure; also treat a negative
     * value from an externally registered codec as failure. */
    if ((*tif->tif_encodestrip)(tif, (uint8_t *)data, cc, sample) <= 0)
    {
        return ((tmsize_t)-1);
    }
    if (!(*tif->tif_postencode)(tif))
    {
        return ((tmsize_t)-1);
    }
    if (needRawBitRev(tif))
    {
        TIFFReverseBits(tif->tif_rawdata, tif->tif_rawcc);
    }
    if (tif->tif_rawcc > 0 &&
        !TIFFAppendToStrip(tif, strip, tif->tif_rawdata, tif->tif_rawcc))
    {
        return ((tmsize_t)-1);
    }
    tif->tif_rawcc = 0;
    tif->tif_rawcp = tif->tif_rawdata;
    return (cc);
}

/**
 * @brief Do the work of TIFFWriteRawStrip(), which describes it.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in,out] tif Non-NULL live handle.
 * @param[in] strip Strip index.
 * @param[in,out] data Data to write, which can be modified.
 * @param[in] cc Size of the data in bytes.
 * @return As TIFFWriteRawStrip().
 */
static tmsize_t TIFFPutRawStrip(TIFF *tif, uint32_t strip, void *data,
                                tmsize_t cc)
{
    static const char module[] = "TIFFWriteRawStrip";
    TIFFDirectory *td = &tif->tif_dir;

    if (cc < 0)
    {
        TIFFErrorExtR(tif, module, "Invalid data size %" TIFF_SSIZE_FORMAT, cc);
        return ((tmsize_t)-1);
    }
    if (!WRITECHECKSTRIPS(tif, module))
    {
        return ((tmsize_t)-1);
    }
    /* Refuse the strip before anything is changed, as
     * TIFFWriteEncodedStrip() does. */
    if (!TIFFCheckStripIndex(tif, strip, module))
    {
        return ((tmsize_t)-1);
    }
    /*
     * Finish a strip that TIFFWriteScanline() left pending while it is still
     * the current strip: switching first would drop its encoded data or
     * write it to the new strip, and a pending strip keeps the raw buffer
     * from being replaced below.
     */
    if (!TIFFFlushData(tif))
    {
        return ((tmsize_t)-1);
    }
    /* TIFFCheckStripIndex() allows only the strip after the last one. */
    if (strip >= td->td_nstrips)
    {
        /*
         * Watch out for a growing image.  The value of
         * strips/image will initially be 1 (since it
         * can't be deduced until the imagelength is known).
         */
        if (strip >= td->td_stripsperimage)
        {
            td->td_stripsperimage =
                TIFFhowmany_32(td->td_imagelength, td->td_rowsperstrip);
        }
        if (!TIFFGrowStrips(tif, 1, module))
        {
            return ((tmsize_t)-1);
        }
    }

    TIFFForgetScanlineRows(tif, strip);
    tif->tif_flags &= ~(TIFF_SCANLINESTRIP | TIFF_STRIPREAD);
    if (tif->tif_dir.td_curstrip != strip)
    {
        tif->tif_dir.td_curstrip = strip;

        /* this informs TIFFAppendToStrip() we have changed or reset strip */
        tif->tif_curoff = 0;
    }

    if (td->td_stripsperimage == 0)
    {
        TIFFErrorExtR(tif, module, "Zero strips per image");
        return ((tmsize_t)-1);
    }
    if (TIFFSafeModMul32(tif, module, strip, td->td_stripsperimage,
                         td->td_rowsperstrip, &tif->tif_dir.td_row))
    {
        return ((tmsize_t)-1);
    }
    return (TIFFAppendToStrip(tif, strip, (uint8_t *)data, cc) ? cc
                                                               : (tmsize_t)-1);
}

/*
 * Write and compress a tile of data.  The
 * tile is selected by the (x,y,z,s) coordinates.
 */
tmsize_t TIFFWriteTile(TIFF *tif, void *buf, uint32_t x, uint32_t y, uint32_t z,
                       uint16_t s)
{
    bool overflow = false;
    uint32_t tile;

    if (!TIFFCheckTile(tif, x, y, z, s))
    {
        return ((tmsize_t)(-1));
    }
    /* An overflow returns 0, which is also a valid tile. */
    tile = _TIFFComputeTileExt(tif, x, y, z, s, &overflow);
    if (overflow)
    {
        return ((tmsize_t)(-1));
    }
    /*
     * NB: A tile size of -1 is used instead of tif_tilesize knowing
     *     that TIFFWriteEncodedTile will clamp this to the tile size.
     *     This is done because the tile size may not be defined until
     *     after the output buffer is setup in TIFFWriteBufferSetup.
     */
    return (TIFFWriteEncodedTile(tif, tile, buf, (tmsize_t)(-1)));
}

/**
 * @brief Do the work of TIFFWriteEncodedTile(), which describes it.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in,out] tif Non-NULL live handle.
 * @param[in] tile Tile index.
 * @param[in,out] data Data to write, which can be modified.
 * @param[in] cc Size of the data in bytes; the tile size if out of range.
 * @return As TIFFWriteEncodedTile().
 */
static tmsize_t TIFFPutEncodedTile(TIFF *tif, uint32_t tile, void *data,
                                   tmsize_t cc)
{
    static const char module[] = "TIFFWriteEncodedTile";
    TIFFDirectory *td;
    uint16_t sample;
    uint32_t howmany32;

    if (!WRITECHECKTILES(tif, module))
    {
        return ((tmsize_t)(-1));
    }
    td = &tif->tif_dir;
    if (tile >= td->td_nstrips)
    {
        TIFFErrorExtR(tif, module, "Tile %lu out of range, max %lu",
                      (unsigned long)tile, (unsigned long)td->td_nstrips);
        return ((tmsize_t)(-1));
    }
    /*
     * Handle delayed allocation of data buffer.  This
     * permits it to be sized more intelligently (using
     * directory information).
     */
    if (!BUFFERCHECK(tif))
    {
        return ((tmsize_t)(-1));
    }

    tif->tif_flags |= TIFF_BUF4WRITE;

    tif->tif_dir.td_curtile = tile;

    /* this informs TIFFAppendToStrip() we have changed or reset tile */
    tif->tif_curoff = 0;

    if (!_TIFFReserveLargeEnoughWriteBuffer(tif, tile))
    {
        return ((tmsize_t)(-1));
    }

    tif->tif_rawcc = 0;
    tif->tif_rawcp = tif->tif_rawdata;

    /*
     * Compute tiles per row & per column to compute
     * current row and column
     */
    howmany32 = TIFFhowmany_32(td->td_imagelength, td->td_tilelength);
    if (howmany32 == 0)
    {
        TIFFErrorExtR(tif, module, "Zero tiles");
        return ((tmsize_t)(-1));
    }
    if (TIFFSafeModMul32(tif, module, tile, howmany32, td->td_tilelength,
                         &tif->tif_dir.td_row))
    {
        return ((tmsize_t)(-1));
    }
    howmany32 = TIFFhowmany_32(td->td_imagewidth, td->td_tilewidth);
    if (howmany32 == 0)
    {
        TIFFErrorExtR(tif, module, "Zero tiles");
        return ((tmsize_t)(-1));
    }
    if (TIFFSafeModMul32(tif, module, tile, howmany32, td->td_tilewidth,
                         &tif->tif_dir.td_col))
    {
        return ((tmsize_t)(-1));
    }

    if ((tif->tif_flags & TIFF_CODERSETUP) == 0)
    {
        if (!(*tif->tif_setupencode)(tif))
        {
            return ((tmsize_t)(-1));
        }
        tif->tif_flags |= TIFF_CODERSETUP;
    }
    tif->tif_flags &= ~TIFF_POSTENCODE;

    /*
     * Clamp write amount to the tile size.  This is mostly
     * done so that callers can pass in some large number
     * (e.g. -1) and have the tile size used instead.
     */
    if (cc < 1 || cc > tif->tif_dir.td_tilesize)
    {
        cc = tif->tif_dir.td_tilesize;
    }

    /* shortcut to avoid an extra memcpy() */
    if (td->td_compression == COMPRESSION_NONE)
    {
        /* swab if needed - note that source buffer will be altered */
        if (!_TIFFCheckPostDecodeLength(tif, tif->tif_postdecode, cc, module))
        {
            return ((tmsize_t)(-1));
        }
        tif->tif_postdecode(tif, (uint8_t *)data, cc);

        if (needRawBitRev(tif))
        {
            TIFFReverseBits((uint8_t *)data, cc);
        }

        if (cc > 0 && !TIFFAppendToStrip(tif, tile, (uint8_t *)data, cc))
        {
            return ((tmsize_t)-1);
        }
        return (cc);
    }

    sample = (uint16_t)(tile / td->td_stripsperimage);
    if (!(*tif->tif_preencode)(tif, sample))
    {
        return ((tmsize_t)(-1));
    }
    /* swab if needed - note that source buffer will be altered */
    if (!_TIFFCheckPostDecodeLength(tif, tif->tif_postdecode, cc, module))
    {
        return ((tmsize_t)(-1));
    }
    tif->tif_postdecode(tif, (uint8_t *)data, cc);
    if (needImageBitRev(tif))
    {
        TIFFReverseBits((uint8_t *)data, cc);
    }

    /* Encoders return 1 on success and 0 on failure; also treat a negative
     * value from an externally registered codec as failure. */
    if ((*tif->tif_encodetile)(tif, (uint8_t *)data, cc, sample) <= 0)
    {
        return ((tmsize_t)-1);
    }
    if (!(*tif->tif_postencode)(tif))
    {
        return ((tmsize_t)(-1));
    }
    if (needRawBitRev(tif))
    {
        TIFFReverseBits(tif->tif_rawdata, tif->tif_rawcc);
    }
    if (tif->tif_rawcc > 0 &&
        !TIFFAppendToStrip(tif, tile, tif->tif_rawdata, tif->tif_rawcc))
    {
        return ((tmsize_t)(-1));
    }
    tif->tif_rawcc = 0;
    tif->tif_rawcp = tif->tif_rawdata;
    return (cc);
}

/**
 * @brief Do the work of TIFFWriteRawTile(), which describes it.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in,out] tif Non-NULL live handle.
 * @param[in] tile Tile index.
 * @param[in,out] data Data to write, which can be modified.
 * @param[in] cc Size of the data in bytes.
 * @return As TIFFWriteRawTile().
 */
static tmsize_t TIFFPutRawTile(TIFF *tif, uint32_t tile, void *data,
                               tmsize_t cc)
{
    static const char module[] = "TIFFWriteRawTile";

    if (cc < 0)
    {
        TIFFErrorExtR(tif, module, "Invalid data size %" TIFF_SSIZE_FORMAT, cc);
        return ((tmsize_t)(-1));
    }
    if (!WRITECHECKTILES(tif, module))
    {
        return ((tmsize_t)(-1));
    }
    if (tile >= tif->tif_dir.td_nstrips)
    {
        TIFFErrorExtR(tif, module, "Tile %lu out of range, max %lu",
                      (unsigned long)tile,
                      (unsigned long)tif->tif_dir.td_nstrips);
        return ((tmsize_t)(-1));
    }
    return (TIFFAppendToStrip(tif, tile, (uint8_t *)data, cc) ? cc
                                                              : (tmsize_t)(-1));
}

/**
 * @brief Test the zero-image-length provisional strile case.
 * @ingroup libtiff_private_image_transfers
 *
 * Pure test with no side effects; it reads the presence bitmap and
 * ImageLength only.
 *
 * @param[in] tif Live handle expression, evaluated twice.
 * @param[in] f Valid presence-bit index, evaluated twice (by
 * TIFFFieldSet()).
 * @return Nonzero if the bit is set and ImageLength is zero.
 */
#define isUnspecified(tif, f)                                                  \
    (TIFFFieldSet(tif, f) && (tif)->tif_dir.td_imagelength == 0)

int TIFFSetupStrips(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;

    if (isTiled(tif))
    {
        td->td_stripsperimage = isUnspecified(tif, FIELD_TILEDIMENSIONS)
                                    ? td->td_samplesperpixel
                                    : TIFFNumberOfTiles(tif);
    }
    else
    {
        td->td_stripsperimage = isUnspecified(tif, FIELD_ROWSPERSTRIP)
                                    ? td->td_samplesperpixel
                                    : TIFFNumberOfStrips(tif);
    }
    td->td_nstrips = td->td_stripsperimage;
    /* TIFFWriteDirectoryTagData has a limitation to 0x80000000U bytes */
    if (td->td_nstrips >=
        0x80000000U / ((tif->tif_flags & TIFF_BIGTIFF) ? 0x8U : 0x4U))
    {
        TIFFErrorExtR(tif, "TIFFSetupStrips",
                      "Too large Strip/Tile Offsets/ByteCounts arrays");
        return 0;
    }
    if (td->td_planarconfig == PLANARCONFIG_SEPARATE)
    {
        td->td_stripsperimage /= td->td_samplesperpixel;
    }

    if (td->td_stripoffset_p != NULL)
    {
        _TIFFfreeExt(tif, td->td_stripoffset_p);
    }
    td->td_stripoffset_p = (uint64_t *)_TIFFCheckMalloc(
        tif, td->td_nstrips, sizeof(uint64_t), "for \"StripOffsets\" array");
    if (td->td_stripbytecount_p != NULL)
    {
        _TIFFfreeExt(tif, td->td_stripbytecount_p);
    }
    td->td_stripbytecount_p = (uint64_t *)_TIFFCheckMalloc(
        tif, td->td_nstrips, sizeof(uint64_t), "for \"StripByteCounts\" array");
    if (td->td_stripoffset_p == NULL || td->td_stripbytecount_p == NULL)
    {
        /* The capacity of the array that was allocated, if any. */
        td->td_stripoffsetbyteallocsize =
            td->td_stripoffset_p == NULL && td->td_stripbytecount_p == NULL
                ? 0
                : td->td_nstrips;
        return (0);
    }
    td->td_stripoffsetbyteallocsize = td->td_nstrips;
    /*
     * Place data at the end-of-file
     * (by setting offsets to zero).
     */
    _TIFFmemset(td->td_stripoffset_p, 0,
                (tmsize_t)td->td_nstrips * (tmsize_t)sizeof(uint64_t));
    _TIFFmemset(td->td_stripbytecount_p, 0,
                (tmsize_t)td->td_nstrips * (tmsize_t)sizeof(uint64_t));
    TIFFSetFieldBit(tif, FIELD_STRIPOFFSETS);
    TIFFSetFieldBit(tif, FIELD_STRIPBYTECOUNTS);
    return (1);
}
#undef isUnspecified

/**
 * @brief Compute the 32-bit FNV-1a checksum of a byte array.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in] data Bytes to read.
 * @param[in] count Number of bytes.
 * @return The checksum.
 */
static uint32_t TIFFChecksum(const uint8_t *data, uint32_t count)
{
    /* A 64-bit product of two values below 2^32 cannot wrap. */
    uint64_t sum = 2166136261U;
    for (uint32_t i = 0; i < count; i++)
    {
        sum = ((sum ^ data[i]) * 16777619U) & 0xFFFFFFFFU;
    }
    return (uint32_t)sum;
}

/**
 * @brief Record how the current directory's strips or tiles are stored.
 * @ingroup libtiff_private_image_transfers
 *
 * The PixarLog and SGILog codecs store one format whatever the application
 * supplies, and set BitsPerSample, SampleFormat and, for SGILog,
 * SamplesPerPixel to describe it when they are closed.  Those tags then say
 * nothing about the stored data, and are recorded as zero.
 *
 * @param[in,out] tif Non-NULL live handle; its tags are read.
 * @param[out] layout Receives every member.
 */
static void TIFFGetStrileLayout(TIFF *tif, TIFFStrileLayout *layout)
{
    const TIFFDirectory *td = &tif->tif_dir;
    layout->imagewidth = td->td_imagewidth;
    layout->imagedepth = td->td_imagedepth;
    layout->imagelength = td->td_imagelength;
    layout->rowsperstrip = td->td_rowsperstrip;
    layout->tilewidth = td->td_tilewidth;
    layout->tilelength = td->td_tilelength;
    layout->tiledepth = td->td_tiledepth;
    layout->bitspersample = td->td_bitspersample;
    layout->sampleformat = td->td_sampleformat;
    layout->samplesperpixel = td->td_samplesperpixel;
    layout->planarconfig = td->td_planarconfig;
    layout->compression = td->td_compression;
    layout->photometric = td->td_photometric;
    layout->fillorder = td->td_fillorder;
    layout->ycbcrsubsampling[0] = td->td_ycbcrsubsampling[0];
    layout->ycbcrsubsampling[1] = td->td_ycbcrsubsampling[1];

    /* Codec settings that a decoder needs, and that the strips or tiles do not
     * carry themselves.  TIFFGetField() leaves the default in place if the
     * codec does not have the tag, or it is not set. */
    layout->predictor = PREDICTOR_NONE;
    (void)TIFFGetField(tif, TIFFTAG_PREDICTOR, &layout->predictor);
    layout->codecoptions = 0;
    layout->faxmode = 0;
    int option = 0;
    switch (td->td_compression)
    {
        case COMPRESSION_CCITTFAX3:
            (void)TIFFGetField(tif, TIFFTAG_GROUP3OPTIONS,
                               &layout->codecoptions);
            (void)TIFFGetField(tif, TIFFTAG_FAXMODE, &layout->faxmode);
            break;
        case COMPRESSION_CCITTFAX4:
            (void)TIFFGetField(tif, TIFFTAG_GROUP4OPTIONS,
                               &layout->codecoptions);
            (void)TIFFGetField(tif, TIFFTAG_FAXMODE, &layout->faxmode);
            break;
        case COMPRESSION_CCITTRLE:
        case COMPRESSION_CCITTRLEW:
            (void)TIFFGetField(tif, TIFFTAG_FAXMODE, &layout->faxmode);
            break;
        case COMPRESSION_LERC:
            (void)TIFFGetField(tif, TIFFTAG_LERC_ADD_COMPRESSION, &option);
            layout->codecoptions = (uint32_t)option;
            break;
        case COMPRESSION_JPEG:
            (void)TIFFGetField(tif, TIFFTAG_JPEGTABLESMODE, &option);
            layout->codecoptions = (uint32_t)option;
            break;
        default:
            break;
    }

    layout->jpegtables = 0;
    layout->lercalpha = 0;
    if (td->td_compression == COMPRESSION_JPEG)
    {
        uint32_t count = 0;
        const void *tables = NULL;
        if (TIFFGetField(tif, TIFFTAG_JPEGTABLES, &count, &tables) &&
            tables != NULL)
        {
            layout->jpegtables = TIFFChecksum((const uint8_t *)tables, count);
        }
    }
    else if (td->td_compression == COMPRESSION_LERC &&
             td->td_extrasamples > 0 && td->td_sampleinfo != NULL)
    {
        layout->lercalpha = td->td_sampleinfo[td->td_extrasamples - 1] ==
                            EXTRASAMPLE_UNASSALPHA;
    }

    layout->stripsperplane = 0;
    if (td->td_planarconfig == PLANARCONFIG_SEPARATE &&
        td->td_samplesperpixel > 1)
    {
        const uint32_t rows =
            isTiled(tif) ? td->td_tilelength : td->td_rowsperstrip;
        layout->stripsperplane =
            rows == 0 ? 0
                      : TIFFhowmany_32_maxuint_compat(td->td_imagelength, rows);
    }

    const int sgilog = td->td_compression == COMPRESSION_SGILOG ||
                       td->td_compression == COMPRESSION_SGILOG24;
    if (sgilog || td->td_compression == COMPRESSION_PIXARLOG)
    {
        layout->bitspersample = 0;
        layout->sampleformat = 0;
    }
    if (sgilog)
    {
        layout->samplesperpixel = 0;
        layout->stripsperplane = 0;
    }
}

/**
 * @brief Compare two strip or tile layouts.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in] a First layout.
 * @param[in] b Second layout.
 * @return Nonzero if every member except imagelength is equal.
 */
static int TIFFSameStrileLayout(const TIFFStrileLayout *a,
                                const TIFFStrileLayout *b)
{
    return a->imagewidth == b->imagewidth && a->imagedepth == b->imagedepth &&
           a->rowsperstrip == b->rowsperstrip && a->tilewidth == b->tilewidth &&
           a->tilelength == b->tilelength && a->tiledepth == b->tiledepth &&
           a->bitspersample == b->bitspersample &&
           a->sampleformat == b->sampleformat &&
           a->samplesperpixel == b->samplesperpixel &&
           a->planarconfig == b->planarconfig &&
           a->compression == b->compression &&
           a->photometric == b->photometric && a->fillorder == b->fillorder &&
           a->ycbcrsubsampling[0] == b->ycbcrsubsampling[0] &&
           a->ycbcrsubsampling[1] == b->ycbcrsubsampling[1] &&
           a->predictor == b->predictor && a->codecoptions == b->codecoptions &&
           a->faxmode == b->faxmode && a->stripsperplane == b->stripsperplane &&
           a->jpegtables == b->jpegtables && a->lercalpha == b->lercalpha;
}

/**
 * @brief Reduce a layout to what decides how a reader decodes the strips.
 * @ingroup libtiff_private_image_transfers
 *
 * Replaces values that differ without affecting decoding by a common one, so
 * that TIFFSameStrileLayout() ignores them.  A codec that is not listed, which
 * includes those registered by the application, is assumed to depend on
 * PhotometricInterpretation and SampleFormat.
 *
 * @param[in,out] layout Layout to reduce.
 */
static void TIFFReduceLayoutToDecoding(TIFFStrileLayout *layout)
{
    int anyphotometric = 0;
    int anysampleformat = 0;
    switch (layout->compression)
    {
        case COMPRESSION_CCITTFAX3:
            layout->codecoptions &= ~(uint32_t)GROUP3OPT_FILLBITS;
            anyphotometric = 1;
            anysampleformat = 1;
            break;
        case COMPRESSION_NONE:
        case COMPRESSION_CCITTRLE:
        case COMPRESSION_CCITTRLEW:
        case COMPRESSION_CCITTFAX4:
        case COMPRESSION_LZW:
        case COMPRESSION_PACKBITS:
        case COMPRESSION_DEFLATE:
        case COMPRESSION_ADOBE_DEFLATE:
        case COMPRESSION_LZMA:
        case COMPRESSION_ZSTD:
        case COMPRESSION_PIXARLOG:
        case COMPRESSION_JBIG:
            anyphotometric = 1;
            anysampleformat = 1;
            break;
        case COMPRESSION_LERC:
        case COMPRESSION_WEBP:
            anyphotometric = 1;
            break;
        case COMPRESSION_JPEG:
            if (layout->photometric == PHOTOMETRIC_MINISWHITE)
            {
                layout->photometric = PHOTOMETRIC_MINISBLACK;
            }
            /* JPEGTablesMode is not stored; JPEGTables is. */
            layout->codecoptions = 0;
            anysampleformat = 1;
            break;
        default:
            break;
    }
    /* Subsampling, which decides the size of a strip, needs YCbCr. */
    if (layout->photometric != PHOTOMETRIC_YCBCR)
    {
        layout->ycbcrsubsampling[0] = 1;
        layout->ycbcrsubsampling[1] = 1;
    }
    if (anyphotometric)
    {
        layout->photometric = 0;
    }
    /* Complex samples are swapped in halves in a file of the other byte
     * order, and the floating-point predictor needs its own format. */
    if (anysampleformat && layout->predictor != PREDICTOR_FLOATINGPOINT &&
        layout->sampleformat != SAMPLEFORMAT_COMPLEXINT &&
        layout->sampleformat != SAMPLEFORMAT_COMPLEXIEEEFP)
    {
        layout->sampleformat = 0;
    }
    if (layout->samplesperpixel == 1)
    {
        layout->planarconfig = PLANARCONFIG_CONTIG;
    }
    /* FaxMode is not stored. */
    layout->faxmode = 0;
}

/*
 * TIFFWriteDirectory() is about to let the tags be changed again.  Record how
 * the strips or tiles written so far are stored, in case it fails.
 */
void _TIFFRecordStrileLayout(TIFF *tif)
{
    TIFFGetStrileLayout(tif, &tif->tif_dir.td_writelayout);
    tif->tif_dir.td_dirwritefailed = 1;
}

/**
 * @brief Report whether a codec can decode fewer rows than a strip holds.
 * @ingroup libtiff_private_image_transfers
 *
 * JPEG strips record their height, but JPEGPreDecode() accepts a last strip
 * that is too tall within limits, which are repeated here: at most
 * RowsPerStrip rows, or ImageLength rows if RowsPerStrip has its default
 * value, and not in a separate plane with vertical subsampling.
 *
 * @param[in] td Non-NULL directory that describes the strips.
 * @return Zero if the strips record their height, which must match, or if the
 * codec is not known; nonzero otherwise.
 */
static int TIFFCanDecodeFewerRows(const TIFFDirectory *td)
{
    switch (td->td_compression)
    {
        case COMPRESSION_NONE:
        case COMPRESSION_CCITTRLE:
        case COMPRESSION_CCITTRLEW:
        case COMPRESSION_CCITTFAX3:
        case COMPRESSION_CCITTFAX4:
        case COMPRESSION_LZW:
        case COMPRESSION_PACKBITS:
        case COMPRESSION_DEFLATE:
        case COMPRESSION_ADOBE_DEFLATE:
        case COMPRESSION_LZMA:
        case COMPRESSION_ZSTD:
        case COMPRESSION_PIXARLOG:
        case COMPRESSION_SGILOG:
        case COMPRESSION_SGILOG24:
            return (1);
        case COMPRESSION_JPEG:
            return (td->td_rowsperstrip != UINT32_MAX &&
                    (td->td_planarconfig != PLANARCONFIG_SEPARATE ||
                     td->td_photometric != PHOTOMETRIC_YCBCR ||
                     td->td_ycbcrsubsampling[1] == 1));
        default:
            return (0);
    }
}

/**
 * @brief Compute the rows of a strip that are in the image.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in] strip Strip index within its plane.
 * @param[in] rowsperstrip RowsPerStrip.
 * @param[in] length ImageLength.
 * @return The number of rows; zero if the strip is past the end.
 */
static uint32_t TIFFRowsInStrip(uint32_t strip, uint32_t rowsperstrip,
                                uint32_t length)
{
    const uint64_t first = (uint64_t)strip * rowsperstrip;
    if (first >= length)
    {
        return (0);
    }
    const uint32_t left = length - (uint32_t)first;
    return (left < rowsperstrip ? left : rowsperstrip);
}

/**
 * @brief Check that a changed ImageLength still suits the strips written.
 * @ingroup libtiff_private_image_transfers
 *
 * A strip keeps the rows that it was written with.  If the image becomes
 * longer, a last strip that was short must have more; if it becomes shorter,
 * the last strip has too many, which matters only to some codecs.  A strip
 * that was or is past the end of the image is not checked, and nor are tiles,
 * which are always whole.  Diagnoses refusal; no other side effects.
 *
 * @param[in,out] tif Non-NULL live handle whose tags otherwise match written.
 * @param[in] written Layout recorded when the directory write failed.
 * @param[in] module Borrowed diagnostic context string.
 * @return One if every strip with data can be decoded, zero after an error.
 */
static int TIFFCheckStripRows(TIFF *tif, const TIFFStrileLayout *written,
                              const char *module)
{
    const TIFFDirectory *td = &tif->tif_dir;
    const uint32_t length = td->td_imagelength;
    if (isTiled(tif) || length == written->imagelength)
    {
        return (1);
    }
    const int fewer = TIFFCanDecodeFewerRows(td);
    for (uint32_t strip = 0; strip < td->td_nstrips; strip++)
    {
        if (td->td_stripbytecount_p[strip] == 0)
        {
            continue;
        }
        const uint32_t inplane = written->stripsperplane != 0
                                     ? strip % written->stripsperplane
                                     : strip;
        const uint32_t had =
            TIFFRowsInStrip(inplane, td->td_rowsperstrip, written->imagelength);
        const uint32_t needs =
            TIFFRowsInStrip(inplane, td->td_rowsperstrip, length);
        if (had == 0 || needs == 0 || needs == had || (needs < had && fewer))
        {
            continue;
        }
        if (td->td_compression == COMPRESSION_NONE)
        {
            /* The strip can hold more rows than ImageLength gave it. */
            const uint64_t size = TIFFVStripSize64(tif, needs);
            if (size != 0 && td->td_stripbytecount_p[strip] >= size)
            {
                continue;
            }
        }
        TIFFErrorExtR(tif, module,
                      "%s: Cannot write the directory: ImageLength changed "
                      "from %" PRIu32 " to %" PRIu32
                      " since the last attempt failed, but strip %" PRIu32
                      " was written with %" PRIu32 " rows, not %" PRIu32
                      "; restore ImageLength, or write the image data again",
                      tif->tif_name, written->imagelength, length, strip, had,
                      needs);
        return (0);
    }
    return (1);
}

/*
 * A directory write is being retried after a failure.  The strips or tiles
 * are those written before it, so the tags must still describe them.
 */
int _TIFFCheckDirectoryRetry(TIFF *tif, const char *module)
{
    const TIFFDirectory *td = &tif->tif_dir;
    if (!td->td_dirwritefailed || td->td_stripbytecount_p == NULL)
    {
        return (1);
    }
    uint32_t strip = 0;
    while (strip < td->td_nstrips && td->td_stripbytecount_p[strip] == 0)
    {
        strip++;
    }
    if (strip >= td->td_nstrips)
    {
        return (1); /* no data that the tags could misdescribe */
    }
    TIFFStrileLayout written = td->td_writelayout;
    TIFFStrileLayout layout;
    TIFFGetStrileLayout(tif, &layout);
    TIFFReduceLayoutToDecoding(&written);
    TIFFReduceLayoutToDecoding(&layout);
    if (TIFFSameStrileLayout(&layout, &written))
    {
        return (TIFFCheckStripRows(tif, &written, module));
    }
    TIFFErrorExtR(tif, module,
                  "%s: Cannot write the directory: tags changed since the last "
                  "attempt failed no longer match the strips or tiles; restore "
                  "the tags, or write the image data again",
                  tif->tif_name);
    return (0);
}

/**
 * @brief Strile arrays set aside while a new image is started.
 * @ingroup libtiff_private_image_transfers
 */
typedef struct
{
    /** @brief Nonzero if arrays were set aside; else every member is zero. */
    int active;
    /** @brief Owned offset array, or NULL. */
    uint64_t *stripoffset;
    /** @brief Owned byte-count array, or NULL. */
    uint64_t *stripbytecount;
    /** @brief Element capacity of the arrays. */
    uint32_t alloc;
    /** @brief Strips or tiles in total. */
    uint32_t nstrips;
    /** @brief Strips or tiles per plane. */
    uint32_t stripsperimage;
    /** @brief ImageLength, which writing a scanline can increase. */
    uint32_t imagelength;
} TIFFSavedStriles;

/**
 * @brief Forget the current strip or tile.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in,out] tif Non-NULL live handle with no buffered data to write.
 */
static void TIFFForgetCurrentStrile(TIFF *tif)
{
    tif->tif_dir.td_curstrip = NOSTRIP;
    tif->tif_dir.td_scanlinestrip = NOSTRIP;
    tif->tif_dir.td_curtile = NOTILE;
    tif->tif_dir.td_row = (uint32_t)-1;
    tif->tif_dir.td_col = (uint32_t)-1;
    tif->tif_curoff = 0;
    tif->tif_flags &= ~TIFF_SCANLINESTRIP;
}

/**
 * @brief Set the old strips or tiles aside if a write starts another image.
 * @ingroup libtiff_private_image_transfers
 *
 * TIFFWriteDirectory() allows the tags to be changed again when it fails, but
 * the strips or tiles written before that are still recorded.  If the layout
 * has changed they belong to another image, which the application is now
 * replacing: they must not be described with the new tags (#1227).  They are
 * dropped only when the write succeeds, by TIFFSettleStriles(), which must
 * follow.  With the same layout nothing is done, and they are kept.  Nor is
 * anything done once TIFF_BEENWRITING is set: a refused write can leave it
 * set, and the arrays are then already those of the current layout.
 *
 * @param[in,out] tif Non-NULL live handle; TIFFWriteCheck() sets up new
 * arrays if the old ones are set aside.
 * @param[out] saved Receives the old arrays, and whether there are any.
 */
static void TIFFSetAsideStriles(TIFF *tif, TIFFSavedStriles *saved)
{
    TIFFDirectory *td = &tif->tif_dir;
    _TIFFmemset(saved, 0, (tmsize_t)sizeof(*saved));
    if (!td->td_dirwritefailed || (tif->tif_flags & TIFF_BEENWRITING))
    {
        return;
    }
    _TIFFFillStriles(tif);
    TIFFStrileLayout layout;
    TIFFGetStrileLayout(tif, &layout);
    if (TIFFSameStrileLayout(&layout, &td->td_writelayout))
    {
        return;
    }
    saved->active = 1;
    saved->stripoffset = td->td_stripoffset_p;
    saved->stripbytecount = td->td_stripbytecount_p;
    saved->alloc = td->td_stripoffsetbyteallocsize;
    saved->nstrips = td->td_nstrips;
    saved->stripsperimage = td->td_stripsperimage;
    saved->imagelength = td->td_imagelength;
    td->td_stripoffset_p = NULL;
    td->td_stripbytecount_p = NULL;
    td->td_stripoffsetbyteallocsize = 0;
    td->td_dirwritefailed = 0;
    TIFFForgetCurrentStrile(tif);
}

/**
 * @brief Drop the strips or tiles that were set aside, or put them back.
 * @ingroup libtiff_private_image_transfers
 *
 * After a failed write that set strips or tiles aside, the handle is as the
 * failed directory write left it: the tags can be changed or restored, and the
 * directory write retried.  A write that succeeds ends the recovery, so that
 * _TIFFCheckDirectoryRetry() no longer checks the tags.
 *
 * @param[in,out] tif Handle passed to TIFFSetAsideStriles().
 * @param[in,out] saved Its result; the arrays are released or returned to
 * the handle.
 * @param[in] written Nonzero if the write that followed succeeded.
 */
static void TIFFSettleStriles(TIFF *tif, TIFFSavedStriles *saved, int written)
{
    TIFFDirectory *td = &tif->tif_dir;
    if (written)
    {
        td->td_dirwritefailed = 0;
    }
    if (!saved->active)
    {
        return;
    }
    if (written)
    {
        _TIFFfreeExt(tif, saved->stripoffset);
        _TIFFfreeExt(tif, saved->stripbytecount);
        return;
    }
    _TIFFfreeExt(tif, td->td_stripoffset_p);
    _TIFFfreeExt(tif, td->td_stripbytecount_p);
    td->td_stripoffset_p = saved->stripoffset;
    td->td_stripbytecount_p = saved->stripbytecount;
    td->td_stripoffsetbyteallocsize = saved->alloc;
    td->td_nstrips = saved->nstrips;
    td->td_stripsperimage = saved->stripsperimage;
    td->td_imagelength = saved->imagelength;
    td->td_dirwritefailed = 1;
    TIFFForgetCurrentStrile(tif);
    /* Discard what the write encoded, and let the next one set up the encoder
     * and a buffer of its own for the tags as they are then. */
    tif->tif_rawcc = 0;
    tif->tif_rawcp = tif->tif_rawdata;
    tif->tif_flags &= ~(TIFF_BEENWRITING | TIFF_CODERSETUP | TIFF_POSTENCODE);
    if (tif->tif_flags & TIFF_MYBUFFER)
    {
        tif->tif_flags &= ~TIFF_BUFFERSETUP;
    }
}

/**
 * @brief Do the work of TIFFWriteCheck(), which describes it.
 * @ingroup libtiff_private_image_transfers
 *
 * @param[in,out] tif Non-NULL live handle.
 * @param[in] tiles Nonzero to require a tiled image, zero a striped one.
 * @param[in] module Borrowed diagnostic context string.
 * @return One if the image can be written, zero after an error.
 */
static int TIFFPrepareWrite(TIFF *tif, int tiles, const char *module)
{
    if (tif->tif_mode == O_RDONLY)
    {
        TIFFErrorExtR(tif, module, "File not open for writing");
        return (0);
    }
    if (tiles ^ isTiled(tif))
    {
        TIFFErrorExtR(tif, module,
                      tiles ? "Can not write tiles to a striped image"
                            : "Can not write scanlines to a tiled image");
        return (0);
    }

    _TIFFFillStriles(tif);

    /*
     * On the first write verify all the required information
     * has been setup and initialize any data structures that
     * had to wait until directory information was set.
     * Note that a lot of our work is assumed to remain valid
     * because we disallow any of the important parameters
     * from changing after we start writing (i.e. once
     * TIFF_BEENWRITING is set, TIFFSetField will only allow
     * the image's length to be changed).
     */
    if (!TIFFFieldSet(tif, FIELD_IMAGEDIMENSIONS))
    {
        TIFFErrorExtR(tif, module,
                      "Must set \"ImageWidth\" before writing data");
        return (0);
    }
    if (tif->tif_dir.td_stripoffset_p == NULL && !TIFFSetupStrips(tif))
    {
        tif->tif_dir.td_nstrips = 0;
        TIFFErrorExtR(tif, module, "No space for %s arrays",
                      isTiled(tif) ? "tile" : "strip");
        return (0);
    }
    if (isTiled(tif))
    {
        tif->tif_dir.td_tilesize = TIFFTileSize(tif);
        if (tif->tif_dir.td_tilesize == 0)
        {
            return (0);
        }
    }
    else
    {
        tif->tif_dir.td_tilesize = (tmsize_t)(-1);
    }
    tif->tif_dir.td_scanlinesize = TIFFScanlineSize(tif);
    if (tif->tif_dir.td_scanlinesize == 0)
    {
        return (0);
    }
    tif->tif_flags |= TIFF_BEENWRITING;

    if (tif->tif_dir.td_stripoffset_entry.tdir_tag != 0 &&
        tif->tif_dir.td_stripoffset_entry.tdir_count == 0 &&
        tif->tif_dir.td_stripoffset_entry.tdir_type == 0 &&
        tif->tif_dir.td_stripoffset_entry.tdir_offset.toff_long8 == 0 &&
        tif->tif_dir.td_stripbytecount_entry.tdir_tag != 0 &&
        tif->tif_dir.td_stripbytecount_entry.tdir_count == 0 &&
        tif->tif_dir.td_stripbytecount_entry.tdir_type == 0 &&
        tif->tif_dir.td_stripbytecount_entry.tdir_offset.toff_long8 == 0 &&
        !(tif->tif_flags & TIFF_DIRTYDIRECT) &&
        !TIFFForceStrileArrayWriting(tif))
    {
        /* Write macros skip TIFFWriteCheck() while this flag is set */
        tif->tif_flags &= ~TIFF_BEENWRITING;
        return (0);
    }

    return (1);
}

/*
 * Verify file is writable and that the directory
 * information is setup properly.  In doing the latter
 * we also "freeze" the state of the directory so
 * that important information is not changed.
 */
int TIFFWriteCheck(TIFF *tif, int tiles, const char *module)
{
    TIFFSavedStriles saved;
    TIFFSetAsideStriles(tif, &saved);
    const int ok = TIFFPrepareWrite(tif, tiles, module);
    /* No data is written, so with the same layout the recovery goes on. */
    if (saved.active)
    {
        TIFFSettleStriles(tif, &saved, ok);
    }
    return (ok);
}

/*
 * The functions that write image data.  Strips or tiles left from another
 * image are dropped only if the write succeeds: see TIFFSetAsideStriles().
 */
int TIFFWriteScanline(TIFF *tif, void *buf, uint32_t row, uint16_t sample)
{
    TIFFSavedStriles saved;
    TIFFSetAsideStriles(tif, &saved);
    const int status = TIFFPutScanline(tif, buf, row, sample);
    TIFFSettleStriles(tif, &saved, status > 0);
    return (status);
}

/*
 * Encode the supplied data and write it to the
 * specified strip.
 *
 * NB: Image length must be setup before writing.
 */
tmsize_t TIFFWriteEncodedStrip(TIFF *tif, uint32_t strip, void *data,
                               tmsize_t cc)
{
    TIFFSavedStriles saved;
    TIFFSetAsideStriles(tif, &saved);
    const tmsize_t size = TIFFPutEncodedStrip(tif, strip, data, cc);
    TIFFSettleStriles(tif, &saved, size > 0);
    return (size);
}

/*
 * Write the supplied data to the specified strip.
 *
 * NB: Image length must be setup before writing.
 */
tmsize_t TIFFWriteRawStrip(TIFF *tif, uint32_t strip, void *data, tmsize_t cc)
{
    TIFFSavedStriles saved;
    TIFFSetAsideStriles(tif, &saved);
    const tmsize_t size = TIFFPutRawStrip(tif, strip, data, cc);
    TIFFSettleStriles(tif, &saved, size > 0);
    return (size);
}

/*
 * Encode the supplied data and write it to the
 * specified tile.  There must be space for the
 * data.  The function clamps individual writes
 * to a tile to the tile size, but does not (and
 * can not) check that multiple writes to the same
 * tile do not write more than tile size data.
 *
 * NB: Image length must be setup before writing; this
 *     interface does not support automatically growing
 *     the image on each write (as TIFFWriteScanline does).
 */
tmsize_t TIFFWriteEncodedTile(TIFF *tif, uint32_t tile, void *data, tmsize_t cc)
{
    TIFFSavedStriles saved;
    TIFFSetAsideStriles(tif, &saved);
    const tmsize_t size = TIFFPutEncodedTile(tif, tile, data, cc);
    TIFFSettleStriles(tif, &saved, size > 0);
    return (size);
}

/*
 * Write the supplied data to the specified strip.
 * There must be space for the data; we don't check
 * if strips overlap!
 *
 * NB: Image length must be setup before writing; this
 *     interface does not support automatically growing
 *     the image on each write (as TIFFWriteScanline does).
 */
tmsize_t TIFFWriteRawTile(TIFF *tif, uint32_t tile, void *data, tmsize_t cc)
{
    TIFFSavedStriles saved;
    TIFFSetAsideStriles(tif, &saved);
    const tmsize_t size = TIFFPutRawTile(tif, tile, data, cc);
    TIFFSettleStriles(tif, &saved, size > 0);
    return (size);
}

/*
 * Setup the raw data buffer used for encoding.
 */
int TIFFWriteBufferSetup(TIFF *tif, void *bp, tmsize_t size)
{
    static const char module[] = "TIFFWriteBufferSetup";

    /* Size -1 selects the library default; any other size must be positive. */
    if (size != (tmsize_t)(-1) && size <= 0)
    {
        TIFFErrorExtR(tif, module,
                      "Invalid raw data buffer size %" TIFF_SSIZE_FORMAT, size);
        return (0);
    }

    /*
     * While a strip is open, the encoder can hold pointers into the raw
     * buffer, and some of its bytes may not have reached the file.  Replacing
     * the buffer then leaves those pointers dangling or loses data.  Refuse
     * instead and keep the current buffer, so the image is unchanged.
     */
    if (tif->tif_rawdata && (tif->tif_flags & TIFF_BUF4WRITE) &&
        ((tif->tif_flags & TIFF_POSTENCODE) || tif->tif_rawcc > 0))
    {
        TIFFErrorExtR(tif, module,
                      "Cannot replace the raw data buffer while a strip is "
                      "open");
        return (0);
    }

    if (tif->tif_rawdata)
    {
        if (tif->tif_flags & TIFF_MYBUFFER)
        {
            _TIFFfreeExt(tif, tif->tif_rawdata);
            tif->tif_flags &= ~TIFF_MYBUFFER;
        }
        tif->tif_rawdata = NULL;
        tif->tif_rawdatasize = 0;
    }
    if (size == (tmsize_t)(-1))
    {
        size = (isTiled(tif) ? tif->tif_dir.td_tilesize : TIFFStripSize(tif));

        /* Adds 10% margin for cases where compression would expand a bit */
        if (size < TIFF_TMSIZE_T_MAX - size / 10)
        {
            size += size / 10;
        }
        /*
         * Make raw data buffer at least 8K
         */
        if (size < 8 * 1024)
        {
            size = 8 * 1024;
        }
        bp = NULL; /* NB: force malloc */
    }
    if (bp == NULL)
    {
        bp = _TIFFmallocExt(tif, size);
        if (bp == NULL)
        {
            TIFFErrorExtR(tif, module, "No space for output buffer");
            return (0);
        }
        tif->tif_flags |= TIFF_MYBUFFER;
    }
    else
    {
        tif->tif_flags &= ~TIFF_MYBUFFER;
    }
    tif->tif_rawdata = (uint8_t *)bp;
    tif->tif_rawdatasize = size;
    tif->tif_rawcc = 0;
    tif->tif_rawcp = tif->tif_rawdata;
    tif->tif_flags |= TIFF_BUFFERSETUP;
    return (1);
}
/**
 * @brief Grow contiguous strip offset/count arrays by a requested delta.
 * @ingroup libtiff_private_image_transfers
 *
 * Requires contiguous layout and representable nonnegative allocation
 * products. Reallocates arrays separately, updates each pointer
 * immediately, zeroes new slots and marks directory dirty on success. If
 * either realloc fails, sets td_nstrips zero but retains the latest
 * allocated pointers; old views can already be invalidated. Does not grow
 * image height itself. No client I/O; diagnoses allocation failure. See
 * @ref image_transfers.
 *
 * @param[in,out] tif Non-NULL live handle with matching current geometry
 * and codec methods; serialise access externally.
 * @param[in] delta Number of slots to add; allocation products and new
 * uint32_t count must be representable.
 * @param[in] module Borrowed diagnostic context string.
 * @return One on both reallocations, zero on failure with changed
 * pointer/count state.
 */

/*
 * Grow the strip data structures by delta strips.
 */
static int TIFFGrowStrips(TIFF *tif, uint32_t delta, const char *module)
{
    TIFFDirectory *td = &tif->tif_dir;
    uint64_t *new_stripoffset;
    uint64_t *new_stripbytecount;

    assert(td->td_planarconfig == PLANARCONFIG_CONTIG);
    /*
     * Keep the grown arrays within the same 0x80000000U bytes limitation of
     * TIFFWriteDirectoryTagData() that TIFFSetupStrips() enforces for the
     * serialised tag, and compute the in-memory size of the arrays with an
     * overflow check so that it cannot wrap on 32-bit platforms.
     */
    const uint64_t new_nstrips = (uint64_t)td->td_nstrips + delta;
    if (new_nstrips >=
        0x80000000U / ((tif->tif_flags & TIFF_BIGTIFF) ? 0x8U : 0x4U))
    {
        TIFFErrorExtR(tif, module,
                      "Too large Strip/Tile Offsets/ByteCounts arrays");
        return (0);
    }
    const tmsize_t arrays_size = _TIFFMultiplySSize(
        tif, (tmsize_t)new_nstrips, (tmsize_t)sizeof(uint64_t), module);
    if (arrays_size == 0)
    {
        return (0);
    }
    new_stripoffset =
        (uint64_t *)_TIFFreallocExt(tif, td->td_stripoffset_p, arrays_size);
    /*
     * Update td_stripoffset_p immediately so the old pointer is not left
     * dangling if the second realloc fails.
     */
    if (new_stripoffset)
    {
        td->td_stripoffset_p = new_stripoffset;
    }
    new_stripbytecount =
        (uint64_t *)_TIFFreallocExt(tif, td->td_stripbytecount_p, arrays_size);
    if (new_stripbytecount)
    {
        td->td_stripbytecount_p = new_stripbytecount;
    }
    if (new_stripoffset == NULL || new_stripbytecount == NULL)
    {
        /*
         * A failed reallocation leaves the old array in place, so both
         * still hold td_nstrips entries: keep that count, so that a strip
         * already written, or still pending, can be finished.
         * td_stripoffsetbyteallocsize still bounds the array not grown.
         */
        TIFFErrorExtR(tif, module, "No space to expand strip arrays");
        return (0);
    }
    _TIFFmemset(td->td_stripoffset_p + td->td_nstrips, 0,
                (tmsize_t)delta * (tmsize_t)sizeof(uint64_t));
    _TIFFmemset(td->td_stripbytecount_p + td->td_nstrips, 0,
                (tmsize_t)delta * (tmsize_t)sizeof(uint64_t));
    td->td_nstrips += delta;
    td->td_stripoffsetbyteallocsize = td->td_nstrips;
    tif->tif_flags |= TIFF_DIRTYDIRECT;

    return (1);
}
/**
 * @brief Limit the room for rewriting the directory in place to data
 * appended after it.
 * @ingroup libtiff_private_image_transfers
 *
 * A directory that ended at the end of the file when it was read may be
 * rewritten in place at any size (td_dirdatasize_read is UINT64_MAX).
 * Once data is appended after it, it may only grow up to that data:
 * otherwise TIFFWriteDirectory() would write over the start of it. No I/O,
 * allocation or diagnostics.
 *
 * @param[in,out] tif Non-NULL live handle; serialise access externally.
 * @param[in] offset File offset at which data is about to be appended.
 */
static void TIFFLimitDirectoryRoomBefore(TIFF *tif, uint64_t offset)
{
    TIFFDirectory *td = &tif->tif_dir;
    if (td->td_dirdatasize_read == UINT64_MAX && offset > tif->tif_diroff)
    {
        td->td_dirdatasize_read = offset - tif->tif_diroff;
    }
}

/**
 * @brief Append stored bytes or relocate a growing overwritten strile.
 * @ingroup libtiff_private_image_transfers
 *
 * Validates current arrays/index, chooses existing reusable extent or EOF,
 * resets counts when starting a write, and moves previously appended bytes
 * to EOF if they outgrow a reused extent or no longer end at the write
 * offset (as after TIFFCheckpointDirectory()). Temporary copying storage is
 * freed on ordinary exits. Checks EOF seeks and file-size wrap and reports
 * I/O/allocation failures; a failed EOF seek leaves the strile offset and
 * byte count unchanged. A strile to relocate whose byte count runs past the
 * end of the file (possible with a corrupt "r+" file) is rejected, also
 * unchanged. May modify earlier bytes and array offsets/counts
 * before failure; no overlap proof, rollback, IFD persistence, or durability
 * guarantee. Seeks, reads and writes through the client procedures and
 * dispatches diagnostics; does not touch the raw buffer. No handle or
 * caller-buffer ownership transfers. See @ref image_transfers.
 *
 * @param[in,out] tif Non-NULL live handle with matching current geometry
 * and codec methods; serialise access externally.
 * @param[in] strip Zero-based strip or tile index; NOSTRIP and values not
 * below td_nstrips are diagnosed and rejected.
 * @param[in] data Borrowed readable stored bytes; no alias with buffers
 * that append/copy may replace.
 * @param[in] cc Nonnegative byte extent with representable
 * file-offset/count additions.
 * @return One after append, zero on detected metadata/extent/allocation/I/O
 * failure; previous bytes and counts may have changed.
 */

/*
 * Append the data to the specified strip.
 */
static int TIFFAppendToStrip(TIFF *tif, uint32_t strip, uint8_t *data,
                             tmsize_t cc)
{
    static const char module[] = "TIFFAppendToStrip";
    TIFFDirectory *td = &tif->tif_dir;
    uint64_t m = 0;
    int64_t old_byte_count = -1;
    int relocate;

    /* Some security checks */
    if (td->td_stripoffset_p == NULL)
    {
        TIFFErrorExtR(tif, module, "Strip offset array pointer is NULL");
        return (0);
    }
    if (td->td_stripbytecount_p == NULL)
    {
        TIFFErrorExtR(tif, module, "Strip bytecount array pointer is NULL");
        return (0);
    }
    if (strip == NOSTRIP)
    {
        TIFFErrorExtR(tif, module, "Strip number not valid (NOSTRIP)");
        return (0);
    }
    if (strip >= td->td_nstrips)
    {
        TIFFErrorExtR(tif, module, "%lu: Strip out of range, max %lu",
                      (unsigned long)strip, (unsigned long)td->td_nstrips);
        return (0);
    }

    if (tif->tif_curoff == 0)
    {
        tif->tif_lastvalidoff = 0;
    }

    if (td->td_stripoffset_p[strip] == 0 || tif->tif_curoff == 0)
    {
        assert(td->td_nstrips > 0);

        if (td->td_stripbytecount_p[strip] != 0 &&
            td->td_stripoffset_p[strip] != 0 &&
            td->td_stripbytecount_p[strip] >= (uint64_t)cc)
        {
            /*
             * There is already tile data on disk, and the new tile
             * data we have will fit in the same space.  The only
             * aspect of this that is risky is that there could be
             * more data to append to this strip before we are done
             * depending on how we are getting called.
             */
            if (!SeekOK(tif, td->td_stripoffset_p[strip]))
            {
                TIFFErrorExtR(tif, module, "Seek error at scanline %lu",
                              (unsigned long)tif->tif_dir.td_row);
                return (0);
            }

            tif->tif_lastvalidoff =
                td->td_stripoffset_p[strip] + td->td_stripbytecount_p[strip];
        }
        else
        {
            /*
             * Seek to end of file, and set that as our location to
             * write this strip.
             */
            uint64_t eof = TIFFSeekFile(tif, 0, SEEK_END);
            if (eof == (uint64_t)-1)
            {
                TIFFErrorExtR(tif, module, "Seek error");
                return (0);
            }
            td->td_stripoffset_p[strip] = eof;
            tif->tif_flags |= TIFF_DIRTYSTRIP;
            TIFFLimitDirectoryRoomBefore(tif, eof);
        }

        tif->tif_curoff = td->td_stripoffset_p[strip];

        /*
         * We are starting a fresh strip/tile, so set the size to zero.
         */
        old_byte_count = (int64_t)td->td_stripbytecount_p[strip];
        td->td_stripbytecount_p[strip] = 0;
    }

    /*
     * Continuing a strip/tile whose data does not end at the write position.
     * TIFFCheckpointDirectory() does this: it may write the directory just
     * after the data of the strip in progress, and moves the write position
     * to the end of the file.  Appending at the write position would leave
     * the directory inside the strip's byte range, so move the strip to the
     * end of the file first, as below.
     */
    relocate = tif->tif_curoff < td->td_stripoffset_p[strip] ||
               tif->tif_curoff - td->td_stripoffset_p[strip] !=
                   td->td_stripbytecount_p[strip];

    if (!relocate)
    {
        m = tif->tif_curoff + (uint64_t)cc;
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            m = (uint32_t)m;
        }
        if ((m < tif->tif_curoff) || (m < (uint64_t)cc))
        {
            TIFFErrorExtR(tif, module, "Maximum TIFF file size exceeded");
            return (0);
        }

        /* Ouch: we have detected that we are rewriting in place a strip/tile
         * with several calls to TIFFAppendToStrip(). The first call was with
         * a size smaller than the previous size of the strip/tile, so we
         * opted to rewrite in place, but a following call causes us to go
         * outsize of the strip/tile area, so we have to finally go for a
         * append-at-end-of-file strategy, and start by moving what we already
         * wrote. */
        relocate = tif->tif_lastvalidoff != 0 && m > tif->tif_lastvalidoff &&
                   td->td_stripbytecount_p[strip] > 0;
    }

    if (relocate)
    {
        tmsize_t tempSize;
        void *temp = NULL;
        uint64_t offsetRead;
        uint64_t offsetWrite;
        uint64_t toCopy = td->td_stripbytecount_p[strip];

        if (toCopy < 1024 * 1024)
        {
            tempSize = (tmsize_t)toCopy;
        }
        else
        {
            tempSize = 1024 * 1024;
        }

        offsetRead = td->td_stripoffset_p[strip];
        offsetWrite = TIFFSeekFile(tif, 0, SEEK_END);
        if (offsetWrite == (uint64_t)-1)
        {
            TIFFErrorExtR(tif, module, "Seek error");
            return (0);
        }
        TIFFLimitDirectoryRoomBefore(tif, offsetWrite);

        /* Check each addition separately: if offsetWrite + toCopy wraps,
         * adding cc can take the sum back above offsetWrite. */
        if (toCopy > UINT64_MAX - offsetWrite ||
            (uint64_t)cc > UINT64_MAX - offsetWrite - toCopy)
        {
            TIFFErrorExtR(tif, module, "Maximum TIFF file size exceeded");
            return (0);
        }
        m = offsetWrite + toCopy + (uint64_t)cc;
        if (!(tif->tif_flags & TIFF_BIGTIFF) && m != (uint32_t)m)
        {
            TIFFErrorExtR(tif, module, "Maximum TIFF file size exceeded");
            return (0);
        }

        /* The data to copy must lie within the file.  The byte count can
         * come from the file ("r+"); past the end of the file, the loop
         * below would read back the data it has just written and the file
         * would grow without end. */
        if (offsetRead > offsetWrite || toCopy > offsetWrite - offsetRead)
        {
            TIFFErrorExtR(
                tif, module,
                "Data of strip/tile %lu runs past the end of the file",
                (unsigned long)strip);
            return (0);
        }

        if (tempSize > 0)
        {
            temp = _TIFFmallocExt(tif, tempSize);
            if (temp == NULL)
            {
                TIFFErrorExtR(tif, module, "No space for output buffer");
                return (0);
            }
        }

        tif->tif_flags |= TIFF_DIRTYSTRIP;

        td->td_stripoffset_p[strip] = offsetWrite;
        td->td_stripbytecount_p[strip] = 0;

        /* Move data written by previous calls to us at end of file */
        while (toCopy > 0)
        {
            tmsize_t chunkSize =
                toCopy < (uint64_t)tempSize ? (tmsize_t)toCopy : tempSize;
            if (!SeekOK(tif, offsetRead))
            {
                TIFFErrorExtR(tif, module, "Seek error");
                _TIFFfreeExt(tif, temp);
                return (0);
            }
            if (!ReadOK(tif, temp, chunkSize))
            {
                TIFFErrorExtR(tif, module, "Cannot read");
                _TIFFfreeExt(tif, temp);
                return (0);
            }
            if (!SeekOK(tif, offsetWrite))
            {
                TIFFErrorExtR(tif, module, "Seek error");
                _TIFFfreeExt(tif, temp);
                return (0);
            }
            if (!WriteOK(tif, temp, chunkSize))
            {
                TIFFErrorExtR(tif, module, "Cannot write");
                _TIFFfreeExt(tif, temp);
                return (0);
            }
            offsetRead += (uint64_t)chunkSize;
            offsetWrite += (uint64_t)chunkSize;
            td->td_stripbytecount_p[strip] += (uint64_t)chunkSize;
            toCopy -= (uint64_t)chunkSize;
        }
        if (temp != NULL)
        {
            _TIFFfreeExt(tif, temp);
        }

        /* Append the data of this call */
        offsetWrite += (uint64_t)cc;
        m = offsetWrite;

        /* The strip now ends at the end of the file, so there is no old
         * slot left to stay within: later appends to it must not move it
         * again (#1052). */
        tif->tif_lastvalidoff = 0;
    }

    if (!WriteOK(tif, data, cc))
    {
        TIFFErrorExtR(tif, module, "Write error at scanline %lu",
                      (unsigned long)tif->tif_dir.td_row);
        return (0);
    }
    tif->tif_curoff = m;
    td->td_stripbytecount_p[strip] += (uint64_t)cc;

    if ((int64_t)td->td_stripbytecount_p[strip] != old_byte_count)
    {
        tif->tif_flags |= TIFF_DIRTYSTRIP;
    }

    return (1);
}

/*
 * Internal version of TIFFFlushData that can be
 * called by ``encodestrip routines'' w/o concern
 * for infinite recursion.
 */
int TIFFFlushData1(TIFF *tif)
{
    if (tif->tif_rawcc > 0 && tif->tif_flags & TIFF_BUF4WRITE)
    {
        /*
         * TIFFWriteScanline() can leave the raw cursor of an uncompressed
         * strip behind rows the buffer already holds, after writing an
         * earlier row again.  td_row is the cursor's row.  All the rows
         * held are written now and the cursor goes back to the start of
         * the buffer, which is where the first row not yet written goes:
         * move td_row to that row, so that a row now in the file is not
         * taken as the next one.  Only then is the cursor known to point
         * into tif_rawdata: a codec's post-encode step can flush its own
         * output buffer through tif_rawdata (LERC does).
         */
        if (!isTiled(tif) && tif->tif_dir.td_compression == COMPRESSION_NONE &&
            tif->tif_dir.td_scanlinesize > 0)
        {
            const tmsize_t held =
                tif->tif_rawcc - (tif->tif_rawcp - tif->tif_rawdata);
            if (held > 0)
            {
                tif->tif_dir.td_row +=
                    (uint32_t)(held / tif->tif_dir.td_scanlinesize);
            }
        }
        if (needRawBitRev(tif))
        {
            TIFFReverseBits(tif->tif_rawdata, tif->tif_rawcc);
        }
        if (!TIFFAppendToStrip(tif,
                               isTiled(tif) ? tif->tif_dir.td_curtile
                                            : tif->tif_dir.td_curstrip,
                               tif->tif_rawdata, tif->tif_rawcc))
        {
            /* We update those variables even in case of error since there's */
            /* code that doesn't really check the return code of this */
            /* function */
            tif->tif_rawcc = 0;
            tif->tif_rawcp = tif->tif_rawdata;
            /*
             * The rows held are lost, so TIFFWriteScanline() must not add
             * later rows to the strip: only its first row starts it again.
             * Uncompressed data does not use TIFF_SCANLINESTRIP.
             */
            tif->tif_flags &= ~TIFF_SCANLINESTRIP;
            if (!isTiled(tif))
            {
                TIFFForgetScanlineRows(tif, tif->tif_dir.td_curstrip);
            }
            if (!isTiled(tif) &&
                tif->tif_dir.td_compression == COMPRESSION_NONE)
            {
                tif->tif_dir.td_curstrip = NOSTRIP;
            }
            return (0);
        }
        tif->tif_rawcc = 0;
        tif->tif_rawcp = tif->tif_rawdata;
    }
    return (1);
}

/*
 * Set the current write offset.  This should only be
 * used to set the offset to a known previous location
 * (very carefully), or to 0 so that the next write gets
 * appended to the end of the file.
 */
void TIFFSetWriteOffset(TIFF *tif, toff_t off)
{
    tif->tif_curoff = off;
    tif->tif_lastvalidoff = 0;
}
