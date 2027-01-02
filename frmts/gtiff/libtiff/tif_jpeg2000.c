/*
 * Copyright (c) 2024 Mark Harfouche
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
 * @file
 * @brief Strip and tile compression with raw JPEG 2000 codestreams.
 * @ingroup libtiff_private_jpeg2000
 */

#include "tiffiop.h"

#ifdef JPEG2000_SUPPORT

#include <math.h>
#include <openjpeg.h>

/** @brief Diagnostic module name for the JPEG 2000 codec. */
static const char jpeg2000_module[] = "JPEG2000";

/** @brief Native-endian TIFF samples for the current strip or tile.
 *  @ingroup libtiff_private_jpeg2000
 */
typedef struct
{
    uint8_t *pixels;           /**< @brief Native-endian samples, interleaved
                                    or packed in YCbCr data units. */
    tmsize_t capacity;         /**< @brief Allocated sample storage. */
    tmsize_t size;             /**< @brief Number of sample bytes held. */
    tmsize_t position;         /**< @brief Next byte to return or skip. */
    uint16_t row_block;        /**< @brief Rows in one row of data units: the
                                    vertical subsampling factor for packed YCbCr,
                                    otherwise 1. */
    tmsize_t block_row_size;   /**< @brief Bytes of one row of data units. */
    int by_scanline;           /**< @brief Nonzero when the strile being
                                    written came from TIFFWriteScanline(). */
    double psnr;               /**< @brief TIFFTAG_JPEG2000_PSNR: target PSNR in
                                    dB, or 0 for none. */
    double ratio;              /**< @brief TIFFTAG_JPEG2000_RATIO: target
                                    compression ratio, or 0 for none. */
    double strile_psnr;        /**< @brief PSNR target of the strile being
                                    written, taken when it began. */
    double strile_ratio;       /**< @brief Ratio target of the strile being
                                    written, taken when it began. */
    TIFFVGetMethod vgetparent; /**< @brief Directory get-field method. */
    TIFFVSetMethod vsetparent; /**< @brief Directory set-field method. */
} JPEG2000State;

/** @brief JPEG 2000 codec pseudo-tags.
 *  @ingroup libtiff_private_jpeg2000
 */
static const TIFFField jpeg2000Fields[] = {
    {TIFFTAG_JPEG2000_PSNR, 0, 0, TIFF_ANY, 0, TIFF_SETGET_DOUBLE, FIELD_PSEUDO,
     TRUE, FALSE, "JPEG2000Psnr", NULL},
    {TIFFTAG_JPEG2000_RATIO, 0, 0, TIFF_ANY, 0, TIFF_SETGET_DOUBLE,
     FIELD_PSEUDO, TRUE, FALSE, "JPEG2000Ratio", NULL},
};

/** @brief Bounded OpenJPEG input view of a single TIFF strile.
 *  @ingroup libtiff_private_jpeg2000
 */
typedef struct
{
    const uint8_t *data; /**< @brief Borrowed compressed data. */
    OPJ_OFF_T size;      /**< @brief Length of the strile. */
    OPJ_OFF_T position;  /**< @brief Current stream offset. */
} JPEG2000Input;

/** @brief How the samples of a strile are arranged in TIFF and in J2K.
 *  @ingroup libtiff_private_jpeg2000
 */
typedef enum
{
    JPEG2000_INTERLEAVED,  /**< @brief Interleaved samples, full resolution. */
    JPEG2000_YCBCR_PACKED, /**< @brief Packed YCbCr data units, subsampled
                                chroma. */
    JPEG2000_YCBCR_TO_RGB  /**< @brief Aperio subsampled YCbCr decoded to
                                RGB. */
} JPEG2000Mode;

/** @brief TIFF dimensions and sample counts for one J2K codestream.
 *  @ingroup libtiff_private_jpeg2000
 */
typedef struct
{
    uint32_t width;            /**< @brief Width of one component. */
    uint32_t height;           /**< @brief Height of one component. */
    uint16_t samples;          /**< @brief Number of components. */
    uint16_t bytes_per_sample; /**< @brief Size of each native TIFF sample. */
    tmsize_t pixels;           /**< @brief Number of pixels per component. */
    tmsize_t size;          /**< @brief Total bytes of native TIFF samples. */
    JPEG2000Mode mode;      /**< @brief Sample arrangement of the strile. */
    uint16_t sub_x;         /**< @brief Horizontal chroma subsampling factor. */
    uint16_t sub_y;         /**< @brief Vertical chroma subsampling factor. */
    uint32_t chroma_width;  /**< @brief Width of a chroma component. */
    uint32_t chroma_height; /**< @brief Height of a chroma component. */
    tmsize_t block_row_size; /**< @brief Bytes of one row, or of one row of
                                  YCbCr data units. */
} JPEG2000Layout;

/** @brief Seekable memory stream for a complete encoded strile.
 *  @ingroup libtiff_private_jpeg2000
 */
typedef struct
{
    TIFF *tif;         /**< @brief Handle used for allocations. */
    uint8_t *data;     /**< @brief Compressed bytes. */
    tmsize_t capacity; /**< @brief Allocated storage. */
    tmsize_t size;     /**< @brief Extent of compressed bytes. */
    tmsize_t position; /**< @brief Current stream offset. */
} JPEG2000Output;

/** @brief Reserve space without disturbing the buffer on failure.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle for allocations.
 *  @param[in,out] buffer Allocated bytes.
 *  @param[in,out] capacity Number of allocated bytes.
 *  @param[in] size Minimum capacity required.
 *  @return 1 on success or 0 on allocation failure.
 */
static int JPEG2000Reserve(TIFF *tif, uint8_t **buffer, tmsize_t *capacity,
                           tmsize_t size)
{
    if (size > *capacity)
    {
        if (tif->tif_max_single_mem_alloc == 0 &&
            tif->tif_max_cumulated_mem_alloc == 0 &&
            *capacity <= TIFF_TMSIZE_T_MAX / 2)
        {
            size = TIFFmax(size, 2 * *capacity);
        }

        uint8_t *new_buffer = (uint8_t *)_TIFFreallocExt(tif, *buffer, size);
        if (new_buffer == NULL)
        {
            TIFFErrorExtR(tif, jpeg2000_module,
                          "Cannot allocate JPEG 2000 buffer");
            return 0;
        }
        *buffer = new_buffer;
        *capacity = size;
    }
    return 1;
}

/** @brief Calculate the TIFF strile layout with checked size arithmetic.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  For YCbCr the size is that of the packed TIFF data units, and the chroma
 *  dimensions are those of the subsampled components.
 *
 *  @param[in,out] tif TIFF handle.
 *  @param[in] row First row of the strip, unused for tiles.
 *  @param[out] layout Dimensions and sample sizes.
 *  @return 1 on success or 0 on invalid dimensions or size overflow.
 */
static int JPEG2000GetLayout(TIFF *tif, uint32_t row, JPEG2000Layout *layout)
{
    const TIFFDirectory *td = &tif->tif_dir;
    const uint32_t rows_left =
        row < td->td_imagelength ? td->td_imagelength - row : 0;

    layout->width = isTiled(tif) ? td->td_tilewidth : td->td_imagewidth;
    layout->height = isTiled(tif) ? td->td_tilelength
                                  : TIFFmin(rows_left, td->td_rowsperstrip);
    layout->samples = td->td_planarconfig == PLANARCONFIG_SEPARATE
                          ? 1
                          : td->td_samplesperpixel;
    layout->bytes_per_sample = td->td_bitspersample / 8;

    if (layout->width > INT32_MAX || layout->height > INT32_MAX ||
        layout->width == 0 || layout->height == 0 || layout->samples == 0)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Invalid JPEG 2000 strile dimensions");
        return 0;
    }
    layout->mode = JPEG2000_INTERLEAVED;
    layout->sub_x = 1;
    layout->sub_y = 1;
    layout->chroma_width = layout->width;
    layout->chroma_height = layout->height;
    layout->pixels =
        _TIFFMultiplySSize(tif, (tmsize_t)layout->width,
                           (tmsize_t)layout->height, jpeg2000_module);
    if (layout->pixels == 0)
    {
        return 0;
    }
    if (td->td_photometric == PHOTOMETRIC_YCBCR)
    {
        const uint16_t sub_x = td->td_ycbcrsubsampling[0];
        const uint16_t sub_y = td->td_ycbcrsubsampling[1];
        if (layout->samples != 3 || sub_x == 0 || sub_y == 0)
        {
            TIFFErrorExtR(tif, jpeg2000_module,
                          "Invalid JPEG 2000 YCbCr subsampling");
            return 0;
        }
        layout->mode = JPEG2000_YCBCR_PACKED;
        layout->sub_x = sub_x;
        layout->sub_y = sub_y;
        layout->chroma_width =
            layout->width / sub_x + (layout->width % sub_x != 0);
        layout->chroma_height =
            layout->height / sub_y + (layout->height % sub_y != 0);
        /* A data unit holds sub_x * sub_y luma samples and one each of Cb
         * and Cr. */
        const tmsize_t unit_samples =
            _TIFFMultiplySSize(tif, (tmsize_t)sub_x, (tmsize_t)sub_y,
                               jpeg2000_module) +
            2;
        const tmsize_t unit_bytes = _TIFFMultiplySSize(
            tif, unit_samples, layout->bytes_per_sample, jpeg2000_module);
        layout->block_row_size =
            unit_bytes == 0
                ? 0
                : _TIFFMultiplySSize(tif, (tmsize_t)layout->chroma_width,
                                     unit_bytes, jpeg2000_module);
        layout->size = layout->block_row_size == 0
                           ? 0
                           : _TIFFMultiplySSize(tif, layout->block_row_size,
                                                (tmsize_t)layout->chroma_height,
                                                jpeg2000_module);
        return layout->size != 0;
    }
    layout->size = _TIFFMultiplySSize(
        tif, layout->pixels,
        (tmsize_t)layout->samples * layout->bytes_per_sample, jpeg2000_module);
    layout->block_row_size = layout->size / (tmsize_t)layout->height;
    return layout->size != 0;
}

/** @brief Calculate the layout of the strip or tile currently being written.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 *  @param[out] layout Dimensions and sample sizes.
 *  @return 1 on success or 0 on invalid dimensions or size overflow.
 */
static int JPEG2000WriteLayout(TIFF *tif, JPEG2000Layout *layout)
{
    const TIFFDirectory *td = &tif->tif_dir;
    uint32_t row = 0;
    if (!isTiled(tif) &&
        TIFFSafeModMul32(tif, jpeg2000_module, td->td_curstrip,
                         td->td_stripsperimage, td->td_rowsperstrip, &row))
    {
        return 0;
    }
    return JPEG2000GetLayout(tif, row, layout);
}

/** @brief Read compressed bytes, returning OpenJPEG's sentinel at EOF.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[out] buffer Destination for compressed bytes.
 *  @param[in] count Maximum bytes to copy.
 *  @param[in,out] user_data Stream input view.
 *  @return Bytes copied or (OPJ_SIZE_T)-1 at EOF.
 */
static OPJ_SIZE_T JPEG2000Read(void *buffer, OPJ_SIZE_T count, void *user_data)
{
    JPEG2000Input *input = (JPEG2000Input *)user_data;
    const OPJ_SIZE_T remaining = (OPJ_SIZE_T)(input->size - input->position);
    if (remaining == 0)
    {
        return (OPJ_SIZE_T)-1;
    }
    if (count > remaining)
    {
        count = remaining;
    }
    memcpy(buffer, input->data + input->position, count);
    input->position += (OPJ_OFF_T)count;
    return count;
}

/** @brief Advance within the compressed strile, including backwards skips.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] count Signed distance to move.
 *  @param[in,out] user_data Stream input view.
 *  @return The distance moved or -1 if it falls outside the strile.
 */
static OPJ_OFF_T JPEG2000Skip(OPJ_OFF_T count, void *user_data)
{
    JPEG2000Input *input = (JPEG2000Input *)user_data;
    if (count < -input->position || count > input->size - input->position)
    {
        return -1;
    }
    input->position += count;
    return count;
}

/** @brief Seek to an absolute offset in the compressed strile.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] position New stream offset.
 *  @param[in,out] user_data Stream input view.
 *  @return OPJ_TRUE on success or OPJ_FALSE outside the strile.
 */
static OPJ_BOOL JPEG2000SeekInput(OPJ_OFF_T position, void *user_data)
{
    JPEG2000Input *input = (JPEG2000Input *)user_data;
    if (position < 0 || position > input->size)
    {
        return OPJ_FALSE;
    }
    input->position = position;
    return OPJ_TRUE;
}

/** @brief Measure an OpenJPEG diagnostic without trailing line endings.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] message OpenJPEG diagnostic.
 *  @return Length to pass as a printf string precision.
 */
static int JPEG2000DiagnosticLength(const char *message)
{
    size_t length = strlen(message);
    while (length > 0 &&
           (message[length - 1] == '\r' || message[length - 1] == '\n'))
    {
        --length;
    }
    return (int)TIFFmin(length, (size_t)INT_MAX);
}

/** @brief Relay an OpenJPEG diagnostic through the TIFF error handler.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] message OpenJPEG diagnostic.
 *  @param[in,out] user_data TIFF handle.
 */
static void JPEG2000Error(const char *message, void *user_data)
{
    TIFFErrorExtR((TIFF *)user_data, jpeg2000_module, "%.*s",
                  JPEG2000DiagnosticLength(message), message);
}

/** @brief Relay an OpenJPEG diagnostic through the TIFF warning handler.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] message OpenJPEG diagnostic.
 *  @param[in,out] user_data TIFF handle.
 */
static void JPEG2000Warning(const char *message, void *user_data)
{
    TIFFWarningExtR((TIFF *)user_data, jpeg2000_module, "%.*s",
                    JPEG2000DiagnosticLength(message), message);
}

/** @brief Validate TIFF sample layout and select native-endian samples.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  All four compression values carry raw J2K codestreams. The Aperio
 *  values name Aperio's encoders, MIL (33003) and Kakadu (33005), and are
 *  read alike: subsampled chroma under Photometric RGB is converted to RGB
 *  (see JPEG2000ClassifyAperio()). 33003 is never written; 33005 is written
 *  only for 8-bit unsigned RGB with contiguous samples, the layout Aperio
 *  uses. 33004, which Bio-Formats writes, is read like 34712 but never
 *  written.
 *
 *  @param[in,out] tif TIFF handle.
 *  @param[in] encode Nonzero when preparing to write.
 *  @return 1 for supported sample layouts or 0 on failure.
 */
static int JPEG2000Setup(TIFF *tif, int encode)
{
    const TIFFDirectory *td = &tif->tif_dir;
    if ((td->td_bitspersample != 8 && td->td_bitspersample != 16) ||
        (td->td_sampleformat != SAMPLEFORMAT_UINT &&
         td->td_sampleformat != SAMPLEFORMAT_INT) ||
        (td->td_photometric != PHOTOMETRIC_MINISBLACK &&
         td->td_photometric != PHOTOMETRIC_MINISWHITE &&
         td->td_photometric != PHOTOMETRIC_RGB &&
         td->td_photometric != PHOTOMETRIC_YCBCR) ||
        (isTiled(tif) && td->td_tiledepth != 1))
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Unsupported TIFF sample layout");
        return 0;
    }
    if (td->td_photometric == PHOTOMETRIC_YCBCR)
    {
        const uint16_t sub_x = td->td_ycbcrsubsampling[0];
        const uint16_t sub_y = td->td_ycbcrsubsampling[1];
        if (td->td_samplesperpixel != 3 ||
            td->td_planarconfig != PLANARCONFIG_CONTIG ||
            td->td_sampleformat != SAMPLEFORMAT_UINT)
        {
            TIFFErrorExtR(tif, jpeg2000_module,
                          "JPEG 2000 YCbCr requires 3 unsigned contiguous "
                          "samples");
            return 0;
        }
        if ((sub_x != 1 && sub_x != 2 && sub_x != 4) ||
            (sub_y != 1 && sub_y != 2 && sub_y != 4))
        {
            TIFFErrorExtR(tif, jpeg2000_module,
                          "Unsupported JPEG 2000 YCbCr subsampling %u,%u",
                          (unsigned)sub_x, (unsigned)sub_y);
            return 0;
        }
    }
    if (encode && td->td_compression == COMPRESSION_APERIO_JP2000_MIL)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Writing JPEG 2000 compression %d is not supported",
                      COMPRESSION_APERIO_JP2000_MIL);
        return 0;
    }
    if (encode && td->td_compression == COMPRESSION_JP2000_BIOFORMATS)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Writing JPEG 2000 compression %d is not supported",
                      COMPRESSION_JP2000_BIOFORMATS);
        return 0;
    }
    if (encode && td->td_compression == COMPRESSION_APERIO_JP2000_KAKADU &&
        (td->td_photometric != PHOTOMETRIC_RGB || td->td_samplesperpixel != 3 ||
         td->td_bitspersample != 8 ||
         td->td_sampleformat != SAMPLEFORMAT_UINT ||
         td->td_planarconfig != PLANARCONFIG_CONTIG))
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Aperio Kakadu JPEG 2000 (compression %d) requires "
                      "8-bit unsigned RGB with contiguous samples",
                      COMPRESSION_APERIO_JP2000_KAKADU);
        return 0;
    }
    tif->tif_postdecode = _TIFFNoPostDecode;
    return 1;
}

/** @brief Test for the JP2 signature box at the start of a strile.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  Raw J2K codestreams are the norm, but some writers, such as tifffile
 *  before 2022.2.2, stored JP2 files in strips and tiles.
 *
 *  @param[in] data Compressed strile data.
 *  @param[in] size Length of @p data.
 *  @return 1 if @p data starts with a JP2 signature box, otherwise 0.
 */
static int JPEG2000IsJP2(const uint8_t *data, tmsize_t size)
{
    static const uint8_t signature[12] = {0x00, 0x00, 0x00, 0x0c, 0x6a, 0x50,
                                          0x20, 0x20, 0x0d, 0x0a, 0x87, 0x0a};
    return size >= (tmsize_t)sizeof(signature) &&
           memcmp(data, signature, sizeof(signature)) == 0;
}

/** @brief Look for a palette box in a JP2 file.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  A JP2 file is a sequence of boxes, each with a big-endian 32-bit length,
 *  which includes this header, and a four-character type. A length of 1 is
 *  followed by the length in 64 bits. The palette box ("pclr") belongs in
 *  the JP2 header box ("jp2h"), a box that holds other boxes, but some
 *  decoders also read one outside it. Search both, by stepping over every
 *  box but the header box, and into that. The codestream box ("jp2c") ends
 *  the search, but not one inside the header box: it means nothing there,
 *  and OpenJPEG skips it and reads the boxes after it.
 *
 *  @param[in] data JP2 file.
 *  @param[in] size Length of @p data.
 *  @return 1 if there is a palette box, or if a box does not fit in the file
 *  or the header box that holds it, which OpenJPEG refuses when it reads the
 *  header, or 0 otherwise.
 */
static int JPEG2000HasPalette(const uint8_t *data, size_t size)
{
    uint64_t inside = 0; /* bytes left of the header box, or 0 outside it */
    while (size >= 8 && (inside > 0 || memcmp(data + 4, "jp2c", 4) != 0))
    {
        size_t header = 8;
        uint64_t length = 0;
        size_t i;
        for (i = 0; i < 4; ++i)
        {
            length = (length << 8) | data[i];
        }
        if (length == 1 && size >= 16)
        {
            header = 16;
            length = 0;
            for (i = 8; i < 16; ++i)
            {
                length = (length << 8) | data[i];
            }
        }
        if (memcmp(data + 4, "pclr", 4) == 0 || length < header ||
            length > (inside > 0 ? inside : (uint64_t)size))
        {
            return 1;
        }
        if (inside > 0)
        {
            inside -= length;
        }
        else if (memcmp(data + 4, "jp2h", 4) == 0)
        {
            inside = length - header;
            length = header;
        }
        data += (size_t)length;
        size -= (size_t)length;
    }
    return 0;
}

/** @brief Check a JP2 colour specification against the TIFF photometric.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  OpenJPEG returns components without colour conversion, so the JP2
 *  colour specification must describe the samples as the TIFF directory
 *  does. sRGB matches contiguous RGB, and sYCC matches YCbCr. An Aperio
 *  strile with subsampled YCbCr that is converted to RGB
 * (JPEG2000_YCBCR_TO_RGB) holds YCbCr components under Photometric RGB, so it
 * matches sYCC and not sRGB. Greyscale matches MinIsBlack, and one plane of a
 * separate-plane image, which JP2 cannot label as a colour channel. Everything
 * else is refused: sYCC for other RGB, e-sYCC, CMYK, CIELab, ICC profiles and
 * other colour spaces, which OpenJPEG reports as OPJ_CLRSPC_UNKNOWN, and
 * greyscale for MinIsWhite, since JP2 greyscale is min-is-black. Raw J2K
 * codestreams carry no colour specification and are not checked.
 *
 *  Call this after decoding: OpenJPEG before 2.5.1 sets the colour space
 *  only when it decodes the image, not when it reads the header.
 *
 *  @param[in] tif TIFF handle.
 *  @param[in] image Decoded JP2 image.
 *  @param[in] mode Sample arrangement of the strile.
 *  @return 1 for a matching colour specification or 0 on failure.
 */
static int JPEG2000CheckColour(TIFF *tif, const opj_image_t *image,
                               JPEG2000Mode mode)
{
    const TIFFDirectory *td = &tif->tif_dir;
    const int to_rgb = mode == JPEG2000_YCBCR_TO_RGB;
    if ((image->color_space == OPJ_CLRSPC_SRGB && !to_rgb &&
         td->td_photometric == PHOTOMETRIC_RGB &&
         td->td_planarconfig == PLANARCONFIG_CONTIG) ||
        (image->color_space == OPJ_CLRSPC_SYCC &&
         (td->td_photometric == PHOTOMETRIC_YCBCR || to_rgb)) ||
        (image->color_space == OPJ_CLRSPC_GRAY &&
         td->td_photometric != PHOTOMETRIC_MINISWHITE &&
         (td->td_photometric == PHOTOMETRIC_MINISBLACK ||
          td->td_planarconfig == PLANARCONFIG_SEPARATE)))
    {
        return 1;
    }
    TIFFErrorExtR(tif, jpeg2000_module,
                  "JP2 colour specification (OpenJPEG colour space %d) is "
                  "unsupported or does not match the TIFF photometric %" PRIu16,
                  (int)image->color_space, td->td_photometric);
    return 0;
}

/** @brief Check that every component agrees with the TIFF strile layout.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  Component 0, and any component after the third, must be at full
 *  resolution. Components 1 and 2 must have the layout's chroma subsampling
 *  factors and dimensions, which are those of component 0 unless the strile
 *  holds subsampled YCbCr. Subsampled components must start at the image
 *  origin, so that each chroma sample covers the luma samples of one TIFF
 *  data unit.
 *
 *  Each component's precision may be lower than BitsPerSample, such as
 *  12-bit data in 16-bit samples; its values are stored unscaled. Its
 *  signedness must match SampleFormat. Conversion of Aperio YCbCr to RGB
 *  needs the three components to have the same precision.
 *
 *  @param[in] tif TIFF handle.
 *  @param[in] image JPEG 2000 image.
 *  @param[in] layout Expected dimensions, sample count and subsampling.
 *  @param[in] decoded Require sample storage after decode.
 *  @return 1 for a match or 0 on failure.
 */
static int JPEG2000CheckImage(TIFF *tif, const opj_image_t *image,
                              const JPEG2000Layout *layout, int decoded)
{
    const TIFFDirectory *td = &tif->tif_dir;
    const int subsampled = layout->sub_x > 1 || layout->sub_y > 1;
    if (image->x1 >= image->x0 && image->x1 - image->x0 == layout->width &&
        image->y1 >= image->y0 && image->y1 - image->y0 == layout->height &&
        image->numcomps == layout->samples &&
        (!subsampled || (image->x0 == 0 && image->y0 == 0)))
    {
        uint16_t c;
        for (c = 0; c < layout->samples; ++c)
        {
            const opj_image_comp_t *comp = &image->comps[c];
            const int chroma = c == 1 || c == 2;
            if (comp->dx != (chroma ? layout->sub_x : 1U) ||
                comp->dy != (chroma ? layout->sub_y : 1U) ||
                comp->w != (chroma ? layout->chroma_width : layout->width) ||
                comp->h != (chroma ? layout->chroma_height : layout->height) ||
                comp->prec < 1 || comp->prec > td->td_bitspersample ||
                (layout->mode == JPEG2000_YCBCR_TO_RGB &&
                 comp->prec != image->comps[0].prec) ||
                comp->sgnd !=
                    (OPJ_UINT32)(td->td_sampleformat == SAMPLEFORMAT_INT) ||
                (decoded && comp->data == NULL))
            {
                break;
            }
        }
        if (c == layout->samples)
        {
            return 1;
        }
    }
    TIFFErrorExtR(tif, jpeg2000_module,
                  "Codestream components do not match the TIFF strile");
    return 0;
}

/** @brief Choose RGB conversion for subsampled Aperio YCbCr (33003,
 *  33005).
 *  @ingroup libtiff_private_jpeg2000
 *
 *  Aperio's MIL encoder stores YCbCr components with subsampled chroma
 *  under compression 33003 and Photometric RGB, without YCbCrSubSampling.
 *  Its Kakadu encoder (33005) stores full-resolution RGB, and Bio-Formats
 *  uses 33003 for full-resolution components; neither needs conversion. The
 *  values name the encoder, not a colour model, so for either value a strile
 *  with Photometric RGB and three unsigned
 *  contiguous samples is converted to RGB only when the codestream's chroma
 *  is subsampled: component 0 at full resolution, and components 1 and 2
 *  with the same factors, at least one of them above 1. The layout then
 *  takes the codestream's factors and the chroma dimensions they imply, and
 *  keeps the size of the interleaved RGB samples. Any other strile keeps its
 *  layout, and JPEG2000CheckImage() then checks it as before.
 *
 *  Call this after reading the header and before JPEG2000CheckImage().
 *
 *  @param[in,out] tif TIFF handle.
 *  @param[in] image JPEG 2000 image, with at least its header read.
 *  @param[in,out] layout Strile layout, updated for RGB conversion.
 *  @return 1 on success or 0 if the chroma factors are not 1, 2 or 4.
 */
static int JPEG2000ClassifyAperio(TIFF *tif, const opj_image_t *image,
                                  JPEG2000Layout *layout)
{
    const TIFFDirectory *td = &tif->tif_dir;
    const opj_image_comp_t *comps = image->comps;
    OPJ_UINT32 dx;
    OPJ_UINT32 dy;
    if ((td->td_compression != COMPRESSION_APERIO_JP2000_MIL &&
         td->td_compression != COMPRESSION_APERIO_JP2000_KAKADU) ||
        td->td_photometric != PHOTOMETRIC_RGB || layout->samples != 3 ||
        td->td_planarconfig != PLANARCONFIG_CONTIG ||
        td->td_sampleformat != SAMPLEFORMAT_UINT || image->numcomps != 3 ||
        comps[0].dx != 1 || comps[0].dy != 1 || comps[1].dx != comps[2].dx ||
        comps[1].dy != comps[2].dy || (comps[1].dx == 1 && comps[1].dy == 1))
    {
        return 1;
    }
    dx = comps[1].dx;
    dy = comps[1].dy;
    if ((dx != 1 && dx != 2 && dx != 4) || (dy != 1 && dy != 2 && dy != 4))
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Unsupported Aperio JPEG 2000 chroma subsampling "
                      "%u,%u",
                      (unsigned)dx, (unsigned)dy);
        return 0;
    }
    layout->mode = JPEG2000_YCBCR_TO_RGB;
    layout->sub_x = (uint16_t)dx;
    layout->sub_y = (uint16_t)dy;
    layout->chroma_width = layout->width / dx + (layout->width % dx != 0);
    layout->chroma_height = layout->height / dy + (layout->height % dy != 0);
    return 1;
}

/** @brief Write a decoded sample as a native-endian TIFF sample.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[out] dest Destination for the sample bytes.
 *  @param[in] value Decoded sample, within the TIFF sample range.
 *  @param[in] bytes Bytes per TIFF sample, 1 or 2.
 */
static void JPEG2000StoreSample(uint8_t *dest, OPJ_INT32 value, tmsize_t bytes)
{
    if (bytes == 1)
    {
        *dest = (uint8_t)value;
    }
    else
    {
        const uint16_t sample = (uint16_t)value;
        memcpy(dest, &sample, sizeof(sample));
    }
}

/** @brief Interleave full-resolution components as TIFF samples.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] image Decoded image, checked against @p layout.
 *  @param[in] layout Strile layout, which must be JPEG2000_INTERLEAVED.
 *  @param[out] out Destination for layout->size bytes.
 */
static void JPEG2000StoreInterleaved(const opj_image_t *image,
                                     const JPEG2000Layout *layout, uint8_t *out)
{
    for (uint16_t c = 0; c < layout->samples; ++c)
    {
        const OPJ_INT32 *component = image->comps[c].data;
        if (layout->bytes_per_sample == 1)
        {
            for (tmsize_t i = 0; i < layout->pixels; ++i)
            {
                out[i * layout->samples + c] = (uint8_t)component[i];
            }
        }
        else
        {
            for (tmsize_t i = 0; i < layout->pixels; ++i)
            {
                const uint16_t value = (uint16_t)component[i];
                memcpy(out +
                           (i * layout->samples + c) * layout->bytes_per_sample,
                       &value, sizeof(value));
            }
        }
    }
}

/** @brief Pack luma and subsampled chroma components into YCbCr data units.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  This is the inverse of JPEG2000LoadPackedYCbCr(). Luma samples of edge
 *  data units that lie outside the strile are padding. Each is replicated
 *  from the nearest sample inside the strile, at
 *  (min(x, width - 1), min(y, height - 1)), so that the decoded bytes do not
 *  depend on what the writer stored there.
 *
 *  @param[in] image Decoded image, checked against @p layout.
 *  @param[in] layout Strile layout, which must be JPEG2000_YCBCR_PACKED.
 *  @param[out] out Destination for layout->size bytes.
 */
static void JPEG2000StorePackedYCbCr(const opj_image_t *image,
                                     const JPEG2000Layout *layout, uint8_t *out)
{
    const tmsize_t bytes = layout->bytes_per_sample;
    const OPJ_INT32 *luma = image->comps[0].data;
    const OPJ_INT32 *cb = image->comps[1].data;
    const OPJ_INT32 *cr = image->comps[2].data;
    uint8_t *unit = out;

    for (uint32_t by = 0; by < layout->chroma_height; ++by)
    {
        for (uint32_t bx = 0; bx < layout->chroma_width; ++bx)
        {
            for (uint32_t j = 0; j < layout->sub_y; ++j)
            {
                const uint32_t y =
                    TIFFmin(by * layout->sub_y + j, layout->height - 1);
                const OPJ_INT32 *row = luma + (size_t)y * layout->width;
                for (uint32_t i = 0; i < layout->sub_x; ++i)
                {
                    const uint32_t x =
                        TIFFmin(bx * layout->sub_x + i, layout->width - 1);
                    JPEG2000StoreSample(unit, row[x], bytes);
                    unit += bytes;
                }
            }
            JPEG2000StoreSample(
                unit, cb[(size_t)by * layout->chroma_width + bx], bytes);
            unit += bytes;
            JPEG2000StoreSample(
                unit, cr[(size_t)by * layout->chroma_width + bx], bytes);
            unit += bytes;
        }
    }
}

/** @brief Divide by 65536, rounding towards negative infinity.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  The result is that of an arithmetic right shift by 16, computed without
 *  right-shifting a negative value, which C leaves implementation-defined.
 *
 *  @param[in] value Fixed-point value with 16 fractional bits.
 *  @return The floor of @p value / 65536.
 */
static int64_t JPEG2000FloorDiv65536(int64_t value)
{
    return value >= 0 ? value / 65536 : -((-value + 65535) / 65536);
}

/** @brief Convert subsampled Aperio YCbCr components to interleaved RGB
 *  samples.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  Pixel (x, y) takes chroma sample (x / sub_x, y / sub_y), so chroma is
 *  replicated, as OpenSlide and libvips do. The conversion is full-range
 *  BT.601 as in JFIF, with offset = 2^(p - 1) for p bits of codestream
 *  precision, which all three components share and which may be lower than
 *  BitsPerSample, Cb' = Cb - offset and Cr' = Cr - offset:
 *
 *  - R = Y + 1.402 Cr'
 *  - G = Y - 0.344136 Cb' - 0.714136 Cr'
 *  - B = Y + 1.772 Cb'
 *
 *  each clamped to [0, 2^p - 1]. It uses libjpeg's fixed-point coefficients
 *  with 16 fractional bits, rounded to nearest, so 8-bit results match
 *  libjpeg's and are the same on every platform. Products and sums are
 *  computed in int64_t, so they cannot overflow.
 *
 *  @param[in] image Decoded image, checked against @p layout.
 *  @param[in] layout Strile layout, which must be JPEG2000_YCBCR_TO_RGB.
 *  @param[out] out Destination for layout->size bytes.
 */
static void JPEG2000StoreYCbCrAsRgb(const opj_image_t *image,
                                    const JPEG2000Layout *layout, uint8_t *out)
{
    const tmsize_t bytes = layout->bytes_per_sample;
    const OPJ_UINT32 prec = image->comps[0].prec;
    const int64_t offset = (int64_t)1 << (prec - 1);
    const int64_t max = ((int64_t)1 << prec) - 1;
    const OPJ_INT32 *luma = image->comps[0].data;
    const OPJ_INT32 *cb = image->comps[1].data;
    const OPJ_INT32 *cr = image->comps[2].data;
    uint8_t *dest = out;

    for (uint32_t y = 0; y < layout->height; ++y)
    {
        const OPJ_INT32 *luma_row = luma + (size_t)y * layout->width;
        const size_t chroma_row =
            (size_t)(y / layout->sub_y) * layout->chroma_width;
        for (uint32_t x = 0; x < layout->width; ++x)
        {
            const size_t chroma = chroma_row + x / layout->sub_x;
            const int64_t c1 = (int64_t)cb[chroma] - offset;
            const int64_t c2 = (int64_t)cr[chroma] - offset;
            int64_t rgb[3];
            rgb[0] = JPEG2000FloorDiv65536(91881 * c2 + 32768);
            rgb[1] = JPEG2000FloorDiv65536(-22554 * c1 - 46802 * c2 + 32768);
            rgb[2] = JPEG2000FloorDiv65536(116130 * c1 + 32768);
            for (int c = 0; c < 3; ++c)
            {
                const int64_t value = (int64_t)luma_row[x] + rgb[c];
                JPEG2000StoreSample(
                    dest, (OPJ_INT32)TIFFmin(TIFFmax(value, 0), max), bytes);
                dest += bytes;
            }
        }
    }
}

/** @brief Decode one J2K strip or tile into native TIFF samples.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  The components are checked against the TIFF layout before and after
 *  decoding, then stored as the layout requires: interleaved samples,
 *  packed YCbCr data units for subsampled YCbCr, or interleaved RGB samples
 *  converted from subsampled Aperio YCbCr (33003 or 33005), which
 *  JPEG2000ClassifyAperio() identifies from the codestream header.
 *
 *  @param[in,out] tif TIFF handle with compressed strile data loaded.
 *  @param[in] sample Plane index, unused because each strile is self-contained.
 *  @return 1 on success or 0 on failure.
 */
static int JPEG2000PreDecode(TIFF *tif, uint16_t sample)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    JPEG2000Layout layout;
    JPEG2000Input input = {tif->tif_rawcp, tif->tif_rawcc, 0};
    opj_codec_t *codec = NULL;
    opj_stream_t *stream = NULL;
    opj_image_t *image = NULL;
    opj_dparameters_t parameters;
    void (*store)(const opj_image_t *, const JPEG2000Layout *, uint8_t *) =
        NULL;
    int jp2 = 0;
    int ok = 0;
    (void)sample;

    state->size = 0;
    state->position = 0;
    state->row_block = 1;
    state->block_row_size = 0;

    if (!JPEG2000Setup(tif, 0) ||
        !JPEG2000GetLayout(tif, tif->tif_dir.td_row, &layout))
    {
        return 0;
    }
    if (input.data == NULL || input.size <= 0)
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Missing JPEG 2000 strile data");
        return 0;
    }

    jp2 = JPEG2000IsJP2(input.data, input.size);
    codec = opj_create_decompress(jp2 ? OPJ_CODEC_JP2 : OPJ_CODEC_J2K);
    stream = opj_stream_default_create(OPJ_STREAM_READ);
    if (codec == NULL || stream == NULL)
    {
        goto cleanup;
    }
    opj_set_error_handler(codec, JPEG2000Error, tif);
    opj_set_warning_handler(codec, JPEG2000Warning, tif);
    opj_set_default_decoder_parameters(&parameters);
    opj_stream_set_read_function(stream, JPEG2000Read);
    opj_stream_set_skip_function(stream, JPEG2000Skip);
    opj_stream_set_seek_function(stream, JPEG2000SeekInput);
    opj_stream_set_user_data(stream, &input, NULL);
    opj_stream_set_user_data_length(stream, (OPJ_UINT64)input.size);

    /* OpenJPEG decodes in strict mode by default. Do not call
     * opj_decoder_set_strict_mode(): from OpenJPEG 2.5.3, setting strict mode
     * also turns off the correction for codestreams whose last tile part has
     * TPsot equal to TNsot, and such a tile is then decoded from its first
     * parts only. */
    if (!opj_setup_decoder(codec, &parameters) ||
        !opj_read_header(stream, codec, &image))
    {
        goto cleanup;
    }
    /* OpenJPEG would replace the components with the palette's channels, up
     * to 255 of them, and allocate them outside libtiff's limits. */
    if (jp2 && JPEG2000HasPalette(input.data, (size_t)input.size))
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "JP2 files with a palette are not supported");
        goto cleanup;
    }
    if (((tif->tif_dir.td_compression == COMPRESSION_APERIO_JP2000_MIL ||
          tif->tif_dir.td_compression == COMPRESSION_APERIO_JP2000_KAKADU) &&
         !JPEG2000ClassifyAperio(tif, image, &layout)) ||
        !JPEG2000CheckImage(tif, image, &layout, 0))
    {
        goto cleanup;
    }
    switch (layout.mode)
    {
        case JPEG2000_INTERLEAVED:
            store = JPEG2000StoreInterleaved;
            break;
        case JPEG2000_YCBCR_PACKED:
            store = JPEG2000StorePackedYCbCr;
            break;
        case JPEG2000_YCBCR_TO_RGB:
            store = JPEG2000StoreYCbCrAsRgb;
            break;
        default:
            TIFFErrorExtR(tif, jpeg2000_module,
                          "Unsupported JPEG 2000 sample arrangement");
            goto cleanup;
    }

    /* Check libtiff's output allocation limit before decompressing. OpenJPEG
     * manages its own component and working memory. */
    if (!JPEG2000Reserve(tif, &state->pixels, &state->capacity, layout.size) ||
        !opj_decode(codec, stream, image) ||
        !opj_end_decompress(codec, stream) ||
        (jp2 && !JPEG2000CheckColour(tif, image, layout.mode)) ||
        !JPEG2000CheckImage(tif, image, &layout, 1))
    {
        goto cleanup;
    }

    /* Each store function writes exactly layout.size bytes. */
    store(image, &layout, state->pixels);
    state->size = layout.size;
    state->row_block = layout.mode == JPEG2000_YCBCR_PACKED ? layout.sub_y : 1;
    state->block_row_size = layout.block_row_size;
    ok = 1;

cleanup:
    if (image != NULL)
    {
        opj_image_destroy(image);
    }
    if (stream != NULL)
    {
        opj_stream_destroy(stream);
    }
    if (codec != NULL)
    {
        opj_destroy_codec(codec);
    }
    if (!ok)
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Cannot decode JPEG 2000 strile");
    }
    return ok;
}

/** @brief Copy decoded bytes from the current strip or tile.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 *  @param[out] buffer Destination for decoded bytes.
 *  @param[in] count Number of bytes requested.
 *  @param[in] sample Plane index, unused.
 *  @return 1 on success or 0 on failure.
 */
static int JPEG2000Decode(TIFF *tif, uint8_t *buffer, tmsize_t count,
                          uint16_t sample)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    (void)sample;
    if (state->pixels == NULL || count < 0 ||
        count > state->size - state->position)
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Read exceeds decoded strile");
        return 0;
    }
    if (count > 0)
    {
        memcpy(buffer, state->pixels + state->position, (size_t)count);
    }
    state->position += count;
    return 1;
}

/** @brief Copy one scanline from the current strip.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  TIFFReadScanline() asks for td_scanlinesize bytes. For subsampled YCbCr,
 *  that is a 1/row_block share of a row of data units, rounded down, so
 *  sequential reads would drift from the rows that JPEG2000SeekRows()
 *  finds unless the shares add up to whole rows of data units. Scanline
 *  reads are refused otherwise, as scanline writes are by JPEG2000Encode().
 *
 *  @param[in,out] tif TIFF handle.
 *  @param[out] buffer Destination for decoded bytes.
 *  @param[in] count Number of bytes requested.
 *  @param[in] sample Plane index, unused.
 *  @return 1 on success or 0 on failure.
 */
static int JPEG2000DecodeRow(TIFF *tif, uint8_t *buffer, tmsize_t count,
                             uint16_t sample)
{
    const TIFFDirectory *td = &tif->tif_dir;
    const JPEG2000State *state = (const JPEG2000State *)tif->tif_data;
    if (state->row_block > 1 &&
        td->td_scanlinesize * state->row_block != state->block_row_size)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "JPEG 2000 YCbCr with subsampling %u,%u cannot be read "
                      "by scanline: a row of data units is not a whole "
                      "number of scanlines",
                      (unsigned)td->td_ycbcrsubsampling[0],
                      (unsigned)td->td_ycbcrsubsampling[1]);
        return 0;
    }
    return JPEG2000Decode(tif, buffer, count, sample);
}

/** @brief Move the scanline cursor forward to a row of the decoded strip.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  Installed only on read-only handles. TIFFWriteScanline() refuses a
 *  skipped row before it changes the image only when tif_seek is
 *  _TIFFNoSeek, and this seek cannot move the encoder. Writable handles
 *  therefore read scanlines in order, as with the other compressed codecs.
 *
 *  The cursor is set from the target row, counted from the first row of the
 *  strip, rather than moved by @p rows. The decoded strip is a sequence of
 *  rows of data units, each block_row_size bytes and row_block scanlines
 *  high: one row of samples, or row_block rows of subsampled YCbCr. The
 *  scanlines of a row of YCbCr data units cannot be separated, so the
 *  target row must be the first of a row of data units. Reading on from
 *  there in order reaches the other rows.
 *
 *  @param[in,out] tif TIFF handle, whose current row is tif_dir.td_row.
 *  @param[in] rows Number of rows to skip from the current row.
 *  @return 1 on success or 0 if the target row is outside the strip or
 *          inside a row of YCbCr data units.
 */
static int JPEG2000SeekRows(TIFF *tif, uint32_t rows)
{
    const TIFFDirectory *td = &tif->tif_dir;
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    uint32_t first = 0;
    uint64_t target;
    uint64_t block;
    if (state->block_row_size == 0 || state->row_block == 0 ||
        td->td_stripsperimage == 0 ||
        TIFFSafeModMul32(tif, jpeg2000_module, td->td_curstrip,
                         td->td_stripsperimage, td->td_rowsperstrip, &first) ||
        (uint64_t)td->td_row + rows < first)
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Seek exceeds decoded strip");
        return 0;
    }
    target = (uint64_t)td->td_row + rows - first;
    if (target % state->row_block != 0)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "JPEG 2000 YCbCr scanlines can only be skipped to the "
                      "first row of %u-row data units",
                      (unsigned)state->row_block);
        return 0;
    }
    block = target / state->row_block;
    if (block >= (uint64_t)(state->size / state->block_row_size))
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Seek exceeds decoded strip");
        return 0;
    }
    state->position = (tmsize_t)block * state->block_row_size;
    return 1;
}

/** @brief Free JPEG 2000 state and reset the compression callbacks.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 */
static void JPEG2000Cleanup(TIFF *tif)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    tif->tif_tagmethods.vgetfield = state->vgetparent;
    tif->tif_tagmethods.vsetfield = state->vsetparent;
    _TIFFfreeExt(tif, state->pixels);
    _TIFFfreeExt(tif, state);
    tif->tif_data = NULL;
    _TIFFSetDefaultCompressionState(tif);
}

/** @brief Smallest non-zero TIFFTAG_JPEG2000_PSNR, in dB. */
static const double jpeg2000_psnr_min = 0.01;
/** @brief Largest TIFFTAG_JPEG2000_PSNR, in dB. */
static const double jpeg2000_psnr_max = 1000.0;
/** @brief Largest TIFFTAG_JPEG2000_RATIO. No strip or tile can reach it, and
 *  larger values would overflow OpenJPEG's single-precision rate
 *  arithmetic, which would then encode almost losslessly. */
static const double jpeg2000_ratio_max = 1e9;

/** @brief Set a JPEG 2000 pseudo-tag or delegate another tag.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  TIFFTAG_JPEG2000_PSNR takes a double that is 0 or from 0.01 to 1000;
 *  TIFFTAG_JPEG2000_RATIO takes a double that is 0, or greater than 1 and at
 *  most 1e9. Any other value is reported and leaves the stored value
 *  unchanged.
 *
 *  @param[in,out] tif TIFF handle with JPEG 2000 state.
 *  @param[in] tag Tag to set.
 *  @param[in,out] ap Tag value arguments.
 *  @return 1 on success, 0 for an invalid value, otherwise the parent status.
 */
static int JPEG2000VSetField(TIFF *tif, uint32_t tag, va_list ap)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    double value;

    switch (tag)
    {
        case TIFFTAG_JPEG2000_PSNR:
            value = va_arg(ap, double);
            if (!isfinite(value) || value < 0.0 ||
                (value > 0.0 &&
                 (value < jpeg2000_psnr_min || value > jpeg2000_psnr_max)))
            {
                TIFFErrorExtR(tif, jpeg2000_module,
                              "JPEG2000_PSNR must be 0 or from 0.01 to 1000");
                return 0;
            }
            state->psnr = value;
            return 1;
        case TIFFTAG_JPEG2000_RATIO:
            value = va_arg(ap, double);
            if (!isfinite(value) || value < 0.0 ||
                (value > 0.0 && (value <= 1.0 || value > jpeg2000_ratio_max)))
            {
                TIFFErrorExtR(tif, jpeg2000_module,
                              "JPEG2000_RATIO must be 0, or greater than 1 and "
                              "at most 1e9");
                return 0;
            }
            state->ratio = value;
            return 1;
        default:
            return (*state->vsetparent)(tif, tag, ap);
    }
}

/** @brief Get a JPEG 2000 pseudo-tag or delegate another tag.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle with JPEG 2000 state.
 *  @param[in] tag Tag to get; the pseudo-tags take a non-NULL double *.
 *  @param[in,out] ap Tag value arguments.
 *  @return 1 for a pseudo-tag, otherwise the parent status.
 */
static int JPEG2000VGetField(TIFF *tif, uint32_t tag, va_list ap)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;

    switch (tag)
    {
        case TIFFTAG_JPEG2000_PSNR:
            *va_arg(ap, double *) = state->psnr;
            return 1;
        case TIFFTAG_JPEG2000_RATIO:
            *va_arg(ap, double *) = state->ratio;
            return 1;
        default:
            return (*state->vgetparent)(tif, tag, ap);
    }
}

/** @brief Prepare to accumulate native-endian samples for a new strile.
 *
 *  The lossy targets are taken here, so that a target set while a strile
 *  is written by scanline applies from the next strile.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 *  @param[in] sample Plane index, unused.
 *  @return 1 on success or 0 if both lossy targets are set or the TIFF
 *  layout is unsupported.
 */
static int JPEG2000PreEncode(TIFF *tif, uint16_t sample)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    (void)sample;
    if (state->psnr > 0.0 && state->ratio > 0.0)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "JPEG2000_PSNR and JPEG2000_RATIO cannot both be set");
        return 0;
    }
    state->strile_psnr = state->psnr;
    state->strile_ratio = state->ratio;
    state->size = 0;
    state->position = 0;
    state->row_block = 1;
    state->block_row_size = 0;
    state->by_scanline = 0;
    return JPEG2000Setup(tif, 1);
}

/** @brief Append one native-endian scanline or complete strile.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 *  @param[in] buffer Samples to copy.
 *  @param[in] count Number of bytes supplied.
 *  @param[in] sample Plane index, unused.
 *  @return 1 on success or 0 on failure.
 */
static int JPEG2000Encode(TIFF *tif, uint8_t *buffer, tmsize_t count,
                          uint16_t sample)
{
    const TIFFDirectory *td = &tif->tif_dir;
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    JPEG2000Layout layout;
    (void)sample;

    if (!JPEG2000WriteLayout(tif, &layout))
    {
        return 0;
    }
    /* A short final strip holds fewer rows than RowsPerStrip, but callers
     * may pass a buffer of TIFFStripSize() for it, as other codecs accept.
     * Encode only the rows that are in the strip. */
    if (!isTiled(tif) && (tif->tif_flags & TIFF_SCANLINESTRIP) == 0 &&
        count > layout.size)
    {
        count = layout.size;
    }
    if (count <= 0 || count > layout.size - state->size ||
        ((tif->tif_flags & TIFF_SCANLINESTRIP) == 0 && count != layout.size))
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Invalid JPEG 2000 write size");
        return 0;
    }

    /* TIFFWriteScanline() passes td_scanlinesize bytes. For subsampled
     * YCbCr, that is a 1/sub_y share of a row of data units, rounded down,
     * as for the other codecs; the strip is only complete if the shares add
     * up to whole rows of data units. */
    if ((tif->tif_flags & TIFF_SCANLINESTRIP) &&
        layout.mode == JPEG2000_YCBCR_PACKED &&
        td->td_scanlinesize * layout.sub_y != layout.block_row_size)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "JPEG 2000 YCbCr with subsampling %u,%u cannot be "
                      "written by scanline: a row of data units is not a "
                      "whole number of scanlines",
                      (unsigned)layout.sub_x, (unsigned)layout.sub_y);
        return 0;
    }
    /* Nor is a strip whose rows end part way through a row of data units:
     * its scanlines supply only a share of that last row. A full strip of
     * RowsPerStrip rows keeps its height, so refuse its first row, rather
     * than failing when the strip is flushed. A shorter last strip is not
     * known to be final: TIFFWriteScanline() may grow ImageLength. It fails
     * when it is flushed (JPEG2000PostEncode()). */
    if ((tif->tif_flags & TIFF_SCANLINESTRIP) &&
        layout.mode == JPEG2000_YCBCR_PACKED &&
        layout.height == td->td_rowsperstrip &&
        layout.height % layout.sub_y != 0)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "JPEG 2000 YCbCr with subsampling %u,%u cannot be "
                      "written by scanline: RowsPerStrip, %u, is not a "
                      "multiple of %u",
                      (unsigned)layout.sub_x, (unsigned)layout.sub_y,
                      (unsigned)layout.height, (unsigned)layout.sub_y);
        return 0;
    }
    if (tif->tif_flags & TIFF_SCANLINESTRIP)
    {
        state->by_scanline = 1;
    }

    /* For scanline writes, the next row may have extended ImageLength. */
    if ((tif->tif_flags & TIFF_SCANLINESTRIP) &&
        (td->td_row >= td->td_imagelength ||
         state->size != (tmsize_t)(td->td_row % td->td_rowsperstrip) *
                            td->td_scanlinesize))
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "JPEG 2000 scanlines must be consecutive");
        return 0;
    }

    if (!JPEG2000Reserve(tif, &state->pixels, &state->capacity,
                         state->size + count))
    {
        return 0;
    }
    memcpy(state->pixels + state->size, buffer, (size_t)count);
    state->size += count;
    return 1;
}

/** @brief Seek in the buffered J2K output, zero-filling any new space.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] position Destination offset.
 *  @param[in,out] user_data Output stream view.
 *  @return OPJ_TRUE on success or OPJ_FALSE on invalid offset/allocation
 * failure.
 */
static OPJ_BOOL JPEG2000SeekOutput(OPJ_OFF_T position, void *user_data)
{
    JPEG2000Output *output = (JPEG2000Output *)user_data;
    if (position < 0 || position > TIFF_TMSIZE_T_MAX)
    {
        return OPJ_FALSE;
    }
    if (position > output->size)
    {
        if (!JPEG2000Reserve(output->tif, &output->data, &output->capacity,
                             (tmsize_t)position))
        {
            return OPJ_FALSE;
        }
        memset(output->data + output->size, 0,
               (size_t)(position - output->size));
        output->size = (tmsize_t)position;
    }
    output->position = (tmsize_t)position;
    return OPJ_TRUE;
}

/** @brief Skip relative to the current compressed output position.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] count Signed distance to move.
 *  @param[in,out] user_data Output stream view.
 *  @return Distance moved or -1 on failure.
 */
static OPJ_OFF_T JPEG2000SkipOutput(OPJ_OFF_T count, void *user_data)
{
    JPEG2000Output *output = (JPEG2000Output *)user_data;
    if (count < -output->position ||
        count > TIFF_TMSIZE_T_MAX - output->position ||
        !JPEG2000SeekOutput(output->position + count, output))
    {
        return -1;
    }
    return count;
}

/** @brief Write bytes to the compressed output buffer.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] buffer Compressed bytes to copy.
 *  @param[in] count Number of bytes supplied.
 *  @param[in,out] user_data Output stream view.
 *  @return Bytes written or (OPJ_SIZE_T)-1 on failure.
 */
static OPJ_SIZE_T JPEG2000Write(void *buffer, OPJ_SIZE_T count, void *user_data)
{
    JPEG2000Output *output = (JPEG2000Output *)user_data;
    tmsize_t end;
    if (count > (OPJ_SIZE_T)(TIFF_TMSIZE_T_MAX - output->position))
    {
        return (OPJ_SIZE_T)-1;
    }
    if (count == 0)
    {
        return 0;
    }

    end = output->position + (tmsize_t)count;
    if (!JPEG2000Reserve(output->tif, &output->data, &output->capacity, end))
    {
        return (OPJ_SIZE_T)-1;
    }
    memcpy(output->data + output->position, buffer, count);
    output->position = end;
    if (end > output->size)
    {
        output->size = end;
    }
    return count;
}

/** @brief Store native-endian TIFF samples in OpenJPEG's signed int32 planes.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in] source TIFF sample bytes.
 *  @param[in] bits Bits per TIFF sample.
 *  @param[in] is_signed Whether the samples are signed.
 *  @return The sample value supplied to OpenJPEG.
 */
static OPJ_INT32 JPEG2000LoadSample(const uint8_t *source, uint16_t bits,
                                    uint32_t is_signed)
{
    if (bits == 8)
    {
        if (!is_signed)
        {
            return *source;
        }
        int8_t value;
        memcpy(&value, source, sizeof(value));
        return value;
    }
    if (is_signed)
    {
        int16_t value;
        memcpy(&value, source, sizeof(value));
        return value;
    }
    uint16_t value;
    memcpy(&value, source, sizeof(value));
    return value;
}

/** @brief Fill the component planes of a YCbCr image from packed data units.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  Each data unit holds sub_x * sub_y luma samples in raster order within the
 *  block, then one Cb and one Cr sample. Luma samples that lie outside the
 *  strile, where the width or height is not a multiple of the subsampling
 *  factors, are padding and are dropped.
 *
 *  @param[in] packed TIFF data units in native byte order.
 *  @param[in] layout Strile layout, which must be JPEG2000_YCBCR_PACKED.
 *  @param[in,out] image Image whose component planes are filled.
 */
static void JPEG2000LoadPackedYCbCr(const uint8_t *packed,
                                    const JPEG2000Layout *layout,
                                    opj_image_t *image)
{
    const uint16_t bits = (uint16_t)(layout->bytes_per_sample * 8);
    const tmsize_t bytes = layout->bytes_per_sample;
    const uint32_t luma_stride = layout->width;
    const uint32_t chroma_stride = layout->chroma_width;
    OPJ_INT32 *luma = image->comps[0].data;
    OPJ_INT32 *cb = image->comps[1].data;
    OPJ_INT32 *cr = image->comps[2].data;
    const uint8_t *unit = packed;

    for (uint32_t by = 0; by < layout->chroma_height; ++by)
    {
        for (uint32_t bx = 0; bx < layout->chroma_width; ++bx)
        {
            for (uint32_t j = 0; j < layout->sub_y; ++j)
            {
                for (uint32_t i = 0; i < layout->sub_x; ++i)
                {
                    const uint32_t x = bx * layout->sub_x + i;
                    const uint32_t y = by * layout->sub_y + j;
                    if (x < layout->width && y < layout->height)
                    {
                        luma[(size_t)y * luma_stride + x] =
                            JPEG2000LoadSample(unit, bits, 0);
                    }
                    unit += bytes;
                }
            }
            cb[(size_t)by * chroma_stride + bx] =
                JPEG2000LoadSample(unit, bits, 0);
            unit += bytes;
            cr[(size_t)by * chroma_stride + bx] =
                JPEG2000LoadSample(unit, bits, 0);
            unit += bytes;
        }
    }
}

/** @brief Flush an encoded strile through libtiff's normal raw output path.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 *  @param[in,out] output Encoded bytes, which FillOrder conversion may modify.
 *  @return 1 on success or 0 on I/O failure.
 */
static int JPEG2000FlushOutput(TIFF *tif, JPEG2000Output *output)
{
    uint8_t *rawdata = tif->tif_rawdata;
    tmsize_t rawdatasize = tif->tif_rawdatasize;
    int ok;
    /* Use the completed codestream as the raw buffer for this write. This
     * preserves any caller-supplied buffer and avoids emitting partial output
     * if OpenJPEG fails. */
    tif->tif_rawdata = output->data;
    tif->tif_rawdatasize = output->capacity;
    tif->tif_rawcc = output->size;
    tif->tif_rawcp = output->data;
    ok = TIFFFlushData1(tif);
    tif->tif_rawdata = rawdata;
    tif->tif_rawdatasize = rawdatasize;
    tif->tif_rawcp = rawdata;
    tif->tif_rawcc = 0;
    return ok;
}

/** @brief Encode the complete strile as a J2K codestream.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  The codestream is lossless, with the reversible 5/3 wavelet, unless
 *  TIFFTAG_JPEG2000_PSNR or TIFFTAG_JPEG2000_RATIO is set; then it uses the
 *  irreversible 9/7 wavelet with that target.
 *
 *  A strile that received no samples, because the write of its first row
 *  was refused, is left unwritten, so that it can still be written whole.
 *  An incomplete strile is refused; one written by scanline whose row
 *  count is not a multiple of the vertical YCbCr subsampling factor is
 *  reported as such.
 *
 *  @param[in,out] tif TIFF handle.
 *  @return 1 on success or when the strile is empty, or 0 on an incomplete
 *  strile or codec, allocation, or output failure.
 */
static int JPEG2000PostEncode(TIFF *tif)
{
    const TIFFDirectory *td = &tif->tif_dir;
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    JPEG2000Layout layout;
    JPEG2000Output output = {tif, NULL, 0, 0, 0};
    opj_image_cmptparm_t *components = NULL;
    opj_image_t *image = NULL;
    opj_codec_t *codec = NULL;
    opj_stream_t *stream = NULL;
    opj_cparameters_t parameters;
    uint32_t short_side;
    int ok = 0;
    char emptyStr[] = "";

    if (!JPEG2000WriteLayout(tif, &layout))
    {
        return 0;
    }
    /* A strip whose first row was refused holds nothing: leave it
     * unwritten, so that it can still be written whole. */
    if (state->size == 0)
    {
        return 1;
    }
    if (state->size != layout.size)
    {
        if (state->by_scanline && layout.mode == JPEG2000_YCBCR_PACKED &&
            layout.height % layout.sub_y != 0)
        {
            TIFFErrorExtR(
                tif, jpeg2000_module,
                "JPEG 2000 YCbCr with subsampling %u,%u cannot be written by "
                "scanline: the %s, %u, is not a multiple of %u; write the "
                "strip with TIFFWriteEncodedStrip()",
                (unsigned)layout.sub_x, (unsigned)layout.sub_y,
                layout.height == td->td_rowsperstrip
                    ? "RowsPerStrip"
                    : "final strip's row count",
                (unsigned)layout.height, (unsigned)layout.sub_y);
        }
        else
        {
            TIFFErrorExtR(tif, jpeg2000_module,
                          "JPEG 2000 requires a complete strip or tile");
        }
        state->size = 0;
        return 0;
    }

    components = (opj_image_cmptparm_t *)_TIFFcallocExt(tif, layout.samples,
                                                        sizeof(*components));
    if (components == NULL)
    {
        goto cleanup;
    }
    for (uint16_t c = 0; c < layout.samples; ++c)
    {
        const int chroma = layout.mode == JPEG2000_YCBCR_PACKED && c > 0;
        components[c].dx = chroma ? layout.sub_x : 1;
        components[c].dy = chroma ? layout.sub_y : 1;
        components[c].w = chroma ? layout.chroma_width : layout.width;
        components[c].h = chroma ? layout.chroma_height : layout.height;
        components[c].prec = td->td_bitspersample;
        components[c].sgnd =
            (OPJ_UINT32)(td->td_sampleformat == SAMPLEFORMAT_INT);
    }
    image = opj_image_create(
        layout.samples, components,
        layout.mode == JPEG2000_YCBCR_PACKED ? OPJ_CLRSPC_SYCC
        : td->td_photometric == PHOTOMETRIC_RGB && layout.samples >= 3
            ? OPJ_CLRSPC_SRGB
            : OPJ_CLRSPC_GRAY);
    codec = opj_create_compress(OPJ_CODEC_J2K);
    stream = opj_stream_default_create(OPJ_STREAM_WRITE);
    if (image == NULL || codec == NULL || stream == NULL)
    {
        goto cleanup;
    }
    image->x1 = layout.width;
    image->y1 = layout.height;
    if (layout.mode == JPEG2000_YCBCR_PACKED)
    {
        JPEG2000LoadPackedYCbCr(state->pixels, &layout, image);
    }
    else
    {
        for (uint16_t c = 0; c < layout.samples; ++c)
        {
            OPJ_INT32 *samples = image->comps[c].data;
            for (tmsize_t i = 0; i < layout.pixels; ++i)
            {
                samples[i] = JPEG2000LoadSample(
                    state->pixels +
                        (i * layout.samples + c) * layout.bytes_per_sample,
                    td->td_bitspersample, components[c].sgnd);
            }
        }
    }

    opj_set_default_encoder_parameters(&parameters);
    parameters.tcp_numlayers = 1;
    parameters.tcp_rates[0] = 0;
    parameters.cp_disto_alloc = 1;
    parameters.irreversible = 0;
    parameters.cp_comment = emptyStr;

    if (state->strile_psnr > 0.0)
    {
        parameters.irreversible = 1;
        parameters.cp_disto_alloc = 0;
        parameters.cp_fixed_quality = 1;
        parameters.tcp_distoratio[0] = (float)state->strile_psnr;
    }
    else if (state->strile_ratio > 0.0 && layout.size > 0)
    {
        /* OpenJPEG budgets every component at the size of the first, which
         * subsampled chroma is not. Scale the rate so that the codestream
         * is the requested fraction of the strile. */
        const double full = (double)layout.samples * (double)layout.width *
                            (double)layout.height *
                            (double)td->td_bitspersample / 8.0;
        parameters.irreversible = 1;
        parameters.tcp_rates[0] =
            (float)(state->strile_ratio * full / (double)layout.size);
    }
    parameters.tcp_mct =
        (char)(td->td_photometric == PHOTOMETRIC_RGB && layout.samples == 3);
    /* A short strip or narrow image may need fewer than the default six
     * wavelet resolutions. Chroma components can be smaller still. */
    short_side = TIFFmin(layout.width, layout.height);
    short_side = TIFFmin(short_side, layout.chroma_width);
    short_side = TIFFmin(short_side, layout.chroma_height);
    while (parameters.numresolution > 1 &&
           short_side < (1U << (parameters.numresolution - 1)))
    {
        --parameters.numresolution;
    }

    opj_set_error_handler(codec, JPEG2000Error, tif);
    opj_set_warning_handler(codec, JPEG2000Warning, tif);
    opj_stream_set_write_function(stream, JPEG2000Write);
    opj_stream_set_skip_function(stream, JPEG2000SkipOutput);
    opj_stream_set_seek_function(stream, JPEG2000SeekOutput);
    opj_stream_set_user_data(stream, &output, NULL);

    if (!opj_setup_encoder(codec, &parameters, image) ||
        !opj_start_compress(codec, image, stream) ||
        !opj_encode(codec, stream) || !opj_end_compress(codec, stream) ||
        output.size == 0)
    {
        goto cleanup;
    }
    ok = JPEG2000FlushOutput(tif, &output);

cleanup:
    _TIFFfreeExt(tif, output.data);
    _TIFFfreeExt(tif, components);
    if (image != NULL)
    {
        opj_image_destroy(image);
    }
    if (stream != NULL)
    {
        opj_stream_destroy(stream);
    }
    if (codec != NULL)
    {
        opj_destroy_codec(codec);
    }
    state->size = 0;
    if (!ok)
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Cannot encode JPEG 2000 strile");
    }
    return ok;
}

int TIFFInitJPEG2000(TIFF *tif, int scheme)
{
    JPEG2000State *state;
    (void)scheme;
    if (!_TIFFMergeFields(tif, jpeg2000Fields, TIFFArrayCount(jpeg2000Fields)))
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Merging JPEG 2000 codec-specific tags failed");
        return 0;
    }
    tif->tif_data = (uint8_t *)_TIFFcallocExt(tif, 1, sizeof(JPEG2000State));
    if (tif->tif_data == NULL)
    {
        return 0;
    }
    state = (JPEG2000State *)tif->tif_data;
    state->vgetparent = tif->tif_tagmethods.vgetfield;
    tif->tif_tagmethods.vgetfield = JPEG2000VGetField;
    state->vsetparent = tif->tif_tagmethods.vsetfield;
    tif->tif_tagmethods.vsetfield = JPEG2000VSetField;

    if (tif->tif_mode == O_RDONLY)
    {
        tif->tif_seek = JPEG2000SeekRows;
    }
    tif->tif_predecode = JPEG2000PreDecode;
    tif->tif_decoderow = JPEG2000DecodeRow;
    tif->tif_decodestrip = JPEG2000Decode;
    tif->tif_decodetile = JPEG2000Decode;
    tif->tif_cleanup = JPEG2000Cleanup;
    tif->tif_preencode = JPEG2000PreEncode;
    tif->tif_encoderow = JPEG2000Encode;
    tif->tif_encodestrip = JPEG2000Encode;
    tif->tif_encodetile = JPEG2000Encode;
    tif->tif_postencode = JPEG2000PostEncode;
    return 1;
}

#endif /* JPEG2000_SUPPORT */
