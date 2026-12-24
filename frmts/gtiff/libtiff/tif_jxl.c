/*
 * Copyright (c) 2021-2026, Airbus DS Intelligence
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
 * @file
 * @brief Strip and tile compression with JPEG-XL codestreams.
 * @ingroup libtiff_private_jxl
 */

#include "tiffiop.h"

#ifdef JXL_SUPPORT

#include <jxl/decode.h>
#include <jxl/encode.h>

#include <stdint.h>

#include <assert.h>

/**
 * @brief JXLState::state flag set once the codec is set up for decoding.
 * @ingroup libtiff_private_jxl
 */
#define LSTATE_INIT_DECODE 0x01
/**
 * @brief JXLState::state flag set once the codec is set up for encoding.
 * @ingroup libtiff_private_jxl
 */
#define LSTATE_INIT_ENCODE 0x02

#ifdef HAVE_JxlEncoderInitExtraChannelInfo
/**
 * @brief Defined if libjxl can encode extra channels other than one alpha
 * channel.
 * @ingroup libtiff_private_jxl
 */
#define HAVE_JxlExtraChannels
#endif

/**
 * @brief State of the JPEG-XL codec for one open TIFF handle.
 * @ingroup libtiff_private_jxl
 *
 * TIFFInitJXL() allocates the block and JXLCleanup() releases it, together
 * with the buffer and the decoder that it owns.
 */
typedef struct
{
    /** @brief Current mode: 0, LSTATE_INIT_DECODE or LSTATE_INIT_ENCODE. */
    int state;

    /** @brief TRUE, the default, for lossless encoding; FALSE for lossy. */
    int lossless;
    /** @brief Encoder effort, from 1 to 9; 5 by default. */
    int effort;
    /** @brief Butteraugli distance for lossy encoding, 0 to 15; default 1. */
    float distance;
    /**
     * @brief Distance for alpha channels, 0 to 15, or -1, the default, to
     * treat them like the main channels.
     */
    float alpha_distance;

    /** @brief Width in pixels of the current strip or tile. */
    uint32_t segment_width;
    /** @brief Height in rows of the current strip or tile. */
    uint32_t segment_height;

    /** @brief Size in bytes of the current strip or tile, uncompressed. */
    unsigned int uncompressed_size;
    /** @brief Allocated size in bytes of uncompressed_buffer. */
    unsigned int uncompressed_alloc;
    /** @brief Owned buffer for one uncompressed strip or tile, or NULL. */
    uint8_t *uncompressed_buffer;
    /** @brief Number of bytes of the strip or tile already transferred. */
    unsigned int uncompressed_offset;

    /** @brief Owned decoder, reused between strips and tiles, or NULL. */
    JxlDecoder *decoder;

    /** @brief Parent tag getter, restored by JXLCleanup(). */
    TIFFVGetMethod vgetparent;
    /** @brief Parent tag setter, restored by JXLCleanup(). */
    TIFFVSetMethod vsetparent;
} JXLState;

/**
 * @brief Get the codec state of a TIFF handle.
 * @ingroup libtiff_private_jxl
 *
 * @param[in] tif Handle that uses this codec; evaluated once.
 * @return Borrowed pointer to the codec state.
 */
#define GetJXLState(tif) ((JXLState *)(tif)->tif_data)
/**
 * @brief Get the codec state of a TIFF handle, for decoding.
 * @ingroup libtiff_private_jxl
 *
 * @param[in] tif Handle that uses this codec; evaluated once.
 * @return Borrowed pointer to the codec state.
 */
#define JXLDecoderState(tif) GetJXLState(tif)
/**
 * @brief Get the codec state of a TIFF handle, for encoding.
 * @ingroup libtiff_private_jxl
 *
 * @param[in] tif Handle that uses this codec; evaluated once.
 * @return Borrowed pointer to the codec state.
 */
#define JXLEncoderState(tif) GetJXLState(tif)

static int JXLEncode(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s);
static int JXLDecode(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s);

/**
 * @brief Get the libjxl sample type for the current directory.
 * @ingroup libtiff_private_jxl
 *
 * The supported samples are 8-bit and 16-bit unsigned integers, and 16-bit
 * and 32-bit IEEE floating point.
 *
 * @param[in] tif Handle whose SampleFormat and BitsPerSample are read.
 * @return A JxlDataType value, or -1, with an error reported, for any other
 * combination.
 */
static int GetJXLDataType(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;
    static const char module[] = "GetJXLDataType";

    if (td->td_sampleformat == SAMPLEFORMAT_UINT && td->td_bitspersample == 8)
    {
        return JXL_TYPE_UINT8;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_UINT && td->td_bitspersample == 16)
    {
        return JXL_TYPE_UINT16;
    }

    /* 20210903: Not supported yet by libjxl*/
    /*
    if( td->td_sampleformat == SAMPLEFORMAT_INT &&
            td->td_bitspersample == 32 )
    {
        return JXL_TYPE_UINT32;
    }
    */

    if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP &&
        td->td_bitspersample == 32)
    {
        return JXL_TYPE_FLOAT;
    }

    if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP &&
        td->td_bitspersample == 16)
    {
        return JXL_TYPE_FLOAT16;
    }

    TIFFErrorExtR(
        tif, module,
        "Unsupported combination of SampleFormat(=%d) and BitsPerSample(=%d)",
        td->td_sampleformat, td->td_bitspersample);
    return -1;
}

/**
 * @brief Get the size of one sample of a libjxl sample type.
 * @ingroup libtiff_private_jxl
 *
 * @param[in] dtype Sample type.
 * @return Size in bytes, or 0 for a type that this codec does not use.
 */
static int GetJXLDataTypeSize(JxlDataType dtype)
{
    switch (dtype)
    {
        case JXL_TYPE_UINT8:
            return 1;
        case JXL_TYPE_UINT16:
            return 2;
        case JXL_TYPE_FLOAT:
            return 4;
        case JXL_TYPE_FLOAT16:
            return 2;
        default:
            return 0;
    }
}

/**
 * @brief Accept the tags of a directory without changing them.
 * @ingroup libtiff_private_jxl
 *
 * @param[in] tif Unused.
 * @return Always 1.
 */
static int JXLFixupTags(TIFF *tif)
{
    (void)tif;
    return 1;
}

/**
 * @brief Prepare the codec for decoding, ending any encoding mode.
 * @ingroup libtiff_private_jxl
 *
 * @param[in,out] tif Handle whose codec state is changed.
 * @return Always 1.
 */
static int JXLSetupDecode(TIFF *tif)
{
    JXLState *sp = JXLDecoderState(tif);

    assert(sp != NULL);

    /* if we were last encoding, terminate this mode */
    if (sp->state & LSTATE_INIT_ENCODE)
    {
        sp->state = 0;
    }

    sp->state |= LSTATE_INIT_DECODE;
    return 1;
}

/**
 * @brief Set the size of the current strip or tile and allocate its buffer.
 * @ingroup libtiff_private_jxl
 *
 * The last strip is shortened to the rows that remain in the image. The
 * buffer is kept if it is already large enough, and its contents are not
 * cleared.
 *
 * @param[in] tif Handle whose directory gives the geometry and sample type.
 * @param[in,out] sp Codec state, whose segment size, buffer and offset are
 * set.
 * @param[in] module Function name to use in error messages.
 * @retval 1 The buffer is ready and the offset is 0.
 * @retval 0 The sample type is not supported, the strip or tile is too large,
 * or allocation failed. An error is reported and the buffer is released.
 */
static int SetupUncompressedBuffer(TIFF *tif, JXLState *sp, const char *module)
{
    TIFFDirectory *td = &tif->tif_dir;
    uint64_t new_size_64;
    uint64_t new_alloc_64;
    unsigned int new_size;
    unsigned int new_alloc;

    sp->uncompressed_offset = 0;

    if (isTiled(tif))
    {
        sp->segment_width = td->td_tilewidth;
        sp->segment_height = td->td_tilelength;
    }
    else
    {
        sp->segment_width = td->td_imagewidth;
        sp->segment_height = td->td_imagelength - td->td_row;
        if (sp->segment_height > td->td_rowsperstrip)
        {
            sp->segment_height = td->td_rowsperstrip;
        }
    }

    const int dtypeAsInt = GetJXLDataType(tif);
    if (dtypeAsInt < 0)
    {
        _TIFFfreeExt(tif, sp->uncompressed_buffer);
        sp->uncompressed_buffer = 0;
        sp->uncompressed_alloc = 0;
        return 0;
    }
    const JxlDataType dtype = (JxlDataType)dtypeAsInt;
    const int nBytesPerSample = GetJXLDataTypeSize(dtype);
    new_size_64 = (uint64_t)sp->segment_width * sp->segment_height *
                  (uint64_t)nBytesPerSample;
    if (td->td_planarconfig == PLANARCONFIG_CONTIG)
    {
        new_size_64 *= td->td_samplesperpixel;
    }

    new_size = (unsigned int)new_size_64;
    sp->uncompressed_size = new_size;

    /* add some margin */
    new_alloc_64 = 100 + new_size_64 + new_size_64 / 3;
    new_alloc = (unsigned int)new_alloc_64;
    if (new_alloc != new_alloc_64)
    {
        TIFFErrorExtR(tif, module, "Too large uncompressed strip/tile");
        _TIFFfreeExt(tif, sp->uncompressed_buffer);
        sp->uncompressed_buffer = 0;
        sp->uncompressed_alloc = 0;
        return 0;
    }

    if (sp->uncompressed_alloc < new_alloc)
    {
        _TIFFfreeExt(tif, sp->uncompressed_buffer);
        sp->uncompressed_buffer = (uint8_t *)_TIFFmallocExt(tif, new_alloc);
        if (!sp->uncompressed_buffer)
        {
            TIFFErrorExtR(tif, module, "Cannot allocate buffer");
            _TIFFfreeExt(tif, sp->uncompressed_buffer);
            sp->uncompressed_buffer = 0;
            sp->uncompressed_alloc = 0;
            return 0;
        }
        sp->uncompressed_alloc = new_alloc;
    }

    return 1;
}

/**
 * @brief Decode a whole strip or tile into the codec's buffer.
 * @ingroup libtiff_private_jxl
 *
 * The raw data must hold the complete codestream. Its size, bit depth and
 * number of channels are checked against the directory. Extra channels, which
 * libjxl decodes separately, are interleaved with the main channels. If the
 * encoder left out an opaque alpha channel, it is restored.
 *
 * @param[in,out] tif Handle with the raw data loaded.
 * @param[in] s Unused sample plane.
 * @retval 1 The pixels are ready for JXLDecode().
 * @retval 0 The codestream is invalid or does not match the directory, or
 * allocation failed. The contents of the codec's buffer are then unspecified.
 */
static int JXLPreDecode(TIFF *tif, uint16_t s)
{
    static const char module[] = "JXLPreDecode";
    JXLState *sp = JXLDecoderState(tif);
    TIFFDirectory *td = &tif->tif_dir;

    (void)s;
    assert(sp != NULL);
    if (sp->state != LSTATE_INIT_DECODE)
    {
        tif->tif_setupdecode(tif);
    }

    const int jxlDataType = GetJXLDataType(tif);
    if (jxlDataType < 0)
    {
        return 0;
    }

    if (!SetupUncompressedBuffer(tif, sp, module))
    {
        return 0;
    }

    if (sp->decoder == NULL)
    {
        sp->decoder = JxlDecoderCreate(NULL);
        if (sp->decoder == NULL)
        {
            TIFFErrorExtR(tif, module, "JxlDecoderCreate() failed");
            return 0;
        }
    }
    else
    {
        JxlDecoderReset(sp->decoder);
    }

    JxlDecoderStatus status;
    status = JxlDecoderSubscribeEvents(sp->decoder,
                                       JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE);
    if (status != JXL_DEC_SUCCESS)
    {
        TIFFErrorExtR(tif, module, "JxlDecoderSubscribeEvents() failed");
        return 0;
    }

    status = JxlDecoderSetInput(sp->decoder, (const uint8_t *)tif->tif_rawcp,
                                (size_t)tif->tif_rawcc);
    if (status != JXL_DEC_SUCCESS)
    {
        TIFFErrorExtR(tif, module, "JxlDecoderSetInput() failed with %u",
                      status);
        return 0;
    }

    status = JxlDecoderProcessInput(sp->decoder);
    if (status != JXL_DEC_BASIC_INFO)
    {
        TIFFErrorExtR(tif, module, "JxlDecoderProcessInput() failed with %u",
                      status);
        JxlDecoderReleaseInput(sp->decoder);
        return 0;
    }

    JxlBasicInfo info;
    status = JxlDecoderGetBasicInfo(sp->decoder, &info);
    if (status != JXL_DEC_SUCCESS)
    {
        TIFFErrorExtR(tif, module, "JxlDecoderGetBasicInfo() failed with %u",
                      status);
        JxlDecoderReleaseInput(sp->decoder);
        return 0;
    }

    if (sp->segment_width != info.xsize)
    {
        TIFFErrorExtR(tif, module,
                      "JXL basic info xsize = %u, whereas %u was expected",
                      info.xsize, sp->segment_width);
        JxlDecoderReleaseInput(sp->decoder);
        return 0;
    }

    if (sp->segment_height != info.ysize)
    {
        TIFFErrorExtR(tif, module,
                      "JXL basic info ysize = %u, whereas %u was expected",
                      info.ysize, sp->segment_height);
        JxlDecoderReleaseInput(sp->decoder);
        return 0;
    }

    if (td->td_bitspersample != info.bits_per_sample)
    {
        TIFFErrorExtR(
            tif, module,
            "JXL basic info bits_per_sample = %u, whereas %d was expected",
            info.bits_per_sample, td->td_bitspersample);
        JxlDecoderReleaseInput(sp->decoder);
        return 0;
    }

    // libjxl >= 0.13 encoder can strip a fully opaque alpha channel
    // from the resulting codestream.
    int bAlphaStripped = 0;
    if (td->td_planarconfig == PLANARCONFIG_CONTIG && info.alpha_bits == 0 &&
        td->td_extrasamples > 0 &&
        (td->td_sampleinfo[0] == EXTRASAMPLE_UNASSALPHA ||
         td->td_sampleinfo[0] == EXTRASAMPLE_ASSOCALPHA) &&
        info.num_color_channels + info.num_extra_channels + 1 ==
            td->td_samplesperpixel)
    {
        bAlphaStripped = 1;
    }

    if (td->td_planarconfig == PLANARCONFIG_CONTIG)
    {
        if ((int)(info.num_color_channels + info.num_extra_channels) +
                bAlphaStripped !=
            td->td_samplesperpixel)
        {
            TIFFErrorExtR(
                tif, module,
                "JXL basic info channels = %d, whereas %d was expected",
                (int)(info.num_color_channels + info.num_extra_channels),
                td->td_samplesperpixel);
            JxlDecoderReleaseInput(sp->decoder);
            return 0;
        }
        if (bAlphaStripped && info.num_extra_channels > 0)
        {
            // cannot happen with GDAL-created tif files, but check anyhow
            TIFFErrorExtR(tif, module,
                          "Decoding a JXL codestream with stripped alpha "
                          "and additional extra channels "
                          "(JXL_ENC_FRAME_SETTING_STRIP_ALPHA=2) is "
                          "not (yet) supported");
            JxlDecoderReleaseInput(sp->decoder);
            return 0;
        }
    }
    else
    {
        if (info.num_color_channels != 1 || info.alpha_bits > 0 ||
            info.num_extra_channels > 0)
        {
            TIFFErrorExtR(tif, module,
                          "JXL basic info invalid number of channels");
            JxlDecoderReleaseInput(sp->decoder);
            return 0;
        }
    }

    JxlPixelFormat format = {0};
    format.data_type = (JxlDataType)jxlDataType;
    format.endianness = JXL_NATIVE_ENDIAN;
    format.align = 0;
    // alpha_bits is set even for a gray, gray, Alpha, gray, gray
    // or for R, G, B, undefined, Alpha
    // Probably a defect of libjxl: https://github.com/libjxl/libjxl/issues/1773
    // So for num_color_channels==3, num_color_channels > 1 and
    // alpha_bits != 0, get information of the first extra channel to
    // check if it is alpha, to detect R, G, B, Alpha, undefined.
    // Note: there's no difference in the codestream if writing RGBAU
    // as num_channels == 3 with 2 extra channels the first one being
    // explicitly set to alpha, or with num_channels == 4.
    int bAlphaEmbedded = 0;
    if (info.alpha_bits != 0)
    {
        if ((info.num_color_channels == 3 || info.num_color_channels == 1) &&
            (info.num_extra_channels == 1))
        {
            bAlphaEmbedded = 1;
        }
        else if (info.num_color_channels == 3 && info.num_extra_channels > 1)
        {
            JxlExtraChannelInfo extra_channel_info;
            memset(&extra_channel_info, 0, sizeof(extra_channel_info));
            if (JxlDecoderGetExtraChannelInfo(
                    sp->decoder, 0, &extra_channel_info) == JXL_DEC_SUCCESS &&
                extra_channel_info.type == JXL_CHANNEL_ALPHA)
            {
                bAlphaEmbedded = 1;
            }
        }
    }
    uint32_t nFirstExtraChannel = (bAlphaEmbedded) ? 1 : 0;
    unsigned int main_buffer_size = sp->uncompressed_size;
    unsigned int channel_size = main_buffer_size / td->td_samplesperpixel;
    uint8_t *extra_channel_buffer = NULL;

    int nBytesPerSample = GetJXLDataTypeSize(format.data_type);

    if (nFirstExtraChannel < info.num_extra_channels)
    {
        int nExtraChannelsToExtract =
            (int)(info.num_extra_channels - nFirstExtraChannel);
        format.num_channels = 1;
        main_buffer_size =
            channel_size * (info.num_color_channels + (bAlphaEmbedded ? 1 : 0));
        extra_channel_buffer = (uint8_t *)_TIFFmallocExt(
            tif, (tmsize_t)channel_size * nExtraChannelsToExtract);
        if (extra_channel_buffer == NULL)
        {
            return 0;
        }
        for (int i = 0; i < nExtraChannelsToExtract; ++i)
        {
            size_t buffer_size;
            const uint32_t iCorrectedIdx = (uint32_t)i + nFirstExtraChannel;

            if (JxlDecoderExtraChannelBufferSize(sp->decoder, &format,
                                                 &buffer_size, iCorrectedIdx) !=
                JXL_DEC_SUCCESS)
            {
                TIFFErrorExtR(tif, module,
                              "JxlDecoderExtraChannelBufferSize failed()");
                _TIFFfreeExt(tif, extra_channel_buffer);
                return 0;
            }
            if (buffer_size != channel_size)
            {
                TIFFErrorExtR(tif, module,
                              "JxlDecoderExtraChannelBufferSize returned "
                              "%" TIFF_SIZE_FORMAT ", expecting %u",
                              buffer_size, channel_size);
                _TIFFfreeExt(tif, extra_channel_buffer);
                return 0;
            }

#ifdef CHECK_CONSISTENCY
            // Check consistency of JXL codestream header regarding
            // extra alpha channels and TIFF ExtraSamples tag
            JxlExtraChannelInfo extra_channel_info;
            memset(&extra_channel_info, 0, sizeof(extra_channel_info));
            if (JxlDecoderGetExtraChannelInfo(sp->decoder, iCorrectedIdx,
                                              &extra_channel_info) ==
                JXL_DEC_SUCCESS)
            {
                if (extra_channel_info.type == JXL_CHANNEL_ALPHA &&
                    !extra_channel_info.alpha_premultiplied)
                {
                    if (iCorrectedIdx < td->td_extrasamples &&
                        td->td_sampleinfo[iCorrectedIdx] ==
                            EXTRASAMPLE_UNASSALPHA)
                    {
                        // ok
                    }
                    else
                    {
                        TIFFWarningExtR(tif, module,
                                        "Unpremultiplied alpha channel "
                                        "expected from JXL codestream "
                                        "in extra channel %d, but other value "
                                        "found in ExtraSamples tag",
                                        iCorrectedIdx);
                    }
                }
                else if (extra_channel_info.type == JXL_CHANNEL_ALPHA &&
                         extra_channel_info.alpha_premultiplied)
                {
                    if (iCorrectedIdx < td->td_extrasamples &&
                        td->td_sampleinfo[iCorrectedIdx] ==
                            EXTRASAMPLE_ASSOCALPHA)
                    {
                        // ok
                    }
                    else
                    {
                        TIFFWarningExtR(tif, module,
                                        "Premultiplied alpha channel expected "
                                        "from JXL codestream "
                                        "in extra channel %u, but other value "
                                        "found in ExtraSamples tag",
                                        iCorrectedIdx);
                    }
                }
                else if (iCorrectedIdx < td->td_extrasamples &&
                         td->td_sampleinfo[iCorrectedIdx] ==
                             EXTRASAMPLE_UNASSALPHA)
                {
                    TIFFWarningExtR(tif, module,
                                    "Unpremultiplied alpha channel expected "
                                    "from ExtraSamples tag "
                                    "in extra channel %u, but other value "
                                    "found in JXL codestream",
                                    iCorrectedIdx);
                }
                else if (iCorrectedIdx < td->td_extrasamples &&
                         td->td_sampleinfo[iCorrectedIdx] ==
                             EXTRASAMPLE_ASSOCALPHA)
                {
                    TIFFWarningExtR(tif, module,
                                    "Premultiplied alpha channel expected from "
                                    "ExtraSamples tag "
                                    "in extra channel %u, but other value "
                                    "found in JXL codestream",
                                    iCorrectedIdx);
                }
            }
#endif
            if (JxlDecoderSetExtraChannelBuffer(
                    sp->decoder, &format,
                    extra_channel_buffer + (size_t)i * channel_size,
                    channel_size,
                    (uint32_t)i + nFirstExtraChannel) != JXL_DEC_SUCCESS)
            {
                TIFFErrorExtR(tif, module,
                              "JxlDecoderSetExtraChannelBuffer failed()");
                _TIFFfreeExt(tif, extra_channel_buffer);
                return 0;
            }
        }
    }

    format.num_channels = info.num_color_channels;
    if (bAlphaEmbedded)
    {
        format.num_channels++;
    }
    if (bAlphaStripped)
    {
        main_buffer_size = channel_size * info.num_color_channels;
    }

    status = JxlDecoderProcessInput(sp->decoder);
    if (status != JXL_DEC_NEED_IMAGE_OUT_BUFFER)
    {
        TIFFErrorExtR(tif, module,
                      "JxlDecoderProcessInput() (second call) failed with %u",
                      status);
        JxlDecoderReleaseInput(sp->decoder);
        _TIFFfreeExt(tif, extra_channel_buffer);
        return 0;
    }

    status = JxlDecoderSetImageOutBuffer(
        sp->decoder, &format, sp->uncompressed_buffer, main_buffer_size);
    if (status != JXL_DEC_SUCCESS)
    {
        TIFFErrorExtR(tif, module,
                      "JxlDecoderSetImageOutBuffer() failed with %u", status);
        JxlDecoderReleaseInput(sp->decoder);
        _TIFFfreeExt(tif, extra_channel_buffer);
        return 0;
    }

    status = JxlDecoderProcessInput(sp->decoder);
    if (status != JXL_DEC_FULL_IMAGE)
    {
        TIFFErrorExtR(tif, module,
                      "JxlDecoderProcessInput() (third call) failed with %u",
                      status);
        JxlDecoderReleaseInput(sp->decoder);
        _TIFFfreeExt(tif, extra_channel_buffer);
        return 0;
    }
    if (bAlphaStripped)
    {
        // Spread color pixels to their final position, from the end of the
        // buffer so that source and target never overlap destructively, and
        // add an opaque alpha value.
        uint8_t abyOpaque[4] = {0, 0, 0, 0};
        switch (format.data_type)
        {
            case JXL_TYPE_UINT8:
                abyOpaque[0] = 0xFF;
                break;
            case JXL_TYPE_UINT16:
            {
                const uint16_t v = 0xFFFF;
                memcpy(abyOpaque, &v, sizeof(v));
                break;
            }
            case JXL_TYPE_FLOAT16:
            {
                const uint16_t v = 0x3C00; /* 1.0 as IEEE half */
                memcpy(abyOpaque, &v, sizeof(v));
                break;
            }
            case JXL_TYPE_FLOAT:
            {
                const float v = 1.0f;
                memcpy(abyOpaque, &v, sizeof(v));
                break;
            }
            default:
                break;
        }
        const unsigned int nColorSize =
            info.num_color_channels * (unsigned int)nBytesPerSample;
        const unsigned int nColorPlusAlphaSize =
            nColorSize + (unsigned int)nBytesPerSample;
        const unsigned int nNumPixels = info.xsize * info.ysize;
        for (unsigned int k = nNumPixels; k > 0;)
        {
            --k;
            uint8_t *pabyDst =
                sp->uncompressed_buffer + (size_t)k * nColorPlusAlphaSize;
            memmove(pabyDst, sp->uncompressed_buffer + (size_t)k * nColorSize,
                    nColorSize);
            memcpy(pabyDst + nColorSize, abyOpaque, (size_t)nBytesPerSample);
        }
    }
    if (nFirstExtraChannel < info.num_extra_channels)
    {
        // first reorder the main buffer
        const int nMainChannels = bAlphaEmbedded
                                      ? (int)(info.num_color_channels + 1)
                                      : (int)info.num_color_channels;
        const unsigned int mainPixSize =
            (unsigned)nMainChannels * (unsigned)nBytesPerSample;
        const unsigned int fullPixSize =
            (unsigned)td->td_samplesperpixel * (unsigned)nBytesPerSample;
        assert(fullPixSize > mainPixSize);

        /* Find min value of k such that k * fullPixSize >= (k + 1) *
         * mainPixSize:
         * ==> k = ceil(mainPixSize / (fullPixSize - mainPixSize))
         * ==> k = (mainPixSize + (fullPixSize - mainPixSize) - 1) /
         * (fullPixSize - mainPixSize)
         * ==> k = (fullPixSize - 1) / (fullPixSize - mainPixSize)
         */
        const unsigned int nNumPixels = info.xsize * info.ysize;
        unsigned int outOff = sp->uncompressed_size - fullPixSize;
        unsigned int inOff = main_buffer_size - mainPixSize;
        const unsigned int kThreshold =
            (fullPixSize - 1) / (fullPixSize - mainPixSize);
        if (mainPixSize == 1)
        {
            for (unsigned int k = kThreshold; k < nNumPixels; ++k)
            {
                memcpy(sp->uncompressed_buffer + outOff,
                       sp->uncompressed_buffer + inOff, /*mainPixSize=*/1);
                inOff -= /*mainPixSize=*/1;
                outOff -= fullPixSize;
            }
        }
        else if (mainPixSize == 2)
        {
            for (unsigned int k = kThreshold; k < nNumPixels; ++k)
            {
                memcpy(sp->uncompressed_buffer + outOff,
                       sp->uncompressed_buffer + inOff, /*mainPixSize=*/2);
                inOff -= /*mainPixSize=*/2;
                outOff -= fullPixSize;
            }
        }
        else if (mainPixSize == 3)
        {
            for (unsigned int k = kThreshold; k < nNumPixels; ++k)
            {
                memcpy(sp->uncompressed_buffer + outOff,
                       sp->uncompressed_buffer + inOff, /*mainPixSize=*/3);
                inOff -= /*mainPixSize=*/3;
                outOff -= fullPixSize;
            }
        }
        else if (mainPixSize == 4)
        {
            for (unsigned int k = kThreshold; k < nNumPixels; ++k)
            {
                memcpy(sp->uncompressed_buffer + outOff,
                       sp->uncompressed_buffer + inOff, /*mainPixSize=*/4);
                inOff -= /*mainPixSize=*/4;
                outOff -= fullPixSize;
            }
        }
        else if (mainPixSize == 3 * 2)
        {
            for (unsigned int k = kThreshold; k < nNumPixels; ++k)
            {
                memcpy(sp->uncompressed_buffer + outOff,
                       sp->uncompressed_buffer + inOff, /*mainPixSize=*/3 * 2);
                inOff -= /*mainPixSize=*/3 * 2;
                outOff -= fullPixSize;
            }
        }
        else if (mainPixSize == 4 * 2)
        {
            for (unsigned int k = kThreshold; k < nNumPixels; ++k)
            {
                memcpy(sp->uncompressed_buffer + outOff,
                       sp->uncompressed_buffer + inOff, /*mainPixSize=*/4 * 2);
                inOff -= /*mainPixSize=*/4 * 2;
                outOff -= fullPixSize;
            }
        }
        else
        {
            for (unsigned int k = kThreshold; k < nNumPixels; ++k)
            {
                memcpy(sp->uncompressed_buffer + outOff,
                       sp->uncompressed_buffer + inOff, mainPixSize);
                inOff -= mainPixSize;
                outOff -= fullPixSize;
            }
        }

        const unsigned nLastIterations =
            kThreshold < nNumPixels ? kThreshold : nNumPixels;
        /* Last iterations need memmove() because of overlapping between */
        /* source and target regions. */
        for (unsigned int k = nLastIterations; k > 1;)
        {
            --k;
            memmove(sp->uncompressed_buffer + outOff,
                    sp->uncompressed_buffer + inOff, mainPixSize);
            inOff -= mainPixSize;
            outOff -= fullPixSize;
        }

        // then copy over the data from the extra_channel_buffer
        const int nExtraChannelsToExtract =
            (int)(info.num_extra_channels - nFirstExtraChannel);
        for (int i = 0; i < nExtraChannelsToExtract; ++i)
        {
            outOff = (unsigned)(i + nMainChannels) * (unsigned)nBytesPerSample;
            uint8_t *channel_buffer =
                extra_channel_buffer + (size_t)i * channel_size;
            if (nBytesPerSample == 1)
            {
                for (; outOff < sp->uncompressed_size;
                     outOff += fullPixSize,
                     channel_buffer += /*nBytesPerSample=*/1)
                {
                    memcpy(sp->uncompressed_buffer + outOff, channel_buffer,
                           /*nBytesPerSample=*/1);
                }
            }
            else if (nBytesPerSample == 2)
            {
                for (; outOff < sp->uncompressed_size;
                     outOff += fullPixSize,
                     channel_buffer += /*nBytesPerSample=*/2)
                {
                    memcpy(sp->uncompressed_buffer + outOff, channel_buffer,
                           /*nBytesPerSample=*/2);
                }
            }
            else
            {
                assert(nBytesPerSample == 4);
                for (; outOff < sp->uncompressed_size;
                     outOff += fullPixSize, channel_buffer += nBytesPerSample)
                {
                    memcpy(sp->uncompressed_buffer + outOff, channel_buffer,
                           (size_t)nBytesPerSample);
                }
            }
        }
        _TIFFfreeExt(tif, extra_channel_buffer);
    }

    /*const size_t nRemaining = */ JxlDecoderReleaseInput(sp->decoder);
    /*if( nRemaining != 0 )
    {
        TIFFErrorExtR(tif, module,
                     "JxlDecoderReleaseInput(): %u input bytes remaining",
                     (unsigned)nRemaining);
    }*/

    return 1;
}

/**
 * @brief Copy the next decoded bytes of a strip or tile to the caller.
 * @ingroup libtiff_private_jxl
 *
 * @pre JXLPreDecode() succeeded for the strip or tile.
 *
 * @param[in,out] tif Handle whose codec state holds the decoded pixels.
 * @param[out] op Destination of at least occ bytes.
 * @param[in] occ Number of bytes to copy; must not be negative.
 * @param[in] s Unused sample plane.
 * @retval 1 The bytes were copied and the offset was advanced.
 * @retval 0 There is no buffer, or fewer than occ bytes remain. An error is
 * reported and op is unchanged.
 */
static int JXLDecode(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s)
{
    static const char module[] = "JXLDecode";
    JXLState *sp = JXLDecoderState(tif);

    (void)s;
    assert(sp != NULL);
    assert(sp->state == LSTATE_INIT_DECODE);

    if (sp->uncompressed_buffer == 0)
    {
        TIFFErrorExtR(tif, module, "Uncompressed buffer not allocated");
        return 0;
    }

    if ((uint64_t)sp->uncompressed_offset + (uint64_t)occ >
        sp->uncompressed_size)
    {
        TIFFErrorExtR(tif, module, "Too many bytes read");
        return 0;
    }

    memcpy(op, sp->uncompressed_buffer + sp->uncompressed_offset, (size_t)occ);
    sp->uncompressed_offset += (unsigned)occ;

    return 1;
}

/**
 * @brief Prepare the codec for encoding, ending any decoding mode.
 * @ingroup libtiff_private_jxl
 *
 * @param[in,out] tif Handle whose codec state is changed.
 * @retval 1 The codec is ready to encode.
 * @retval 0 The sample type is not supported; an error is reported.
 */
static int JXLSetupEncode(TIFF *tif)
{
    JXLState *sp = JXLEncoderState(tif);

    assert(sp != NULL);
    if (sp->state & LSTATE_INIT_DECODE)
    {
        sp->state = 0;
    }

    if (GetJXLDataType(tif) < 0)
    {
        return 0;
    }

    sp->state |= LSTATE_INIT_ENCODE;

    return 1;
}

/**
 * @brief Prepare the buffer for the pixels of a strip or tile.
 * @ingroup libtiff_private_jxl
 *
 * @param[in,out] tif Handle whose codec state is changed.
 * @param[in] s Unused sample plane.
 * @retval 1 The buffer is ready for JXLEncode().
 * @retval 0 SetupUncompressedBuffer() failed and reported an error.
 */
static int JXLPreEncode(TIFF *tif, uint16_t s)
{
    static const char module[] = "JXLPreEncode";
    JXLState *sp = JXLEncoderState(tif);

    (void)s;
    assert(sp != NULL);
    if (sp->state != LSTATE_INIT_ENCODE)
    {
        tif->tif_setupencode(tif);
    }

    if (!SetupUncompressedBuffer(tif, sp, module))
    {
        return 0;
    }

    return 1;
}

/**
 * @brief Add pixels to the buffer of the current strip or tile.
 * @ingroup libtiff_private_jxl
 *
 * Nothing is compressed until JXLPostEncode() is called.
 *
 * @pre JXLPreEncode() succeeded for the strip or tile.
 *
 * @param[in,out] tif Handle whose codec state receives the pixels.
 * @param[in] bp Source of cc bytes, which is not changed.
 * @param[in] cc Number of bytes to add; must not be negative.
 * @param[in] s Unused sample plane.
 * @retval 1 The bytes were copied and the offset was advanced.
 * @retval 0 The bytes do not fit in the strip or tile. An error is reported
 * and nothing is copied.
 */
static int JXLEncode(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    static const char module[] = "JXLEncode";
    JXLState *sp = JXLEncoderState(tif);

    (void)s;
    assert(sp != NULL);
    assert(sp->state == LSTATE_INIT_ENCODE);

    if ((uint64_t)sp->uncompressed_offset + (uint64_t)cc >
        sp->uncompressed_size)
    {
        TIFFErrorExtR(tif, module, "Too many bytes written");
        return 0;
    }

    memcpy(sp->uncompressed_buffer + sp->uncompressed_offset, bp, (size_t)cc);
    sp->uncompressed_offset += (unsigned)cc;

    return 1;
}

/**
 * @brief Compress the buffered strip or tile and write it.
 * @ingroup libtiff_private_jxl
 *
 * The codestream is written with TIFFFlushData1(), in several parts if it is
 * larger than the raw data buffer. A separate alpha distance is ignored, with
 * a warning, if libjxl has no JxlEncoderSetExtraChannelDistance().
 *
 * @param[in,out] tif Handle whose buffered pixels are compressed.
 * @retval 1 The whole codestream was written.
 * @retval 0 The strip or tile is incomplete, or allocation, compression or
 * writing failed. Part of the codestream may already have been written.
 */
static int JXLPostEncode(TIFF *tif)
{
    static const char module[] = "JXLPostEncode";
    JXLState *sp = JXLEncoderState(tif);
    TIFFDirectory *td = &tif->tif_dir;

    if (sp->uncompressed_offset != sp->uncompressed_size)
    {
        TIFFErrorExtR(tif, module, "Unexpected number of bytes in the buffer");
        return 0;
    }

    JxlEncoder *enc = JxlEncoderCreate(NULL);
    if (enc == NULL)
    {
        TIFFErrorExtR(tif, module, "JxlEncoderCreate() failed");
        return 0;
    }
    JxlEncoderUseContainer(enc, JXL_FALSE);

#ifdef HAVE_JxlEncoderFrameSettingsCreate
    JxlEncoderFrameSettings *opts = JxlEncoderFrameSettingsCreate(enc, NULL);
#else
    JxlEncoderOptions *opts = JxlEncoderOptionsCreate(enc, NULL);
#endif
    if (opts == NULL)
    {
        TIFFErrorExtR(tif, module, "JxlEncoderFrameSettingsCreate() failed");
        JxlEncoderDestroy(enc);
        return 0;
    }

    JxlPixelFormat format = {0};
    memset(&format, 0, sizeof(format));
    format.data_type = (JxlDataType)GetJXLDataType(tif);
    format.endianness = JXL_NATIVE_ENDIAN;
    format.align = 0;

#ifdef HAVE_JxlEncoderSetCodestreamLevel
    if (td->td_bitspersample > 12)
    {
        JxlEncoderSetCodestreamLevel(enc, 10);
    }
#endif
    JxlBasicInfo basic_info;
    memset(&basic_info, 0, sizeof(basic_info));
    JxlEncoderInitBasicInfo(&basic_info);
    basic_info.xsize = sp->segment_width;
    basic_info.ysize = sp->segment_height;
    basic_info.bits_per_sample = td->td_bitspersample;
    basic_info.orientation = JXL_ORIENT_IDENTITY;
    if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP)
    {
        if (td->td_bitspersample == 32)
        {
            basic_info.exponent_bits_per_sample = 8;
        }
        else
        {
            basic_info.exponent_bits_per_sample = 5;
        }
    }
    else
    {
        basic_info.exponent_bits_per_sample = 0;
    }

    int bAlphaEmbedded = 0;
    /* The equality tests are written as ordered comparisons, which, unlike
     * TIFF_FLOAT_EQ(), are false for a NaN. */
    const int bAlphaDistanceSameAsMainChannel =
        (sp->alpha_distance < 0.0f) ||
        ((sp->lossless && sp->alpha_distance <= 0.0f) ||
         (!sp->lossless && sp->alpha_distance <= sp->distance &&
          sp->alpha_distance >= sp->distance));
#ifndef HAVE_JxlEncoderSetExtraChannelDistance
    if (!bAlphaDistanceSameAsMainChannel)
    {
        TIFFWarningExtR(tif, module,
                        "AlphaDistance ignored due to "
                        "JxlEncoderSetExtraChannelDistance() not being "
                        "available. Please upgrade libjxl to > 0.8.1");
    }
#endif

    if (td->td_planarconfig == PLANARCONFIG_SEPARATE)
    {
        format.num_channels = 1;
        basic_info.num_color_channels = 1;
        basic_info.num_extra_channels = 0;
        basic_info.alpha_bits = 0;
        basic_info.alpha_exponent_bits = 0;
    }
    else
    {
        if (td->td_photometric == PHOTOMETRIC_MINISBLACK &&
            td->td_extrasamples > 0 &&
            td->td_extrasamples == td->td_samplesperpixel - 1 &&
            td->td_sampleinfo[0] == EXTRASAMPLE_UNASSALPHA &&
            bAlphaDistanceSameAsMainChannel)
        { // gray with alpha
            format.num_channels = 2;
            basic_info.num_color_channels = 1;
            basic_info.num_extra_channels = td->td_extrasamples;
            basic_info.alpha_bits = td->td_bitspersample;
            basic_info.alpha_exponent_bits =
                basic_info.exponent_bits_per_sample;
            bAlphaEmbedded = 1;
        }
        else if (td->td_photometric == PHOTOMETRIC_RGB &&
                 td->td_extrasamples > 0 &&
                 td->td_extrasamples == td->td_samplesperpixel - 3 &&
                 td->td_sampleinfo[0] == EXTRASAMPLE_UNASSALPHA &&
                 bAlphaDistanceSameAsMainChannel)
        { // rgb with alpha, and same distance for alpha vs non-alpha channels
            format.num_channels = 4;
            basic_info.num_color_channels = 3;
            basic_info.num_extra_channels =
                (uint32_t)(td->td_samplesperpixel - 3);
            basic_info.alpha_bits = td->td_bitspersample;
            basic_info.alpha_exponent_bits =
                basic_info.exponent_bits_per_sample;
            bAlphaEmbedded = 1;
        }
        else if (td->td_photometric == PHOTOMETRIC_RGB &&
                 ((td->td_extrasamples == 0) ||
                  (td->td_extrasamples > 0 &&
                   td->td_extrasamples == td->td_samplesperpixel - 3 &&
                   (td->td_sampleinfo[0] != EXTRASAMPLE_UNASSALPHA ||
                    !bAlphaDistanceSameAsMainChannel))))
        { // rgb without alpha, or different distance for alpha vs non-alpha
            // channels
            format.num_channels = 3;
            basic_info.num_color_channels = 3;
            basic_info.num_extra_channels =
                (uint32_t)(td->td_samplesperpixel - 3);
            basic_info.alpha_bits = 0;
            basic_info.alpha_exponent_bits = 0;
        }
        else
        { // fallback to gray without alpha and with eventual extra channels
            format.num_channels = 1;
            basic_info.num_color_channels = 1;
            basic_info.num_extra_channels =
                (uint32_t)(td->td_samplesperpixel - 1);
            basic_info.alpha_bits = 0;
            basic_info.alpha_exponent_bits = 0;
        }
#ifndef HAVE_JxlExtraChannels
        if (basic_info.num_extra_channels > 1 ||
            (basic_info.num_extra_channels == 1 && !bAlphaEmbedded))
        {
            TIFFErrorExtR(
                tif, module,
                "JXL: INTERLEAVE=PIXEL does not support this combination of "
                "bands. Please upgrade libjxl to 0.8+");
            JxlEncoderDestroy(enc);
            return 0;
        }
#endif
    }

    if (sp->lossless)
    {
#ifdef HAVE_JxlEncoderSetFrameLossless
        JxlEncoderSetFrameLossless(opts, TRUE);
#else
        JxlEncoderOptionsSetLossless(opts, TRUE);
#endif
#ifdef HAVE_JxlEncoderSetFrameDistance
        JxlEncoderSetFrameDistance(opts, 0);
#else
        JxlEncoderOptionsSetDistance(opts, 0);
#endif
        basic_info.uses_original_profile = JXL_TRUE;
    }
    else
    {
#ifdef HAVE_JxlEncoderSetFrameDistance
        if (JxlEncoderSetFrameDistance(opts, sp->distance) != JXL_ENC_SUCCESS)
#else
        if (JxlEncoderOptionsSetDistance(opts, sp->distance) != JXL_ENC_SUCCESS)
#endif
        {
            TIFFErrorExtR(tif, module, "JxlEncoderSetFrameDistance() failed");
            JxlEncoderDestroy(enc);
            return 0;
        }
    }
#ifdef HAVE_JxlEncoderFrameSettingsSetOption
    if (JxlEncoderFrameSettingsSetOption(opts, JXL_ENC_FRAME_SETTING_EFFORT,
                                         sp->effort) != JXL_ENC_SUCCESS)
#else
    if (JxlEncoderOptionsSetEffort(opts, sp->effort) != JXL_ENC_SUCCESS)
#endif
    {
        TIFFErrorExtR(tif, module, "JxlEncoderFrameSettingsSetOption() failed");
        JxlEncoderDestroy(enc);
        return 0;
    }

    if (JXL_ENC_SUCCESS != JxlEncoderSetBasicInfo(enc, &basic_info))
    {
        TIFFErrorExtR(tif, module, "JxlEncoderSetBasicInfo() failed");
        JxlEncoderDestroy(enc);
        return 0;
    }

    JxlColorEncoding color_encoding;
    memset(&color_encoding, 0, sizeof(color_encoding));
    JxlColorEncodingSetToSRGB(&color_encoding, /*is_gray*/
                              (td->td_planarconfig == PLANARCONFIG_SEPARATE ||
                               basic_info.num_color_channels == 1));
    if (JXL_ENC_SUCCESS != JxlEncoderSetColorEncoding(enc, &color_encoding))
    {
        TIFFErrorExtR(tif, module, "JxlEncoderSetColorEncoding() failed");
        JxlEncoderDestroy(enc);
        return 0;
    }

    uint8_t *main_buffer = sp->uncompressed_buffer;
    unsigned int main_size = sp->uncompressed_size;

#ifdef HAVE_JxlExtraChannels
    int nBytesPerSample = GetJXLDataTypeSize(format.data_type);
    if (td->td_planarconfig == PLANARCONFIG_CONTIG &&
        (basic_info.num_extra_channels > 1 ||
         (basic_info.num_extra_channels == 1 && !bAlphaEmbedded)))
    {
        main_size = (sp->uncompressed_size / td->td_samplesperpixel);
        int nMainChannels = (int)basic_info.num_color_channels;
        if (bAlphaEmbedded)
        {
            nMainChannels++;
        }
        main_size *= (unsigned)nMainChannels;
        main_buffer = (uint8_t *)_TIFFmallocExt(tif, main_size);
        if (main_buffer == NULL)
        {
            JxlEncoderDestroy(enc);
            return 0;
        }
        int outChunkSize = nBytesPerSample * nMainChannels;
        int inStep = nBytesPerSample * td->td_samplesperpixel;
        uint8_t *cur_outbuffer = main_buffer;
        uint8_t *cur_inbuffer = sp->uncompressed_buffer;
        for (; (size_t)(cur_outbuffer - main_buffer) < main_size;
             cur_outbuffer += outChunkSize, cur_inbuffer += inStep)
        {
            memcpy(cur_outbuffer, cur_inbuffer, (size_t)outChunkSize);
        }
        for (int iChannel = nMainChannels; iChannel < td->td_samplesperpixel;
             iChannel++)
        {
            JxlExtraChannelInfo extra_channel_info;
            JxlExtraChannelType channelType = JXL_CHANNEL_OPTIONAL;
            const int iExtraChannel = iChannel - nMainChannels + bAlphaEmbedded;
            if (iExtraChannel < td->td_extrasamples &&
                (td->td_sampleinfo[iExtraChannel] == EXTRASAMPLE_UNASSALPHA ||
                 td->td_sampleinfo[iExtraChannel] == EXTRASAMPLE_ASSOCALPHA))
            {
                channelType = JXL_CHANNEL_ALPHA;
            }
            JxlEncoderInitExtraChannelInfo(channelType, &extra_channel_info);
            extra_channel_info.bits_per_sample = basic_info.bits_per_sample;
            extra_channel_info.exponent_bits_per_sample =
                basic_info.exponent_bits_per_sample;
            if (iExtraChannel < td->td_extrasamples &&
                td->td_sampleinfo[iExtraChannel] == EXTRASAMPLE_ASSOCALPHA)
            {
                extra_channel_info.alpha_premultiplied = JXL_TRUE;
            }

            if (JXL_ENC_SUCCESS !=
                JxlEncoderSetExtraChannelInfo(enc, (uint32_t)iExtraChannel,
                                              &extra_channel_info))
            {
                TIFFErrorExtR(tif, module,
                              "JxlEncoderSetExtraChannelInfo(%d) failed",
                              iChannel);
                JxlEncoderDestroy(enc);
                _TIFFfreeExt(tif, main_buffer);
                return 0;
            }
#ifdef HAVE_JxlEncoderSetExtraChannelDistance
            if (channelType == JXL_CHANNEL_ALPHA && sp->alpha_distance >= 0.0f)
            {
                if (JXL_ENC_SUCCESS !=
                    JxlEncoderSetExtraChannelDistance(
                        opts, (uint32_t)iExtraChannel, sp->alpha_distance))
                {
                    TIFFErrorExtR(
                        tif, module,
                        "JxlEncoderSetExtraChannelDistance(%d) failed",
                        iChannel);
                    JxlEncoderDestroy(enc);
                    _TIFFfreeExt(tif, main_buffer);
                    return 0;
                }
            }
            else if (!(sp->lossless))
            {
                // By default libjxl applies lossless encoding for extra
                // channels
                if (JXL_ENC_SUCCESS !=
                    JxlEncoderSetExtraChannelDistance(
                        opts, (uint32_t)iExtraChannel, sp->distance))
                {
                    TIFFErrorExtR(
                        tif, module,
                        "JxlEncoderSetExtraChannelDistance(%d) failed",
                        iChannel);
                    JxlEncoderDestroy(enc);
                    _TIFFfreeExt(tif, main_buffer);
                    return 0;
                }
            }
#endif
        }
    }
#endif

    int retCode =
        (int)JxlEncoderAddImageFrame(opts, &format, main_buffer, main_size);
    // cleanup now
    if (main_buffer != sp->uncompressed_buffer)
    {
        _TIFFfreeExt(tif, main_buffer);
    }
    if (retCode != JXL_ENC_SUCCESS)
    {
        TIFFErrorExtR(tif, module, "JxlEncoderAddImageFrame() failed");
        JxlEncoderDestroy(enc);
        return 0;
    }

#ifdef HAVE_JxlExtraChannels
    if (td->td_planarconfig == PLANARCONFIG_CONTIG &&
        (basic_info.num_extra_channels > 1 ||
         (basic_info.num_extra_channels == 1 && !bAlphaEmbedded)))
    {
        int nMainChannels = (int)basic_info.num_color_channels;
        if (bAlphaEmbedded)
        {
            nMainChannels++;
        }
        int extra_channel_size =
            (int)(sp->uncompressed_size / td->td_samplesperpixel);
        uint8_t *extra_channel_buffer =
            (uint8_t *)_TIFFmallocExt(tif, extra_channel_size);
        if (extra_channel_buffer == NULL)
        {
            JxlEncoderDestroy(enc);
            return 0;
        }
        int inStep = nBytesPerSample * td->td_samplesperpixel;
        int outStep = nBytesPerSample;
        for (int iChannel = nMainChannels; iChannel < td->td_samplesperpixel;
             iChannel++)
        {
            uint8_t *cur_outbuffer = extra_channel_buffer;
            uint8_t *cur_inbuffer =
                sp->uncompressed_buffer + (size_t)iChannel * (unsigned)outStep;
            for (; cur_outbuffer - extra_channel_buffer < extra_channel_size;
                 cur_outbuffer += outStep, cur_inbuffer += inStep)
            {
                memcpy(cur_outbuffer, cur_inbuffer, (size_t)outStep);
            }
            if (JxlEncoderSetExtraChannelBuffer(
                    opts, &format, extra_channel_buffer,
                    (size_t)extra_channel_size,
                    (bAlphaEmbedded) ? (uint32_t)(iChannel - nMainChannels + 1)
                                     : (uint32_t)(iChannel - nMainChannels)) !=
                JXL_ENC_SUCCESS)
            {
                TIFFErrorExtR(tif, module,
                              "JxlEncoderSetExtraChannelBuffer() failed");
                _TIFFfreeExt(tif, extra_channel_buffer);
                JxlEncoderDestroy(enc);
                return 0;
            }
        }
        _TIFFfreeExt(tif, extra_channel_buffer);
    }
#endif

    JxlEncoderCloseInput(enc);

    while (TRUE)
    {
        size_t len = (size_t)tif->tif_rawdatasize;
        uint8_t *buf = tif->tif_rawdata;
        JxlEncoderStatus process_result =
            JxlEncoderProcessOutput(enc, &buf, &len);
        if (process_result == JXL_ENC_ERROR)
        {
            TIFFErrorExtR(tif, module, "JxlEncoderProcessOutput() failed");
            JxlEncoderDestroy(enc);
            return 0;
        }
        tif->tif_rawcc = tif->tif_rawdatasize - (tmsize_t)len;
        if (!TIFFFlushData1(tif))
        {
            JxlEncoderDestroy(enc);
            return 0;
        }
        if (process_result != JXL_ENC_NEED_MORE_OUTPUT)
        {
            break;
        }
    }

    JxlEncoderDestroy(enc);
    return 1;
}

/**
 * @brief Release the codec state and restore the parent tag methods.
 * @ingroup libtiff_private_jxl
 *
 * @param[in,out] tif Handle that uses this codec; it is left in the default
 * compression state.
 */
static void JXLCleanup(TIFF *tif)
{
    JXLState *sp = GetJXLState(tif);

    assert(sp != 0);

    tif->tif_tagmethods.vgetfield = sp->vgetparent;
    tif->tif_tagmethods.vsetfield = sp->vsetparent;

    _TIFFfreeExt(tif, sp->uncompressed_buffer);

    if (sp->decoder)
    {
        JxlDecoderDestroy(sp->decoder);
    }

    _TIFFfreeExt(tif, sp);
    tif->tif_data = NULL;

    _TIFFSetDefaultCompressionState(tif);
}

/**
 * @brief Pseudo-tags that control JPEG-XL encoding; they are never written.
 * @ingroup libtiff_private_jxl
 */
static const TIFFField JXLFields[] = {
    {TIFFTAG_JXL_LOSSYNESS, 0, 0, TIFF_ANY, 0, TIFF_SETGET_UINT32, FIELD_PSEUDO,
     FALSE, FALSE, "Lossyness", NULL},
    {TIFFTAG_JXL_EFFORT, 0, 0, TIFF_ANY, 0, TIFF_SETGET_UINT32, FIELD_PSEUDO,
     FALSE, FALSE, "Effort", NULL},
    {TIFFTAG_JXL_DISTANCE, 0, 0, TIFF_ANY, 0, TIFF_SETGET_FLOAT, FIELD_PSEUDO,
     FALSE, FALSE, "Distance", NULL},
    {TIFFTAG_JXL_ALPHA_DISTANCE, 0, 0, TIFF_ANY, 0, TIFF_SETGET_FLOAT,
     FIELD_PSEUDO, FALSE, FALSE, "AlphaDistance", NULL},
};

/**
 * @brief Set a JPEG-XL pseudo-tag, or pass another tag to the parent method.
 * @ingroup libtiff_private_jxl
 *
 * @param[in,out] tif Handle whose codec state is changed.
 * @param[in] tag Tag to set.
 * @param[in,out] ap Value: a uint32_t for TIFFTAG_JXL_LOSSYNESS and
 * TIFFTAG_JXL_EFFORT, or a double for TIFFTAG_JXL_DISTANCE and
 * TIFFTAG_JXL_ALPHA_DISTANCE.
 * @return 1 if the value was set. 0 if it is out of range, with an error
 * reported and the old value kept. For other tags, the result of the parent
 * method.
 */
static int JXLVSetField(TIFF *tif, uint32_t tag, va_list ap)
{
    static const char module[] = "JXLVSetField";
    JXLState *sp = GetJXLState(tif);

    switch (tag)
    {
        case TIFFTAG_JXL_LOSSYNESS:
        {
            uint32_t lossyness = va_arg(ap, uint32_t);
            if (lossyness == JXL_LOSSLESS)
            {
                sp->lossless = TRUE;
            }
            else if (lossyness == JXL_LOSSY)
            {
                sp->lossless = FALSE;
            }
            else
            {
                TIFFErrorExtR(tif, module, "Invalid value for Lossyness: %u",
                              lossyness);
                return 0;
            }
            return 1;
        }

        case TIFFTAG_JXL_EFFORT:
        {
            uint32_t effort = va_arg(ap, uint32_t);
            if (effort < 1 || effort > 9)
            {
                TIFFErrorExtR(tif, module, "Invalid value for Effort: %u",
                              effort);
                return 0;
            }
            sp->effort = (int)effort;
            return 1;
        }

        case TIFFTAG_JXL_DISTANCE:
        {
            const double dfDistance = va_arg(ap, double);
            const float distance = (float)dfDistance;
            if (distance < 0 || distance > 15)
            {
                TIFFErrorExtR(tif, module, "Invalid value for Distance: %f",
                              dfDistance);
                return 0;
            }
            sp->distance = distance;
            return 1;
        }

        case TIFFTAG_JXL_ALPHA_DISTANCE:
        {
            const double dfAlphaDistance = va_arg(ap, double);
            const float alpha_distance = (float)dfAlphaDistance;
            if (!TIFF_FLOAT_EQ(alpha_distance, -1.0f) &&
                (alpha_distance < 0 || alpha_distance > 15))
            {
                TIFFErrorExtR(tif, module,
                              "Invalid value for AlphaDistance: %f",
                              dfAlphaDistance);
                return 0;
            }
            sp->alpha_distance = alpha_distance;
            return 1;
        }

        default:
        {
            return (*sp->vsetparent)(tif, tag, ap);
        }
    }
    /*NOTREACHED*/
}

/**
 * @brief Get a JPEG-XL pseudo-tag, or pass another tag to the parent method.
 * @ingroup libtiff_private_jxl
 *
 * @param[in] tif Handle whose codec state is read.
 * @param[in] tag Tag to get.
 * @param[in,out] ap Non-NULL destination: a uint32_t pointer for
 * TIFFTAG_JXL_LOSSYNESS and TIFFTAG_JXL_EFFORT, or a float pointer for
 * TIFFTAG_JXL_DISTANCE and TIFFTAG_JXL_ALPHA_DISTANCE.
 * @return 1 for a JPEG-XL pseudo-tag, or else the result of the parent method.
 */
static int JXLVGetField(TIFF *tif, uint32_t tag, va_list ap)
{
    JXLState *sp = GetJXLState(tif);

    switch (tag)
    {
        case TIFFTAG_JXL_LOSSYNESS:
            *va_arg(ap, uint32_t *) = sp->lossless ? JXL_LOSSLESS : JXL_LOSSY;
            break;
        case TIFFTAG_JXL_EFFORT:
            *va_arg(ap, uint32_t *) = (uint32_t)sp->effort;
            break;
        case TIFFTAG_JXL_DISTANCE:
            *va_arg(ap, float *) = sp->distance;
            break;
        case TIFFTAG_JXL_ALPHA_DISTANCE:
            *va_arg(ap, float *) = sp->alpha_distance;
            break;
        default:
            return (*sp->vgetparent)(tif, tag, ap);
    }
    return 1;
}

/**
 * @brief Get an upper limit for the compression ratio of valid data.
 * @ingroup libtiff_private_jxl
 *
 * The limit is well above the ratios listed in the function, which were
 * measured for images of different sizes and types.
 *
 * @param[in] tif Unused.
 * @return The largest plausible ratio of uncompressed to compressed size.
 */
static uint64_t JXLGetMaxCompressionRatio(TIFF *tif)
{
    (void)tif;
    /* 1024x1024:                5323 */
    /* 1024x1024 RGB:           16216 */
    /* 4096x4096:               25079 */
    /* 4096x4096 UInt16:        46669 */
    /* 4096x4096 RGB:           75574 */
    /* 4096x4096 RGBA:          90934 */
    /* 4096x4096 RGB UInt16:   117735 */
    /* 16383x16383:             45360 */
    /* 16383x16383 RGB:        136148 */
    /* 16383x16383 UInt16:      90069 */
    /* 16383x16383 RGB UInt16: 228234 */

    return 1000000;
}

int TIFFInitJXL(TIFF *tif, int scheme)
{
    static const char module[] = "TIFFInitJXL";
    JXLState *sp;

    (void)scheme;
    assert(scheme == COMPRESSION_JXL || scheme == COMPRESSION_JXL_DNG_1_7);

    /*
     * Merge codec-specific tag information.
     */
    if (!_TIFFMergeFields(tif, JXLFields, TIFFArrayCount(JXLFields)))
    {
        TIFFErrorExtR(tif, module, "Merging JXL codec-specific tags failed");
        return 0;
    }

    /*
     * Allocate state block so tag methods have storage to record values.
     */
    tif->tif_data = (uint8_t *)_TIFFcallocExt(tif, 1, sizeof(JXLState));
    if (tif->tif_data == NULL)
    {
        goto bad;
    }
    sp = GetJXLState(tif);

    /*
     * Override parent get/set field methods.
     */
    sp->vgetparent = tif->tif_tagmethods.vgetfield;
    tif->tif_tagmethods.vgetfield = JXLVGetField; /* hook for codec tags */
    sp->vsetparent = tif->tif_tagmethods.vsetfield;
    tif->tif_tagmethods.vsetfield = JXLVSetField; /* hook for codec tags */

    /*
     * Install codec methods.
     */
    tif->tif_fixuptags = JXLFixupTags;
    tif->tif_setupdecode = JXLSetupDecode;
    tif->tif_predecode = JXLPreDecode;
    tif->tif_decoderow = JXLDecode;
    tif->tif_decodestrip = JXLDecode;
    tif->tif_decodetile = JXLDecode;
    tif->tif_setupencode = JXLSetupEncode;
    tif->tif_preencode = JXLPreEncode;
    tif->tif_postencode = JXLPostEncode;
    tif->tif_encoderow = JXLEncode;
    tif->tif_encodestrip = JXLEncode;
    tif->tif_encodetile = JXLEncode;
    tif->tif_cleanup = JXLCleanup;
    tif->tif_getmaxcompressionratio = JXLGetMaxCompressionRatio;

    /* Default values for codec-specific fields */
    sp->decoder = NULL;

    sp->state = 0;
    sp->lossless = TRUE;
    sp->effort = 5;
    sp->distance = 1.0f;
    sp->alpha_distance = -1.0f;

    return 1;
bad:
    TIFFErrorExtR(tif, module, "No space for JXL state block");
    return 0;
}

#endif /* JXL_SUPPORT */
