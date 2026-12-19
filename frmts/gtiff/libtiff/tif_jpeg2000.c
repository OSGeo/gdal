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

#include <openjpeg.h>

/** @brief Diagnostic module name for the JPEG 2000 codec. */
static const char jpeg2000_module[] = "JPEG2000";

/** @brief Native-endian TIFF samples for the current strip or tile.
 *  @ingroup libtiff_private_jpeg2000
 */
typedef struct
{
    uint8_t *pixels;   /**< @brief Interleaved, native-endian samples. */
    tmsize_t capacity; /**< @brief Allocated sample storage. */
    tmsize_t size;     /**< @brief Number of sample bytes held. */
    tmsize_t position; /**< @brief Next byte to return or skip. */
    tmsize_t row_size; /**< @brief Number of bytes per decoded row. */
} JPEG2000State;

/** @brief Bounded OpenJPEG input view of a single TIFF strile.
 *  @ingroup libtiff_private_jpeg2000
 */
typedef struct
{
    const uint8_t *data; /**< @brief Borrowed compressed data. */
    OPJ_OFF_T size;      /**< @brief Length of the strile. */
    OPJ_OFF_T position;  /**< @brief Current stream offset. */
} JPEG2000Input;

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
    tmsize_t size; /**< @brief Total bytes of native TIFF samples. */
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
    layout->pixels =
        _TIFFMultiplySSize(tif, (tmsize_t)layout->width,
                           (tmsize_t)layout->height, jpeg2000_module);
    if (layout->pixels == 0)
    {
        return 0;
    }
    layout->size = _TIFFMultiplySSize(
        tif, layout->pixels,
        (tmsize_t)layout->samples * layout->bytes_per_sample, jpeg2000_module);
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
 *  All four compression values carry raw J2K codestreams. Aperio YCbCr
 *  (33003) needs chroma upsampling and colour conversion, which are not yet
 *  supported. Aperio RGB (33005) is written only for 8-bit unsigned RGB with
 *  contiguous samples, the layout Aperio uses; it is read like 34712. The
 *  meaning of 33004 is undocumented, so it is read like 34712 but never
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
         td->td_photometric != PHOTOMETRIC_RGB) ||
        (isTiled(tif) && td->td_tiledepth != 1))
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Unsupported TIFF sample layout");
        return 0;
    }
    if (td->td_compression == COMPRESSION_APERIO_JP2000_YCBCR)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Aperio YCbCr JPEG 2000 (compression %d) is not "
                      "supported",
                      COMPRESSION_APERIO_JP2000_YCBCR);
        return 0;
    }
    if (encode && td->td_compression == COMPRESSION_APERIO_JP2000_UNKNOWN)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Writing JPEG 2000 compression %d is not supported",
                      COMPRESSION_APERIO_JP2000_UNKNOWN);
        return 0;
    }
    if (encode && td->td_compression == COMPRESSION_APERIO_JP2000_RGB &&
        (td->td_photometric != PHOTOMETRIC_RGB || td->td_samplesperpixel != 3 ||
         td->td_bitspersample != 8 ||
         td->td_sampleformat != SAMPLEFORMAT_UINT ||
         td->td_planarconfig != PLANARCONFIG_CONTIG))
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "Aperio RGB JPEG 2000 (compression %d) requires 8-bit "
                      "unsigned RGB with contiguous samples",
                      COMPRESSION_APERIO_JP2000_RGB);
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

/** @brief Check a JP2 colour specification against the TIFF photometric.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  OpenJPEG returns components without colour conversion, so the JP2
 *  colour specification must describe the samples as the TIFF directory
 *  does. sRGB matches contiguous RGB. Greyscale matches MinIsBlack, and one
 *  plane of a separate-plane image, which JP2 cannot label as a colour
 *  channel. Everything else is refused: YCC, CMYK, CIELab, ICC profiles and
 *  other colour spaces, which OpenJPEG reports as OPJ_CLRSPC_UNKNOWN, and
 *  greyscale for MinIsWhite, since JP2 greyscale is min-is-black. Raw J2K
 *  codestreams carry no colour specification and are not checked.
 *
 *  Call this after decoding: OpenJPEG before 2.5.1 sets the colour space
 *  only when it decodes the image, not when it reads the header.
 *
 *  @param[in] tif TIFF handle.
 *  @param[in] image Decoded JP2 image.
 *  @return 1 for a matching colour specification or 0 on failure.
 */
static int JPEG2000CheckColour(TIFF *tif, const opj_image_t *image)
{
    const TIFFDirectory *td = &tif->tif_dir;
    if ((image->color_space == OPJ_CLRSPC_SRGB &&
         td->td_photometric == PHOTOMETRIC_RGB &&
         td->td_planarconfig == PLANARCONFIG_CONTIG) ||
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
 *  @param[in] tif TIFF handle.
 *  @param[in] image JPEG 2000 image.
 *  @param[in] width Expected component width.
 *  @param[in] height Expected component height.
 *  @param[in] samples Expected component count.
 *  @param[in] decoded Require sample storage after decode.
 *  @return 1 for a match or 0 on failure.
 */
static int JPEG2000CheckImage(TIFF *tif, const opj_image_t *image,
                              uint32_t width, uint32_t height, uint16_t samples,
                              int decoded)
{
    const TIFFDirectory *td = &tif->tif_dir;
    if (image->x1 >= image->x0 && image->x1 - image->x0 == width &&
        image->y1 >= image->y0 && image->y1 - image->y0 == height &&
        image->numcomps == samples)
    {
        uint16_t c;
        for (c = 0; c < samples; ++c)
        {
            const opj_image_comp_t *comp = &image->comps[c];
            if (comp->dx != 1 || comp->dy != 1 || comp->w != width ||
                comp->h != height || comp->prec != td->td_bitspersample ||
                comp->sgnd !=
                    (OPJ_UINT32)(td->td_sampleformat == SAMPLEFORMAT_INT) ||
                (decoded && comp->data == NULL))
            {
                break;
            }
        }
        if (c == samples)
        {
            return 1;
        }
    }
    TIFFErrorExtR(tif, jpeg2000_module,
                  "Codestream components do not match the TIFF strile");
    return 0;
}

/** @brief Decode and interleave one raw J2K strip or tile.
 *  @ingroup libtiff_private_jpeg2000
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
    int jp2 = 0;
    int ok = 0;
    (void)sample;

    state->size = 0;
    state->position = 0;
    state->row_size = 0;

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

    if (!opj_setup_decoder(codec, &parameters) ||
        !opj_decoder_set_strict_mode(codec, OPJ_TRUE) ||
        !opj_read_header(stream, codec, &image))
    {
        goto cleanup;
    }
    if (!JPEG2000CheckImage(tif, image, layout.width, layout.height,
                            layout.samples, 0))
    {
        goto cleanup;
    }

    /* Check libtiff's output allocation limit before decompressing. OpenJPEG
     * manages its own component and working memory. */
    if (!JPEG2000Reserve(tif, &state->pixels, &state->capacity, layout.size) ||
        !opj_decode(codec, stream, image) ||
        !opj_end_decompress(codec, stream) ||
        (jp2 && !JPEG2000CheckColour(tif, image)) ||
        !JPEG2000CheckImage(tif, image, layout.width, layout.height,
                            layout.samples, 1))
    {
        goto cleanup;
    }

    for (uint16_t c = 0; c < layout.samples; ++c)
    {
        const OPJ_INT32 *component = image->comps[c].data;
        if (layout.bytes_per_sample == 1)
        {
            for (tmsize_t i = 0; i < layout.pixels; ++i)
            {
                state->pixels[i * layout.samples + c] = (uint8_t)component[i];
            }
        }
        else
        {
            for (tmsize_t i = 0; i < layout.pixels; ++i)
            {
                const uint16_t value = (uint16_t)component[i];
                memcpy(state->pixels +
                           (i * layout.samples + c) * layout.bytes_per_sample,
                       &value, sizeof(value));
            }
        }
    }
    state->size = layout.size;
    state->row_size = layout.size / layout.height;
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

/** @brief Advance the scanline cursor inside the decoded strip.
 *  @ingroup libtiff_private_jpeg2000
 *
 *  Installed only on read-only handles. TIFFWriteScanline() refuses a
 *  skipped row before it changes the image only when tif_seek is
 *  _TIFFNoSeek, and this seek cannot move the encoder. Writable handles
 *  therefore read scanlines in order, as with the other compressed codecs.
 *
 *  @param[in,out] tif TIFF handle.
 *  @param[in] rows Number of rows to skip.
 *  @return 1 on success or 0 if the requested row is outside the strip.
 */
static int JPEG2000SeekRows(TIFF *tif, uint32_t rows)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    if (state->row_size == 0 ||
        rows >= (uint64_t)((state->size - state->position) / state->row_size))
    {
        TIFFErrorExtR(tif, jpeg2000_module, "Seek exceeds decoded strip");
        return 0;
    }
    state->position += (tmsize_t)rows * state->row_size;
    return 1;
}

/** @brief Free JPEG 2000 state and reset the compression callbacks.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 */
static void JPEG2000Cleanup(TIFF *tif)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    _TIFFfreeExt(tif, state->pixels);
    _TIFFfreeExt(tif, state);
    tif->tif_data = NULL;
    _TIFFSetDefaultCompressionState(tif);
}

/** @brief Prepare to accumulate native-endian samples for a new strile.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 *  @param[in] sample Plane index, unused.
 *  @return 1 on success or 0 if the TIFF layout is unsupported.
 */
static int JPEG2000PreEncode(TIFF *tif, uint16_t sample)
{
    JPEG2000State *state = (JPEG2000State *)tif->tif_data;
    (void)sample;
    state->size = 0;
    state->position = 0;
    state->row_size = 0;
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

    /* For scanline writes, the next row may have extended ImageLength. */
    if ((tif->tif_flags & TIFF_SCANLINESTRIP) &&
        (td->td_row >= td->td_imagelength ||
         state->size != (tmsize_t)(td->td_row % td->td_rowsperstrip) *
                            (tmsize_t)(layout.size / layout.height)))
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

/** @brief Encode the complete strile as a lossless J2K codestream.
 *  @ingroup libtiff_private_jpeg2000
 *  @param[in,out] tif TIFF handle.
 *  @return 1 on success or 0 on codec, allocation, or output failure.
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

    if (!JPEG2000WriteLayout(tif, &layout))
    {
        return 0;
    }
    if (state->size != layout.size)
    {
        TIFFErrorExtR(tif, jpeg2000_module,
                      "JPEG 2000 requires a complete strip or tile");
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
        components[c].dx = 1;
        components[c].dy = 1;
        components[c].w = layout.width;
        components[c].h = layout.height;
        components[c].prec = td->td_bitspersample;
        components[c].sgnd =
            (OPJ_UINT32)(td->td_sampleformat == SAMPLEFORMAT_INT);
    }
    image = opj_image_create(layout.samples, components,
                             td->td_photometric == PHOTOMETRIC_RGB &&
                                     layout.samples >= 3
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
    for (uint16_t c = 0; c < layout.samples; ++c)
    {
        OPJ_INT32 *samples = image->comps[c].data;
        for (tmsize_t i = 0; i < layout.pixels; ++i)
        {
            samples[i] =
                JPEG2000LoadSample(state->pixels + (i * layout.samples + c) *
                                                       layout.bytes_per_sample,
                                   td->td_bitspersample, components[c].sgnd);
        }
    }

    opj_set_default_encoder_parameters(&parameters);
    parameters.tcp_numlayers = 1;
    parameters.tcp_rates[0] = 0;
    parameters.cp_disto_alloc = 1;
    parameters.irreversible = 0;
    parameters.tcp_mct =
        (char)(td->td_photometric == PHOTOMETRIC_RGB && layout.samples == 3);
    /* A short strip or narrow image may need fewer than the default six
     * wavelet resolutions. */
    short_side = TIFFmin(layout.width, layout.height);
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
    (void)scheme;
    tif->tif_data = (uint8_t *)_TIFFcallocExt(tif, 1, sizeof(JPEG2000State));
    if (tif->tif_data == NULL)
    {
        return 0;
    }

    if (tif->tif_mode == O_RDONLY)
    {
        tif->tif_seek = JPEG2000SeekRows;
    }
    tif->tif_predecode = JPEG2000PreDecode;
    tif->tif_decoderow = JPEG2000Decode;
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
