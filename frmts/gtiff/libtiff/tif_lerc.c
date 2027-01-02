/*
 * Copyright (c) 2018, Even Rouault
 * Author: <even.rouault at spatialys.com>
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
 * @file tif_lerc.c
 * @brief Stage LERC scalar planes masks and optional secondary compression.
 */

#include "tiffiop.h"
#ifdef LERC_SUPPORT
/*
 * TIFF Library.
 *
 * LERC Compression Support
 *
 */

#include "Lerc_c_api.h"
#include "zlib.h"
#include <math.h>
#ifdef ZSTD_SUPPORT
#include "zstd.h"
#endif

#ifdef LIBDEFLATE_SUPPORT
#include "libdeflate.h"
#endif
#define LIBDEFLATE_MAX_COMPRESSION_LEVEL 12

#include <assert.h>

#define LSTATE_INIT_DECODE 0x01
#define LSTATE_INIT_ENCODE 0x02

#ifndef LERC_AT_LEAST_VERSION
#define LERC_AT_LEAST_VERSION(maj, min, patch) 0
#endif

/*
 * State block for each open TIFF file using LERC compression/decompression.
 */
/**
 * @brief Own LERC full-strile staging masks and secondary-compression state.
 * @ingroup libtiff_private_lerc
 *
 * Codec-owned state must remain live until cleanup. Internal buffers and
 * dependency objects have the individual ownership described below;
 * borrowed parent methods must remain callable.
 */
typedef struct
{
    /**
     * @brief Cached maximum encoding error, zero for default lossless
     * operation.
     */
    double maxzerror;
    /** @brief Cached encoded LERC version. */
    int lerc_version;
    /** @brief Secondary none/Deflate/ZSTD selection. */
    int additional_compression;
    /** @brief Cached ZSTD level, including warned values. */
    int zstd_compress_level;
    /**
     * @brief Cached Deflate quality, including rejected attempted assignments.
     */
    int zipquality;
    /** @brief Encode/decode mode flags. */
    int state;
    /**
     * @brief Nonzero once a newer blob version has been reported; reset
     * by LERCSetupDecode(), so once per directory.
     */
    int version_warned;

    /** @brief Current strile width in pixels. */
    uint32_t segment_width;
    /** @brief Current tile or truncated-strip height in rows. */
    uint32_t segment_height;

    /** @brief Logical current-strile decoded extent in bytes. */
    unsigned int uncompressed_size;
    /**
     * @brief Allocated main staging capacity in bytes, including compression
     * margin.
     */
    unsigned int uncompressed_alloc;
    /**
     * @brief Owned Ext row-interleaved staging reused as secondary-compression
     * output.
     */
    uint8_t *uncompressed_buffer TIFF_COUNTED_BY_OR_NULL(uncompressed_alloc);
    /** @brief Next staged input/output byte offset. */
    unsigned int uncompressed_offset;

    /** @brief Owned Ext planar staging for one-band-per-sample blobs. */
    uint8_t *uncompressed_buffer_multiband;
    /** @brief Multiband staging capacity in bytes. */
    unsigned int uncompressed_buffer_multiband_alloc;

    /** @brief Validity-mask allocation capacity in bytes. */
    unsigned int mask_size;
    /** @brief Owned Ext pixel or per-band validity masks. */
    uint8_t *mask_buffer TIFF_COUNTED_BY_OR_NULL(mask_size);

    /** @brief Compressed/intermediate allocation capacity in bytes. */
    unsigned int compressed_size;
    /** @brief Owned Ext LERC blob or secondary-decompressed staging. */
    void *compressed_buffer;

#ifdef LIBDEFLATE_SUPPORT
    /**
     * @brief Owned optional libdeflate decompressor released by its matching
     * free function.
     */
    struct libdeflate_decompressor *libdeflate_dec;
    /**
     * @brief Owned optional libdeflate compressor released on quality
     * change/cleanup.
     */
    struct libdeflate_compressor *libdeflate_enc;
#endif

    /** @brief Borrowed parent tag getter restored during cleanup. */
    TIFFVGetMethod vgetparent;
    /** @brief Borrowed parent tag setter restored during cleanup. */
    TIFFVSetMethod vsetparent;
} LERCState;

#define GetLERCState(tif) ((LERCState *)(tif)->tif_data)
#define LERCDecoderState(tif) GetLERCState(tif)
#define LERCEncoderState(tif) GetLERCState(tif)

static int LERCDecode(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s);
static int LERCCheckSampleType(TIFF *tif, const char *module);
static int LERCCheckSubsampling(TIFF *tif, const char *module);

/**
 * @brief Accept LERC tag fixup without changes.
 * @ingroup libtiff_private_lerc
 *
 * No allocation, I/O, diagnostics, state or ownership effects.
 *
 * @param[in] tif Unused handle.
 * @return One unconditionally.
 */
static int LERCFixupTags(TIFF *tif)
{
    (void)tif;
    return 1;
}

/**
 * @brief Select LERC decode mode.
 * @ingroup libtiff_private_lerc
 *
 * Rejects, with a diagnostic, a sample type LERC cannot store, or
 * subsampled YCbCr. Otherwise
 * clears previous encode mode bits and marks decode initialisation without
 * freeing reusable staging/dependency objects. No allocation, pixel I/O or
 * ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @return One when decoding is set up, zero on an unsupported sample
 * type or layout.
 */
static int LERCSetupDecode(TIFF *tif)
{
    static const char module[] = "LERCSetupDecode";
    LERCState *sp = LERCDecoderState(tif);

    assert(sp != NULL);

    if (!LERCCheckSampleType(tif, module) || !LERCCheckSubsampling(tif, module))
    {
        return 0;
    }

    /* if we were last encoding, terminate this mode */
    if (sp->state & LSTATE_INIT_ENCODE)
    {
        sp->state = 0;
    }

    sp->state |= LSTATE_INIT_DECODE;
    sp->version_warned = 0;
    return 1;
}

/**
 * @brief Map TIFF sample format and depth to a LERC scalar code.
 * @ingroup libtiff_private_lerc
 *
 * Recognises signed/unsigned 8/16/32-bit integers and IEEE 32/64-bit
 * floats. No diagnostics (LERCCheckSampleType() reports an unsupported
 * combination), allocation, I/O, state mutation or ownership transfer.
 *
 * @param[in] tif Non-NULL live LERC handle; only its SampleFormat and
 * BitsPerSample are read.
 * @return LERC data type code zero through seven, or minus one on
 * unsupported input.
 */
static int GetLercDataType(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;

    if (td->td_sampleformat == SAMPLEFORMAT_INT && td->td_bitspersample == 8)
    {
        return 0;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_UINT && td->td_bitspersample == 8)
    {
        return 1;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_INT && td->td_bitspersample == 16)
    {
        return 2;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_UINT && td->td_bitspersample == 16)
    {
        return 3;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_INT && td->td_bitspersample == 32)
    {
        return 4;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_UINT && td->td_bitspersample == 32)
    {
        return 5;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP &&
        td->td_bitspersample == 32)
    {
        return 6;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP &&
        td->td_bitspersample == 64)
    {
        return 7;
    }

    return -1;
}

/**
 * @brief Check that LERC can store the directory's sample type.
 * @ingroup libtiff_private_lerc
 *
 * Diagnoses an unsupported SampleFormat and BitsPerSample combination,
 * naming both. No allocation, I/O, state mutation or ownership transfer.
 *
 * @param[in] tif Non-NULL live LERC handle; only its SampleFormat and
 * BitsPerSample are read (and it is passed to the error handler).
 * @param[in] module Borrowed diagnostic context string, used synchronously.
 * @return One when the sample type is supported, zero otherwise.
 */
static int LERCCheckSampleType(TIFF *tif, const char *module)
{
    static const char *const format_names[] = {
        NULL, "UINT", "INT", "IEEEFP", "VOID", "COMPLEXINT", "COMPLEXIEEEFP"};
    const TIFFDirectory *td = &tif->tif_dir;

    if (GetLercDataType(tif) >= 0)
    {
        return 1;
    }
    if (td->td_sampleformat >= 1 &&
        td->td_sampleformat < TIFFArrayCount(format_names))
    {
        TIFFErrorExtR(tif, module,
                      "LERC does not support SampleFormat=%s with "
                      "BitsPerSample=%u",
                      format_names[td->td_sampleformat],
                      (unsigned)td->td_bitspersample);
    }
    else
    {
        TIFFErrorExtR(tif, module,
                      "LERC does not support SampleFormat=%u with "
                      "BitsPerSample=%u",
                      (unsigned)td->td_sampleformat,
                      (unsigned)td->td_bitspersample);
    }
    return 0;
}

/**
 * @brief Reject subsampled YCbCr, which LERC cannot store.
 * @ingroup libtiff_private_lerc
 *
 * LERC stores width * height * SamplesPerPixel values per strile, while a
 * contiguous subsampled YCbCr strile is packed in blocks. Diagnoses such a
 * layout; no allocation, I/O, state mutation or ownership transfer.
 *
 * @param[in] tif Non-NULL live LERC handle; only its directory is read
 * (and it is passed to the error handler).
 * @param[in] module Borrowed diagnostic context string, used synchronously.
 * @return One when the layout is not subsampled YCbCr, zero otherwise.
 */
static int LERCCheckSubsampling(TIFF *tif, const char *module)
{
    const TIFFDirectory *td = &tif->tif_dir;

    if (td->td_photometric == PHOTOMETRIC_YCBCR &&
        td->td_planarconfig == PLANARCONFIG_CONTIG &&
        (td->td_ycbcrsubsampling[0] != 1 || td->td_ycbcrsubsampling[1] != 1))
    {
        TIFFErrorExtR(tif, module,
                      "LERC does not support subsampled YCbCr "
                      "(YCbCrSubsampling %u,%u)",
                      (unsigned)td->td_ycbcrsubsampling[0],
                      (unsigned)td->td_ycbcrsubsampling[1]);
        return 0;
    }
    return 1;
}

/**
 * @brief Report whether the image layout allows the binary alpha mask.
 * @ingroup libtiff_private_lerc
 *
 * True for contiguous 8-bit unsigned data with more than one sample per
 * pixel whose last extra sample is unassociated alpha. The encoder then
 * stores the alpha as the LERC validity mask when it holds only 0 and 255
 * and every other sample of each pixel with alpha 0 is 0, so that nothing
 * is lost; the decoder rebuilds it from a blob with SamplesPerPixel - 1
 * values per pixel. No allocation, I/O, diagnostics or state changes.
 *
 * @param[in] tif Non-NULL live LERC handle; only its directory is read.
 * @return One when the layout allows the alpha mask, zero otherwise.
 */
static int LERCAlphaMaskCandidate(TIFF *tif)
{
    const TIFFDirectory *td = &tif->tif_dir;

    return td->td_planarconfig == PLANARCONFIG_CONTIG &&
           td->td_samplesperpixel > 1 && td->td_extrasamples > 0 &&
           td->td_sampleinfo &&
           td->td_sampleinfo[td->td_extrasamples - 1] ==
               EXTRASAMPLE_UNASSALPHA &&
           td->td_sampleformat == SAMPLEFORMAT_UINT &&
           td->td_bitspersample == 8;
}

/**
 * @brief Report whether a Lerc2 codec version is a known one.
 * @ingroup libtiff_private_lerc
 *
 * Versions 2 (Lerc2 v2.2) to 6 (v2.6) are known. No allocation, I/O,
 * diagnostics or state changes.
 *
 * @param[in] version Lerc2 codec version, as in LercParameters.
 * @return One for a known version, zero otherwise.
 */
static int LERCIsKnownVersion(int version)
{
    return version >= 2 && version <= LERC_VERSION_2_6;
}

/**
 * @brief Report whether the codec supports an additional compression.
 * @ingroup libtiff_private_lerc
 *
 * ZSTD is supported only in builds with ZSTD_SUPPORT. No allocation, I/O,
 * diagnostics or state changes.
 *
 * @param[in] additional_compression LERC_ADD_COMPRESSION_* value, as in
 * LercParameters.
 * @return One for a supported value, zero otherwise.
 */
static int LERCIsSupportedAddCompression(int additional_compression)
{
    switch (additional_compression)
    {
        case LERC_ADD_COMPRESSION_NONE:
        case LERC_ADD_COMPRESSION_DEFLATE:
#ifdef ZSTD_SUPPORT
        case LERC_ADD_COMPRESSION_ZSTD:
#endif
            return 1;
        default:
            return 0;
    }
}

/**
 * @brief Upper bound on the size of a Lerc2 blob.
 * @ingroup libtiff_private_lerc
 *
 * Each band is a complete Lerc2 blob: a header of less than 128 bytes, a
 * run-length coded validity mask of at most npix / 8 bytes plus 2 bytes
 * per 32767-byte run and a few bytes of framing, a minimum and a maximum
 * per depth, a mode byte, and at most the raw values, which the encoder
 * falls back to when it cannot compress them. A margin of a third of the
 * raw values is added. Checked against lerc_computeCompressedSizeForVersion()
 * of liblerc 4.3.1 for codec versions 2 to 6, all data types, 1 to 256
 * values per pixel, 1 to 5 bands, 0, 1 or one mask per band, and random
 * or constant data: the largest blob was 86% of this bound. The encoder
 * never needs more, and the decoder accepts no more. No allocation, I/O,
 * diagnostics or state changes.
 *
 * @param[in] npix Pixels in the strile.
 * @param[in] nbands Bands (concatenated blobs).
 * @param[in] ndepth Values per pixel in each band.
 * @param[in] sample_size Bytes per value: 1, 2, 4 or 8.
 * @return The bound in bytes; it does not overflow for 32-bit arguments.
 */
static uint64_t LERCMaxBlobSize(uint64_t npix, unsigned nbands, unsigned ndepth,
                                unsigned sample_size)
{
    /* Each product is at most 2^32 * 2^16 * 2^3 for 32-bit npix and
     * 16-bit nbands and ndepth, so the sums stay far below 2^64. */
    const uint64_t raw = npix * ndepth * sample_size;
    const uint64_t mask = npix / 8 + (npix / 8 / 32767) * 2 + 8;
    const uint64_t per_band =
        128 + mask + 2 * (uint64_t)ndepth * sample_size + raw + 1;
    return nbands * per_band + nbands * raw / 3;
}

#ifndef LERC_READ_ONLY
/**
 * @brief Grow the main staging buffer, discarding its contents.
 * @ingroup libtiff_private_lerc
 *
 * Replaces uncompressed_buffer with one of at least size bytes when it is
 * smaller. On failure, diagnoses and leaves the buffer NULL with a
 * capacity of zero. No payload I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle; serialise access.
 * @param[in,out] sp Borrowed live LERC state owned by tif.
 * @param[in] size Required capacity in bytes.
 * @param[in] module Borrowed diagnostic context string, used synchronously.
 * @return One when the buffer holds at least size bytes, zero otherwise.
 */
static int LERCGrowUncompressedBuffer(TIFF *tif, LERCState *sp, uint64_t size,
                                      const char *module)
{
    if (size <= sp->uncompressed_alloc)
    {
        return 1;
    }
    _TIFFfreeExt(tif, sp->uncompressed_buffer);
    sp->uncompressed_buffer = NULL;
    sp->uncompressed_alloc = 0;
    if (size > UINT_MAX)
    {
        TIFFErrorExtR(tif, module, "Too large strip/tile for LERC");
        return 0;
    }
    sp->uncompressed_buffer = (uint8_t *)_TIFFmallocExt(tif, (tmsize_t)size);
    if (sp->uncompressed_buffer == NULL)
    {
        TIFFErrorExtR(tif, module, "Cannot allocate buffer");
        return 0;
    }
    sp->uncompressed_alloc = (unsigned int)size;
    return 1;
}
#endif /* LERC_READ_ONLY */

/**
 * @brief Grow the blob buffer, discarding its contents.
 * @ingroup libtiff_private_lerc
 *
 * Replaces compressed_buffer with one of at least size bytes when it is
 * smaller. On failure, diagnoses and leaves the buffer NULL with a
 * capacity of zero. No payload I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle; serialise access.
 * @param[in,out] sp Borrowed live LERC state owned by tif.
 * @param[in] size Required capacity in bytes.
 * @param[in] module Borrowed diagnostic context string, used synchronously.
 * @return One when the buffer holds at least size bytes, zero otherwise.
 */
static int LERCGrowCompressedBuffer(TIFF *tif, LERCState *sp, uint64_t size,
                                    const char *module)
{
    if (size <= sp->compressed_size)
    {
        return 1;
    }
    _TIFFfreeExt(tif, sp->compressed_buffer);
    sp->compressed_buffer = NULL;
    sp->compressed_size = 0;
    if (size > UINT_MAX)
    {
        TIFFErrorExtR(tif, module, "Too large strip/tile for LERC");
        return 0;
    }
    sp->compressed_buffer = _TIFFmallocExt(tif, (tmsize_t)size);
    if (sp->compressed_buffer == NULL)
    {
        TIFFErrorExtR(tif, module, "Cannot allocate buffer");
        return 0;
    }
    sp->compressed_size = (unsigned int)size;
    return 1;
}

/**
 * @brief Next size for a growing decompression buffer.
 * @ingroup libtiff_private_lerc
 *
 * No allocation, I/O, diagnostics or state changes.
 *
 * @param[in] current Current capacity in bytes.
 * @param[in] max_size Largest valid blob, the limit of the growth.
 * @return Twice current, at most max_size; zero when current is already
 * max_size or more, so that the caller stops growing.
 */
static uint64_t LERCNextBlobBufferSize(uint64_t current, uint64_t max_size)
{
    if (current >= max_size)
    {
        return 0;
    }
    return current > max_size / 2 ? max_size : current * 2;
}

/**
 * @brief Compute the current strile's geometry and decoded size.
 * @ingroup libtiff_private_lerc
 *
 * Sets segment_width, segment_height (a short last strip included) and
 * uncompressed_size, and resets the staging offset. Rejects a decoded size
 * above UINT_MAX before narrowing it. No allocation, payload I/O or
 * ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in,out] sp Borrowed live LERC state owned by tif.
 * @param[in] module Borrowed diagnostic context string, used synchronously.
 * @return One on success, zero on a too large strile.
 */
static int LERCSetupSegment(TIFF *tif, LERCState *sp, const char *module)
{
    TIFFDirectory *td = &tif->tif_dir;
    uint64_t new_size_64;

    sp->uncompressed_offset = 0;

    if (isTiled(tif))
    {
        sp->segment_width = td->td_tilewidth;
        sp->segment_height = td->td_tilelength;
    }
    else
    {
        sp->segment_width = td->td_imagewidth;
        sp->segment_height = td->td_imagelength - tif->tif_dir.td_row;
        if (sp->segment_height > td->td_rowsperstrip)
        {
            sp->segment_height = td->td_rowsperstrip;
        }
    }

    new_size_64 = (uint64_t)sp->segment_width * sp->segment_height *
                  (td->td_bitspersample / 8);
    if (td->td_planarconfig == PLANARCONFIG_CONTIG)
    {
        new_size_64 *= td->td_samplesperpixel;
    }

    /* The narrowing below has no check of its own; make it explicit rather
     * than relying on the allocation-size check further down. */
    if (new_size_64 > UINT_MAX)
    {
        TIFFErrorExtR(tif, module, "Too large uncompressed strip/tile");
        return 0;
    }

    sp->uncompressed_size = (unsigned int)new_size_64;
    return 1;
}

/**
 * @brief Reserve full-strile sample and validity-mask storage.
 * @ingroup libtiff_private_lerc
 *
 * Requires LERCSetupSegment() for the current strile. Reserves its
 * row-interleaved sample bytes with margin for secondary compression.
 * Mask-size products are checked and an overflow is diagnosed. Requires
 * the intermediate uint64_t products/sums and dependency size casts to be
 * representable; these checks are not comprehensive overflow validation.
 * Replaces owned uncompressed storage when growing and optionally grows
 * masks for alpha/NaN/per-band validity. Failure can release prior sample
 * storage and leave capacities/state changed, with the old mask allocation
 * retained after failed realloc. Diagnostics report detected
 * extent/allocation errors; no payload I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in,out] sp Borrowed live LERC state owned by tif.
 * @param[in] module Borrowed diagnostic context string, used synchronously.
 * @return One after applicable reservations, zero on detected
 * allocation/extent failure.
 */
static int LERCAllocateBuffers(TIFF *tif, LERCState *sp, const char *module)
{
    TIFFDirectory *td = &tif->tif_dir;
    const uint64_t new_size_64 = sp->uncompressed_size;
    uint64_t new_alloc_64;
    unsigned int new_alloc;

    /* add some margin as we are going to use it also to store deflate/zstd
     * compressed data. */
    new_alloc_64 = 256 + new_size_64 + new_size_64 / 3;
#ifdef ZSTD_SUPPORT
    {
        size_t zstd_max = ZSTD_compressBound((size_t)new_size_64);
        if (new_alloc_64 < zstd_max)
        {
            new_alloc_64 = zstd_max;
        }
    }
#endif
    if (new_alloc_64 > UINT_MAX)
    {
        TIFFErrorExtR(tif, module, "Too large uncompressed strip/tile");
        _TIFFfreeExt(tif, sp->uncompressed_buffer);
        sp->uncompressed_buffer = NULL;
        sp->uncompressed_alloc = 0;
        return 0;
    }
    new_alloc = (unsigned int)new_alloc_64;

    if (sp->uncompressed_alloc < new_alloc)
    {
        _TIFFfreeExt(tif, sp->uncompressed_buffer);
        sp->uncompressed_buffer = (uint8_t *)_TIFFmallocExt(tif, new_alloc);
        if (!sp->uncompressed_buffer)
        {
            TIFFErrorExtR(tif, module, "Cannot allocate buffer");
            _TIFFfreeExt(tif, sp->uncompressed_buffer);
            sp->uncompressed_buffer = NULL;
            sp->uncompressed_alloc = 0;
            return 0;
        }
        sp->uncompressed_alloc = new_alloc;
    }

    if (LERCAlphaMaskCandidate(tif) ||
        (td->td_sampleformat == SAMPLEFORMAT_IEEEFP &&
         (td->td_bitspersample == 32 || td->td_bitspersample == 64)))
    {
        unsigned int mask_size =
            _TIFFMultiply32(tif, sp->segment_width, sp->segment_height, module);
        if (mask_size == 0)
        {
            return 0;
        }
#if LERC_AT_LEAST_VERSION(3, 0, 0)
        if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP &&
            td->td_planarconfig == PLANARCONFIG_CONTIG)
        {
            /* We may need one mask per band */
            mask_size =
                _TIFFMultiply32(tif, mask_size, td->td_samplesperpixel, module);
            if (mask_size == 0)
            {
                return 0;
            }
        }
#endif
        if (sp->mask_size < mask_size)
        {
            void *mask_buffer =
                _TIFFreallocExt(tif, sp->mask_buffer, mask_size);
            if (mask_buffer == NULL)
            {
                TIFFErrorExtR(tif, module, "Cannot allocate buffer");
                sp->mask_size = 0;
                _TIFFfreeExt(tif, sp->uncompressed_buffer);
                sp->uncompressed_buffer = NULL;
                sp->uncompressed_alloc = 0;
                return 0;
            }
            sp->mask_buffer = (uint8_t *)mask_buffer;
            sp->mask_size = mask_size;
        }
    }

    return 1;
}

#ifndef LERC_READ_ONLY
/**
 * @brief Compute the strile geometry and reserve its storage.
 * @ingroup libtiff_private_lerc
 *
 * LERCSetupSegment() followed by LERCAllocateBuffers().
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in,out] sp Borrowed live LERC state owned by tif.
 * @param[in] module Borrowed diagnostic context string, used synchronously.
 * @return One on success, zero on a too large strile or allocation failure.
 */
static int SetupBuffers(TIFF *tif, LERCState *sp, const char *module)
{
    return LERCSetupSegment(tif, sp, module) &&
           LERCAllocateBuffers(tif, sp, module);
}
#endif /* LERC_READ_ONLY */

/**
 * @brief Grow the validity-mask buffer.
 * @ingroup libtiff_private_lerc
 *
 * Reallocates mask_buffer to at least size bytes when it is smaller,
 * keeping its contents. On failure, diagnoses and sets the capacity to
 * zero, keeping the old block. No payload I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle; serialise access.
 * @param[in,out] sp Borrowed live LERC state owned by tif.
 * @param[in] size Required capacity in bytes.
 * @param[in] module Borrowed diagnostic context string, used synchronously.
 * @return One when the buffer holds at least size bytes, zero otherwise.
 */
static int LERCReserveMasks(TIFF *tif, LERCState *sp, uint64_t size,
                            const char *module)
{
    if (size <= sp->mask_size)
    {
        return 1;
    }
    if (size > UINT_MAX)
    {
        TIFFErrorExtR(tif, module, "Too large strip/tile for LERC");
        return 0;
    }
    void *mask_buffer = _TIFFreallocExt(tif, sp->mask_buffer, (tmsize_t)size);
    if (mask_buffer == NULL)
    {
        TIFFErrorExtR(tif, module, "Cannot allocate buffer");
        sp->mask_size = 0;
        return 0;
    }
    sp->mask_buffer = (uint8_t *)mask_buffer;
    sp->mask_size = (unsigned int)size;
    return 1;
}

/**
 * @brief Interleave band-sequential samples into pixel order.
 * @ingroup libtiff_private_lerc
 *
 * Copies sample j of pixel i from src[(j * npix + i) * sample_size] to
 * dst[(i * nbands + j) * sample_size]. No allocation, I/O, diagnostics or
 * ownership transfer.
 *
 * @param[out] dst Borrowed npix * nbands * sample_size bytes, not
 * overlapping src.
 * @param[in] src Borrowed band-sequential samples of the same size.
 * @param[in] npix Pixels per band.
 * @param[in] nbands Bands, the samples per pixel of dst.
 * @param[in] sample_size Bytes per sample: 1, 2, 4 or 8.
 */
static void LERCInterleaveBands(uint8_t *dst, const uint8_t *src, unsigned npix,
                                unsigned nbands, unsigned sample_size)
{
    for (unsigned j = 0; j < nbands; j++)
    {
        const uint8_t *band = src + (size_t)j * npix * sample_size;
        uint8_t *out = dst + (size_t)j * sample_size;
        for (unsigned i = 0; i < npix; i++)
        {
            memcpy(out + (size_t)i * nbands * sample_size,
                   band + (size_t)i * sample_size, sample_size);
        }
    }
}

/**
 * @brief Set the samples that validity masks mark invalid.
 * @ingroup libtiff_private_lerc
 *
 * Sample j of pixel i is invalid when masks[i] is zero (one mask) or
 * masks[j * npix + i] is zero (one mask per sample). Invalid floating
 * samples become the quiet NaN 0x7fc00000 (or its double value), and
 * invalid integer samples 0, whatever liblerc left in them. No
 * allocation, I/O, diagnostics or ownership transfer.
 *
 * @param[in] tif Non-NULL live LERC handle; only its SampleFormat and
 * BitsPerSample are read.
 * @param[in,out] buf Borrowed pixel-interleaved samples, npix * nsamples
 * of them, aligned for the sample type.
 * @param[in] masks Borrowed masks: npix bytes, or npix * nsamples when
 * nmasks is greater than one.
 * @param[in] nmasks 1, or nsamples.
 * @param[in] npix Pixels.
 * @param[in] nsamples Samples per pixel in buf.
 */
static void LERCApplyMasks(TIFF *tif, uint8_t *buf, const uint8_t *masks,
                           unsigned nmasks, unsigned npix, unsigned nsamples)
{
    const TIFFDirectory *td = &tif->tif_dir;
#if WORDS_BIGENDIAN
    const unsigned char nan_bytes[] = {0x7f, 0xc0, 0, 0};
#else
    const unsigned char nan_bytes[] = {0, 0, 0xc0, 0x7f};
#endif
    float nan_float32;
    memcpy(&nan_float32, nan_bytes, 4);
    const double nan_float64 = (double)nan_float32;

    const int is_float = td->td_sampleformat == SAMPLEFORMAT_IEEEFP;
    const size_t sample_size = (size_t)(td->td_bitspersample / 8);

    for (unsigned i = 0; i < npix; i++)
    {
        for (unsigned j = 0; j < nsamples; j++)
        {
            const uint8_t valid =
                nmasks > 1 ? masks[(size_t)j * npix + i] : masks[i];
            if (valid != 0)
            {
                continue;
            }
            const size_t k = (size_t)i * nsamples + j;
            if (!is_float)
            {
                memset(buf + k * sample_size, 0, sample_size);
            }
            else if (td->td_bitspersample == 32)
            {
                TIFF_ALIGNED_CAST(float *, buf)[k] = nan_float32;
            }
            else
            {
                TIFF_ALIGNED_CAST(double *, buf)[k] = nan_float64;
            }
        }
    }
}

#if LERC_AT_LEAST_VERSION(4, 0, 0)
/**
 * @brief Set floating samples holding their band's noData value to NaN.
 * @ingroup libtiff_private_lerc
 *
 * Sample j of each pixel belongs to band j when the blob held one band
 * per sample, and to band 0 otherwise. A floating sample whose bits equal
 * those of its band's noData value, converted to the sample type, becomes
 * the quiet NaN 0x7fc00000 (or its double value), as for a sample a mask
 * marks invalid. Integer samples keep the noData value, the writer's own
 * marker. No allocation, I/O, diagnostics or ownership transfer.
 *
 * @param[in] tif Non-NULL live LERC handle; only its SampleFormat and
 * BitsPerSample are read.
 * @param[in,out] buf Borrowed pixel-interleaved samples, npix * nsamples
 * of them, aligned for the sample type.
 * @param[in] npix Pixels.
 * @param[in] nsamples Samples per pixel in buf.
 * @param[in] nbands Bands of the blob: 1, or nsamples.
 * @param[in] used Borrowed nbands flags: nonzero when the band has a
 * noData value.
 * @param[in] values Borrowed nbands noData values.
 */
static void LERCApplyNoData(TIFF *tif, uint8_t *buf, unsigned npix,
                            unsigned nsamples, unsigned nbands,
                            const uint8_t *used, const double *values)
{
    const TIFFDirectory *td = &tif->tif_dir;
#if WORDS_BIGENDIAN
    const unsigned char nan_bytes[] = {0x7f, 0xc0, 0, 0};
#else
    const unsigned char nan_bytes[] = {0, 0, 0xc0, 0x7f};
#endif
    float nan_float32;
    memcpy(&nan_float32, nan_bytes, 4);
    const double nan_float64 = (double)nan_float32;

    if (td->td_sampleformat != SAMPLEFORMAT_IEEEFP)
    {
        return;
    }
    for (unsigned j = 0; j < nsamples; j++)
    {
        const unsigned band = nbands > 1 ? j : 0;
        if (!used[band])
        {
            continue;
        }
        /* Compare bit patterns: the value was stored exactly. */
        if (td->td_bitspersample == 32)
        {
            const float nodata = (float)values[band];
            uint32_t nodata_bits;
            memcpy(&nodata_bits, &nodata, sizeof(nodata_bits));
            for (unsigned i = 0; i < npix; i++)
            {
                float *v =
                    &TIFF_ALIGNED_CAST(float *, buf)[(size_t)i * nsamples + j];
                uint32_t bits;
                memcpy(&bits, v, sizeof(bits));
                if (bits == nodata_bits)
                {
                    *v = nan_float32;
                }
            }
        }
        else
        {
            const double nodata = values[band];
            uint64_t nodata_bits;
            memcpy(&nodata_bits, &nodata, sizeof(nodata_bits));
            for (unsigned i = 0; i < npix; i++)
            {
                double *v =
                    &TIFF_ALIGNED_CAST(double *, buf)[(size_t)i * nsamples + j];
                uint64_t bits;
                memcpy(&bits, v, sizeof(bits));
                if (bits == nodata_bits)
                {
                    *v = nan_float64;
                }
            }
        }
    }
}
#endif

/*
 * Setup state for decoding a strip.
 */
/**
 * @brief Decode and validate an entire LERC strile into owned staging.
 * @ingroup libtiff_private_lerc
 *
 * Selects data type, reserves buffers and optionally decompresses
 * Deflate/ZSTD into reusable compressed storage, which grows (ZSTD: to the
 * size recorded in the frame; Deflate: by doubling) up to LERCMaxBlobSize()
 * for one band per sample. Inspects blob type, dimensions, bands, size and
 * masks, warning once per directory about a blob version newer than
 * LercParameters records. Accepts the samples pixel-interleaved (nDim
 * values per pixel) or, with liblerc 3.0 or later, as one band per sample
 * of any data type, which is interleaved; and 0, 1 or one mask per band.
 * Decodes samples, expands binary alpha masks or restores invalid floating
 * samples as NaNs. Pixel-count and multiband byte-count products are
 * checked and an overflow is diagnosed. Requires valid representable
 * geometry/counts and raw extents within dependency unsigned sizes.
 * Buffers/dependency state can change on failure and staged data must not be
 * used after failure. Allocations remain codec-owned until replacement/cleanup.
 * Does not copy caller output, consume it, or transfer ownership;
 * dependency/validation errors diagnose. Failure to allocate the multiband
 * staging buffer returns zero without a codec diagnostic (only
 * _TIFFmallocExt()'s memory-limit error, if a configured limit was exceeded).
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in] s Unused sample-plane compatibility argument.
 * @return One after complete staged decode, zero on detected
 * format/geometry/allocation/dependency failure.
 */
static int LERCPreDecode(TIFF *tif, uint16_t s)
{
    static const char module[] = "LERCPreDecode";
    lerc_status lerc_ret;
    TIFFDirectory *td = &tif->tif_dir;
    LERCState *sp = LERCDecoderState(tif);
    int lerc_data_type;
    /* liblerc fills as many entries as it knows: 9 for 3.x, 11 for 4.x. */
    unsigned int infoArray[11] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t *lerc_data = tif->tif_rawcp;
    unsigned int lerc_data_size = (unsigned int)tif->tif_rawcc;

    (void)s;
    assert(sp != NULL);
    if (sp->state != LSTATE_INIT_DECODE && !tif->tif_setupdecode(tif))
    {
        tif->tif_flags &= ~TIFF_CODERSETUP;
        return 0;
    }

    /* Normally checked by the setup; the directory may have changed. */
    if (!LERCCheckSampleType(tif, module))
    {
        return 0;
    }
    lerc_data_type = GetLercDataType(tif);

    /* The staging is allocated once the blob header has been checked:
     * a strile whose blob does not match is rejected without it. */
    if (!LERCSetupSegment(tif, sp, module))
    {
        return 0;
    }

    /* The largest valid blob for this strile: one band per sample, the
     * layout with the most headers.  A decompressed blob may be larger
     * than the strile, up to this size. */
    const uint64_t max_blob_size = LERCMaxBlobSize(
        (uint64_t)sp->segment_width * sp->segment_height,
        td->td_planarconfig == PLANARCONFIG_CONTIG ? td->td_samplesperpixel : 1,
        1, (unsigned)(td->td_bitspersample / 8));

    if (sp->additional_compression != LERC_ADD_COMPRESSION_NONE)
    {
        /* Usually large enough for the decompressed blob. */
        if (!LERCGrowCompressedBuffer(tif, sp,
                                      256 + (uint64_t)sp->uncompressed_size +
                                          sp->uncompressed_size / 3,
                                      module))
        {
            return 0;
        }
    }

    if (sp->additional_compression == LERC_ADD_COMPRESSION_DEFLATE)
    {
#ifdef LIBDEFLATE_SUPPORT
        enum libdeflate_result res;
        size_t lerc_data_sizet = 0;
        if (sp->libdeflate_dec == NULL)
        {
            sp->libdeflate_dec = libdeflate_alloc_decompressor();
            if (sp->libdeflate_dec == NULL)
            {
                TIFFErrorExtR(tif, module, "Cannot allocate decompressor");
                return 0;
            }
        }

        for (;;)
        {
            res = libdeflate_zlib_decompress(
                sp->libdeflate_dec, tif->tif_rawcp, (size_t)tif->tif_rawcc,
                sp->compressed_buffer, sp->compressed_size, &lerc_data_sizet);
            if (res != LIBDEFLATE_INSUFFICIENT_SPACE)
            {
                break;
            }
            const uint64_t next_size =
                LERCNextBlobBufferSize(sp->compressed_size, max_blob_size);
            if (next_size == 0)
            {
                break;
            }
            if (!LERCGrowCompressedBuffer(tif, sp, next_size, module))
            {
                return 0;
            }
        }
        if (res != LIBDEFLATE_SUCCESS)
        {
            TIFFErrorExtR(tif, module, "Decoding error at scanline %lu",
                          (unsigned long)tif->tif_dir.td_row);
            return 0;
        }
        lerc_data = (uint8_t *)sp->compressed_buffer;
        lerc_data_size = (unsigned int)lerc_data_sizet;
#else
        z_stream strm;
        int zlib_ret;

        memset(&strm, 0, sizeof(strm));
        strm.zalloc = NULL;
        strm.zfree = NULL;
        strm.opaque = NULL;
        zlib_ret = inflateInit(&strm);
        if (zlib_ret != Z_OK)
        {
            TIFFErrorExtR(tif, module, "inflateInit() failed");
            inflateEnd(&strm);
            return 0;
        }

        for (;;)
        {
            strm.avail_in = (uInt)tif->tif_rawcc;
            strm.next_in = tif->tif_rawcp;
            strm.avail_out = sp->compressed_size;
            strm.next_out = (Bytef *)sp->compressed_buffer;
            zlib_ret = inflate(&strm, Z_FINISH);
            if (zlib_ret == Z_STREAM_END ||
                (zlib_ret != Z_OK && zlib_ret != Z_BUF_ERROR) ||
                strm.avail_out != 0)
            {
                break;
            }
            /* The output buffer is full: start again with a larger one. */
            const uint64_t next_size =
                LERCNextBlobBufferSize(sp->compressed_size, max_blob_size);
            if (next_size == 0)
            {
                break;
            }
            if (!LERCGrowCompressedBuffer(tif, sp, next_size, module) ||
                inflateReset(&strm) != Z_OK)
            {
                inflateEnd(&strm);
                return 0;
            }
        }
        if (zlib_ret != Z_STREAM_END)
        {
            TIFFErrorExtR(tif, module, "inflate() failed");
            inflateEnd(&strm);
            return 0;
        }
        lerc_data = (uint8_t *)sp->compressed_buffer;
        lerc_data_size = sp->compressed_size - strm.avail_out;
        inflateEnd(&strm);
#endif
    }
    else if (sp->additional_compression == LERC_ADD_COMPRESSION_ZSTD)
    {
#ifdef ZSTD_SUPPORT
        size_t zstd_ret;
#if ZSTD_VERSION_NUMBER >= 10300
        const unsigned long long content_size =
            ZSTD_getFrameContentSize(tif->tif_rawcp, (size_t)tif->tif_rawcc);

        /* ZSTD_CONTENTSIZE_ERROR and ZSTD_CONTENTSIZE_UNKNOWN are defined
         * as 0ULL - 2 and 0ULL - 1, which the unsigned-integer-overflow
         * sanitizer reports; ~1ULL and ~0ULL are the same values. */
        if (content_size == ~1ULL)
        {
            TIFFErrorExtR(tif, module, "Invalid ZSTD frame");
            return 0;
        }
        const int size_known = content_size != ~0ULL;
#else
        /* zstd before 1.3.0 has only ZSTD_getDecompressedSize(), which
         * returns 0 for an unknown size or an invalid frame; the latter
         * ZSTD_decompress() reports below. */
        const unsigned long long content_size =
            ZSTD_getDecompressedSize(tif->tif_rawcp, (size_t)tif->tif_rawcc);
        const int size_known = content_size != 0;
#endif
        /* libtiff records the size in the frame; allow the largest valid
         * blob when another writer did not. */
        const uint64_t needed =
            size_known ? (uint64_t)content_size : max_blob_size;
        if (needed > max_blob_size)
        {
            TIFFErrorExtR(tif, module,
                          "ZSTD frame of %" PRIu64
                          " bytes is larger than a LERC blob of this "
                          "strip/tile can be",
                          needed);
            return 0;
        }
        if (!LERCGrowCompressedBuffer(tif, sp, needed, module))
        {
            return 0;
        }

        zstd_ret = ZSTD_decompress(sp->compressed_buffer, sp->compressed_size,
                                   tif->tif_rawcp, (size_t)tif->tif_rawcc);
        if (ZSTD_isError(zstd_ret))
        {
            TIFFErrorExtR(tif, module, "Error in ZSTD_decompress(): %s",
                          ZSTD_getErrorName(zstd_ret));
            return 0;
        }

        lerc_data = (uint8_t *)sp->compressed_buffer;
        lerc_data_size = (unsigned int)zstd_ret;
#else
        TIFFErrorExtR(tif, module, "ZSTD support missing");
        return 0;
#endif
    }
    else if (sp->additional_compression != LERC_ADD_COMPRESSION_NONE)
    {
        TIFFErrorExtR(tif, module, "Unhandled additional compression");
        return 0;
    }

    lerc_ret =
        lerc_getBlobInfo(lerc_data, lerc_data_size, infoArray, NULL, 11, 0);
    if (lerc_ret != 0)
    {
        TIFFErrorExtR(tif, module, "lerc_getBlobInfo() failed");
        return 0;
    }

    /* Info returned in infoArray is { version, dataType, nDim/nDepth, nCols,
        nRows, nBands, nValidPixels, blobSize,
        and starting with liblerc 3.0 nMasks,
        and starting with liblerc 4.0 nDepth, nUsesNoDataValue } */
    /* liblerc decodes every version it knows, and fails on the others,
     * so a version other than the one LercParameters records is only
     * worth noting, once per directory, when it is newer. */
    if (sp->lerc_version >= 0 && infoArray[0] > (unsigned)sp->lerc_version &&
        !sp->version_warned)
    {
        TIFFWarningExtR(tif, module,
                        "LERC blob version %u is newer than the LercParameters "
                        "version %d",
                        infoArray[0], sp->lerc_version);
        sp->version_warned = 1;
    }
    if (infoArray[1] != (unsigned)lerc_data_type)
    {
        TIFFErrorExtR(tif, module, "Unexpected dataType: %u. Expected: %d",
                      infoArray[1], lerc_data_type);
        return 0;
    }

    /* Values per pixel in the strile: all samples when contiguous, one
     * plane otherwise. */
    const unsigned nsamples = td->td_planarconfig == PLANARCONFIG_CONTIG
                                  ? (unsigned)td->td_samplesperpixel
                                  : 1U;
    const unsigned nFoundDims = infoArray[2];
    const unsigned nFoundBands = infoArray[5];

    /* The binary alpha written by libtiff's encoder: the alpha sample is
     * left out of the blob, and stored as its mask. */
    const int alpha_mask = LERCAlphaMaskCandidate(tif) &&
                           nFoundDims == td->td_samplesperpixel - 1U &&
                           nFoundBands == 1;

    /* Otherwise the blob holds the samples either pixel-interleaved (nDim
     * values per pixel, one band) or, with liblerc 3.0 or later, one band
     * per sample (nDim 1, nBands values per pixel). */
    unsigned expected_bands = 1;
    if (!alpha_mask)
    {
#if LERC_AT_LEAST_VERSION(3, 0, 0)
        const int band_sequential = nsamples > 1 && nFoundDims == 1;
        if (band_sequential)
        {
            expected_bands = nsamples;
        }
        else if (nFoundDims != nsamples)
        {
            if (nsamples > 1)
            {
                TIFFErrorExtR(tif, module,
                              "Unexpected nDim: %u. Expected: 1 or %u",
                              nFoundDims, nsamples);
            }
            else
            {
                TIFFErrorExtR(tif, module, "Unexpected nDim: %u. Expected: 1",
                              nFoundDims);
            }
            return 0;
        }
#else
        if (nFoundDims != nsamples)
        {
            TIFFErrorExtR(tif, module, "Unexpected nDim: %u. Expected: %u",
                          nFoundDims, nsamples);
            return 0;
        }
#endif
    }

    if (infoArray[3] != sp->segment_width)
    {
        TIFFErrorExtR(tif, module, "Unexpected nCols: %u. Expected: %u",
                      infoArray[3], sp->segment_width);
        return 0;
    }
    if (infoArray[4] != sp->segment_height)
    {
        TIFFErrorExtR(tif, module, "Unexpected nRows: %u. Expected: %u",
                      infoArray[4], sp->segment_height);
        return 0;
    }
    if (nFoundBands != expected_bands)
    {
        TIFFErrorExtR(tif, module, "Unexpected nBands: %u. Expected: %u",
                      nFoundBands, expected_bands);
        return 0;
    }
    if (infoArray[7] != lerc_data_size)
    {
        TIFFErrorExtR(tif, module, "Unexpected blobSize: %u. Expected: %u",
                      infoArray[7], lerc_data_size);
        return 0;
    }

    if (!LERCAllocateBuffers(tif, sp, module))
    {
        return 0;
    }

    /* Masks to request: the alpha mask, or the blob's validity masks. */
    unsigned nRequestedMasks = 0;
#if LERC_AT_LEAST_VERSION(3, 0, 0)
    const unsigned nFoundMasks = infoArray[8];
    if (nFoundMasks != 0 && nFoundMasks != 1 && nFoundMasks != nFoundBands)
    {
        TIFFErrorExtR(tif, module,
                      "Unexpected nFoundMasks: %u. Expected: 0, 1 or %u",
                      nFoundMasks, nFoundBands);
        return 0;
    }
    if (alpha_mask)
    {
        /* liblerc reports all pixels valid when the blob has no mask. */
        nRequestedMasks = 1;
    }
    else
    {
        /* liblerc refuses to decode a blob with masks without them. */
        nRequestedMasks = nFoundMasks;
    }
#else
    /* liblerc before 3.0 does not report whether the blob has a mask, but
     * fills the mask buffer (all valid without one) whenever it is given
     * one: always ask for it. */
    nRequestedMasks = 1;
#endif

    const unsigned nb_pixels =
        _TIFFMultiply32(tif, sp->segment_width, sp->segment_height, module);
    if (nb_pixels == 0)
    {
        return 0;
    }
    if (nRequestedMasks > 0 &&
        !LERCReserveMasks(tif, sp, (uint64_t)nb_pixels * nRequestedMasks,
                          module))
    {
        return 0;
    }

    /* A blob of one band per sample is decoded band after band into the
     * multiband staging, and interleaved below. */
    uint8_t *decode_buffer = sp->uncompressed_buffer;
    if (nFoundBands > 1)
    {
        unsigned int num_bytes_needed =
            _TIFFMultiply32(tif, nb_pixels, nsamples, module);
        if (num_bytes_needed == 0)
        {
            return 0;
        }
        num_bytes_needed =
            _TIFFMultiply32(tif, num_bytes_needed,
                            (uint32_t)(td->td_bitspersample / 8), module);
        if (num_bytes_needed == 0)
        {
            return 0;
        }
        if (sp->uncompressed_buffer_multiband_alloc < num_bytes_needed)
        {
            _TIFFfreeExt(tif, sp->uncompressed_buffer_multiband);
            sp->uncompressed_buffer_multiband =
                (uint8_t *)_TIFFmallocExt(tif, num_bytes_needed);
            if (!sp->uncompressed_buffer_multiband)
            {
                sp->uncompressed_buffer_multiband_alloc = 0;
                return 0;
            }
            sp->uncompressed_buffer_multiband_alloc = num_bytes_needed;
        }
        decode_buffer = sp->uncompressed_buffer_multiband;
    }

#if !LERC_AT_LEAST_VERSION(4, 0, 0)
    /* Only liblerc 4.0 and later report noData values, and decode them
     * with lerc_decode_4D(): libtiff built against an older liblerc can
     * still run with a newer one, which fills this entry. */
    if (infoArray[10] != 0)
    {
        TIFFErrorExtR(tif, module,
                      "LERC blob uses noData values, which need libtiff "
                      "built with liblerc 4.0 or later");
        return 0;
    }
#endif

#if LERC_AT_LEAST_VERSION(4, 0, 0)
    /* A blob with a noData value, used for pixels valid in some of their
     * samples only, needs lerc_decode_4D(), which reports the value of
     * each band. */
    uint8_t *nodata_used = NULL;
    double *nodata_values = NULL;
    if (infoArray[10] != 0)
    {
        nodata_used = (uint8_t *)_TIFFmallocExt(tif, (tmsize_t)nFoundBands);
        nodata_values = (double *)_TIFFCheckMalloc(
            tif, (tmsize_t)nFoundBands, (tmsize_t)sizeof(double), module);
        if (nodata_used == NULL || nodata_values == NULL)
        {
            TIFFErrorExtR(tif, module, "Cannot allocate buffer");
            _TIFFfreeExt(tif, nodata_used);
            _TIFFfreeExt(tif, nodata_values);
            return 0;
        }
        lerc_ret = lerc_decode_4D(
            lerc_data, lerc_data_size, (int)nRequestedMasks,
            nRequestedMasks > 0 ? sp->mask_buffer : NULL, (int)nFoundDims,
            (int)sp->segment_width, (int)sp->segment_height, (int)nFoundBands,
            (unsigned int)lerc_data_type, decode_buffer, nodata_used,
            nodata_values);
    }
    else
#endif
    {
        lerc_ret = lerc_decode(lerc_data, lerc_data_size,
#if LERC_AT_LEAST_VERSION(3, 0, 0)
                               (int)nRequestedMasks,
#endif
                               nRequestedMasks > 0 ? sp->mask_buffer : NULL,
                               (int)nFoundDims, (int)sp->segment_width,
                               (int)sp->segment_height, (int)nFoundBands,
                               (unsigned int)lerc_data_type, decode_buffer);
    }
    if (lerc_ret != 0)
    {
        TIFFErrorExtR(tif, module, "lerc_decode() failed");
#if LERC_AT_LEAST_VERSION(4, 0, 0)
        _TIFFfreeExt(tif, nodata_used);
        _TIFFfreeExt(tif, nodata_values);
#endif
        return 0;
    }

    if (nFoundBands > 1)
    {
        LERCInterleaveBands(sp->uncompressed_buffer,
                            sp->uncompressed_buffer_multiband, nb_pixels,
                            nsamples, (unsigned)(td->td_bitspersample / 8));
    }

    if (alpha_mask)
    {
        /* Interleave alpha mask with other samples. */
        const unsigned color_samples = td->td_samplesperpixel - 1U;
        const unsigned src_stride = color_samples;
        const unsigned dst_stride = td->td_samplesperpixel;
        unsigned i = nb_pixels;
        /* Operate from end to begin to be able to move in place */
        while (i > 0 && i > color_samples)
        {
            i--;
            sp->uncompressed_buffer[(size_t)i * dst_stride +
                                    td->td_samplesperpixel - 1] =
                (uint8_t)(255 * sp->mask_buffer[i]);
            memcpy(sp->uncompressed_buffer + (size_t)i * dst_stride,
                   sp->uncompressed_buffer + (size_t)i * src_stride,
                   src_stride);
            /* The encoder stores a transparent pixel only when its other
             * samples are 0; do not rely on liblerc to restore them. */
            if (sp->mask_buffer[i] == 0)
            {
                memset(sp->uncompressed_buffer + (size_t)i * dst_stride, 0,
                       src_stride);
            }
        }
        /* First pixels must use memmove due to overlapping areas */
        while (i > 0)
        {
            i--;
            sp->uncompressed_buffer[(size_t)i * dst_stride +
                                    td->td_samplesperpixel - 1] =
                (uint8_t)(255 * sp->mask_buffer[i]);
            memmove(sp->uncompressed_buffer + (size_t)i * dst_stride,
                    sp->uncompressed_buffer + (size_t)i * src_stride,
                    src_stride);
            if (sp->mask_buffer[i] == 0)
            {
                memset(sp->uncompressed_buffer + (size_t)i * dst_stride, 0,
                       src_stride);
            }
        }
    }
    else if (nRequestedMasks > 0)
    {
        LERCApplyMasks(tif, sp->uncompressed_buffer, sp->mask_buffer,
                       nRequestedMasks, nb_pixels, nsamples);
    }

#if LERC_AT_LEAST_VERSION(4, 0, 0)
    if (nodata_used != NULL)
    {
        LERCApplyNoData(tif, sp->uncompressed_buffer, nb_pixels, nsamples,
                        nFoundBands, nodata_used, nodata_values);
        _TIFFfreeExt(tif, nodata_used);
        _TIFFfreeExt(tif, nodata_values);
    }
#endif

    return 1;
}

/*
 * Decode a strip, tile or scanline.
 */
/**
 * @brief Copy the next decoded byte extent from LERC staging.
 * @ingroup libtiff_private_lerc
 *
 * Requires successful predecode and a nonnegative request. Checks staging
 * presence and remaining bounds, copies bytes and advances
 * uncompressed_offset. Rejection clears requested output and diagnoses. No
 * allocation, dependency decoding, client I/O or ownership transfer;
 * source/destination must not overlap.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[out] op Borrowed writable occ-byte destination, disjoint from
 * codec staging.
 * @param[in] occ Nonnegative decoded byte extent within remaining staging
 * data.
 * @param[in] s Unused sample-plane compatibility argument.
 * @return One after copy, zero on missing staging or overread request.
 */
static int LERCDecode(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s)
{
    static const char module[] = "LERCDecode";
    LERCState *sp = LERCDecoderState(tif);

    (void)s;
    assert(sp != NULL);
    if (sp->state != LSTATE_INIT_DECODE)
    {
        memset(op, 0, (size_t)occ);
        TIFFErrorExtR(tif, module,
                      "LERC codec state is not initialized for decoding");
        return 0;
    }

    if (sp->uncompressed_buffer == NULL)
    {
        memset(op, 0, (size_t)occ);
        TIFFErrorExtR(tif, module, "Uncompressed buffer not allocated");
        return 0;
    }

    if ((uint64_t)sp->uncompressed_offset + (uint64_t)occ >
        sp->uncompressed_size)
    {
        memset(op, 0, (size_t)occ);
        TIFFErrorExtR(tif, module, "Too many bytes read");
        return 0;
    }

    memcpy(op, sp->uncompressed_buffer + sp->uncompressed_offset, (size_t)occ);
    sp->uncompressed_offset += (unsigned int)occ;

    return 1;
}

/**
 * @brief Skip decoded rows of the current strip.
 * @ingroup libtiff_private_lerc
 *
 * LERCPreDecode() decodes the whole strip, so skipping rows only advances
 * uncompressed_offset by nrows scanlines. Rejects, with a diagnostic, a
 * skip when not decoding or past the decoded strip. Scanline access is for
 * strips only. Installed only on read-only handles (see TIFFInitLERC()).
 * No allocation, I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle after a successful
 * predecode; serialise access.
 * @param[in] nrows Rows to skip.
 * @return One after the skip, zero when not decoding or when it would pass
 * the end of the strip.
 */
static int LERCSeek(TIFF *tif, uint32_t nrows)
{
    static const char module[] = "LERCSeek";
    LERCState *sp = LERCDecoderState(tif);
    const uint64_t nbytes = (uint64_t)nrows * TIFFScanlineSize64(tif);

    assert(sp != NULL);
    if (sp->state != LSTATE_INIT_DECODE)
    {
        TIFFErrorExtR(tif, module,
                      "LERC codec state is not initialized for decoding");
        return 0;
    }
    if ((uint64_t)sp->uncompressed_offset + nbytes > sp->uncompressed_size)
    {
        TIFFErrorExtR(tif, module, "Seek past end of strip");
        return 0;
    }
    sp->uncompressed_offset += (unsigned int)nbytes;
    return 1;
}

/**
 * @brief Report whether the liblerc in use can write a Lerc2 codec version.
 * @ingroup libtiff_private_lerc
 *
 * Encodes one 8-bit pixel with that version into a local buffer: liblerc
 * refuses a version it does not know. liblerc allocates while encoding, so
 * this is called only when writing or selecting a version. No I/O, diagnostics
 * or state changes.
 *
 * @param[in] version Lerc2 codec version.
 * @return One when liblerc can write the version, zero otherwise.
 */
static int LERCCanWriteVersion(int version)
{
    const unsigned char pixel = 0;
    unsigned char blob[256];
    unsigned int written = 0;

    return lerc_encodeForVersion(&pixel, version, 1, 1, 1, 1, 1,
#if LERC_AT_LEAST_VERSION(3, 0, 0)
                                 0,
#endif
                                 NULL, 0.0, blob, sizeof(blob), &written) == 0;
}

#ifndef LERC_READ_ONLY

/**
 * @brief Report whether every blob of the image has several values per pixel.
 * @ingroup libtiff_private_lerc
 *
 * Lerc2 v2.2 and v2.3 store one value per pixel. A contiguous image of
 * several samples has such blobs in two cases only. Unassociated alpha, as
 * the second of two 8-bit samples, is stored as the LERC mask, or, with
 * liblerc 3.0 or later, as a band of its own when it cannot be the mask.
 * With liblerc 3.0 or later, floating-point data with NaN in some samples
 * of a pixel is stored as one band per sample, which depends on the data.
 * No allocation, I/O, diagnostics or state changes.
 *
 * @param[in] tif Non-NULL live LERC handle; only its directory is read.
 * @return One when every blob has several values per pixel, zero otherwise.
 */
static int LERCNeedsSeveralValuesPerPixel(TIFF *tif)
{
    const TIFFDirectory *td = &tif->tif_dir;

    if (td->td_planarconfig != PLANARCONFIG_CONTIG ||
        td->td_samplesperpixel <= 1)
    {
        return 0;
    }
    if (td->td_samplesperpixel == 2 && td->td_extrasamples > 0 &&
        td->td_sampleinfo &&
        td->td_sampleinfo[td->td_extrasamples - 1] == EXTRASAMPLE_UNASSALPHA &&
        td->td_sampleformat == SAMPLEFORMAT_UINT && td->td_bitspersample == 8)
    {
        return 0;
    }
#if LERC_AT_LEAST_VERSION(3, 0, 0)
    if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP)
    {
        return 0;
    }
#endif
    return 1;
}

/**
 * @brief Select LERC encode mode.
 * @ingroup libtiff_private_lerc
 *
 * Rejects, with a diagnostic, a sample type LERC cannot store, subsampled
 * YCbCr, a LercParameters version or additional compression that the
 * encoder cannot write, or version 2 or 3 for an image whose blobs always
 * have several values per pixel. The tags cannot change while writing, so
 * this is checked once per directory. Otherwise clears previous decode mode
 * bits and marks encoding without freeing reusable buffers. No allocation,
 * payload I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @return One when encoding is set up, zero on an unsupported sample
 * type, layout or LercParameters.
 */
static int LERCSetupEncode(TIFF *tif)
{
    static const char module[] = "LERCSetupEncode";
    LERCState *sp = LERCEncoderState(tif);

    assert(sp != NULL);

    if (!LERCCheckSampleType(tif, module) || !LERCCheckSubsampling(tif, module))
    {
        return 0;
    }

    /* LercParameters read from a file, or set through the API, are kept
     * with only a warning; they cannot be used for writing. */
    if (!LERCIsKnownVersion(sp->lerc_version))
    {
        TIFFErrorExtR(tif, module,
                      "Cannot write LercParameters version %d: not supported",
                      sp->lerc_version);
        return 0;
    }
    if (!LERCCanWriteVersion(sp->lerc_version))
    {
        TIFFErrorExtR(tif, module,
                      "Cannot write LercParameters version %d: not supported "
                      "by this liblerc",
                      sp->lerc_version);
        return 0;
    }
    if (!LERCIsSupportedAddCompression(sp->additional_compression))
    {
        TIFFErrorExtR(tif, module,
                      "Cannot write LercParameters additional compression "
                      "%d: not supported",
                      sp->additional_compression);
        return 0;
    }
    /* Lerc2 v2.2 and v2.3 store one value per pixel. When some striles
     * may still have one, LERCPostEncode() checks each. */
    if (sp->lerc_version < LERC_VERSION_2_4 &&
        LERCNeedsSeveralValuesPerPixel(tif))
    {
        TIFFErrorExtR(tif, module,
                      "Cannot write LercParameters version %d with %u samples "
                      "per pixel: it stores one value per pixel; use version "
                      "4 or later, or PlanarConfig separate",
                      sp->lerc_version,
                      (unsigned)tif->tif_dir.td_samplesperpixel);
        return 0;
    }
    if (sp->state & LSTATE_INIT_DECODE)
    {
        sp->state = 0;
    }

    sp->state |= LSTATE_INIT_ENCODE;

    return 1;
}

/*
 * Reset encoding state at the start of a strip.
 */
/**
 * @brief Validate LERC sample type and prepare full-strile input storage.
 * @ingroup libtiff_private_lerc
 *
 * Ensures encode mode, maps sample type and reserves buffers/masks through
 * SetupBuffers. Requires valid representable geometry and successful setup;
 * helper failures can invalidate old staging. No pixel I/O or caller
 * ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in] s Unused sample-plane compatibility argument.
 * @return One after preparation, zero on sample-type or buffer setup
 * failure.
 */
static int LERCPreEncode(TIFF *tif, uint16_t s)
{
    static const char module[] = "LERCPreEncode";
    LERCState *sp = LERCEncoderState(tif);

    (void)s;
    assert(sp != NULL);
    if (sp->state != LSTATE_INIT_ENCODE && !tif->tif_setupencode(tif))
    {
        tif->tif_flags &= ~TIFF_CODERSETUP;
        return 0;
    }

    /* Normally checked by the setup; the directory may have changed. */
    if (!LERCCheckSampleType(tif, module))
    {
        return 0;
    }

    if (!SetupBuffers(tif, sp, module))
    {
        return 0;
    }

    return 1;
}

/*
 * Encode a chunk of pixels.
 */
/**
 * @brief Stage the next LERC input bytes for later frame encoding.
 * @ingroup libtiff_private_lerc
 *
 * Requires successful preencode and nonnegative cc; a state not initialised
 * for encoding is diagnosed and rejected. Checks offset+cc
 * against decoded strile size, copies borrowed input and advances offset.
 * Does not compress until postencode; input remains unchanged. Rejection
 * diagnoses without copying. No client I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in] bp Borrowed readable cc-byte input copied synchronously; not
 * retained or modified.
 * @param[in] cc Nonnegative input byte extent within remaining staging
 * capacity.
 * @param[in] s Unused sample-plane compatibility argument.
 * @return One after staging, zero on wrong codec state or excess input
 * extent.
 */
static int LERCEncode(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    static const char module[] = "LERCEncode";
    LERCState *sp = LERCEncoderState(tif);

    (void)s;
    assert(sp != NULL);
    if (sp->state != LSTATE_INIT_ENCODE)
    {
        TIFFErrorExtR(tif, module,
                      "LERC codec state is not initialized for encoding");
        return 0;
    }

    if ((uint64_t)sp->uncompressed_offset + (uint64_t)cc >
        sp->uncompressed_size)
    {
        TIFFErrorExtR(tif, module, "Too many bytes written");
        return 0;
    }

    memcpy(sp->uncompressed_buffer + sp->uncompressed_offset, bp, (size_t)cc);
    sp->uncompressed_offset += (unsigned int)cc;

    return 1;
}

/*
 * Finish off an encoded strip by flushing it.
 */
#if LERC_AT_LEAST_VERSION(3, 0, 0)
/**
 * @brief Copy a staged strile's interleaved samples into one band per
 * sample.
 * @ingroup libtiff_private_lerc
 *
 * Grows the band-sequential staging buffer to hold @p nbands bands of
 * @p nb_pixels samples each, then copies sample j of pixel i from the
 * staging buffer to position i of band j. The byte-count products are
 * checked and an overflow is diagnosed. Failure to allocate the buffer
 * returns zero without a codec diagnostic (only _TIFFmallocExt()'s
 * memory-limit error, if a configured limit was exceeded).
 *
 * @param[in] tif Non-NULL live LERC handle being encoded.
 * @param[in,out] sp Non-NULL codec state whose staging buffer holds
 * @p nb_pixels pixels of @p nbands interleaved samples.
 * @param[in] nb_pixels Number of pixels in the strile; nonzero.
 * @param[in] nbands Samples per pixel in the staging buffer; nonzero.
 * @param[in] module Non-NULL module name for diagnostics.
 * @return One when the bands are copied, zero on overflow or allocation
 * failure.
 */
static int LERCSplitBands(TIFF *tif, LERCState *sp, unsigned nb_pixels,
                          unsigned nbands, const char *module)
{
    const unsigned sample_size = (unsigned)(tif->tif_dir.td_bitspersample / 8);
    unsigned int num_bytes_needed =
        _TIFFMultiply32(tif, nb_pixels, nbands, module);
    if (num_bytes_needed == 0)
    {
        return 0;
    }
    num_bytes_needed =
        _TIFFMultiply32(tif, num_bytes_needed, sample_size, module);
    if (num_bytes_needed == 0)
    {
        return 0;
    }
    if (sp->uncompressed_buffer_multiband_alloc < num_bytes_needed)
    {
        _TIFFfreeExt(tif, sp->uncompressed_buffer_multiband);
        sp->uncompressed_buffer_multiband =
            (uint8_t *)_TIFFmallocExt(tif, num_bytes_needed);
        if (!sp->uncompressed_buffer_multiband)
        {
            sp->uncompressed_buffer_multiband_alloc = 0;
            return 0;
        }
        sp->uncompressed_buffer_multiband_alloc = num_bytes_needed;
    }
    for (unsigned i = 0; i < nb_pixels; i++)
    {
        for (unsigned j = 0; j < nbands; j++)
        {
            memcpy(sp->uncompressed_buffer_multiband +
                       ((size_t)j * nb_pixels + i) * sample_size,
                   sp->uncompressed_buffer +
                       ((size_t)i * nbands + j) * sample_size,
                   sample_size);
        }
    }
    return 1;
}
#endif

/**
 * @brief Encode a fully staged LERC strile and flush optional secondary
 * compression.
 * @ingroup libtiff_private_lerc
 *
 * A state not initialised for encoding is diagnosed and rejected. Requires
 * exact staged byte count, valid scalar/geometry arithmetic and
 * suitable masks; pixel-count and multiband byte-count products are checked
 * and an overflow is diagnosed. Compacts binary unassociated alpha into
 * validity masks or detects floating NaNs; per-band NaN masks require supported
 * LERC versions. With Lerc2 v2.2 and v2.3, two 8-bit samples whose second is
 * alpha that cannot be the mask are stored as one band per sample with
 * liblerc 3.0 or later, and refused without it. Can allocate
 * multiband/compressed storage, mutate staging, encode the selected
 * version/error tolerance, then optionally compress with Deflate/ZSTD.
 * Temporarily replaces tif_rawdata and tif_rawdatasize with the codec buffer
 * and its size during flush and restores both afterward; rawcp can still refer
 * into codec staging until reset. Dependency/validation/I/O errors diagnose
 * where handled and can leave changed buffers, metadata or file bytes; no
 * rollback, IFD persistence or durability guarantee. Failure to allocate the
 * compressed or multiband staging buffer returns zero without a codec
 * diagnostic (only _TIFFmallocExt()'s memory-limit error, if a configured limit
 * was exceeded). Caller input had already been copied; no ownership transfer.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @return One after encoding and payload flush, zero on wrong codec state or
 * detected extent/mask/allocation/dependency/I/O failure.
 */
static int LERCPostEncode(TIFF *tif)
{
    lerc_status lerc_ret;
    static const char module[] = "LERCPostEncode";
    LERCState *sp = LERCEncoderState(tif);
    unsigned int numBytesWritten = 0;
    TIFFDirectory *td = &tif->tif_dir;
    int use_mask = 0;
    unsigned dst_nbands = td->td_samplesperpixel;

    if (sp->state != LSTATE_INIT_ENCODE)
    {
        TIFFErrorExtR(tif, module,
                      "LERC codec state is not initialized for encoding");
        return 0;
    }

    if (sp->uncompressed_offset != sp->uncompressed_size)
    {
        TIFFErrorExtR(tif, module, "Unexpected number of bytes in the buffer");
        return 0;
    }

    int mask_count = 1;
    const unsigned nb_pixels =
        _TIFFMultiply32(tif, sp->segment_width, sp->segment_height, module);
    if (nb_pixels == 0)
    {
        return 0;
    }

    /* Extract alpha mask (if containing only 0 and 255 values, */
    /* and compact array of regular bands */
    if (LERCAlphaMaskCandidate(tif))
    {
        const unsigned dst_stride =
            (unsigned int)((td->td_samplesperpixel - 1) *
                           (td->td_bitspersample / 8));
        const unsigned src_stride =
            (unsigned int)(td->td_samplesperpixel * (td->td_bitspersample / 8));
        unsigned i = 0;

        /* The mask cannot hold the other samples of a pixel whose alpha
         * is 0, so use it only when they are 0, as the decoder restores
         * them: storing the image is then still lossless. */
        use_mask = 1;
        for (i = 0; i < nb_pixels && use_mask; i++)
        {
            const uint8_t *pixel =
                sp->uncompressed_buffer + (size_t)i * src_stride;
            const int v = pixel[td->td_samplesperpixel - 1];
            if (v == 0)
            {
                for (int j = 0; j < td->td_samplesperpixel - 1; j++)
                {
                    if (pixel[j] != 0)
                    {
                        use_mask = 0;
                        break;
                    }
                }
            }
            else if (v != 255)
            {
                use_mask = 0;
            }
        }

        if (use_mask)
        {
            dst_nbands--;
            /* First pixels must use memmove due to overlapping areas */
            for (i = 0; i < dst_nbands && i < nb_pixels; i++)
            {
                memmove(sp->uncompressed_buffer + (size_t)i * dst_stride,
                        sp->uncompressed_buffer + (size_t)i * src_stride,
                        dst_stride);
                sp->mask_buffer[i] =
                    sp->uncompressed_buffer[(size_t)i * src_stride +
                                            td->td_samplesperpixel - 1];
            }
            for (; i < nb_pixels; i++)
            {
                memcpy(sp->uncompressed_buffer + (size_t)i * dst_stride,
                       sp->uncompressed_buffer + (size_t)i * src_stride,
                       dst_stride);
                sp->mask_buffer[i] =
                    sp->uncompressed_buffer[(size_t)i * src_stride +
                                            td->td_samplesperpixel - 1];
            }
        }
    }
    else if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP &&
             (td->td_bitspersample == 32 || td->td_bitspersample == 64))
    {
        /* Check for NaN values */
        unsigned i;
        if (td->td_bitspersample == 32)
        {
            if (td->td_planarconfig == PLANARCONFIG_CONTIG && dst_nbands > 1)
            {
                unsigned k = 0;
                for (i = 0; i < nb_pixels; i++)
                {
                    int count_nan = 0;
                    for (int j = 0; j < td->td_samplesperpixel; ++j)
                    {
                        const float val = TIFF_ALIGNED_CAST(
                            float *, sp->uncompressed_buffer)[k];
                        ++k;
                        if (isnan(val))
                        {
                            ++count_nan;
                        }
                    }
                    if (count_nan > 0)
                    {
                        use_mask = 1;
                        if (count_nan < td->td_samplesperpixel)
                        {
                            mask_count = td->td_samplesperpixel;
                            break;
                        }
                    }
                }
            }
            else
            {
                for (i = 0; i < nb_pixels; i++)
                {
                    const float val =
                        TIFF_ALIGNED_CAST(float *, sp->uncompressed_buffer)[i];
                    if (isnan(val))
                    {
                        use_mask = 1;
                        break;
                    }
                }
            }
        }
        else
        {
            if (td->td_planarconfig == PLANARCONFIG_CONTIG && dst_nbands > 1)
            {
                unsigned k = 0;
                for (i = 0; i < nb_pixels; i++)
                {
                    int count_nan = 0;
                    for (int j = 0; j < td->td_samplesperpixel; ++j)
                    {
                        const double val = TIFF_ALIGNED_CAST(
                            double *, sp->uncompressed_buffer)[k];
                        ++k;
                        if (isnan(val))
                        {
                            ++count_nan;
                        }
                    }
                    if (count_nan > 0)
                    {
                        use_mask = 1;
                        if (count_nan < td->td_samplesperpixel)
                        {
                            mask_count = td->td_samplesperpixel;
                            break;
                        }
                    }
                }
            }
            else
            {
                for (i = 0; i < nb_pixels; i++)
                {
                    const double val =
                        TIFF_ALIGNED_CAST(double *, sp->uncompressed_buffer)[i];
                    if (isnan(val))
                    {
                        use_mask = 1;
                        break;
                    }
                }
            }
        }

        if (use_mask)
        {
            if (mask_count > 1)
            {
#if LERC_AT_LEAST_VERSION(3, 0, 0)
                unsigned int num_bytes_needed =
                    _TIFFMultiply32(tif, nb_pixels, dst_nbands, module);
                if (num_bytes_needed == 0)
                {
                    return 0;
                }
                num_bytes_needed = _TIFFMultiply32(
                    tif, num_bytes_needed, (uint32_t)(td->td_bitspersample / 8),
                    module);
                if (num_bytes_needed == 0)
                {
                    return 0;
                }
                if (sp->uncompressed_buffer_multiband_alloc < num_bytes_needed)
                {
                    _TIFFfreeExt(tif, sp->uncompressed_buffer_multiband);
                    sp->uncompressed_buffer_multiband =
                        (uint8_t *)_TIFFmallocExt(tif, num_bytes_needed);
                    if (!sp->uncompressed_buffer_multiband)
                    {
                        sp->uncompressed_buffer_multiband_alloc = 0;
                        return 0;
                    }
                    sp->uncompressed_buffer_multiband_alloc = num_bytes_needed;
                }

                unsigned k = 0;
                if (td->td_bitspersample == 32)
                {
                    for (i = 0; i < nb_pixels; i++)
                    {
                        for (int j = 0; j < td->td_samplesperpixel; ++j)
                        {
                            const float val = TIFF_ALIGNED_CAST(
                                float *, sp->uncompressed_buffer)[k];
                            TIFF_ALIGNED_CAST(float *,
                                              sp->uncompressed_buffer_multiband)
                            [i + (unsigned int)j * nb_pixels] = val;
                            ++k;
                            sp->mask_buffer[i + (unsigned int)j * nb_pixels] =
                                !isnan(val) ? 255 : 0;
                        }
                    }
                }
                else
                {
                    for (i = 0; i < nb_pixels; i++)
                    {
                        for (int j = 0; j < td->td_samplesperpixel; ++j)
                        {
                            const double val = TIFF_ALIGNED_CAST(
                                double *, sp->uncompressed_buffer)[k];
                            TIFF_ALIGNED_CAST(double *,
                                              sp->uncompressed_buffer_multiband)
                            [i + (unsigned int)j * nb_pixels] = val;
                            ++k;
                            sp->mask_buffer[i + (unsigned int)j * nb_pixels] =
                                !isnan(val) ? 255 : 0;
                        }
                    }
                }
#else
                TIFFErrorExtR(tif, module,
                              "lerc_encode() would need to create one mask per "
                              "sample, but this requires liblerc >= 3.0");
                return 0;
#endif
            }
            else if (td->td_planarconfig == PLANARCONFIG_CONTIG &&
                     dst_nbands > 1)
            {
                if (td->td_bitspersample == 32)
                {
                    for (i = 0; i < nb_pixels; i++)
                    {
                        const float val = TIFF_ALIGNED_CAST(
                            float *,
                            sp->uncompressed_buffer)[(size_t)i * dst_nbands];
                        sp->mask_buffer[i] = !isnan(val) ? 255 : 0;
                    }
                }
                else
                {
                    for (i = 0; i < nb_pixels; i++)
                    {
                        const double val = TIFF_ALIGNED_CAST(
                            double *,
                            sp->uncompressed_buffer)[(size_t)i * dst_nbands];
                        sp->mask_buffer[i] = !isnan(val) ? 255 : 0;
                    }
                }
            }
            else
            {
                if (td->td_bitspersample == 32)
                {
                    for (i = 0; i < nb_pixels; i++)
                    {
                        const float val = TIFF_ALIGNED_CAST(
                            float *, sp->uncompressed_buffer)[i];
                        sp->mask_buffer[i] = !isnan(val) ? 255 : 0;
                    }
                }
                else
                {
                    for (i = 0; i < nb_pixels; i++)
                    {
                        const double val = TIFF_ALIGNED_CAST(
                            double *, sp->uncompressed_buffer)[i];
                        sp->mask_buffer[i] = !isnan(val) ? 255 : 0;
                    }
                }
            }
        }
    }

    /* Size the blob buffer for this blob's layout: its header and masks
     * can exceed the uncompressed size of a small strile with many
     * samples. */
    unsigned blob_bands = 1;
    unsigned blob_depth =
        td->td_planarconfig == PLANARCONFIG_CONTIG ? dst_nbands : 1;
#if LERC_AT_LEAST_VERSION(3, 0, 0)
    int split_bands = 0;
    if (mask_count > 1)
    {
        blob_bands = dst_nbands;
        blob_depth = 1;
    }
    else if (sp->lerc_version < LERC_VERSION_2_4 && blob_depth > 1 &&
             LERCAlphaMaskCandidate(tif))
    {
        /* Lerc2 v2.2 and v2.3 store one value per pixel, and the alpha
         * could not be the mask: store the two samples as one band each,
         * without a mask, to keep the samples.  The decoder reads such
         * blobs with liblerc 3.0 or later; earlier libtiff releases
         * refuse them.  Floating-point data is not stored this way:
         * without masks that differ between its bands, those releases
         * would read the blob as interleaved samples. */
        if (!LERCSplitBands(tif, sp, nb_pixels, dst_nbands, module))
        {
            return 0;
        }
        split_bands = 1;
        blob_bands = dst_nbands;
        blob_depth = 1;
    }
#endif
    /* Lerc2 v2.2 and v2.3 store one value per pixel. Whether this strile
     * needs more depends on the masks chosen above. */
    if (sp->lerc_version < LERC_VERSION_2_4 && blob_depth > 1)
    {
        TIFFErrorExtR(tif, module,
                      "Cannot write this strip/tile with LercParameters "
                      "version %d: it stores one value per pixel, and the "
                      "strip/tile needs %u",
                      sp->lerc_version, blob_depth);
        return 0;
    }
    const uint64_t max_blob_size =
        LERCMaxBlobSize(nb_pixels, blob_bands, blob_depth,
                        (unsigned)(td->td_bitspersample / 8));
    if (max_blob_size > UINT_MAX)
    {
        TIFFErrorExtR(tif, module, "Too large strip/tile for LERC");
        return 0;
    }
    const unsigned int estimated_compressed_size = (unsigned int)max_blob_size;

    if (sp->compressed_size < estimated_compressed_size)
    {
        _TIFFfreeExt(tif, sp->compressed_buffer);
        sp->compressed_buffer = _TIFFmallocExt(tif, estimated_compressed_size);
        if (!sp->compressed_buffer)
        {
            sp->compressed_size = 0;
            return 0;
        }
        sp->compressed_size = estimated_compressed_size;
    }

#if LERC_AT_LEAST_VERSION(3, 0, 0)
    if (mask_count > 1 || split_bands)
    {
        lerc_ret = lerc_encodeForVersion(
            sp->uncompressed_buffer_multiband, sp->lerc_version,
            (unsigned int)GetLercDataType(tif), 1, (int)sp->segment_width,
            (int)sp->segment_height, (int)dst_nbands,
            split_bands ? 0 : (int)dst_nbands,
            split_bands ? NULL : sp->mask_buffer, sp->maxzerror,
            (unsigned char *)sp->compressed_buffer, sp->compressed_size,
            &numBytesWritten);
    }
    else
#endif
    {
        lerc_ret = lerc_encodeForVersion(
            sp->uncompressed_buffer, sp->lerc_version,
            (unsigned int)GetLercDataType(tif),
            (int)(td->td_planarconfig == PLANARCONFIG_CONTIG ? dst_nbands : 1),
            (int)sp->segment_width, (int)sp->segment_height, 1,
#if LERC_AT_LEAST_VERSION(3, 0, 0)
            use_mask ? 1 : 0,
#endif
            use_mask ? sp->mask_buffer : NULL, sp->maxzerror,
            (unsigned char *)sp->compressed_buffer, sp->compressed_size,
            &numBytesWritten);
    }
    if (lerc_ret != 0)
    {
        TIFFErrorExtR(tif, module, "lerc_encode() failed");
        return 0;
    }

    if (sp->additional_compression == LERC_ADD_COMPRESSION_DEFLATE)
    {
#ifdef LIBDEFLATE_SUPPORT
        if (sp->libdeflate_enc == NULL)
        {
            /* To get results as good as zlib, we ask for an extra */
            /* level of compression */
            sp->libdeflate_enc = libdeflate_alloc_compressor(
                sp->zipquality == Z_DEFAULT_COMPRESSION ? 7
                : sp->zipquality >= 6 && sp->zipquality <= 9
                    ? sp->zipquality + 1
                    : sp->zipquality);
            if (sp->libdeflate_enc == NULL)
            {
                TIFFErrorExtR(tif, module, "Cannot allocate compressor");
                return 0;
            }
        }

        /* The staged samples have been encoded, so the staging buffer
         * takes the compressed blob, which can be larger than the strile. */
        if (!LERCGrowUncompressedBuffer(
                tif, sp,
                libdeflate_zlib_compress_bound(sp->libdeflate_enc,
                                               numBytesWritten),
                module))
        {
            return 0;
        }

        tif->tif_rawcc = (tmsize_t)libdeflate_zlib_compress(
            sp->libdeflate_enc, sp->compressed_buffer, numBytesWritten,
            sp->uncompressed_buffer, sp->uncompressed_alloc);

        if (tif->tif_rawcc == 0)
        {
            TIFFErrorExtR(tif, module, "Encoder error at scanline %lu",
                          (unsigned long)tif->tif_dir.td_row);
            return 0;
        }
#else
        z_stream strm;
        int zlib_ret;
        int cappedQuality = sp->zipquality;
        if (cappedQuality > Z_BEST_COMPRESSION)
        {
            cappedQuality = Z_BEST_COMPRESSION;
        }

        memset(&strm, 0, sizeof(strm));
        strm.zalloc = NULL;
        strm.zfree = NULL;
        strm.opaque = NULL;
        zlib_ret = deflateInit(&strm, cappedQuality);
        if (zlib_ret != Z_OK)
        {
            TIFFErrorExtR(tif, module, "deflateInit() failed");
            return 0;
        }
        /* The staged samples have been encoded, so the staging buffer
         * takes the compressed blob, which can be larger than the strile. */
        if (!LERCGrowUncompressedBuffer(
                tif, sp, deflateBound(&strm, numBytesWritten), module))
        {
            deflateEnd(&strm);
            return 0;
        }

        strm.avail_in = numBytesWritten;
        strm.next_in = (Bytef *)sp->compressed_buffer;
        strm.avail_out = sp->uncompressed_alloc;
        strm.next_out = sp->uncompressed_buffer;
        zlib_ret = deflate(&strm, Z_FINISH);
        if (zlib_ret == Z_STREAM_END)
        {
            tif->tif_rawcc = sp->uncompressed_alloc - strm.avail_out;
        }
        deflateEnd(&strm);
        if (zlib_ret != Z_STREAM_END)
        {
            TIFFErrorExtR(tif, module, "deflate() failed");
            return 0;
        }
#endif
        {
            int ret;
            uint8_t *tif_rawdata_backup = tif->tif_rawdata;
            tmsize_t tif_rawdatasize_backup = tif->tif_rawdatasize;
            tif->tif_rawdatasize = (tmsize_t)sp->uncompressed_alloc;
            tif->tif_rawdata = sp->uncompressed_buffer;
            ret = TIFFFlushData1(tif);
            tif->tif_rawdatasize = tif_rawdatasize_backup;
            tif->tif_rawdata = tif_rawdata_backup;
            if (!ret)
            {
                return 0;
            }
        }
    }
    else if (sp->additional_compression == LERC_ADD_COMPRESSION_ZSTD)
    {
#ifdef ZSTD_SUPPORT
        /* The staged samples have been encoded, so the staging buffer
         * takes the compressed blob, which can be larger than the strile. */
        if (!LERCGrowUncompressedBuffer(
                tif, sp, ZSTD_compressBound(numBytesWritten), module))
        {
            return 0;
        }
        size_t zstd_ret = ZSTD_compress(
            sp->uncompressed_buffer, sp->uncompressed_alloc,
            sp->compressed_buffer, numBytesWritten, sp->zstd_compress_level);
        if (ZSTD_isError(zstd_ret))
        {
            TIFFErrorExtR(tif, module, "Error in ZSTD_compress(): %s",
                          ZSTD_getErrorName(zstd_ret));
            return 0;
        }

        {
            int ret;
            uint8_t *tif_rawdata_backup = tif->tif_rawdata;
            tmsize_t tif_rawdatasize_backup = tif->tif_rawdatasize;
            tif->tif_rawdatasize = (tmsize_t)sp->uncompressed_alloc;
            tif->tif_rawdata = sp->uncompressed_buffer;
            tif->tif_rawcc = (tmsize_t)zstd_ret;
            ret = TIFFFlushData1(tif);
            tif->tif_rawdatasize = tif_rawdatasize_backup;
            tif->tif_rawdata = tif_rawdata_backup;
            if (!ret)
            {
                return 0;
            }
        }
#else
        TIFFErrorExtR(tif, module, "ZSTD support missing");
        return 0;
#endif
    }
    else if (sp->additional_compression != LERC_ADD_COMPRESSION_NONE)
    {
        TIFFErrorExtR(tif, module, "Unhandled additional compression");
        return 0;
    }
    else
    {
        int ret;
        uint8_t *tif_rawdata_backup = tif->tif_rawdata;
        tmsize_t tif_rawdatasize_backup = tif->tif_rawdatasize;
        tif->tif_rawdatasize = (tmsize_t)sp->compressed_size;
        tif->tif_rawdata = (uint8_t *)sp->compressed_buffer;
        tif->tif_rawcc = numBytesWritten;
        ret = TIFFFlushData1(tif);
        tif->tif_rawdatasize = tif_rawdatasize_backup;
        tif->tif_rawdata = tif_rawdata_backup;
        if (!ret)
        {
            return 0;
        }
    }

    return 1;
}

#endif /* LERC_READ_ONLY */

/**
 * @brief Release LERC staging masks secondary compressors and outer state.
 * @ingroup libtiff_private_lerc
 *
 * Restores saved tag hooks, frees sample/multiband/compressed/mask Ext
 * allocations and optional libdeflate objects, frees outer state, clears
 * tif_data and resets compression methods. Invalidates all codec-owned
 * views. Does not encode or flush pending staging, close the borrowed
 * handle or return status.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 */
static void LERCCleanup(TIFF *tif)
{
    LERCState *sp = GetLERCState(tif);

    assert(sp != NULL);

    tif->tif_tagmethods.vgetfield = sp->vgetparent;
    tif->tif_tagmethods.vsetfield = sp->vsetparent;

    _TIFFfreeExt(tif, sp->uncompressed_buffer);
    _TIFFfreeExt(tif, sp->uncompressed_buffer_multiband);
    _TIFFfreeExt(tif, sp->compressed_buffer);
    _TIFFfreeExt(tif, sp->mask_buffer);

#ifdef LIBDEFLATE_SUPPORT
    if (sp->libdeflate_dec)
    {
        libdeflate_free_decompressor(sp->libdeflate_dec);
    }
    if (sp->libdeflate_enc)
    {
        libdeflate_free_compressor(sp->libdeflate_enc);
    }
#endif

    _TIFFfreeExt(tif, sp);
    tif->tif_data = NULL;

    _TIFFSetDefaultCompressionState(tif);
}

/**
 * @brief Define LERC parameters error tolerance version and
 * secondary-compression tags.
 * @ingroup libtiff_private_lerc
 *
 * Immutable library-lifetime metadata merged into a handle; no caller
 * ownership transfer.
 */
static const TIFFField LERCFields[] = {
    {TIFFTAG_LERC_PARAMETERS, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_LONG, 0,
     TIFF_SETGET_C32_UINT32, FIELD_CUSTOM, FALSE, TRUE, "LercParameters", NULL},
    {TIFFTAG_LERC_MAXZERROR, 0, 0, TIFF_ANY, 0, TIFF_SETGET_DOUBLE,
     FIELD_PSEUDO, TRUE, FALSE, "LercMaximumError", NULL},
    {TIFFTAG_LERC_VERSION, 0, 0, TIFF_ANY, 0, TIFF_SETGET_UINT32, FIELD_PSEUDO,
     FALSE, FALSE, "LercVersion", NULL},
    {TIFFTAG_LERC_ADD_COMPRESSION, 0, 0, TIFF_ANY, 0, TIFF_SETGET_UINT32,
     FIELD_PSEUDO, FALSE, FALSE, "LercAdditionalCompression", NULL},
    {TIFFTAG_ZSTD_LEVEL, 0, 0, TIFF_ANY, 0, TIFF_SETGET_INT, FIELD_PSEUDO, TRUE,
     FALSE, "ZSTD zstd_compress_level", NULL},
    {TIFFTAG_ZIPQUALITY, 0, 0, TIFF_ANY, 0, TIFF_SETGET_INT, FIELD_PSEUDO, TRUE,
     FALSE, "", NULL},
};

/**
 * @brief Forward a variadic assignment directly to the saved parent setter.
 * @ingroup libtiff_private_lerc
 *
 * Constructs a va_list and synchronously calls vsetparent, then ends the
 * list. Used to store LERC_PARAMETERS without recursive codec dispatch.
 * Tag-specific promotion, ownership and side effects follow the parent
 * setter; see @ref tag_arguments. No independent payload I/O.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in] tag Codec pseudo-tag/custom tag or delegated identifier.
 * @param[in] ... Promoted tag-specific values/pointers required by the
 * saved parent setter; consumed synchronously.
 * @return Saved parent setter status.
 */
static int LERCVSetFieldBase(TIFF *tif, uint32_t tag, ...)
{
    LERCState *sp = GetLERCState(tif);
    int ret;
    va_list ap;
    va_start(ap, tag);
    ret = (*sp->vsetparent)(tif, tag, ap);
    va_end(ap);
    return ret;
}

/**
 * @brief Set LERC version error tolerance or secondary-compression controls.
 * @ingroup libtiff_private_lerc
 *
 * LERC_PARAMETERS consumes int count then int*; a count below two is
 * rejected, otherwise it caches version/backend and delegates custom-array
 * storage; an unsupported version or additional compression is kept
 * with a warning, so that a file carrying it stays readable, and
 * LERCSetupEncode() refuses to write with it. MAXZERROR
 * consumes double and rejects NaN, negative and infinite values, keeping
 * the previous value. VERSION and ADD_COMPRESSION
 * consume int, validate supported values, cache and update the two-entry
 * custom tag through the parent. ZSTD_LEVEL (ZSTD_SUPPORT builds only;
 * otherwise delegated to the parent setter) consumes int and stores
 * out-of-range values with a warning, as tif_zstd.c does (libzstd clamps
 * the level itself). ZIPQUALITY consumes int and validates it before
 * storing it, so a rejected value leaves the previous quality in effect; on
 * every accepted assignment it frees any cached libdeflate compressor. Other
 * tags delegate. State/custom-tag allocation changes can survive failure;
 * borrowed input arrays are consumed/copied through the parent contract.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in] tag Codec pseudo-tag/custom tag or delegated identifier.
 * @param[in,out] ap Live tag-specific va_list consumed synchronously; not
 * retained.
 * @return One on accepted pseudo-tag assignment, zero on explicit
 * validation or parent storage failure, otherwise delegated status.
 */
static int LERCVSetField(TIFF *tif, uint32_t tag, va_list ap)
{
    static const char module[] = "LERCVSetField";
    LERCState *sp = GetLERCState(tif);

    switch (tag)
    {
        case TIFFTAG_LERC_PARAMETERS:
        {
            uint32_t count = (uint32_t)va_arg(ap, int);
            int *params = va_arg(ap, int *);
            if (count < 2)
            {
                TIFFErrorExtR(tif, module,
                              "Invalid count for LercParameters: %u", count);
                return 0;
            }
            /* The values may come from a file being read, so an unknown
             * value is kept with a warning, to leave the file readable;
             * LERCSetupEncode() refuses to write with it. */
            if (!LERCIsKnownVersion(params[0]))
            {
                TIFFWarningExtR(tif, module,
                                "Unsupported LercParameters version %d",
                                params[0]);
            }
            if (!LERCIsSupportedAddCompression(params[1]))
            {
                TIFFWarningExtR(
                    tif, module,
                    "Unsupported LercParameters additional compression %d",
                    params[1]);
            }
            sp->lerc_version = params[0];
            sp->additional_compression = params[1];
            return LERCVSetFieldBase(tif, TIFFTAG_LERC_PARAMETERS, count,
                                     params);
        }
        case TIFFTAG_LERC_MAXZERROR:
        {
            const double maxzerror = va_arg(ap, double);
            /* NaN or infinity makes liblerc encode every sample as the
             * first value, and a negative value makes it fail. */
            if (!(maxzerror >= 0.0) || isinf(maxzerror))
            {
                TIFFErrorExtR(tif, module,
                              "Invalid value for LercMaximumError: %g",
                              maxzerror);
                return 0;
            }
            sp->maxzerror = maxzerror;
            return 1;
        }
        case TIFFTAG_LERC_VERSION:
        {
            int params[2] = {0, 0};
            int version = va_arg(ap, int);
            if (!LERCIsKnownVersion(version))
            {
                TIFFErrorExtR(tif, module, "Invalid value for LercVersion: %d",
                              version);
                return 0;
            }
            if (!LERCCanWriteVersion(version))
            {
                TIFFErrorExtR(tif, module,
                              "LercVersion %d is not supported by this liblerc",
                              version);
                return 0;
            }
            sp->lerc_version = version;
            params[0] = sp->lerc_version;
            params[1] = sp->additional_compression;
            return LERCVSetFieldBase(tif, TIFFTAG_LERC_PARAMETERS, 2, params);
        }
        case TIFFTAG_LERC_ADD_COMPRESSION:
        {
            int params[2] = {0, 0};
            int additional_compression = va_arg(ap, int);
#ifndef ZSTD_SUPPORT
            if (additional_compression == LERC_ADD_COMPRESSION_ZSTD)
            {
                TIFFErrorExtR(tif, module,
                              "LERC_ZSTD requested, but ZSTD not available");
                return 0;
            }
#endif
            if (!LERCIsSupportedAddCompression(additional_compression))
            {
                TIFFErrorExtR(tif, module,
                              "Invalid value for LercAdditionalCompression: %d",
                              additional_compression);
                return 0;
            }
            sp->additional_compression = additional_compression;
            params[0] = sp->lerc_version;
            params[1] = sp->additional_compression;
            return LERCVSetFieldBase(tif, TIFFTAG_LERC_PARAMETERS, 2, params);
        }
#ifdef ZSTD_SUPPORT
        case TIFFTAG_ZSTD_LEVEL:
        {
            sp->zstd_compress_level = (int)va_arg(ap, int);
            if (sp->zstd_compress_level <= 0 ||
                sp->zstd_compress_level > ZSTD_maxCLevel())
            {
                TIFFWarningExtR(tif, module,
                                "ZSTD_LEVEL should be between 1 and %d",
                                ZSTD_maxCLevel());
            }
            return 1;
        }
#endif
        case TIFFTAG_ZIPQUALITY:
        {
            int zipquality = (int)va_arg(ap, int);
            if (zipquality < Z_DEFAULT_COMPRESSION ||
                zipquality > LIBDEFLATE_MAX_COMPRESSION_LEVEL)
            {
                TIFFErrorExtR(
                    tif, module,
                    "Invalid ZipQuality value. Should be in [-1,%d] range",
                    LIBDEFLATE_MAX_COMPRESSION_LEVEL);
                return 0;
            }
            sp->zipquality = zipquality;

#ifdef LIBDEFLATE_SUPPORT
            if (sp->libdeflate_enc)
            {
                libdeflate_free_compressor(sp->libdeflate_enc);
                sp->libdeflate_enc = NULL;
            }
#endif

            return (1);
        }
        default:
            return (*sp->vsetparent)(tif, tag, ap);
    }
    /*NOTREACHED*/
}

/**
 * @brief Retrieve cached LERC controls or delegate another tag query.
 * @ingroup libtiff_private_lerc
 *
 * MAXZERROR consumes non-NULL double*; VERSION, ADD_COMPRESSION, ZSTD_LEVEL
 * and ZIPQUALITY consume non-NULL int*. ZSTD_LEVEL returns the cached level
 * even in builds without ZSTD_SUPPORT, where the setter delegates it.
 * LERC_PARAMETERS and other tags follow parent variadic contracts, including
 * borrowed custom-array lifetime. No output allocation or ownership transfer
 * for scalar pseudo-tags.
 *
 * @param[in,out] tif Non-NULL live LERC handle with valid current
 * geometry/state; serialise access.
 * @param[in] tag Codec pseudo-tag/custom tag or delegated identifier.
 * @param[in,out] ap Live tag-specific va_list consumed synchronously; not
 * retained.
 * @return One for scalar retrieval, otherwise parent getter status.
 */
static int LERCVGetField(TIFF *tif, uint32_t tag, va_list ap)
{
    LERCState *sp = GetLERCState(tif);

    switch (tag)
    {
        case TIFFTAG_LERC_MAXZERROR:
            *va_arg(ap, double *) = sp->maxzerror;
            break;
        case TIFFTAG_LERC_VERSION:
            *va_arg(ap, int *) = sp->lerc_version;
            break;
        case TIFFTAG_LERC_ADD_COMPRESSION:
            *va_arg(ap, int *) = sp->additional_compression;
            break;
        case TIFFTAG_ZSTD_LEVEL:
            *va_arg(ap, int *) = sp->zstd_compress_level;
            break;
        case TIFFTAG_ZIPQUALITY:
            *va_arg(ap, int *) = sp->zipquality;
            break;
        default:
            return (*sp->vgetparent)(tif, tag, ap);
    }
    return 1;
}

int TIFFInitLERC(TIFF *tif, int scheme)
{
    static const char module[] = "TIFFInitLERC";
    LERCState *sp;

    (void)scheme;
    assert(scheme == COMPRESSION_LERC);

    /*
     * Merge codec-specific tag information.
     */
    if (!_TIFFMergeFields(tif, LERCFields, TIFFArrayCount(LERCFields)))
    {
        TIFFErrorExtR(tif, module, "Merging LERC codec-specific tags failed");
        return 0;
    }

    /*
     * Allocate state block so tag methods have storage to record values.
     */
    tif->tif_data = _TIFFcallocExt(tif, 1, sizeof(LERCState));
    if (tif->tif_data == NULL)
    {
        goto bad;
    }
    sp = GetLERCState(tif);

    /*
     * Override parent get/set field methods.
     */
    sp->vgetparent = tif->tif_tagmethods.vgetfield;
    tif->tif_tagmethods.vgetfield = LERCVGetField; /* hook for codec tags */
    sp->vsetparent = tif->tif_tagmethods.vsetfield;
    tif->tif_tagmethods.vsetfield = LERCVSetField; /* hook for codec tags */

    /*
     * Install codec methods.
     */
    tif->tif_fixuptags = LERCFixupTags;
    tif->tif_setupdecode = LERCSetupDecode;
    tif->tif_predecode = LERCPreDecode;
    tif->tif_decoderow = LERCDecode;
    tif->tif_decodestrip = LERCDecode;
    tif->tif_decodetile = LERCDecode;
    /* Only for read-only handles, as the JPEG 2000 codec does: the seek
     * only decodes, and TIFFWriteScanline() refuses skipped rows of
     * compressed data itself. Writable handles read scanlines in order, as
     * with the other compressed codecs. */
    if (tif->tif_mode == O_RDONLY)
    {
        tif->tif_seek = LERCSeek;
    }
#ifndef LERC_READ_ONLY
    tif->tif_setupencode = LERCSetupEncode;
    tif->tif_preencode = LERCPreEncode;
    tif->tif_postencode = LERCPostEncode;
    tif->tif_encoderow = LERCEncode;
    tif->tif_encodestrip = LERCEncode;
    tif->tif_encodetile = LERCEncode;
#endif
    tif->tif_cleanup = LERCCleanup;

    /* LERC compression ratio can grow to several millions */
    /* eg. 5703725 for Lerc deflate on 16383x16383 array */
    /* or 3829644 for regular Lerc */
    /* See README_for_libtiff_developpers.md for raw data used to estimate
     * the maximum compression rate. */
    /* so we don't define tif->tif_getmaxcompressionratio */

    /* Default values for codec-specific fields */
    sp->maxzerror = 0.0;
    sp->zstd_compress_level = 9;            /* default comp. level */
    sp->zipquality = Z_DEFAULT_COMPRESSION; /* default comp. level */
    sp->state = 0;

    /* Version and additional compression, as one LercParameters value: if
     * it cannot be stored, the init fails with the previous value, if any,
     * kept, and the caller releases this state through LERCCleanup(). */
    {
        int params[2] = {LERC_VERSION_2_4, LERC_ADD_COMPRESSION_NONE};
        if (!TIFFSetField(tif, TIFFTAG_LERC_PARAMETERS, 2, params))
        {
            TIFFErrorExtR(tif, module,
                          "Setting the default LercParameters failed");
            return 0;
        }
    }

    return 1;
bad:
    TIFFErrorExtR(tif, module, "No space for LERC state block");
    return 0;
}
#endif /* LERC_SUPPORT */

/**
 * @def LIBDEFLATE_MAX_COMPRESSION_LEVEL
 * @brief Highest accepted TIFFTAG_ZIPQUALITY value: 12.
 * @ingroup libtiff_private_lerc
 *
 * Matches the libdeflate maximum level; the zlib path caps the level at
 * Z_BEST_COMPRESSION (9). The tag setter rejects values outside [-1, 12].
 */

/**
 * @def LSTATE_INIT_DECODE
 * @brief Bit 0x01 of the codec state field: decoding has been set up.
 * @ingroup libtiff_private_lerc
 *
 * Set by LERCSetupDecode(). Each setup first tears down the other mode, if
 * active, and clears the field.
 */

/**
 * @def LSTATE_INIT_ENCODE
 * @brief Bit 0x02 of the codec state field: encoding has been set up.
 * @ingroup libtiff_private_lerc
 *
 * Set by LERCSetupEncode(). Each setup first tears down the other mode, if
 * active, and clears the field.
 */

/**
 * @def LERC_AT_LEAST_VERSION(maj, min, patch)
 * @brief Fallback used when the LERC header lacks LERC_AT_LEAST_VERSION.
 * @ingroup libtiff_private_lerc
 *
 * Always expands to 0, so code guarded by it treats the dependency as
 * older than any tested version. The operands are not evaluated.
 *
 * @param[in] maj Major version (unused).
 * @param[in] min Minor version (unused).
 * @param[in] patch Patch version (unused).
 */

/**
 * @def GetLERCState(tif)
 * @brief Cast tif->tif_data to the LERCState.
 * @ingroup libtiff_private_lerc
 *
 * tif is evaluated once. Requires the codec to be initialised (tif_data
 * non-NULL).
 *
 * @param[in] tif Handle whose codec state is returned.
 */

/**
 * @def LERCDecoderState(tif)
 * @brief Alias of GetLERCState(), returning the LERCState for decoding.
 * @ingroup libtiff_private_lerc
 *
 * tif is evaluated once. Requires the codec to be initialised.
 *
 * @param[in] tif Handle whose codec state is returned.
 */

/**
 * @def LERCEncoderState(tif)
 * @brief Alias of GetLERCState(), returning the LERCState for encoding.
 * @ingroup libtiff_private_lerc
 *
 * tif is evaluated once. Requires the codec to be initialised.
 *
 * @param[in] tif Handle whose codec state is returned.
 */
