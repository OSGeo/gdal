/*
 * Copyright (c) 1991-1997 Sam Leffler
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
 * TIFF Library
 *
 * Read and return a packed RGBA image.
 */
/**
 * @file tif_getimage.c
 * @brief Read supported images into associated eight-bit RGBA rasters.
 */

#include "tiffiop.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>

static int gtTileContig(TIFFRGBAImage *, uint32_t *, uint32_t, uint32_t);
static int gtTileSeparate(TIFFRGBAImage *, uint32_t *, uint32_t, uint32_t);
static int gtStripContig(TIFFRGBAImage *, uint32_t *, uint32_t, uint32_t);
static int gtStripSeparate(TIFFRGBAImage *, uint32_t *, uint32_t, uint32_t);

/**
 * @brief Return strile bytes delivered in the open mode's bit order to the
 * MSB-first order the RGBA converters consume.
 * @ingroup libtiff_private_image_transfers
 *
 * The strile readers deliver image data in the open mode's bit order:
 * uncompressed data at any sample size, compressed data when packed more
 * than one sample to the byte (#1179).  The converters consume MSB-first
 * packed samples, so the built-in getters reverse their local copy back
 * when the handle order is LSB-first.  Only this buffer is touched: the
 * handle, and the strile cache a later read may reuse, keep the caller's
 * order.
 *
 * Callers pass the byte count the strile read returned, not the count they
 * asked for: the reader delivers no more than the strile holds, and the
 * request can be larger, so reversing the requested count would run past
 * the buffer (#1201).  A failed read (-1) delivered nothing, and nothing is
 * reversed.
 *
 * @param[in] tif Non-NULL open TIFF handle with a current directory.
 * @param[in,out] buf Delivered strile bytes, converted in place.  Not
 * accessed when @p size is not positive.
 * @param[in] size Byte count delivered by the strile read, or -1 if it
 * failed.
 */
static void gtBitRev(TIFF *tif, unsigned char *buf, tmsize_t size)
{
    if (size > 0 && !isFillOrder(tif, FILLORDER_MSB2LSB) &&
        (tif->tif_dir.td_compression == COMPRESSION_NONE ||
         tif->tif_dir.td_bitspersample < 8))
    {
        TIFFReverseBits(buf, size);
    }
}
static int PickContigCase(TIFFRGBAImage *);
static int PickSeparateCase(TIFFRGBAImage *);

static int BuildMapUaToAa(TIFFRGBAImage *img);
static int BuildMapBitdepth16To8(TIFFRGBAImage *img);

/**
 * @brief Name the photometric tag in diagnostic messages.
 * @ingroup libtiff_private_rgba
 *
 * Immutable library-lifetime storage; no ownership transfer.
 */
static const char photoTag[] = "PhotometricInterpretation";

/*
 * Helper constants used in Orientation tag handling
 */
/**
 * @brief Select reversed raster row order.
 * @ingroup libtiff_private_rgba
 *
 * Bit in the setorientation() result: the raster rows must be stored in
 * reverse order relative to the image rows.
 */
#define FLIP_VERTICALLY 0x01
/**
 * @brief Select reversal within copied raster rows.
 * @ingroup libtiff_private_rgba
 *
 * Bit in the setorientation() result: the pixels within each row must be
 * stored in reverse order.
 */
#define FLIP_HORIZONTALLY 0x02

/**
 * @brief Reserve 1024 bytes for RGBA rejection messages.
 * @ingroup libtiff_private_rgba
 *
 * Capacity in bytes, including the terminating null byte, of the emsg
 * buffer passed to TIFFRGBAImageOK() and TIFFRGBAImageBegin(); callers
 * must supply at least this much.
 */
#define EMSG_BUF_SIZE 1024

static int checkYCbCrSupport(TIFF *tif, char emsg[EMSG_BUF_SIZE]);
static int jpegYCbCrNeedsNativeConversion(TIFF *tif);

/*
 * Color conversion constants. We will define display types here.
 */

/**
 * @brief Describe the fixed display transform used for Lab output.
 * @ingroup libtiff_private_rgba
 *
 * The sRGB primaries and white point (D65), as an XYZ-to-RGB matrix, but
 * with a pure 2.4 power curve and a residual black of 1 in 100 per channel,
 * not the sRGB transfer function.  Immutable library-lifetime storage; no
 * ownership transfer.
 */
static const TIFFDisplay display_sRGB = {
    {/* XYZ -> luminance matrix */
     {3.2410f, -1.5374f, -0.4986f},
     {-0.9692f, 1.8760f, 0.0416f},
     {0.0556f, -0.2040f, 1.0570f}},
    100.0f,
    100.0f,
    100.0f, /* Light o/p for reference white */
    255,
    255,
    255, /* Pixel values for ref. white */
    1.0f,
    1.0f,
    1.0f, /* Residual light o/p for black pixel */
    2.4f,
    2.4f,
    2.4f, /* Gamma values for the three guns */
};

/**
 * @brief Map checked orientation numbers to diagnostic labels.
 * @ingroup libtiff_private_rgba
 *
 * Immutable library-lifetime storage; no ownership transfer.
 */
static char const *const orientationStrings[] = {
    "not valid", /*0 for error printout */
    "TOPLEFT",   /*1 row 0 top, col 0 lhs */
    "TOPRIGHT",  /*2 row 0 top, col 0 rhs */
    "BOTRIGHT",  /*3 row 0 bottom, col 0 rhs */
    "BOTLEFT",   /*4 row 0 bottom, col 0 lhs */
    "LEFTTOP",   /*5 row 0 lhs, col 0 top */
    "RIGHTTOP",  /*6 row 0 rhs, col 0 top */
    "RIGHTBOT",  /*7 row 0 rhs, col 0 bottom */
    "LEFTBOT"    /*8 row 0 lhs, col 0 bottom */
};
/**
 * @brief Validate a TIFF orientation number.
 * @ingroup libtiff_private_rgba
 *
 * Pure range test; no allocation, I/O, mutation, diagnostics, or ownership
 * effect.
 *
 * @param[in] orientation Orientation code to check.
 * @return Input orientation in 1..8, or zero otherwise.
 */
static uint16_t checkedOrientation(uint16_t orientation)
{
    if (orientation < 1 || orientation > 8)
    {
        return 0;
    }
    return orientation;
}

/*
 * Check the image to see if TIFFReadRGBAImage can deal with it.
 * 1/0 is returned according to whether or not the image can
 * be handled.  If 0 is returned, emsg contains the reason
 * why it is being rejected.
 */
int TIFFRGBAImageOK(TIFF *tif, char emsg[EMSG_BUF_SIZE])
{
    TIFFDirectory *td = &tif->tif_dir;
    uint16_t photometric;
    int colorchannels;

    if (!tif->tif_decodestatus)
    {
        snprintf(emsg, EMSG_BUF_SIZE,
                 "Sorry, requested compression method is not configured");
        return 0;
    }
    /*
     * A scheme with no codec in the library (or a codec that cannot decode
     * tiles) has only the "not implemented" decoder.  Refuse it here, before
     * a strip or tile buffer sized from the image geometry alone is
     * allocated for a decode that cannot succeed (#1108, #954).
     */
    if (isTiled(tif) ? tif->tif_decodetile == _TIFFNoTileDecode
                     : tif->tif_decodestrip == _TIFFNoStripDecode)
    {
        snprintf(emsg, EMSG_BUF_SIZE,
                 "Sorry, requested compression method has no %s decoder",
                 isTiled(tif) ? "tile" : "strip");
        return 0;
    }
    switch (td->td_bitspersample)
    {
        case 1:
        case 2:
        case 4:
        case 8:
        case 16:
            break;
        default:
            snprintf(emsg, EMSG_BUF_SIZE,
                     "Sorry, can not handle images with %" PRIu16
                     "-bit samples",
                     td->td_bitspersample);
            return 0;
    }
    if (td->td_sampleformat == SAMPLEFORMAT_IEEEFP)
    {
        snprintf(
            emsg, EMSG_BUF_SIZE,
            "Sorry, can not handle images with IEEE floating-point samples");
        return 0;
    }
    colorchannels = td->td_samplesperpixel - td->td_extrasamples;
    if (!TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric))
    {
        switch (colorchannels)
        {
            case 1:
                photometric = PHOTOMETRIC_MINISBLACK;
                break;
            case 3:
                photometric = PHOTOMETRIC_RGB;
                break;
            default:
                snprintf(emsg, EMSG_BUF_SIZE, "Missing needed %s tag",
                         photoTag);
                return 0;
        }
    }
    switch (photometric)
    {
        case PHOTOMETRIC_MINISWHITE:
        case PHOTOMETRIC_MINISBLACK:
        case PHOTOMETRIC_PALETTE:
            if (td->td_planarconfig == PLANARCONFIG_CONTIG &&
                td->td_samplesperpixel != 1 && td->td_bitspersample < 8)
            {
                snprintf(
                    emsg, EMSG_BUF_SIZE,
                    "Sorry, can not handle contiguous data with %s=%" PRIu16
                    ", "
                    "and %s=%" PRIu16 " and Bits/Sample=%" PRIu16 "",
                    photoTag, photometric, "Samples/pixel",
                    td->td_samplesperpixel, td->td_bitspersample);
                return 0;
            }
            /*
             * We should likely validate that any extra samples are either
             * to be ignored, or are alpha, and if alpha we should try to use
             * them.  But for now we won't bother with this.
             */
            break;
        case PHOTOMETRIC_YCBCR:
            if (!checkYCbCrSupport(tif, emsg))
            {
                return 0;
            }
            break;
        case PHOTOMETRIC_RGB:
            if (colorchannels < 3)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, can not handle RGB image with %s=%d",
                         "Color channels", colorchannels);
                return 0;
            }
            break;
        case PHOTOMETRIC_SEPARATED:
        {
            uint16_t inkset;
            TIFFGetFieldDefaulted(tif, TIFFTAG_INKSET, &inkset);
            if (inkset != INKSET_CMYK)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, can not handle separated image with %s=%d",
                         "InkSet", inkset);
                return 0;
            }
            if (td->td_samplesperpixel < 4)
            {
                snprintf(
                    emsg, EMSG_BUF_SIZE,
                    "Sorry, can not handle separated image with %s=%" PRIu16,
                    "Samples/pixel", td->td_samplesperpixel);
                return 0;
            }
            break;
        }
        case PHOTOMETRIC_LOGL:
            if (td->td_compression != COMPRESSION_SGILOG)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, LogL data must have %s=%d", "Compression",
                         COMPRESSION_SGILOG);
                return 0;
            }
            break;
        case PHOTOMETRIC_LOGLUV:
            if (td->td_compression != COMPRESSION_SGILOG &&
                td->td_compression != COMPRESSION_SGILOG24)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, LogLuv data must have %s=%d or %d",
                         "Compression", COMPRESSION_SGILOG,
                         COMPRESSION_SGILOG24);
                return 0;
            }
            if (td->td_planarconfig != PLANARCONFIG_CONTIG)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, can not handle LogLuv images with %s=%" PRIu16,
                         "Planarconfiguration", td->td_planarconfig);
                return 0;
            }
            if (td->td_samplesperpixel != 3 || colorchannels != 3)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, can not handle image with %s=%" PRIu16
                         ", %s=%d",
                         "Samples/pixel", td->td_samplesperpixel,
                         "colorchannels", colorchannels);
                return 0;
            }
            break;
        case PHOTOMETRIC_CIELAB:
            if (td->td_samplesperpixel != 3 || colorchannels != 3 ||
                (td->td_bitspersample != 8 && td->td_bitspersample != 16))
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, can not handle image with %s=%" PRIu16
                         ", %s=%d and %s=%" PRIu16,
                         "Samples/pixel", td->td_samplesperpixel,
                         "colorchannels", colorchannels, "Bits/sample",
                         td->td_bitspersample);
                return 0;
            }
            break;
        default:
            snprintf(emsg, EMSG_BUF_SIZE,
                     "Sorry, can not handle image with %s=%" PRIu16, photoTag,
                     photometric);
            return 0;
    }
    return 1;
}

void TIFFRGBAImageEnd(TIFFRGBAImage *img)
{
    if (img->Map)
    {
        _TIFFfreeExt(img->tif, img->Map);
        img->Map = NULL;
    }
    if (img->BWmap)
    {
        _TIFFfreeExt(img->tif, (void *)img->BWmap);
        img->BWmap = NULL;
    }
    if (img->PALmap)
    {
        _TIFFfreeExt(img->tif, (void *)img->PALmap);
        img->PALmap = NULL;
    }
    if (img->ycbcr)
    {
        _TIFFfreeExt(img->tif, img->ycbcr);
        img->ycbcr = NULL;
    }
    if (img->cielab)
    {
        _TIFFfreeExt(img->tif, img->cielab);
        img->cielab = NULL;
    }
    if (img->UaToAa)
    {
        _TIFFfreeExt(img->tif, img->UaToAa);
        img->UaToAa = NULL;
    }
    if (img->Bitdepth16To8)
    {
        _TIFFfreeExt(img->tif, img->Bitdepth16To8);
        img->Bitdepth16To8 = NULL;
    }

    if (img->redcmap)
    {
        _TIFFfreeExt(img->tif, img->redcmap);
        _TIFFfreeExt(img->tif, img->greencmap);
        _TIFFfreeExt(img->tif, img->bluecmap);
        img->redcmap = img->greencmap = img->bluecmap = NULL;
    }
}

/**
 * @brief Recognise CCITT fax compression schemes.
 * @ingroup libtiff_private_rgba
 *
 * Queries the compression tag through the handle methods; assumes a
 * configured directory. No output allocation or ownership transfer.
 *
 * @param[in] tif Non-NULL live handle with a current directory; only
 * queried through TIFFGetField(). Serialise access externally.
 * @return Nonzero for Fax3/Fax4/RLE/RLEW, zero otherwise.
 */
static int isCCITTCompression(TIFF *tif)
{
    uint16_t compress;
    TIFFGetField(tif, TIFFTAG_COMPRESSION, &compress);
    return (compress == COMPRESSION_CCITTFAX3 ||
            compress == COMPRESSION_CCITTFAX4 ||
            compress == COMPRESSION_CCITTRLE ||
            compress == COMPRESSION_CCITTRLEW);
}

int TIFFRGBAImageBegin(TIFFRGBAImage *img, TIFF *tif, int stop,
                       char emsg[EMSG_BUF_SIZE])
{
    uint16_t *sampleinfo;
    uint16_t extrasamples;
    uint16_t planarconfig;
    uint16_t compress;
    int colorchannels;
    uint16_t *red_orig, *green_orig, *blue_orig;
    uint32_t n_color;

    if (!TIFFRGBAImageOK(tif, emsg))
    {
        return 0;
    }

    /* Initialize to normal values */
    img->row_offset = 0;
    img->col_offset = 0;
    img->redcmap = NULL;
    img->greencmap = NULL;
    img->bluecmap = NULL;
    img->Map = NULL;
    img->BWmap = NULL;
    img->PALmap = NULL;
    img->ycbcr = NULL;
    img->cielab = NULL;
    img->UaToAa = NULL;
    img->Bitdepth16To8 = NULL;
    img->req_orientation = ORIENTATION_BOTLEFT; /* It is the default */

    img->tif = tif;
    img->stoponerr = stop;
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &img->bitspersample);
    switch (img->bitspersample)
    {
        case 1:
        case 2:
        case 4:
        case 8:
        case 16:
            break;
        default:
            snprintf(emsg, EMSG_BUF_SIZE,
                     "Sorry, can not handle images with %" PRIu16
                     "-bit samples",
                     img->bitspersample);
            goto fail_return;
    }
    img->alpha = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &img->samplesperpixel);
    TIFFGetFieldDefaulted(tif, TIFFTAG_EXTRASAMPLES, &extrasamples,
                          &sampleinfo);
    if (extrasamples >= 1 && sampleinfo != NULL)
    {
        switch (sampleinfo[0])
        {
            case EXTRASAMPLE_UNSPECIFIED: /* Workaround for some images without
                                           */
                if (img->samplesperpixel >
                    3) /* correct info about alpha channel */
                {
                    img->alpha = EXTRASAMPLE_ASSOCALPHA;
                }
                break;
            case EXTRASAMPLE_ASSOCALPHA: /* data is pre-multiplied */
            case EXTRASAMPLE_UNASSALPHA: /* data is not pre-multiplied */
                img->alpha = sampleinfo[0];
                break;
            default:
                break;
        }
    }

#ifdef DEFAULT_EXTRASAMPLE_AS_ALPHA
    if (!TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &img->photometric))
    {
        img->photometric = PHOTOMETRIC_MINISWHITE;
    }

    if (extrasamples == 0 && img->samplesperpixel == 4 &&
        img->photometric == PHOTOMETRIC_RGB)
    {
        img->alpha = EXTRASAMPLE_ASSOCALPHA;
        extrasamples = 1;
    }
#endif

    colorchannels = img->samplesperpixel - extrasamples;
    TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &compress);
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planarconfig);
    if (!TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &img->photometric))
    {
        switch (colorchannels)
        {
            case 1:
                if (isCCITTCompression(tif))
                {
                    img->photometric = PHOTOMETRIC_MINISWHITE;
                }
                else
                {
                    img->photometric = PHOTOMETRIC_MINISBLACK;
                }
                break;
            case 3:
                img->photometric = PHOTOMETRIC_RGB;
                break;
            default:
                snprintf(emsg, EMSG_BUF_SIZE, "Missing needed %s tag",
                         photoTag);
                goto fail_return;
        }
    }
    switch (img->photometric)
    {
        case PHOTOMETRIC_PALETTE:
            if (!TIFFGetField(tif, TIFFTAG_COLORMAP, &red_orig, &green_orig,
                              &blue_orig))
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Missing required \"Colormap\" tag");
                goto fail_return;
            }

            /* copy the colormaps so we can modify them */
            n_color = tif->tif_dir.td_colormap_count;
            img->redcmap = (uint16_t *)_TIFFmallocExt(
                tif, (tmsize_t)sizeof(uint16_t) * (tmsize_t)n_color);
            img->greencmap = (uint16_t *)_TIFFmallocExt(
                tif, (tmsize_t)sizeof(uint16_t) * (tmsize_t)n_color);
            img->bluecmap = (uint16_t *)_TIFFmallocExt(
                tif, (tmsize_t)sizeof(uint16_t) * (tmsize_t)n_color);
            if (!img->redcmap || !img->greencmap || !img->bluecmap)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Out of memory for colormap copy");
                goto fail_return;
            }

            _TIFFmemcpy(img->redcmap, red_orig, (tmsize_t)n_color * 2);
            _TIFFmemcpy(img->greencmap, green_orig, (tmsize_t)n_color * 2);
            _TIFFmemcpy(img->bluecmap, blue_orig, (tmsize_t)n_color * 2);

            TIFF_FALLTHROUGH;
        case PHOTOMETRIC_MINISWHITE:
        case PHOTOMETRIC_MINISBLACK:
            if (planarconfig == PLANARCONFIG_CONTIG &&
                img->samplesperpixel != 1 && img->bitspersample < 8)
            {
                snprintf(
                    emsg, EMSG_BUF_SIZE,
                    "Sorry, can not handle contiguous data with %s=%" PRIu16
                    ", "
                    "and %s=%" PRIu16 " and Bits/Sample=%" PRIu16,
                    photoTag, img->photometric, "Samples/pixel",
                    img->samplesperpixel, img->bitspersample);
                goto fail_return;
            }
            break;
        case PHOTOMETRIC_YCBCR:
            /* The layout was checked by TIFFRGBAImageOK() above. */
            if (planarconfig == PLANARCONFIG_CONTIG)
            {
                /* The JPEG colour mode is left set on exit (see the
                 * documentation of TIFFRGBAImageBegin()). */
                switch (compress)
                {
                    case COMPRESSION_JPEG:
                        /*
                         * libjpeg converts with the JFIF equations, which
                         * ignore ReferenceBlackWhite and YCbCrCoefficients,
                         * so it is used only when those are JFIF's: its
                         * chroma interpolation is then closer on natural
                         * images than the put routines' replication, and
                         * it is faster.  Otherwise the samples are read
                         * raw and converted here, as for the other codecs
                         * (#1225).
                         */
                        if (jpegYCbCrNeedsNativeConversion(tif))
                        {
                            TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE,
                                         JPEGCOLORMODE_RAW);
                        }
                        else
                        {
                            TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE,
                                         JPEGCOLORMODE_RGB);
                            img->photometric = PHOTOMETRIC_RGB;
                        }
                        break;
                    default:
                        /* do nothing */;
                        break;
                }
            }
            break;
        case PHOTOMETRIC_RGB:
            if (colorchannels < 3)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, can not handle RGB image with %s=%d",
                         "Color channels", colorchannels);
                goto fail_return;
            }
            break;
        case PHOTOMETRIC_SEPARATED:
        {
            uint16_t inkset;
            TIFFGetFieldDefaulted(tif, TIFFTAG_INKSET, &inkset);
            if (inkset != INKSET_CMYK)
            {
                snprintf(
                    emsg, EMSG_BUF_SIZE,
                    "Sorry, can not handle separated image with %s=%" PRIu16,
                    "InkSet", inkset);
                goto fail_return;
            }
            if (img->samplesperpixel < 4)
            {
                snprintf(
                    emsg, EMSG_BUF_SIZE,
                    "Sorry, can not handle separated image with %s=%" PRIu16,
                    "Samples/pixel", img->samplesperpixel);
                goto fail_return;
            }
        }
        break;
        case PHOTOMETRIC_LOGL:
            if (compress != COMPRESSION_SGILOG)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, LogL data must have %s=%d", "Compression",
                         COMPRESSION_SGILOG);
                goto fail_return;
            }
            TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_8BIT);
            img->photometric = PHOTOMETRIC_MINISBLACK; /* little white lie */
            img->bitspersample = 8;
            break;
        case PHOTOMETRIC_LOGLUV:
            if (compress != COMPRESSION_SGILOG &&
                compress != COMPRESSION_SGILOG24)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, LogLuv data must have %s=%d or %d",
                         "Compression", COMPRESSION_SGILOG,
                         COMPRESSION_SGILOG24);
                goto fail_return;
            }
            if (planarconfig != PLANARCONFIG_CONTIG)
            {
                snprintf(emsg, EMSG_BUF_SIZE,
                         "Sorry, can not handle LogLuv images with %s=%" PRIu16,
                         "Planarconfiguration", planarconfig);
                return 0;
            }
            TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_8BIT);
            img->photometric = PHOTOMETRIC_RGB; /* little white lie */
            img->bitspersample = 8;
            break;
        case PHOTOMETRIC_CIELAB:
            break;
        default:
            snprintf(emsg, EMSG_BUF_SIZE,
                     "Sorry, can not handle image with %s=%" PRIu16, photoTag,
                     img->photometric);
            goto fail_return;
    }
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &img->width);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &img->height);
    TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &img->orientation);
    img->isContig =
        !(planarconfig == PLANARCONFIG_SEPARATE && img->samplesperpixel > 1);
    if (img->isContig)
    {
        if (!PickContigCase(img))
        {
            snprintf(emsg, EMSG_BUF_SIZE, "Sorry, can not handle image");
            goto fail_return;
        }
    }
    else
    {
        if (!PickSeparateCase(img))
        {
            snprintf(emsg, EMSG_BUF_SIZE, "Sorry, can not handle image");
            goto fail_return;
        }
    }
    return 1;

fail_return:
    TIFFRGBAImageEnd(img);
    return 0;
}

int TIFFRGBAImageGet(TIFFRGBAImage *img, uint32_t *raster, uint32_t rwidth,
                     uint32_t rheight)
{
    static const char module[] = "TIFFRGBAImageGet";
    if (img->get == NULL)
    {
        TIFFErrorExtR(img->tif, module, "%s: No \"get\" routine setup",
                      TIFFFileName(img->tif));
        return 0;
    }
    if (img->put.any == NULL)
    {
        TIFFErrorExtR(img->tif, module,
                      "%s: No \"put\" routine setupl; probably can not handle "
                      "image format",
                      TIFFFileName(img->tif));
        return 0;
    }
    /* Check and adaptation of parameters is done within (img->get) function. */
    return (*img->get)(img, raster, rwidth, rheight);
}

/*
 * Read the specified image into an ABGR-format raster taking in account
 * specified orientation.
 */
int TIFFReadRGBAImageOriented(TIFF *tif, uint32_t rwidth, uint32_t rheight,
                              uint32_t *raster, int orientation, int stop)
{
    static const char module[] = "TIFFReadRGBAImageOriented";
    char emsg[EMSG_BUF_SIZE] = "";
    TIFFRGBAImage img;
    int ok;

    if (TIFFRGBAImageBegin(&img, tif, stop, emsg))
    {
        img.req_orientation = (uint16_t)orientation;
        ok = TIFFRGBAImageGet(&img, raster, rwidth, rheight);
        TIFFRGBAImageEnd(&img);
    }
    else
    {
        TIFFErrorExtR(tif, module, "%s: %s", TIFFFileName(tif), emsg);
        ok = 0;
    }
    return ok;
}

/*
 * Read the specified image into an ABGR-format raster. Use bottom left
 * origin for raster by default.
 */
int TIFFReadRGBAImage(TIFF *tif, uint32_t rwidth, uint32_t rheight,
                      uint32_t *raster, int stop)
{
    return TIFFReadRGBAImageOriented(tif, rwidth, rheight, raster,
                                     ORIENTATION_BOTLEFT, stop);
}

/**
 * @brief Choose horizontal and vertical raster flips.
 * @ingroup libtiff_private_rgba
 *
 * Normalises invalid requested orientation to bottom-left with a warning.
 * Does not rotate or transpose; warns for requested/image orientation
 * families requiring rotation. Mutates req_orientation; diagnostics can
 * invoke callbacks. No allocation or pixel I/O.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return Bitmask of FLIP_VERTICALLY and FLIP_HORIZONTALLY.
 */
static int setorientation(TIFFRGBAImage *img)
{
    static const char module[] = "setorientation";
    int flip_ret = 0;
    if (checkedOrientation(img->req_orientation) == 0)
    {
        TIFFWarningExtR(
            img->tif, module,
            "%s: TIFFRGBAImage ERROR: Requested orientation %d is not "
            "within allowed range of image orientations 1 to 8. "
            "Using default",
            TIFFFileName(img->tif), img->req_orientation);
        img->req_orientation = ORIENTATION_BOTLEFT; /* It is the default */
    }
    switch (img->orientation)
    {
        case ORIENTATION_TOPLEFT:
        case ORIENTATION_LEFTTOP:
            if (img->req_orientation == ORIENTATION_TOPRIGHT ||
                img->req_orientation == ORIENTATION_RIGHTTOP)
            {
                flip_ret = FLIP_HORIZONTALLY;
            }
            else if (img->req_orientation == ORIENTATION_BOTRIGHT ||
                     img->req_orientation == ORIENTATION_RIGHTBOT)
            {
                flip_ret = FLIP_HORIZONTALLY | FLIP_VERTICALLY;
            }
            else if (img->req_orientation == ORIENTATION_BOTLEFT ||
                     img->req_orientation == ORIENTATION_LEFTBOT)
            {
                flip_ret = FLIP_VERTICALLY;
            }
            else
            {
                flip_ret = 0;
            }
            break;
        case ORIENTATION_TOPRIGHT:
        case ORIENTATION_RIGHTTOP:
            if (img->req_orientation == ORIENTATION_TOPLEFT ||
                img->req_orientation == ORIENTATION_LEFTTOP)
            {
                flip_ret = FLIP_HORIZONTALLY;
            }
            else if (img->req_orientation == ORIENTATION_BOTRIGHT ||
                     img->req_orientation == ORIENTATION_RIGHTBOT)
            {
                flip_ret = FLIP_VERTICALLY;
            }
            else if (img->req_orientation == ORIENTATION_BOTLEFT ||
                     img->req_orientation == ORIENTATION_LEFTBOT)
            {
                flip_ret = FLIP_HORIZONTALLY | FLIP_VERTICALLY;
            }
            else
            {
                flip_ret = 0;
            }
            break;
        case ORIENTATION_BOTRIGHT:
        case ORIENTATION_RIGHTBOT:
            if (img->req_orientation == ORIENTATION_TOPLEFT ||
                img->req_orientation == ORIENTATION_LEFTTOP)
            {
                flip_ret = FLIP_HORIZONTALLY | FLIP_VERTICALLY;
            }
            else if (img->req_orientation == ORIENTATION_TOPRIGHT ||
                     img->req_orientation == ORIENTATION_RIGHTTOP)
            {
                flip_ret = FLIP_VERTICALLY;
            }
            else if (img->req_orientation == ORIENTATION_BOTLEFT ||
                     img->req_orientation == ORIENTATION_LEFTBOT)
            {
                flip_ret = FLIP_HORIZONTALLY;
            }
            else
            {
                flip_ret = 0;
            }
            break;
        case ORIENTATION_BOTLEFT:
        case ORIENTATION_LEFTBOT:
            if (img->req_orientation == ORIENTATION_TOPLEFT ||
                img->req_orientation == ORIENTATION_LEFTTOP)
            {
                flip_ret = FLIP_VERTICALLY;
            }
            else if (img->req_orientation == ORIENTATION_TOPRIGHT ||
                     img->req_orientation == ORIENTATION_RIGHTTOP)
            {
                flip_ret = FLIP_HORIZONTALLY | FLIP_VERTICALLY;
            }
            else if (img->req_orientation == ORIENTATION_BOTRIGHT ||
                     img->req_orientation == ORIENTATION_RIGHTBOT)
            {
                flip_ret = FLIP_HORIZONTALLY;
            }
            else
            {
                flip_ret = 0;
            }
            break;
        default: /* NOTREACHED */
            flip_ret = 0;
            break;
    }
    /*
     * TIFFRGBAImage cannot rotate images because of its interface restrictions.
     * (see last comment in issue #29)
     * Therefore, check for allowed combinations of img->orientation and
     * img->req_orientation (requested orientation from the user).
     *  The img->req_orientation also defines in which corner of the
     * two dimensional "raster" matrix the image will be moved
     * (i.e. which raster-corner will be the raster origin).
     */
    static const char warnMsg[] =
        "%s: TIFFRGBAImage cannot rotate but only flip. Therefore, image "
        "pixel will be moved to %s corner of the raster matrix as origin "
        "but the image pixel orientation will result in %s";
    if ((img->req_orientation <= ORIENTATION_BOTLEFT) &&
        (img->orientation >= ORIENTATION_LEFTTOP))
    {
        TIFFWarningExtR(
            img->tif, module, warnMsg, TIFFFileName(img->tif),
            orientationStrings[checkedOrientation(img->req_orientation)],
            orientationStrings[checkedOrientation(
                (uint16_t)(img->req_orientation + 4))]);
    }
    else if ((img->req_orientation >= ORIENTATION_LEFTTOP) &&
             (img->orientation <= ORIENTATION_BOTLEFT))
    {
        TIFFWarningExtR(
            img->tif, module, warnMsg, TIFFFileName(img->tif),
            orientationStrings[checkedOrientation(img->req_orientation)],
            orientationStrings[checkedOrientation(
                (uint16_t)(img->req_orientation - 4))]);
    }
    return flip_ret;
}

/* Calculate (initialize) all parameters for gt-functions to put the image area
 * into the raster according to available image and raster sizes as well as to
 * requested orientation and raster-origin.
 * Furthermore, row_offset and col_offset is checked to be 0 or positive and
 * req_orientation value is checked to be in enummeration range. */
/**
 * @brief Compute clipped raster placement and signed row steps.
 * @ingroup libtiff_private_rgba
 *
 * Validates offsets, clips copy extents, calls setorientation(), computes a
 * borrowed raster start pointer and checks signed row-skew bounds. Requires
 * positive raster dimensions, valid tile width for tiled access, and
 * sufficient representable allocation. Outputs can be partially assigned
 * before a diagnosed rejection; no allocation or pixel I/O.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live. setorientation() may reset req_orientation.
 * @param[in] raster Base of the caller's rwidth*rheight raster; not
 * accessed, only used to compute *pp_raster_start.
 * @param[in] rwidth Positive raster stride in pixels.
 * @param[in] rheight Positive raster height; allocation product must be
 * representable.
 * @param[out] pwcpy Non-NULL clipped pixel-width output.
 * @param[out] phcpy Non-NULL clipped row-count output.
 * @param[out] pflip Non-NULL flip-mask output.
 * @param[out] pp_raster_start Non-NULL borrowed start-pointer output within
 * raster.
 * @param[out] ptoskew Non-NULL signed destination row-step adjustment
 * output in pixels.
 * @param[out] py Non-NULL starting row-index output.
 * @param[in] isTiled True for tiled traversal.
 * @param[in] tilewidth Valid tile width in pixels when tiled, zero
 * otherwise.
 * @param[in] funcName Borrowed diagnostic function label.
 * @return One on computed placement, zero on an invalid row or column
 * offset or a row-skew overflow. An invalid requested orientation is
 * normalised with a warning by setorientation(), not rejected.
 */
static int calcCopyToRasterParameter(TIFFRGBAImage *img, uint32_t *raster,
                                     uint32_t rwidth, uint32_t rheight,
                                     uint32_t *pwcpy, uint32_t *phcpy,
                                     int *pflip, uint32_t **pp_raster_start,
                                     int32_t *ptoskew, uint32_t *py,
                                     bool isTiled, uint32_t tilewidth,
                                     const char *funcName)
{
    /* If the raster height is smaller than the image height,
     * or if there is a row_offset, adapt the number of lines to be copied. */
    if (img->row_offset < 0 || (uint32_t)img->row_offset >= img->height)
    {
        TIFFErrorExtR(img->tif, funcName,
                      "%s: row offset %d exceeds "
                      "image height %u",
                      TIFFFileName(img->tif), img->row_offset, img->height);
        return 0;
    }
    *phcpy = TIFFmin(rheight, img->height - (uint32_t)img->row_offset);

    /* If the raster is smaller than the image,
     * or if there is a col_offset, adapt the number of samples to be copied per
     * row. */
    if (img->col_offset < 0 || (uint32_t)img->col_offset >= img->width)
    {
        TIFFErrorExtR(img->tif, funcName,
                      "%s: column offset %d exceeds "
                      "image width %u",
                      TIFFFileName(img->tif), img->col_offset, img->width);
        return 0;
    }
    *pwcpy = TIFFmin(rwidth, img->width - (uint32_t)img->col_offset);

    /* Determine flipping and check req_orientation value. */
    *pflip = setorientation(img);

    /* -- Set raster-origin --
     * Set pointer into raster buffer according img->req_orientation, which
     * defines in which corner of the two dimensional "raster" matrix the image
     * will be moved (i.e. which raster-corner will be the raster origin).
     * Furthermore, if vertical flipping is required adapt pointer into raster
     * to the last line. Then, write the lines from the bottom line to the top
     * line of the image area within the raster buffer.
     */
    switch (img->req_orientation)
    {
        case ORIENTATION_TOPLEFT:
        case ORIENTATION_LEFTTOP:
            *pp_raster_start = raster;
            break;
        case ORIENTATION_TOPRIGHT:
        case ORIENTATION_RIGHTTOP:
            *pp_raster_start = raster + ((size_t)rwidth - *pwcpy);
            break;
        case ORIENTATION_BOTRIGHT:
        case ORIENTATION_RIGHTBOT:
            *pp_raster_start = raster + ((size_t)rheight - *phcpy) * rwidth +
                               ((size_t)rwidth - *pwcpy);
            break;
        case ORIENTATION_BOTLEFT:
        case ORIENTATION_LEFTBOT:
            *pp_raster_start = raster + ((size_t)rheight - *phcpy) * rwidth;
            break;
        default: /* NOTREACHED */
            return 0;
    }

    /* Set increment (toskew) to next or previous line in raster.
     * And initialize row index (y) of the image area within the raster
     * buffer.
     * Tiled images are read tile by tile and therefore toskew has to be
     * calculated using tile-width.
     */
    const uint32_t cpywidth = isTiled ? tilewidth : *pwcpy;
    if (*pflip & FLIP_VERTICALLY)
    {
        if ((int64_t)rwidth + cpywidth > INT_MAX)
        {
            TIFFErrorExtR(img->tif, funcName, "%s: Width overflow",
                          TIFFFileName(img->tif));
            return 0;
        }
        /* Skew back to the raster row before the currently written row
         * -> one raster width plus copied image pixels. */
        *ptoskew = -(int32_t)(rwidth + cpywidth);
        *py = *phcpy - 1; /* start with last image line in raster */
    }
    else
    {
        /* Skew forward to the end of the raster width of the row currently
         * copied. */
        if (cpywidth > ((int64_t)INT_MAX + rwidth) ||
            rwidth > ((int64_t)INT_MAX + cpywidth))
        {
            TIFFErrorExtR(img->tif, funcName, "%s: Width underflow",
                          TIFFFileName(img->tif));
            return 0;
        }
        *ptoskew = (int32_t)((int64_t)rwidth - (int64_t)cpywidth);
        *py = 0; /* start with first image line in raster */
    }
    return 1;
}

/*
 * The sub-byte put routines (bitspersample 1/2/4) always begin reading at a
 * byte boundary, so a horizontal offset whose bit position is not a multiple
 * of 8 would make them emit pixels shifted left within the first byte.  Reject
 * such a request rather than return wrong content.  bitoffset is the bit
 * position of the first sample to read (a multiple of 8 for bps >= 8).
 */
/**
 * @brief Reject a packed-sample offset between byte boundaries.
 * @ingroup libtiff_private_rgba
 *
 * Tests bitoffset modulo eight and diagnoses rejection. No allocation,
 * pixel I/O, ownership transfer, or independent geometry validation.
 *
 * @param[in] img Non-NULL caller-owned RGBA state; only read to build the
 * diagnostic, which can invoke the handle's error callbacks.
 * @param[in] module Borrowed diagnostic context string.
 * @param[in] bitoffset Nonnegative sample bit offset.
 * @return One for byte alignment, zero otherwise.
 */
static int checkColOffsetByteAligned(TIFFRGBAImage *img, const char *module,
                                     uint64_t bitoffset)
{
    if ((bitoffset % 8) != 0)
    {
        TIFFErrorExtR(img->tif, module,
                      "%s: column offset %d does not align to a byte boundary "
                      "for bitspersample %u / samplesperpixel %u",
                      TIFFFileName(img->tif), img->col_offset,
                      (unsigned)img->bitspersample,
                      (unsigned)img->samplesperpixel);
        return 0;
    }
    return 1;
}

/*
 * Get an tile-organized image that has
 *	PlanarConfiguration contiguous if SamplesPerPixel > 1
 * or
 *	SamplesPerPixel == 1
 */
/* Documented in tiffiop.h. */
int _TIFFAddRGBATileSkew(TIFF *tif, const char *module, const char *what,
                         int32_t toskew, int32_t fromskew, int32_t *result)
{
    const int64_t skew = (int64_t)toskew + (int64_t)fromskew;

    if (skew > INT32_MAX || skew < INT32_MIN)
    {
        TIFFErrorExtR(tif, module, "%s: %s %" PRId64, TIFFFileName(tif), what,
                      skew);
        return 0;
    }
    *result = (int32_t)skew;
    return 1;
}

/**
 * @brief Read contiguous tiles into a clipped RGBA raster.
 * @ingroup libtiff_private_rgba
 *
 * Computes placement/skews, validates byte-aligned column offsets,
 * allocates temporary decoded storage, reads striles, dispatches the
 * installed put callback, then optionally flips horizontally. For
 * subsampled YCbCr data that the codec does not upsample, the read offset
 * within a tile is computed in whole subsampling blocks
 * (horizontal*vertical luma samples plus two chroma samples per block), so
 * cropped or offset reads stay within the decoded tile; zero subsampling is
 * diagnosed and rejected, as is a column offset that is not a multiple of
 * the horizontal subsampling. Temporary storage is released on normal
 * completion and read-error exits; early arithmetic rejection paths need not
 * undo prior state. Requires selected callbacks and valid positive raster
 * geometry. stoponerr zero can continue after failed reads when storage exists,
 * using partial or retained bytes. Reader/codec state, raster and file position
 * can change before failure; no rollback or output ownership transfer.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @param[out] raster Borrowed writable positive rwidth*rheight pixel
 * allocation, disjoint from state/input.
 * @param[in] rwidth Positive raster stride in pixels.
 * @param[in] rheight Positive raster height; allocation product must be
 * representable.
 * @return One after traversal including tolerated read errors, zero on
 * detected fatal geometry/allocation/read failure.
 */
static int gtTileContig(TIFFRGBAImage *img, uint32_t *raster, uint32_t rwidth,
                        uint32_t rheight)
{
    static const char module[] = "gtTileContig";
    TIFF *tif = img->tif;
    tileContigRoutine put = img->put.contig;
    uint32_t col, row, y, rowstoread;
    tmsize_t pos;
    uint32_t tw, th;
    unsigned char *buf = NULL;
    int32_t fromskew, toskew;
    uint32_t nrow;
    int ret = 1, flip;
    uint32_t this_tw, tocol;
    int32_t this_toskew, leftmost_toskew;
    int32_t leftmost_fromskew;
    uint32_t leftmost_tw;
    tmsize_t bufsize;

    uint32_t wcpy;            /* samples to copy in raster width direction */
    uint32_t hcpy;            /* lines to copy in raster height direction */
    uint32_t *p_raster_start; /* pointer into raster where imagedata shall start
                                 to be written */

    /* For explanation of some local parameters refer to gtStripContig() */

    TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
    TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);

    if (tw == 0 || th == 0)
    {
        TIFFErrorExtR(tif, module, "%s: tile width or height is zero",
                      TIFFFileName(tif));
        return 0;
    }

    if (!calcCopyToRasterParameter(img, raster, rwidth, rheight, &wcpy, &hcpy,
                                   &flip, &p_raster_start, &toskew, &y, true,
                                   tw, "gtTileContig"))
    {
        return 0;
    }

    bufsize = TIFFTileSize(tif);
    if (bufsize == 0)
    {
        TIFFErrorExtR(tif, module, "%s: %s", TIFFFileName(tif),
                      "No space for tile buffer");
        return 0;
    }

    /*
     * Reading the image data tile by tile.
     * Leftmost tile is clipped on left side if col_offset > 0.
     */
    leftmost_fromskew = (int32_t)((uint32_t)img->col_offset % tw);
    leftmost_tw = (uint32_t)((int32_t)tw - leftmost_fromskew);
    if (!_TIFFAddRGBATileSkew(tif, module, "Invalid skew", toskew,
                              leftmost_fromskew, &leftmost_toskew))
    {
        return 0;
    }
    if (!checkColOffsetByteAligned(img, "gtTileContig",
                                   (uint64_t)(uint32_t)leftmost_fromskew *
                                       img->samplesperpixel *
                                       img->bitspersample))
    {
        return 0;
    }

    /* Determine if YCbCr subsampling requires block-aware pos calculation. */
    int ycbcr_subsampled = 0;
    uint16_t ycbcr_ss_h = 1, ycbcr_ss_v = 1;
    uint32_t ycbcr_bpr = 0; /* blocks per tile row */
    uint32_t ycbcr_bsz = 0; /* bytes per block */
    if (img->photometric == PHOTOMETRIC_YCBCR && !isUpSampled(tif))
    {
        TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING, &ycbcr_ss_h,
                              &ycbcr_ss_v);
        if (ycbcr_ss_h == 0 || ycbcr_ss_v == 0)
        {
            TIFFErrorExtR(tif, module, "%s: Invalid YCbCr subsampling (%d, %d)",
                          TIFFFileName(tif), (int)ycbcr_ss_h, (int)ycbcr_ss_v);
            return 0;
        }
        if (ycbcr_ss_h > 1 || ycbcr_ss_v > 1)
        {
            ycbcr_subsampled = 1;
            ycbcr_bpr = TIFFhowmany_32(tw, ycbcr_ss_h);
            ycbcr_bsz = (uint32_t)ycbcr_ss_h * ycbcr_ss_v + 2;
            /* A column offset inside a sampling block cannot be
             * represented by the packed YCbCr put routines. */
            if (((uint32_t)img->col_offset % ycbcr_ss_h) != 0)
            {
                TIFFErrorExtR(tif, module,
                              "%s: column offset %d does not align "
                              "to the YCbCr subsampling block",
                              TIFFFileName(tif), img->col_offset);
                return 0;
            }
        }
    }

    for (row = 0; ret != 0 && row < hcpy; row += nrow)
    {
        rowstoread = th - (row + (uint32_t)img->row_offset) % th;
        nrow = row + rowstoread > hcpy ? hcpy - row : rowstoread;
        fromskew = leftmost_fromskew;
        this_tw = leftmost_tw;
        this_toskew = leftmost_toskew;
        tocol = 0;
        col = (uint32_t)img->col_offset;
        /* wcpy: only write imagewidth if raster is bigger. */
        while (tocol < wcpy)
        {
            void *vbuf = buf;
            const tmsize_t nread = _TIFFReadTileAndAllocBuffer(
                tif, &vbuf, bufsize, col, row + (uint32_t)img->row_offset, 0,
                0);
            buf = (unsigned char *)vbuf;
            if (nread == (tmsize_t)(-1) && (buf == NULL || img->stoponerr))
            {
                ret = 0;
                break;
            }
            gtBitRev(tif, buf, nread);
            /* Compute the tile-internal start offset in 64-bit so that it
             * cannot wrap on 32-bit builds, and reject a start offset that
             * lies outside the tile buffer. This only validates where the
             * put routine starts reading, not how far it reads. */
            const uint32_t trow = (row + (uint32_t)img->row_offset) % th;
            uint64_t pos64;
            if (ycbcr_subsampled)
            {
                pos64 = (uint64_t)(trow / ycbcr_ss_v) * ycbcr_bpr * ycbcr_bsz +
                        (uint64_t)((uint32_t)fromskew / ycbcr_ss_h) * ycbcr_bsz;
            }
            else
            {
                const tmsize_t trowsize = TIFFTileRowSize(tif);
                if (trowsize <= 0)
                {
                    ret = 0;
                    break;
                }
                pos64 = (uint64_t)trow * (uint64_t)trowsize +
                        ((uint64_t)(uint32_t)fromskew * img->samplesperpixel *
                         img->bitspersample) /
                            8;
            }
            if (pos64 >= (uint64_t)bufsize)
            {
                TIFFErrorExtR(tif, module, "%s: tile offset out of range",
                              TIFFFileName(tif));
                ret = 0;
                break;
            }
            pos = (tmsize_t)pos64;
            if (tocol + this_tw > wcpy)
            {
                /*
                 * Rightmost tile is clipped on right side.
                 */
                fromskew = (int32_t)(tw - (wcpy - tocol));
                this_tw = (uint32_t)((int32_t)tw - fromskew);
                if (!_TIFFAddRGBATileSkew(tif, module,
                                          "Invalid right-edge skew", toskew,
                                          fromskew, &this_toskew))
                {
                    ret = 0;
                    break;
                }
            }
            tmsize_t roffset = (tmsize_t)y * rwidth + tocol;
            (*put)(img, p_raster_start + roffset, tocol, y, this_tw, nrow,
                   fromskew, this_toskew, buf + pos);
            tocol += this_tw;
            col += this_tw;
            /*
             * After the leftmost tile, tiles are no longer clipped on left
             * side.
             */
            fromskew = 0;
            this_tw = tw;
            this_toskew = toskew;
        }

        /* Step to the next band of raster rows.  Flipped, the last band
         * ends at the top row, and stepping past it would wrap. */
        if (!(flip & FLIP_VERTICALLY))
        {
            y += nrow;
        }
        else if (row + nrow < hcpy)
        {
            y -= nrow;
        }
    }
    _TIFFfreeExt(img->tif, buf);

    if (flip & FLIP_HORIZONTALLY)
    {
        uint32_t line;

        for (line = 0; line < hcpy; line++)
        {
            uint32_t *left = p_raster_start + (size_t)line * rwidth;
            /* Use wcpy to only flip horizontally data in place and not complete
             * raster-row. */
            uint32_t *right = left + wcpy - 1;

            while (left < right)
            {
                uint32_t temp = *left;
                *left = *right;
                *right = temp;
                left++;
                right--;
            }
        }
    }

    return ret;
}

/*
 * Get an tile-organized image that has
 *	 SamplesPerPixel > 1
 *	 PlanarConfiguration separated
 * We assume that all such images are RGB.
 */
/**
 * @brief Read separate-plane tiles into a clipped RGBA raster.
 * @ingroup libtiff_private_rgba
 *
 * Computes placement/skews, validates byte-aligned column offsets,
 * allocates temporary decoded storage, reads striles, dispatches the
 * installed put callback, then optionally flips horizontally. Temporary
 * storage is released on normal completion and read-error exits; early
 * arithmetic rejection paths need not undo prior state. Requires selected
 * callbacks and valid positive raster geometry. stoponerr zero can continue
 * after failed reads when storage exists, using partial or retained bytes.
 * Reader/codec state, raster and file position can change before failure;
 * no rollback or output ownership transfer.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @param[out] raster Borrowed writable positive rwidth*rheight pixel
 * allocation, disjoint from state/input.
 * @param[in] rwidth Positive raster stride in pixels.
 * @param[in] rheight Positive raster height; allocation product must be
 * representable.
 * @return One after traversal including tolerated read errors, zero on
 * detected fatal geometry/allocation/read failure.
 */
static int gtTileSeparate(TIFFRGBAImage *img, uint32_t *raster, uint32_t rwidth,
                          uint32_t rheight)
{
    static const char module[] = "gtTileSeparate";
    TIFF *tif = img->tif;
    tileSeparateRoutine put = img->put.separate;
    uint32_t col, row, y, rowstoread;
    tmsize_t pos;
    uint32_t tw, th;
    unsigned char *buf = NULL;
    unsigned char *p0 = NULL;
    unsigned char *p1 = NULL;
    unsigned char *p2 = NULL;
    unsigned char *pa = NULL;
    tmsize_t tilesize;
    tmsize_t bufsize;
    int32_t fromskew, toskew;
    int alpha = img->alpha;
    uint32_t nrow;
    int ret = 1, flip;
    uint16_t colorchannels;
    uint32_t this_tw, tocol;
    int32_t this_toskew, leftmost_toskew;
    int32_t leftmost_fromskew;
    uint32_t leftmost_tw;

    uint32_t wcpy;            /* samples to copy in raster width direction */
    uint32_t hcpy;            /* lines to copy in raster height direction */
    uint32_t *p_raster_start; /* pointer into raster where imagedata shall start
                                 to be written */

    /* For explanation of some local parameters refer to gtStripContig() */

    TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
    TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);

    if (tw == 0 || th == 0)
    {
        TIFFErrorExtR(tif, module, "%s: tile width or height is zero",
                      TIFFFileName(tif));
        return 0;
    }

    if (!calcCopyToRasterParameter(img, raster, rwidth, rheight, &wcpy, &hcpy,
                                   &flip, &p_raster_start, &toskew, &y, true,
                                   tw, "gtTileSeparate"))
    {
        return 0;
    }

    tilesize = TIFFTileSize(tif);
    bufsize =
        _TIFFMultiplySSize(tif, alpha ? 4 : 3, tilesize, "gtTileSeparate");
    if (bufsize == 0)
    {
        return 0;
    }

    switch (img->photometric)
    {
        case PHOTOMETRIC_MINISWHITE:
        case PHOTOMETRIC_MINISBLACK:
        case PHOTOMETRIC_PALETTE:
            colorchannels = 1;
            break;

        default:
            colorchannels = 3;
            break;
    }

    /*
     *	Leftmost tile is clipped on left side if col_offset > 0.
     */
    leftmost_fromskew = (int32_t)((uint32_t)img->col_offset % tw);
    leftmost_tw = (uint32_t)((int32_t)tw - leftmost_fromskew);
    if (!_TIFFAddRGBATileSkew(tif, module, "Invalid skew", toskew,
                              leftmost_fromskew, &leftmost_toskew))
    {
        return 0;
    }
    if (!checkColOffsetByteAligned(img, "gtTileSeparate",
                                   (uint64_t)(uint32_t)leftmost_fromskew *
                                       img->bitspersample))
    {
        return 0;
    }
    for (row = 0; ret != 0 && row < hcpy; row += nrow)
    {
        rowstoread = th - (row + (uint32_t)img->row_offset) % th;
        nrow = row + rowstoread > hcpy ? hcpy - row : rowstoread;
        fromskew = leftmost_fromskew;
        this_tw = leftmost_tw;
        this_toskew = leftmost_toskew;
        tocol = 0;
        col = (uint32_t)img->col_offset;
        /* wcpy: only write imagewidth if raster is bigger. */
        while (tocol < wcpy)
        {
            tmsize_t nread;
            if (buf == NULL)
            {
                void *vbuf = NULL;
                nread = _TIFFReadTileAndAllocBuffer(
                    tif, &vbuf, bufsize, col, (row + (uint32_t)img->row_offset),
                    0, 0);
                buf = (unsigned char *)vbuf;
                if (nread == (tmsize_t)(-1) && (buf == NULL || img->stoponerr))
                {
                    ret = 0;
                    break;
                }
                p0 = buf;
                if (colorchannels == 1)
                {
                    p2 = p1 = p0;
                    pa = (alpha ? (p0 + 3 * tilesize) : NULL);
                }
                else
                {
                    p1 = p0 + tilesize;
                    p2 = p1 + tilesize;
                    pa = (alpha ? (p2 + tilesize) : NULL);
                }
            }
            else
            {
                nread = TIFFReadTile(tif, p0, col,
                                     (row + (uint32_t)img->row_offset), 0, 0);
                if (nread == (tmsize_t)(-1) && img->stoponerr)
                {
                    ret = 0;
                    break;
                }
            }
            gtBitRev(tif, p0, nread);
            if (colorchannels > 1)
            {
                nread = TIFFReadTile(tif, p1, col,
                                     (row + (uint32_t)img->row_offset), 0,
                                     (uint16_t)1);
                if (nread == (tmsize_t)(-1) && img->stoponerr)
                {
                    ret = 0;
                    break;
                }
                gtBitRev(tif, p1, nread);
                nread = TIFFReadTile(tif, p2, col,
                                     (row + (uint32_t)img->row_offset), 0,
                                     (uint16_t)2);
                if (nread == (tmsize_t)(-1) && img->stoponerr)
                {
                    ret = 0;
                    break;
                }
                gtBitRev(tif, p2, nread);
            }
            if (alpha)
            {
                nread = TIFFReadTile(tif, pa, col,
                                     (row + (uint32_t)img->row_offset), 0,
                                     colorchannels);
                if (nread == (tmsize_t)(-1) && img->stoponerr)
                {
                    ret = 0;
                    break;
                }
                gtBitRev(tif, pa, nread);
            }

            /* For SEPARATE the pos-offset is per sample and should not be
             * multiplied by img->samplesperpixel. */
            /* Compute the tile-internal start offset in 64-bit as in
             * gtTileContig(). Each sample plane is tilesize bytes, so the
             * offset must lie within one plane. */
            const uint32_t trow = (row + (uint32_t)img->row_offset) % th;
            const tmsize_t trowsize = TIFFTileRowSize(tif);
            if (trowsize <= 0)
            {
                ret = 0;
                break;
            }
            const uint64_t pos64 =
                (uint64_t)trow * (uint64_t)trowsize +
                ((uint64_t)(uint32_t)fromskew * img->bitspersample) / 8;
            if (pos64 >= (uint64_t)tilesize)
            {
                TIFFErrorExtR(tif, module, "%s: tile offset out of range",
                              TIFFFileName(tif));
                ret = 0;
                break;
            }
            pos = (tmsize_t)pos64;
            if (tocol + this_tw > wcpy)
            {
                /*
                 * Rightmost tile is clipped on right side.
                 */
                fromskew = (int32_t)(tw - (wcpy - tocol));
                this_tw = (uint32_t)((int32_t)tw - fromskew);
                if (!_TIFFAddRGBATileSkew(tif, module,
                                          "Invalid right-edge skew", toskew,
                                          fromskew, &this_toskew))
                {
                    ret = 0;
                    break;
                }
            }
            tmsize_t roffset = (tmsize_t)y * rwidth + tocol;
            (*put)(img, p_raster_start + roffset, tocol, y, this_tw, nrow,
                   fromskew, this_toskew, p0 + pos, p1 + pos, p2 + pos,
                   alpha ? pa + pos : NULL);
            tocol += this_tw;
            col += this_tw;
            /*
             * After the leftmost tile, tiles are no longer clipped on left
             * side.
             */
            fromskew = 0;
            this_tw = tw;
            this_toskew = toskew;
        }

        /* Step to the next band of raster rows.  Flipped, the last band
         * ends at the top row, and stepping past it would wrap. */
        if (!(flip & FLIP_VERTICALLY))
        {
            y += nrow;
        }
        else if (row + nrow < hcpy)
        {
            y -= nrow;
        }
    }

    if (flip & FLIP_HORIZONTALLY)
    {
        uint32_t line;

        for (line = 0; line < hcpy; line++)
        {
            uint32_t *left = p_raster_start + (size_t)line * rwidth;
            /* Use wcpy to only flip horizontally data in place and not complete
             * raster-row. */
            uint32_t *right = left + wcpy - 1;

            while (left < right)
            {
                uint32_t temp = *left;
                *left = *right;
                *right = temp;
                left++;
                right--;
            }
        }
    }

    _TIFFfreeExt(img->tif, buf);
    return ret;
}

/*
 * Get a strip-organized image that has
 *	PlanarConfiguration contiguous if SamplesPerPixel > 1
 * or
 *	SamplesPerPixel == 1
 */
/**
 * @brief Read contiguous strips into a clipped RGBA raster.
 * @ingroup libtiff_private_rgba
 *
 * Computes placement/skews, rejecting a source row skew above INT32_MAX,
 * validates byte-aligned column offsets, allocates temporary decoded
 * storage, reads striles, dispatches the installed put
 * callback, then optionally flips horizontally. Zero horizontal or vertical
 * YCbCr subsampling is diagnosed and rejected. For subsampled YCbCr data that
 * the codec does not upsample, the read offset within a strip is computed in
 * whole subsampling blocks, so cropped or offset reads stay within the
 * decoded strip; a column offset that is not a multiple of the horizontal
 * subsampling is diagnosed and rejected. When the raster is narrower than
 * the image, the put routine skips the blocks of each row of blocks that
 * it does not convert; a skip too large for the int32_t skew is diagnosed
 * and rejected. Each strip read requests
 * TIFFVStripSize() of the rows needed, which accounts for subsampled
 * YCbCr packing. Temporary storage is released on normal completion and
 * read-error exits, but rejection of an invalid per-strip read size returns
 * without releasing a buffer allocated in an earlier iteration (it leaks).
 * Requires selected callbacks and valid positive raster geometry. stoponerr
 * zero can continue after failed reads when storage exists, using partial or
 * retained bytes. Reader/codec state, raster and file position can change
 * before failure; no rollback or output ownership transfer.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @param[out] raster Borrowed writable positive rwidth*rheight pixel
 * allocation, disjoint from state/input.
 * @param[in] rwidth Positive raster stride in pixels.
 * @param[in] rheight Positive raster height; allocation product must be
 * representable.
 * @return One after traversal including tolerated read errors, zero on
 * detected fatal geometry/allocation/read failure.
 */
static int gtStripContig(TIFFRGBAImage *img, uint32_t *raster, uint32_t rwidth,
                         uint32_t rheight)
{
    static const char module[] = "gtStripContig";
    TIFF *tif = img->tif;
    tileContigRoutine put = img->put.contig;
    uint32_t row, y, nrow, nrowsub, rowstoread;
    tmsize_t pos;
    unsigned char *buf = NULL;
    uint32_t rowsperstrip;
    uint16_t subsamplinghor, subsamplingver;
    tmsize_t scanline;
    /* fromskew, toskew are the increments within the input image or the raster
     * from the end of a line to the start of the next line to read or write. */
    int32_t fromskew, toskew;
    int ret = 1, flip;
    tmsize_t maxstripsize;
    int ycbcr_subsampled = 0;
    uint32_t ycbcr_bpr = 0; /* blocks per strip row */
    uint32_t ycbcr_bsz = 0; /* bytes per block */
    tmsize_t size_to_read;

    uint32_t wcpy;            /* samples to copy in raster width direction */
    uint32_t hcpy;            /* lines to copy in raster height direction */
    uint32_t *p_raster_start; /* pointer into raster where imagedata shall start
                                 to be written (image area within raster) */

    if (!calcCopyToRasterParameter(img, raster, rwidth, rheight, &wcpy, &hcpy,
                                   &flip, &p_raster_start, &toskew, &y, false,
                                   0, "gtStripContig"))
    {
        return 0;
    }

    if (!checkColOffsetByteAligned(img, "gtStripContig",
                                   (uint64_t)(uint32_t)img->col_offset *
                                       img->samplesperpixel *
                                       img->bitspersample))
    {
        return 0;
    }

    TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING, &subsamplinghor,
                          &subsamplingver);
    if (subsamplinghor == 0 || subsamplingver == 0)
    {
        TIFFErrorExtR(tif, module, "%s: Invalid YCbCr subsampling",
                      TIFFFileName(tif));
        return 0;
    }
    if (img->photometric == PHOTOMETRIC_YCBCR && !isUpSampled(tif) &&
        (subsamplinghor > 1 || subsamplingver > 1))
    {
        ycbcr_subsampled = 1;
        ycbcr_bpr = TIFFhowmany_32(img->width, subsamplinghor);
        ycbcr_bsz = (uint32_t)subsamplinghor * subsamplingver + 2;
        /* A column offset inside a sampling block cannot be represented by
         * the packed YCbCr put routines. */
        if (((uint32_t)img->col_offset % subsamplinghor) != 0)
        {
            TIFFErrorExtR(tif, module,
                          "%s: column offset %d does not align to "
                          "the YCbCr subsampling block",
                          TIFFFileName(tif), img->col_offset);
            return 0;
        }
    }

    maxstripsize = TIFFStripSize(tif);

    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rowsperstrip);
    if (rowsperstrip == 0)
    {
        TIFFErrorExtR(tif, module, "%s: rowsperstrip is zero",
                      TIFFFileName(tif));
        return 0;
    }

    scanline = TIFFScanlineSize(tif);
    if (wcpy < img->width && (img->width - wcpy) > (uint32_t)INT32_MAX)
    {
        TIFFErrorExtR(tif, module,
                      "%s: Too large fromskew value (width=%" PRIu32 ")",
                      TIFFFileName(tif), img->width);
        return 0;
    }
    fromskew = (int32_t)(wcpy < img->width ? img->width - wcpy : 0);
    if (ycbcr_subsampled)
    {
        /* The put routines skip fromskew / subsamplinghor whole blocks
         * after each row of blocks: skip the blocks of the row that were
         * not converted, which the pixel difference undercounts when the
         * image width is not a multiple of the block width. */
        const uint32_t skipblocks =
            ycbcr_bpr - TIFFhowmany_32(wcpy, subsamplinghor);
        if (skipblocks > (uint32_t)INT32_MAX / subsamplinghor)
        {
            TIFFErrorExtR(tif, module,
                          "%s: Too large fromskew value (width=%" PRIu32 ")",
                          TIFFFileName(tif), img->width);
            return 0;
        }
        fromskew = (int32_t)(skipblocks * subsamplinghor);
    }

    for (row = 0; row < hcpy; row += nrow)
    {
        uint32_t temp;
        /* rowstoread = number of rows within current strip from
         * current row till end of strip.
         * -> rowsFromRowToStripEnd */
        rowstoread =
            rowsperstrip - (row + (uint32_t)img->row_offset) % rowsperstrip;
        /* nrow, nrowsub = number of rows to read within current row-loop.
         * -> rowsToRead, rowsToReadSub */
        nrow = row + rowstoread > hcpy ? hcpy - row : rowstoread;
        nrowsub = nrow;
        if ((nrowsub % subsamplingver) != 0)
        {
            nrowsub += subsamplingver - nrowsub % subsamplingver;
        }
        /* temp = number of rows to read from beginning of current strip over
         * current row till last row to read within current strip.
         * -> rowsToReadFromStripStart */
        temp = (row + (uint32_t)img->row_offset) % rowsperstrip + nrowsub;
        size_to_read = TIFFVStripSize(tif, temp);
        if (size_to_read <= 0)
        {
            TIFFErrorExtR(tif, module, "%s: Invalid strip read size",
                          TIFFFileName(tif));
            return 0;
        }
        void *vbuf = buf;
        const tmsize_t nread = _TIFFReadEncodedStripAndAllocBuffer(
            tif, TIFFComputeStrip(tif, (row + (uint32_t)img->row_offset), 0),
            &vbuf, maxstripsize, size_to_read);
        buf = (unsigned char *)vbuf;
        if (nread == (tmsize_t)(-1) && (buf == NULL || img->stoponerr))
        {
            ret = 0;
            break;
        }
        gtBitRev(tif, buf, nread);
        /* pos = read offset into strip-buffer where to start reading.
         * Compute it in 64-bit so that it cannot wrap on 32-bit builds, and
         * reject a start offset that lies outside the strip buffer. This
         * only validates where the put routine starts reading. */
        const uint32_t row_in_strip =
            (row + (uint32_t)img->row_offset) % rowsperstrip;
        uint64_t pos64;
        if (ycbcr_subsampled)
        {
            pos64 = (uint64_t)(row_in_strip / subsamplingver) * ycbcr_bpr *
                        ycbcr_bsz +
                    (uint64_t)((uint32_t)img->col_offset / subsamplinghor) *
                        ycbcr_bsz;
        }
        else
        {
            pos64 = (uint64_t)row_in_strip * (uint64_t)scanline +
                    ((uint64_t)(uint32_t)img->col_offset *
                     img->samplesperpixel * img->bitspersample) /
                        8;
        }
        if (pos64 >= (uint64_t)maxstripsize)
        {
            TIFFErrorExtR(tif, module, "%s: strip offset out of range",
                          TIFFFileName(tif));
            ret = 0;
            break;
        }
        pos = (tmsize_t)pos64;
        /* roffset = offset into raster, where to write. */
        tmsize_t roffset = (tmsize_t)y * rwidth;
        (*put)(img, p_raster_start + roffset, 0, y, wcpy, nrow, fromskew,
               toskew, buf + pos);
        /* y = row-index into image area within raster where to write
         * (i.e. for offset calculations). */
        /* Step to the next band of raster rows.  Flipped, the last band
         * ends at the top row, and stepping past it would wrap. */
        if (!(flip & FLIP_VERTICALLY))
        {
            y += nrow;
        }
        else if (row + nrow < hcpy)
        {
            y -= nrow;
        }
    }

    if (flip & FLIP_HORIZONTALLY)
    {
        /* Flips the image area within the raster buffer horizontally.
         * Use wcpy to only flip data in place. */
        uint32_t line;

        for (line = 0; line < hcpy; line++)
        {
            uint32_t *left = p_raster_start + (size_t)line * rwidth;
            /* Use wcpy to only flip horizontally data in place and not complete
             * raster-row. */
            uint32_t *right = left + wcpy - 1;

            while (left < right)
            {
                uint32_t temp = *left;
                *left = *right;
                *right = temp;
                left++;
                right--;
            }
        }
    }

    _TIFFfreeExt(img->tif, buf);
    return ret;
}

/*
 * Get a strip-organized image with
 *	 SamplesPerPixel > 1
 *	 PlanarConfiguration separated
 * We assume that all such images are RGB.
 */
/**
 * @brief Read separate-plane strips into a clipped RGBA raster.
 * @ingroup libtiff_private_rgba
 *
 * Computes placement/skews, rejecting a source row skew above INT32_MAX,
 * validates byte-aligned column offsets, allocates temporary decoded
 * storage, reads striles, dispatches the installed put
 * callback, then optionally flips horizontally. Temporary storage is released
 * on normal completion and read-error exits, but the per-strip integer-overflow
 * rejection returns without releasing a buffer allocated in an earlier
 * iteration (it leaks). Requires selected callbacks and valid positive raster
 * geometry. stoponerr zero can continue after failed reads when storage exists,
 * using partial or retained bytes. Reader/codec state, raster and file position
 * can change before failure; no rollback or output ownership transfer.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @param[out] raster Borrowed writable positive rwidth*rheight pixel
 * allocation, disjoint from state/input.
 * @param[in] rwidth Positive raster stride in pixels.
 * @param[in] rheight Positive raster height; allocation product must be
 * representable.
 * @return One after traversal including tolerated read errors, zero on
 * detected fatal geometry/allocation/read failure.
 */
static int gtStripSeparate(TIFFRGBAImage *img, uint32_t *raster,
                           uint32_t rwidth, uint32_t rheight)
{
    static const char module[] = "gtStripSeparate";
    TIFF *tif = img->tif;
    tileSeparateRoutine put = img->put.separate;
    unsigned char *buf = NULL;
    unsigned char *p0 = NULL, *p1 = NULL, *p2 = NULL, *pa = NULL;
    uint32_t row, y, nrow, rowstoread;
    tmsize_t pos;
    tmsize_t scanline;
    uint32_t rowsperstrip, offset_row;
    tmsize_t stripsize;
    tmsize_t bufsize;
    int32_t fromskew, toskew;
    int alpha = img->alpha; /* local variable is faster */
    int ret = 1, flip;
    uint16_t colorchannels;
    uint32_t wcpy;            /* samples to copy in raster width direction */
    uint32_t hcpy;            /* lines to copy in raster height direction */
    uint32_t *p_raster_start; /* pointer into raster where imagedata shall start
                                 to be written */

    /* For explanation of local parameters refer to gtStripContig() */
    if (!calcCopyToRasterParameter(img, raster, rwidth, rheight, &wcpy, &hcpy,
                                   &flip, &p_raster_start, &toskew, &y, false,
                                   0, "gtStripSeparate"))
    {
        return 0;
    }

    if (!checkColOffsetByteAligned(img, "gtStripSeparate",
                                   (uint64_t)(uint32_t)img->col_offset *
                                       img->bitspersample))
    {
        return 0;
    }

    stripsize = TIFFStripSize(tif);
    bufsize =
        _TIFFMultiplySSize(tif, alpha ? 4 : 3, stripsize, "gtStripSeparate");
    if (bufsize == 0)
    {
        return 0;
    }

    switch (img->photometric)
    {
        case PHOTOMETRIC_MINISWHITE:
        case PHOTOMETRIC_MINISBLACK:
        case PHOTOMETRIC_PALETTE:
            colorchannels = 1;
            break;

        default:
            colorchannels = 3;
            break;
    }

    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rowsperstrip);
    if (rowsperstrip == 0)
    {
        TIFFErrorExtR(tif, module, "%s: rowsperstrip is zero",
                      TIFFFileName(tif));
        return 0;
    }

    scanline = TIFFScanlineSize(tif);
    if (wcpy < img->width && (img->width - wcpy) > (uint32_t)INT32_MAX)
    {
        TIFFErrorExtR(tif, module,
                      "%s: Too large fromskew value (width=%" PRIu32 ")",
                      TIFFFileName(tif), img->width);
        return 0;
    }
    fromskew = (int32_t)(wcpy < img->width ? img->width - wcpy : 0);
    for (row = 0; row < hcpy; row += nrow)
    {
        uint32_t temp;
        rowstoread =
            rowsperstrip - ((row + (uint32_t)img->row_offset) % rowsperstrip);
        nrow = row + rowstoread > hcpy ? hcpy - row : rowstoread;
        offset_row = (row + (uint32_t)img->row_offset);
        temp = (row + (uint32_t)img->row_offset) % rowsperstrip + nrow;
        if (scanline > 0 && temp > (size_t)(TIFF_TMSIZE_T_MAX / scanline))
        {
            TIFFErrorExtR(tif, module, "%s: Integer overflow",
                          TIFFFileName(tif));
            return 0;
        }
        tmsize_t nread;
        if (buf == NULL)
        {
            void *vbuf = NULL;
            nread = _TIFFReadEncodedStripAndAllocBuffer(
                tif, TIFFComputeStrip(tif, offset_row, 0), &vbuf, bufsize,
                temp * scanline);
            buf = (unsigned char *)vbuf;
            if (nread == (tmsize_t)(-1) && (buf == NULL || img->stoponerr))
            {
                ret = 0;
                break;
            }
            p0 = buf;
            if (colorchannels == 1)
            {
                p2 = p1 = p0;
                pa = (alpha ? (p0 + 3 * stripsize) : NULL);
            }
            else
            {
                p1 = p0 + stripsize;
                p2 = p1 + stripsize;
                pa = (alpha ? (p2 + stripsize) : NULL);
            }
        }
        else
        {
            nread = TIFFReadEncodedStrip(
                tif, TIFFComputeStrip(tif, offset_row, 0), p0, temp * scanline);
            if (nread == (tmsize_t)(-1) && img->stoponerr)
            {
                ret = 0;
                break;
            }
        }
        gtBitRev(tif, p0, nread);
        if (colorchannels > 1)
        {
            nread = TIFFReadEncodedStrip(
                tif, TIFFComputeStrip(tif, offset_row, 1), p1, temp * scanline);
            if (nread == (tmsize_t)(-1) && img->stoponerr)
            {
                ret = 0;
                break;
            }
            gtBitRev(tif, p1, nread);
            nread = TIFFReadEncodedStrip(
                tif, TIFFComputeStrip(tif, offset_row, 2), p2, temp * scanline);
            if (nread == (tmsize_t)(-1) && img->stoponerr)
            {
                ret = 0;
                break;
            }
            gtBitRev(tif, p2, nread);
        }
        if (alpha)
        {
            nread = TIFFReadEncodedStrip(
                tif, TIFFComputeStrip(tif, offset_row, colorchannels), pa,
                temp * scanline);
            if (nread == (tmsize_t)(-1) && img->stoponerr)
            {
                ret = 0;
                break;
            }
            gtBitRev(tif, pa, nread);
        }

        /* For SEPARATE the pos-offset is per sample and should not be
         * multiplied by img->samplesperpixel. Compute it in 64-bit as in
         * gtStripContig(); each sample plane is stripsize bytes, so the
         * offset must lie within one plane. */
        const uint64_t pos64 =
            (uint64_t)((row + (uint32_t)img->row_offset) % rowsperstrip) *
                (uint64_t)scanline +
            ((uint64_t)(uint32_t)img->col_offset * img->bitspersample) / 8;
        if (pos64 >= (uint64_t)stripsize)
        {
            TIFFErrorExtR(tif, module, "%s: strip offset out of range",
                          TIFFFileName(tif));
            ret = 0;
            break;
        }
        pos = (tmsize_t)pos64;
        tmsize_t roffset = (tmsize_t)y * rwidth;
        (*put)(img, p_raster_start + roffset, 0, y, wcpy, nrow, fromskew,
               toskew, p0 + pos, p1 + pos, p2 + pos,
               (alpha ? (pa + pos) : NULL));
        /* Step to the next band of raster rows.  Flipped, the last band
         * ends at the top row, and stepping past it would wrap. */
        if (!(flip & FLIP_VERTICALLY))
        {
            y += nrow;
        }
        else if (row + nrow < hcpy)
        {
            y -= nrow;
        }
    }

    if (flip & FLIP_HORIZONTALLY)
    {
        uint32_t line;

        for (line = 0; line < hcpy; line++)
        {
            uint32_t *left = p_raster_start + (size_t)line * rwidth;
            /* Use wcpy to only flip horizontally data in place and not complete
             * raster-row. */
            uint32_t *right = left + wcpy - 1;

            while (left < right)
            {
                uint32_t temp = *left;
                *left = *right;
                *right = temp;
                left++;
                right--;
            }
        }
    }

    _TIFFfreeExt(img->tif, buf);
    return ret;
}

/*
 * The following routines move decoded data returned
 * from the TIFF library into rasters filled with packed
 * ABGR pixels (i.e. suitable for passing to lrecwrite.)
 *
 * The routines have been created according to the most
 * important cases and optimized.  PickContigCase and
 * PickSeparateCase analyze the parameters and select
 * the appropriate "get" and "put" routine to use.
 */
/**
 * @brief Expand an operation eight times.
 * @ingroup libtiff_private_rgba
 *
 * Expands to eight copies of op separated by semicolons, with no enclosing
 * braces; use only as a statement in a braced context.
 *
 * @param[in] op Statement to expand; it may modify local cursors.
 */
#define REPEAT8(op)                                                            \
    REPEAT4(op);                                                               \
    REPEAT4(op)
/**
 * @brief Expand an operation four times.
 * @ingroup libtiff_private_rgba
 *
 * Expands to four copies of op separated by semicolons, with no enclosing
 * braces; use only as a statement in a braced context.
 *
 * @param[in] op Statement to expand; it may modify local cursors.
 */
#define REPEAT4(op)                                                            \
    REPEAT2(op);                                                               \
    REPEAT2(op)
/**
 * @brief Expand an operation twice.
 * @ingroup libtiff_private_rgba
 *
 * Expands to two copies of op separated by semicolons, with no enclosing
 * braces; use only as a statement in a braced context.
 *
 * @param[in] op Statement to expand; it may modify local cursors.
 */
#define REPEAT2(op)                                                            \
    op;                                                                        \
    op
/**
 * @brief Dispatch an eight-pixel unrolled remainder.
 * @ingroup libtiff_private_rgba
 *
 * Expands to a switch that falls through to execute op x times for x in
 * 1..7; other values execute nothing. x is evaluated once.
 *
 * @param[in] x Remaining pixel count.
 * @param[in] op Statement to expand; it may modify local cursors.
 */
#define CASE8(x, op)                                                           \
    /* NOLINTBEGIN(bugprone-branch-clone, bugprone-macro-parentheses):         \
     unrolled fallthrough cases of op, a statement */                          \
    switch (x)                                                                 \
    {                                                                          \
        case 7:                                                                \
            op;                                                                \
            TIFF_FALLTHROUGH;                                                  \
        case 6:                                                                \
            op;                                                                \
            TIFF_FALLTHROUGH;                                                  \
        case 5:                                                                \
            op;                                                                \
            TIFF_FALLTHROUGH;                                                  \
        case 4:                                                                \
            op;                                                                \
            TIFF_FALLTHROUGH;                                                  \
        case 3:                                                                \
            op;                                                                \
            TIFF_FALLTHROUGH;                                                  \
        case 2:                                                                \
            op;                                                                \
            TIFF_FALLTHROUGH;                                                  \
        case 1:                                                                \
            op;                                                                \
            break;                                                             \
        default:                                                               \
            break;                                                             \
    }                                                                          \
    /* NOLINTEND(bugprone-branch-clone, bugprone-macro-parentheses) */
/**
 * @brief Dispatch a four-pixel unrolled remainder.
 * @ingroup libtiff_private_rgba
 *
 * Expands to a switch that falls through to execute op x times for x in
 * 1..3; other values execute nothing. x is evaluated once.
 *
 * @param[in] x Remaining pixel count.
 * @param[in] op Statement to expand; it may modify local cursors.
 */
#define CASE4(x, op)                                                           \
    /* NOLINTBEGIN(bugprone-branch-clone, bugprone-macro-parentheses):         \
     unrolled fallthrough cases of op, a statement */                          \
    switch (x)                                                                 \
    {                                                                          \
        case 3:                                                                \
            op;                                                                \
            TIFF_FALLTHROUGH;                                                  \
        case 2:                                                                \
            op;                                                                \
            TIFF_FALLTHROUGH;                                                  \
        case 1:                                                                \
            op;                                                                \
            break;                                                             \
        default:                                                               \
            break;                                                             \
    }                                                                          \
    /* NOLINTEND(bugprone-branch-clone, bugprone-macro-parentheses) */
/**
 * @brief Supply an empty loop operation.
 * @ingroup libtiff_private_rgba
 *
 * Expands to nothing; passed as the per-group op1 argument of UNROLL8()
 * when no work is needed before each group of pixels.
 */
#define NOP

/**
 * @brief Traverse complete eight-pixel groups and their remainder.
 * @ingroup libtiff_private_rgba
 *
 * Copies w into a local counter and, for each group of up to 8 pixels,
 * runs op1 once followed by op2 once per pixel. w is evaluated once and is
 * not modified. Expands to a single do { } while (0) statement declaring a
 * local _x.
 *
 * @param[in] w Pixel count for the row.
 * @param[in] op1 Statement run once before each group, or NOP.
 * @param[in] op2 Per-pixel statement; it may modify local cursors.
 */
#define UNROLL8(w, op1, op2)                                                   \
    do                                                                         \
    {                                                                          \
        uint32_t _x;                                                           \
        for (_x = w; _x >= 8; _x -= 8)                                         \
        {                                                                      \
            op1;                                                               \
            REPEAT8(op2);                                                      \
        }                                                                      \
        if (_x > 0)                                                            \
        {                                                                      \
            op1;                                                               \
            CASE8(_x, op2);                                                    \
        }                                                                      \
    } while (0)
/**
 * @brief Traverse complete four-pixel groups and their remainder.
 * @ingroup libtiff_private_rgba
 *
 * Copies w into a local counter and, for each group of up to 4 pixels,
 * runs op1 once followed by op2 once per pixel. w is evaluated once and is
 * not modified. Expands to a single do { } while (0) statement declaring a
 * local _x.
 *
 * @param[in] w Pixel count for the row.
 * @param[in] op1 Statement run once before each group, or NOP.
 * @param[in] op2 Per-pixel statement; it may modify local cursors.
 */
#define UNROLL4(w, op1, op2)                                                   \
    do                                                                         \
    {                                                                          \
        uint32_t _x;                                                           \
        for (_x = w; _x >= 4; _x -= 4)                                         \
        {                                                                      \
            op1;                                                               \
            REPEAT4(op2);                                                      \
        }                                                                      \
        if (_x > 0)                                                            \
        {                                                                      \
            op1;                                                               \
            CASE4(_x, op2);                                                    \
        }                                                                      \
    } while (0)
/**
 * @brief Traverse complete two-pixel groups and their remainder.
 * @ingroup libtiff_private_rgba
 *
 * Copies w into a local counter and, for each group of up to 2 pixels,
 * runs op1 once followed by op2 once per pixel. w is evaluated once and is
 * not modified. Expands to a single do { } while (0) statement declaring a
 * local _x.
 *
 * @param[in] w Pixel count for the row.
 * @param[in] op1 Statement run once before each group, or NOP.
 * @param[in] op2 Per-pixel statement; it may modify local cursors.
 */
#define UNROLL2(w, op1, op2)                                                   \
    do                                                                         \
    {                                                                          \
        uint32_t _x;                                                           \
        for (_x = w; _x >= 2; _x -= 2)                                         \
        {                                                                      \
            op1;                                                               \
            REPEAT2(op2);                                                      \
        }                                                                      \
        if (_x)                                                                \
        {                                                                      \
            op1;                                                               \
            op2;                                                               \
        }                                                                      \
    } while (0)

/**
 * @brief Advance three plane pointers by a source skew.
 * @ingroup libtiff_private_rgba
 *
 * Adds skew to each of the three plane pointers; skew is evaluated three
 * times.
 *
 * @param[in,out] r Red-plane cursor, advanced in place.
 * @param[in,out] g Green-plane cursor, advanced in place.
 * @param[in,out] b Blue-plane cursor, advanced in place.
 * @param[in] skew Signed element offset added to each cursor.
 */
#define SKEW(r, g, b, skew)                                                    \
    do                                                                         \
    {                                                                          \
        (r) += (skew);                                                         \
        (g) += (skew);                                                         \
        (b) += (skew);                                                         \
    } while (0)
/**
 * @brief Advance four plane pointers by a source skew.
 * @ingroup libtiff_private_rgba
 *
 * Adds skew to each of the four plane pointers; skew is evaluated four
 * times.
 *
 * @param[in,out] r Red-plane cursor, advanced in place.
 * @param[in,out] g Green-plane cursor, advanced in place.
 * @param[in,out] b Blue-plane cursor, advanced in place.
 * @param[in,out] a Alpha- or black-plane cursor, advanced in place.
 * @param[in] skew Signed element offset added to each cursor.
 */
#define SKEW4(r, g, b, a, skew)                                                \
    do                                                                         \
    {                                                                          \
        (r) += (skew);                                                         \
        (g) += (skew);                                                         \
        (b) += (skew);                                                         \
        (a) += (skew);                                                         \
    } while (0)

/**
 * @brief Set an opaque alpha byte in a packed word.
 * @ingroup libtiff_private_rgba
 *
 * Value 0xff000000: the alpha (most significant) byte of a packed raster
 * word set to fully opaque.
 */
#define A1 (((uint32_t)0xffL) << 24)
/**
 * @brief Pack RGB bytes with opaque alpha.
 * @ingroup libtiff_private_rgba
 *
 * Each operand is evaluated once and converted to uint32_t; values must be
 * in 0..255.
 *
 * @param[in] r Red byte, stored in bits 0-7.
 * @param[in] g Green byte, stored in bits 8-15.
 * @param[in] b Blue byte, stored in bits 16-23.
 * @return Packed word with alpha 0xff.
 */
#define PACK(r, g, b)                                                          \
    ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | A1)
/**
 * @brief Pack RGB and alpha bytes.
 * @ingroup libtiff_private_rgba
 *
 * Each operand is evaluated once and converted to uint32_t; values must be
 * in 0..255.
 *
 * @param[in] r Red byte, stored in bits 0-7.
 * @param[in] g Green byte, stored in bits 8-15.
 * @param[in] b Blue byte, stored in bits 16-23.
 * @param[in] a Alpha byte, stored in bits 24-31.
 * @return Packed word.
 */
#define PACK4(r, g, b, a)                                                      \
    ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) |            \
     ((uint32_t)(a) << 24))

/**
 * @brief Declare the concrete contiguous packer signature.
 * @ingroup libtiff_private_rgba
 *
 * Expands to the start of a static function definition of type
 * tileContigRoutine; the function body follows the macro.
 *
 * @param[in] name Identifier of the packer being defined.
 */
#define DECLAREContigPutFunc(name)                                             \
    static void name(TIFFRGBAImage *img, uint32_t *cp, uint32_t x, uint32_t y, \
                     uint32_t w, uint32_t h, int32_t fromskew, int32_t toskew, \
                     unsigned char *pp)

/*
 * 8-bit palette => colormap/RGB
 */
/**
 * @brief Pack 8bitcmaptile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit palette => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(put8bitcmaptile)
{
    uint32_t **PALmap = img->PALmap;
    int samplesperpixel = img->samplesperpixel;
    /* Convert pixel skew to byte skew (8-bit samples) */
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * +(tmsize_t)samplesperpixel;

    (void)y;
    for (; h > 0; --h)
    {
        for (x = w; x > 0; --x)
        {
            *cp++ = PALmap[*pp][0];
            pp += samplesperpixel;
        }
        cp += toskew;
        pp += fromskewLocal;
    }
}

/*
 * 4-bit palette => colormap/RGB
 */
/**
 * @brief Pack 4bitcmaptile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 4-bit palette => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(put4bitcmaptile)
{
    uint32_t **PALmap = img->PALmap;

    (void)x;
    (void)y;
    fromskew /= 2;
    for (; h > 0; --h)
    {
        uint32_t *bw;
        UNROLL2(w, bw = PALmap[*pp++], *cp++ = *bw++);
        cp += toskew;
        pp += fromskew;
    }
}

/*
 * 2-bit palette => colormap/RGB
 */
/**
 * @brief Pack 2bitcmaptile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 2-bit palette => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(put2bitcmaptile)
{
    uint32_t **PALmap = img->PALmap;

    (void)x;
    (void)y;
    fromskew /= 4;
    for (; h > 0; --h)
    {
        uint32_t *bw;
        UNROLL4(w, bw = PALmap[*pp++], *cp++ = *bw++);
        cp += toskew;
        pp += fromskew;
    }
}

/*
 * 1-bit palette => colormap/RGB
 */
/**
 * @brief Pack 1bitcmaptile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 1-bit palette => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(put1bitcmaptile)
{
    uint32_t **PALmap = img->PALmap;

    (void)x;
    (void)y;
    fromskew /= 8;
    for (; h > 0; --h)
    {
        uint32_t *bw;
        UNROLL8(w, bw = PALmap[*pp++], *cp++ = *bw++);
        cp += toskew;
        pp += fromskew;
    }
}

/*
 * 8-bit greyscale => colormap/RGB
 */
/**
 * @brief Pack greytile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit greyscale => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putgreytile)
{
    int samplesperpixel = img->samplesperpixel;
    uint32_t **BWmap = img->BWmap;
    /* Convert pixel skew to byte skew (8-bit samples) */
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * +(tmsize_t)samplesperpixel;

    (void)y;
    for (; h > 0; --h)
    {
        for (x = w; x > 0; --x)
        {
            *cp++ = BWmap[*pp][0];
            pp += samplesperpixel;
        }
        cp += toskew;
        pp += fromskewLocal;
    }
}

/*
 * 8-bit greyscale with associated alpha => colormap/RGBA
 */
/**
 * @brief Pack agreytile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * Eight-bit greyscale with alpha, selected for either alpha association. Inputs
 * and destination must not overlap. Assumes prior geometry, capacity,
 * sample-format and table validation; no bounds checking or status result.
 * Converts into numeric 0xAABBGGRR words. This packer copies the gray map and
 * alpha directly; it does not premultiply unassociated gray through UaToAa. No
 * allocation, I/O, diagnostics, retained pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putagreytile)
{
    int samplesperpixel = img->samplesperpixel;
    uint32_t **BWmap = img->BWmap;
    /* Convert pixel skew to byte skew (8-bit samples) */
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * +(tmsize_t)samplesperpixel;

    (void)y;
    for (; h > 0; --h)
    {
        for (x = w; x > 0; --x)
        {
            *cp++ = BWmap[*pp][0] & ((uint32_t)*(pp + 1) << 24 | ~A1);
            pp += samplesperpixel;
        }
        cp += toskew;
        pp += fromskewLocal;
    }
}

/*
 * 16-bit greyscale => colormap/RGB
 */
/**
 * @brief Pack 16bitbwtile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 16-bit greyscale => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(put16bitbwtile)
{
    int samplesperpixel = img->samplesperpixel;
    uint32_t **BWmap = img->BWmap;
    /* Convert pixel skew to byte skew (16-bit samples) */
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)(2 * samplesperpixel);

    (void)y;
    for (; h > 0; --h)
    {
        /* The strip or tile buffer is allocated, and holds whole 16-bit
         * samples, so the sample pointers are aligned. */
        uint16_t *wp = TIFF_ALIGNED_CAST(uint16_t *, pp);

        for (x = w; x > 0; --x)
        {
            /* use high order byte of 16bit value */

            *cp++ = BWmap[*wp >> 8][0];
            pp += 2 * (ptrdiff_t)samplesperpixel;
            wp += samplesperpixel;
        }
        cp += toskew;
        pp += fromskewLocal;
    }
}

/*
 * 1-bit bilevel => colormap/RGB
 */
/**
 * @brief Pack 1bitbwtile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 1-bit bilevel => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(put1bitbwtile)
{
    uint32_t **BWmap = img->BWmap;

    (void)x;
    (void)y;
    fromskew /= 8;
    for (; h > 0; --h)
    {
        uint32_t *bw;
        UNROLL8(w, bw = BWmap[*pp++], *cp++ = *bw++);
        cp += toskew;
        pp += fromskew;
    }
}

/*
 * 2-bit greyscale => colormap/RGB
 */
/**
 * @brief Pack 2bitbwtile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 2-bit greyscale => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(put2bitbwtile)
{
    uint32_t **BWmap = img->BWmap;

    (void)x;
    (void)y;
    fromskew /= 4;
    for (; h > 0; --h)
    {
        uint32_t *bw;
        UNROLL4(w, bw = BWmap[*pp++], *cp++ = *bw++);
        cp += toskew;
        pp += fromskew;
    }
}

/*
 * 4-bit greyscale => colormap/RGB
 */
/**
 * @brief Pack 4bitbwtile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 4-bit greyscale => colormap/RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(put4bitbwtile)
{
    uint32_t **BWmap = img->BWmap;

    (void)x;
    (void)y;
    fromskew /= 2;
    for (; h > 0; --h)
    {
        uint32_t *bw;
        UNROLL2(w, bw = BWmap[*pp++], *cp++ = *bw++);
        cp += toskew;
        pp += fromskew;
    }
}

/*
 * 8-bit packed samples, no Map => RGB
 */
/**
 * @brief Pack RGBcontig8bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed samples, no Map => RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putRGBcontig8bittile)
{
    int samplesperpixel = img->samplesperpixel;

    (void)x;
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)samplesperpixel;
    for (; h > 0; --h)
    {
        UNROLL8(w, NOP, *cp++ = PACK(pp[0], pp[1], pp[2]);
                pp += samplesperpixel);
        cp += toskew;
        pp += fromskewLocal;
    }
}

/*
 * 8-bit packed samples => RGBA w/ associated alpha
 * (known to have Map == NULL)
 */
/**
 * @brief Pack RGBAAcontig8bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed samples => RGBA w/ associated alpha (known to have Map == NULL).
 * Inputs and destination must not overlap. Assumes prior geometry, capacity,
 * sample-format and table validation; no bounds checking or status result.
 * Converts into numeric 0xAABBGGRR words, copying the associated alpha sample
 * into the alpha byte. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putRGBAAcontig8bittile)
{
    int samplesperpixel = img->samplesperpixel;

    (void)x;
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)samplesperpixel;
    for (; h > 0; --h)
    {
        UNROLL8(w, NOP, *cp++ = PACK4(pp[0], pp[1], pp[2], pp[3]);
                pp += samplesperpixel);
        cp += toskew;
        pp += fromskewLocal;
    }
}

/*
 * 8-bit packed samples => RGBA w/ unassociated alpha
 * (known to have Map == NULL)
 */
/**
 * @brief Pack RGBUAcontig8bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed samples => RGBA w/ unassociated alpha (known to have Map ==
 * NULL). Inputs and destination must not overlap. Assumes prior geometry,
 * capacity, sample-format and table validation; no bounds checking or status
 * result. Converts into numeric 0xAABBGGRR words, premultiplying the colour
 * samples by the unassociated alpha through UaToAa. No allocation, I/O,
 * diagnostics, retained pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putRGBUAcontig8bittile)
{
    int samplesperpixel = img->samplesperpixel;
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)samplesperpixel;
    for (; h > 0; --h)
    {
        uint32_t r, g, b, a;
        uint8_t *m;
        for (x = w; x > 0; --x)
        {
            a = pp[3];
            m = img->UaToAa + ((size_t)a << 8);
            r = m[pp[0]];
            g = m[pp[1]];
            b = m[pp[2]];
            *cp++ = PACK4(r, g, b, a);
            pp += samplesperpixel;
        }
        cp += toskew;
        pp += fromskewLocal;
    }
}

/*
 * 16-bit packed samples => RGB
 */
/**
 * @brief Pack RGBcontig16bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 16-bit packed samples => RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putRGBcontig16bittile)
{
    int samplesperpixel = img->samplesperpixel;
    /* The strip or tile buffer is allocated, and holds whole 16-bit
     * samples, so the sample pointers are aligned. */
    uint16_t *wp = TIFF_ALIGNED_CAST(uint16_t *, pp);
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)samplesperpixel;
    for (; h > 0; --h)
    {
        for (x = w; x > 0; --x)
        {
            *cp++ = PACK(img->Bitdepth16To8[wp[0]], img->Bitdepth16To8[wp[1]],
                         img->Bitdepth16To8[wp[2]]);
            wp += samplesperpixel;
        }
        cp += toskew;
        wp += fromskewLocal;
    }
}

/*
 * 16-bit packed samples => RGBA w/ associated alpha
 * (known to have Map == NULL)
 */
/**
 * @brief Pack RGBAAcontig16bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 16-bit packed samples => RGBA w/ associated alpha (known to have Map ==
 * NULL). Inputs and destination must not overlap. Assumes prior geometry,
 * capacity, sample-format and table validation; no bounds checking or status
 * result. Converts into numeric 0xAABBGGRR words, copying the associated alpha
 * sample into the alpha byte. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putRGBAAcontig16bittile)
{
    int samplesperpixel = img->samplesperpixel;
    /* The strip or tile buffer is allocated, and holds whole 16-bit
     * samples, so the sample pointers are aligned. */
    uint16_t *wp = TIFF_ALIGNED_CAST(uint16_t *, pp);
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)samplesperpixel;
    for (; h > 0; --h)
    {
        for (x = w; x > 0; --x)
        {
            *cp++ = PACK4(img->Bitdepth16To8[wp[0]], img->Bitdepth16To8[wp[1]],
                          img->Bitdepth16To8[wp[2]], img->Bitdepth16To8[wp[3]]);
            wp += samplesperpixel;
        }
        cp += toskew;
        wp += fromskewLocal;
    }
}

/*
 * 16-bit packed samples => RGBA w/ unassociated alpha
 * (known to have Map == NULL)
 */
/**
 * @brief Pack RGBUAcontig16bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 16-bit packed samples => RGBA w/ unassociated alpha (known to have Map ==
 * NULL). Inputs and destination must not overlap. Assumes prior geometry,
 * capacity, sample-format and table validation; no bounds checking or status
 * result. Converts into numeric 0xAABBGGRR words, premultiplying the colour
 * samples by the unassociated alpha through UaToAa. No allocation, I/O,
 * diagnostics, retained pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putRGBUAcontig16bittile)
{
    int samplesperpixel = img->samplesperpixel;
    /* The strip or tile buffer is allocated, and holds whole 16-bit
     * samples, so the sample pointers are aligned. */
    uint16_t *wp = TIFF_ALIGNED_CAST(uint16_t *, pp);
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)samplesperpixel;
    for (; h > 0; --h)
    {
        uint32_t r, g, b, a;
        uint8_t *m;
        for (x = w; x > 0; --x)
        {
            a = img->Bitdepth16To8[wp[3]];
            m = img->UaToAa + ((size_t)a << 8);
            r = m[img->Bitdepth16To8[wp[0]]];
            g = m[img->Bitdepth16To8[wp[1]]];
            b = m[img->Bitdepth16To8[wp[2]]];
            *cp++ = PACK4(r, g, b, a);
            wp += samplesperpixel;
        }
        cp += toskew;
        wp += fromskewLocal;
    }
}

/*
 * 8-bit packed CMYK samples w/o Map => RGB
 *
 * NB: The conversion of CMYK->RGB is *very* crude.
 */
/**
 * @brief Pack RGBcontig8bitCMYKtile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed CMYK samples w/o Map => RGB NB: The conversion of CMYK->RGB is
 * very crude.. Inputs and destination must not overlap. Assumes prior geometry,
 * capacity, sample-format and table validation; no bounds checking or status
 * result. Converts into numeric 0xAABBGGRR words with opaque alpha. No
 * allocation, I/O, diagnostics, retained pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putRGBcontig8bitCMYKtile)
{
    int samplesperpixel = img->samplesperpixel;
    uint16_t r, g, b, k;

    (void)x;
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)samplesperpixel;
    for (; h > 0; --h)
    {
        UNROLL8(w, NOP, k = (uint16_t)(255 - pp[3]);
                r = (uint16_t)((k * (uint16_t)(255 - pp[0])) / 255);
                g = (uint16_t)((k * (uint16_t)(255 - pp[1])) / 255);
                b = (uint16_t)((k * (uint16_t)(255 - pp[2])) / 255);
                *cp++ = PACK(r, g, b); pp += samplesperpixel);
        cp += toskew;
        pp += fromskewLocal;
    }
}

/*
 * 8-bit packed CMYK samples w/Map => RGB
 *
 * NB: The conversion of CMYK->RGB is *very* crude.
 */
/**
 * @brief Pack RGBcontig8bitCMYKMaptile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed CMYK samples w/Map => RGB NB: The conversion of CMYK->RGB is
 * very crude.. Inputs and destination must not overlap. Assumes prior geometry,
 * capacity, sample-format and table validation; no bounds checking or status
 * result. Converts into numeric 0xAABBGGRR words with opaque alpha. No
 * allocation, I/O, diagnostics, retained pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putRGBcontig8bitCMYKMaptile)
{
    int samplesperpixel = img->samplesperpixel;
    TIFFRGBValue *Map = img->Map;
    unsigned int r, g, b, k;

    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)fromskew * (tmsize_t)samplesperpixel;
    for (; h > 0; --h)
    {
        for (x = w; x > 0; --x)
        {
            k = 255U - pp[3];
            r = (k * (255U - pp[0])) / 255U;
            g = (k * (255U - pp[1])) / 255U;
            b = (k * (255U - pp[2])) / 255U;
            *cp++ = PACK(Map[r], Map[g], Map[b]);
            pp += samplesperpixel;
        }
        pp += fromskewLocal;
        cp += toskew;
    }
}

/**
 * @brief Declare the concrete separate-plane packer signature.
 * @ingroup libtiff_private_rgba
 *
 * Expands to the start of a static function definition of type
 * tileSeparateRoutine; the function body follows the macro.
 *
 * @param[in] name Identifier of the packer being defined.
 */
#define DECLARESepPutFunc(name)                                                \
    static void name(TIFFRGBAImage *img, uint32_t *cp, uint32_t x, uint32_t y, \
                     uint32_t w, uint32_t h, int32_t fromskew, int32_t toskew, \
                     unsigned char *r, unsigned char *g, unsigned char *b,     \
                     unsigned char *a)

/*
 * 8-bit unpacked samples => RGB
 */
/**
 * @brief Pack RGBseparate8bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit unpacked samples => RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source pixels to skip after each row; added unscaled
 * to every plane cursor, since each plane holds one sample per pixel.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] r Borrowed non-NULL red (or grey) plane of 8-bit
 * samples; for one-channel images g and b alias it.
 * @param[in] g Borrowed non-NULL green plane; the same pointer as r for
 * one-channel images.
 * @param[in] b Borrowed non-NULL blue plane; the same pointer as r for
 * one-channel images.
 * @param[in] a Not used by this packer; NULL when img->alpha is zero.
 */
DECLARESepPutFunc(putRGBseparate8bittile)
{
    (void)img;
    (void)x;
    (void)y;
    (void)a;
    for (; h > 0; --h)
    {
        UNROLL8(w, NOP, *cp++ = PACK(*r++, *g++, *b++));
        SKEW(r, g, b, fromskew);
        cp += toskew;
    }
}

/*
 * 8-bit unpacked samples => RGBA w/ associated alpha
 */
/**
 * @brief Pack RGBAAseparate8bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit unpacked samples => RGBA w/ associated alpha. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words, copying the associated alpha sample into the alpha byte. No
 * allocation, I/O, diagnostics, retained pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source pixels to skip after each row; added unscaled
 * to every plane cursor, since each plane holds one sample per pixel.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] r Borrowed non-NULL red (or grey) plane of 8-bit
 * samples; for one-channel images g and b alias it.
 * @param[in] g Borrowed non-NULL green plane; the same pointer as r for
 * one-channel images.
 * @param[in] b Borrowed non-NULL blue plane; the same pointer as r for
 * one-channel images.
 * @param[in] a Borrowed non-NULL associated-alpha plane.
 */
DECLARESepPutFunc(putRGBAAseparate8bittile)
{
    (void)img;
    (void)x;
    (void)y;
    for (; h > 0; --h)
    {
        UNROLL8(w, NOP, *cp++ = PACK4(*r++, *g++, *b++, *a++));
        SKEW4(r, g, b, a, fromskew);
        cp += toskew;
    }
}

/*
 * 8-bit unpacked CMYK samples => RGBA
 */
/**
 * @brief Pack CMYKseparate8bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit unpacked CMYK samples => RGBA. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha; the fourth plane is black (K), not alpha. No allocation, I/O,
 * diagnostics, retained pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source pixels to skip after each row; added unscaled
 * to every plane cursor, since each plane holds one sample per pixel.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] r Borrowed non-NULL cyan plane of 8-bit samples.
 * @param[in] g Borrowed non-NULL magenta plane.
 * @param[in] b Borrowed non-NULL yellow plane.
 * @param[in] a Borrowed non-NULL black (K) plane; PickSeparateCase() sets
 * img->alpha so that the caller reads and passes the fourth plane.
 */
DECLARESepPutFunc(putCMYKseparate8bittile)
{
    (void)img;
    (void)y;
    for (; h > 0; --h)
    {
        unsigned int rv, gv, bv, kv;
        for (x = w; x > 0; --x)
        {
            kv = 255U - *a++;
            rv = (kv * (255U - *r++)) / 255U;
            gv = (kv * (255U - *g++)) / 255U;
            bv = (kv * (255U - *b++)) / 255U;
            *cp++ = PACK4(rv, gv, bv, 255);
        }
        SKEW4(r, g, b, a, fromskew);
        cp += toskew;
    }
}

/*
 * 8-bit unpacked samples => RGBA w/ unassociated alpha
 */
/**
 * @brief Pack RGBUAseparate8bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit unpacked samples => RGBA w/ unassociated alpha. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words, premultiplying the colour samples by the unassociated alpha
 * through UaToAa. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source pixels to skip after each row; added unscaled
 * to every plane cursor, since each plane holds one sample per pixel.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] r Borrowed non-NULL red (or grey) plane of 8-bit
 * samples; for one-channel images g and b alias it.
 * @param[in] g Borrowed non-NULL green plane; the same pointer as r for
 * one-channel images.
 * @param[in] b Borrowed non-NULL blue plane; the same pointer as r for
 * one-channel images.
 * @param[in] a Borrowed non-NULL unassociated-alpha plane.
 */
DECLARESepPutFunc(putRGBUAseparate8bittile)
{
    (void)img;
    (void)y;
    for (; h > 0; --h)
    {
        uint32_t rv, gv, bv, av;
        uint8_t *m;
        for (x = w; x > 0; --x)
        {
            av = *a++;
            m = img->UaToAa + ((size_t)av << 8);
            rv = m[*r++];
            gv = m[*g++];
            bv = m[*b++];
            *cp++ = PACK4(rv, gv, bv, av);
        }
        SKEW4(r, g, b, a, fromskew);
        cp += toskew;
    }
}

/*
 * 16-bit unpacked samples => RGB
 */
/**
 * @brief Pack RGBseparate16bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 16-bit unpacked samples => RGB. Inputs and destination must not overlap.
 * Assumes prior geometry, capacity, sample-format and table validation; no
 * bounds checking or status result. Converts into numeric 0xAABBGGRR words with
 * opaque alpha. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source pixels to skip after each row; added unscaled
 * to every plane cursor, counted in uint16_t samples.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] r Borrowed non-NULL red (or grey) plane of uint16_t (passed as
 * unsigned char *) samples; for one-channel images g and b alias it.
 * @param[in] g Borrowed non-NULL green plane; the same pointer as r for
 * one-channel images.
 * @param[in] b Borrowed non-NULL blue plane; the same pointer as r for
 * one-channel images.
 * @param[in] a Not used by this packer; NULL when img->alpha is zero.
 */
DECLARESepPutFunc(putRGBseparate16bittile)
{
    /* The strip or tile buffer is allocated, and holds whole 16-bit
     * samples, so the sample pointers are aligned. */
    uint16_t *wr = TIFF_ALIGNED_CAST(uint16_t *, r);
    uint16_t *wg = TIFF_ALIGNED_CAST(uint16_t *, g);
    uint16_t *wb = TIFF_ALIGNED_CAST(uint16_t *, b);
    (void)img;
    (void)y;
    (void)a;
    for (; h > 0; --h)
    {
        for (x = 0; x < w; x++)
        {
            *cp++ = PACK(img->Bitdepth16To8[*wr++], img->Bitdepth16To8[*wg++],
                         img->Bitdepth16To8[*wb++]);
        }
        SKEW(wr, wg, wb, fromskew);
        cp += toskew;
    }
}

/*
 * 16-bit unpacked samples => RGBA w/ associated alpha
 */
/**
 * @brief Pack RGBAAseparate16bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 16-bit unpacked samples => RGBA w/ associated alpha. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words, copying the associated alpha sample into the alpha byte. No
 * allocation, I/O, diagnostics, retained pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source pixels to skip after each row; added unscaled
 * to every plane cursor, counted in uint16_t samples.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] r Borrowed non-NULL red (or grey) plane of uint16_t (passed as
 * unsigned char *) samples; for one-channel images g and b alias it.
 * @param[in] g Borrowed non-NULL green plane; the same pointer as r for
 * one-channel images.
 * @param[in] b Borrowed non-NULL blue plane; the same pointer as r for
 * one-channel images.
 * @param[in] a Borrowed non-NULL associated-alpha plane.
 */
DECLARESepPutFunc(putRGBAAseparate16bittile)
{
    /* The strip or tile buffer is allocated, and holds whole 16-bit
     * samples, so the sample pointers are aligned. */
    uint16_t *wr = TIFF_ALIGNED_CAST(uint16_t *, r);
    uint16_t *wg = TIFF_ALIGNED_CAST(uint16_t *, g);
    uint16_t *wb = TIFF_ALIGNED_CAST(uint16_t *, b);
    uint16_t *wa = TIFF_ALIGNED_CAST(uint16_t *, a);
    (void)img;
    (void)y;
    for (; h > 0; --h)
    {
        for (x = 0; x < w; x++)
        {
            *cp++ = PACK4(img->Bitdepth16To8[*wr++], img->Bitdepth16To8[*wg++],
                          img->Bitdepth16To8[*wb++], img->Bitdepth16To8[*wa++]);
        }
        SKEW4(wr, wg, wb, wa, fromskew);
        cp += toskew;
    }
}

/*
 * 16-bit unpacked samples => RGBA w/ unassociated alpha
 */
/**
 * @brief Pack RGBUAseparate16bittile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 16-bit unpacked samples => RGBA w/ unassociated alpha. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words, premultiplying the colour samples by the unassociated alpha
 * through UaToAa. No allocation, I/O, diagnostics, retained pointers, or
 * ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source pixels to skip after each row; added unscaled
 * to every plane cursor, counted in uint16_t samples.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] r Borrowed non-NULL red (or grey) plane of uint16_t (passed as
 * unsigned char *) samples; for one-channel images g and b alias it.
 * @param[in] g Borrowed non-NULL green plane; the same pointer as r for
 * one-channel images.
 * @param[in] b Borrowed non-NULL blue plane; the same pointer as r for
 * one-channel images.
 * @param[in] a Borrowed non-NULL unassociated-alpha plane.
 */
DECLARESepPutFunc(putRGBUAseparate16bittile)
{
    /* The strip or tile buffer is allocated, and holds whole 16-bit
     * samples, so the sample pointers are aligned. */
    uint16_t *wr = TIFF_ALIGNED_CAST(uint16_t *, r);
    uint16_t *wg = TIFF_ALIGNED_CAST(uint16_t *, g);
    uint16_t *wb = TIFF_ALIGNED_CAST(uint16_t *, b);
    uint16_t *wa = TIFF_ALIGNED_CAST(uint16_t *, a);
    (void)img;
    (void)y;
    for (; h > 0; --h)
    {
        uint32_t r2, g2, b2, a2;
        uint8_t *m;
        for (x = w; x > 0; --x)
        {
            a2 = img->Bitdepth16To8[*wa++];
            m = img->UaToAa + ((size_t)a2 << 8);
            r2 = m[img->Bitdepth16To8[*wr++]];
            g2 = m[img->Bitdepth16To8[*wg++]];
            b2 = m[img->Bitdepth16To8[*wb++]];
            *cp++ = PACK4(r2, g2, b2, a2);
        }
        SKEW4(wr, wg, wb, wa, fromskew);
        cp += toskew;
    }
}

/*
 * 8-bit packed CIE L*a*b 1976 samples => RGB
 */
/**
 * @brief Convert 8-bit CIE L*a*b* pixels to RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * Shared by putcontig8bitCIELab8() and putcontig8bitCIELab8Neutral().  On
 * the conversion adapted to the display white (cielabAdaptDisplay()), the
 * three channels of a pixel with a* = b* = 0 are equal but for the rounding
 * of the matrix, which can put them either side of a table step; with
 * neutralEqual, all three take the green value.  No allocation, I/O,
 * diagnostics or status result.
 *
 * @param[in] img Borrowed initialised conversion state with the Lab tables
 * set up.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] w Positive visible width.
 * @param[in] h Positive visible row count.
 * @param[in] fromskew Source row adjustment in pixels; scaled here by the
 * three samples per pixel.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples.
 * @param[in] neutralEqual Nonzero to give pixels with a* = b* = 0 the green
 * value in all three channels.
 */
static void putCIELab8(TIFFRGBAImage *img, uint32_t *cp, uint32_t w, uint32_t h,
                       int32_t fromskew, int32_t toskew, unsigned char *pp,
                       int neutralEqual)
{
    float X, Y, Z;
    uint32_t r, g, b;
    uint32_t x;
    const tmsize_t fromskewLocal = (tmsize_t)fromskew * (tmsize_t)3;
    for (; h > 0; --h)
    {
        for (x = w; x > 0; --x)
        {
            TIFFCIELabToXYZ(img->cielab, pp[0], (signed char)pp[1],
                            (signed char)pp[2], &X, &Y, &Z);
            TIFFXYZToRGB(img->cielab, X, Y, Z, &r, &g, &b);
            if (neutralEqual && pp[1] == 0 && pp[2] == 0)
            {
                r = b = g;
            }
            *cp++ = PACK(r, g, b);
            pp += 3;
        }
        cp += toskew;
        pp += fromskewLocal;
    }
}

/**
 * @brief Pack contig8bitCIELab8 samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed CIE L a b 1976 samples => RGB. Inputs and destination must not
 * overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitCIELab8)
{
    (void)x;
    (void)y;
    putCIELab8(img, cp, w, h, fromskew, toskew, pp, 0);
}

/**
 * @brief Pack 8-bit CIE L*a*b* samples converted with the adapted display.
 * @ingroup libtiff_private_rgba
 *
 * As putcontig8bitCIELab8(), but pixels with a* = b* = 0 take the green
 * value in all three channels (putCIELab8()).  Selected when the conversion
 * is adapted to the display white.
 *
 * @param[in] img Borrowed initialised conversion state with the Lab tables
 * set up.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Unused.
 * @param[in] y Unused.
 * @param[in] w Positive visible width.
 * @param[in] h Positive visible row count.
 * @param[in] fromskew Source row adjustment in pixels.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples.
 */
DECLAREContigPutFunc(putcontig8bitCIELab8Neutral)
{
    (void)x;
    (void)y;
    putCIELab8(img, cp, w, h, fromskew, toskew, pp, 1);
}

/*
 * 16-bit packed CIE L*a*b 1976 samples => RGB
 */
/**
 * @brief Convert 16-bit CIE L*a*b* pixels to RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * Shared by putcontig8bitCIELab16() and putcontig8bitCIELab16Neutral(), as
 * putCIELab8() is by the 8-bit packers.  No allocation, I/O, diagnostics or
 * status result.
 *
 * @param[in] img Borrowed initialised conversion state with the Lab tables
 * set up.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] w Positive visible width.
 * @param[in] h Positive visible row count.
 * @param[in] fromskew Source row adjustment in pixels; scaled here by the
 * three samples per pixel.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples, aligned for uint16_t.
 * @param[in] neutralEqual Nonzero to give pixels with a* = b* = 0 the green
 * value in all three channels.
 */
static void putCIELab16(TIFFRGBAImage *img, uint32_t *cp, uint32_t w,
                        uint32_t h, int32_t fromskew, int32_t toskew,
                        unsigned char *pp, int neutralEqual)
{
    float X, Y, Z;
    uint32_t r, g, b;
    uint32_t x;
    /* The strip or tile buffer is allocated, and holds whole 16-bit
     * samples, so the sample pointers are aligned. */
    uint16_t *wp = TIFF_ALIGNED_CAST(uint16_t *, pp);
    const tmsize_t fromskewLocal = (tmsize_t)fromskew * (tmsize_t)3;
    for (; h > 0; --h)
    {
        for (x = w; x > 0; --x)
        {
            TIFFCIELab16ToXYZ(img->cielab, wp[0], (int16_t)wp[1],
                              (int16_t)wp[2], &X, &Y, &Z);
            TIFFXYZToRGB(img->cielab, X, Y, Z, &r, &g, &b);
            if (neutralEqual && wp[1] == 0 && wp[2] == 0)
            {
                r = b = g;
            }
            *cp++ = PACK(r, g, b);
            wp += 3;
        }
        cp += toskew;
        wp += fromskewLocal;
    }
}

/**
 * @brief Pack contig8bitCIELab16 samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 16-bit packed CIE L a b 1976 samples => RGB. Inputs and destination must not
 * overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitCIELab16)
{
    (void)x;
    (void)y;
    putCIELab16(img, cp, w, h, fromskew, toskew, pp, 0);
}

/**
 * @brief Pack 16-bit CIE L*a*b* samples converted with the adapted display.
 * @ingroup libtiff_private_rgba
 *
 * As putcontig8bitCIELab16(), but pixels with a* = b* = 0 take the green
 * value in all three channels (putCIELab16()).  Selected when the
 * conversion is adapted to the display white.
 *
 * @param[in] img Borrowed initialised conversion state with the Lab tables
 * set up.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Unused.
 * @param[in] y Unused.
 * @param[in] w Positive visible width.
 * @param[in] h Positive visible row count.
 * @param[in] fromskew Source row adjustment in pixels.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples, aligned for uint16_t.
 */
DECLAREContigPutFunc(putcontig8bitCIELab16Neutral)
{
    (void)x;
    (void)y;
    putCIELab16(img, cp, w, h, fromskew, toskew, pp, 1);
}

/*
 * YCbCr -> RGB conversion and packing routines.
 */

/**
 * @brief Convert a local YCbCr group and pack an opaque output word.
 * @ingroup libtiff_private_rgba
 *
 * Converts luma Y with the chroma values in the enclosing locals Cb and Cr
 * through img->ycbcr and assigns the packed result to dst. Expands to a
 * single do { } while (0) statement declaring locals r, g and b; each
 * operand is evaluated once.
 *
 * @param[out] dst Lvalue receiving the packed output word.
 * @param[in] Y Luma sample value.
 */
#define YCbCrtoRGB(dst, Y)                                                     \
    do                                                                         \
    {                                                                          \
        uint32_t r, g, b;                                                      \
        TIFFYCbCrtoRGB(img->ycbcr, (Y), (int32_t)Cb, (int32_t)Cr, &r, &g, &b); \
        (dst) = PACK(r, g, b);                                                 \
    } while (0)

/*
 * 8-bit packed YCbCr samples w/ 4,4 subsampling => RGB
 */
/**
 * @brief Pack contig8bitYCbCr44tile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed YCbCr samples w/ 4,4 subsampling => RGB. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitYCbCr44tile)
{
    uint32_t *cp1 = cp + w + toskew;
    uint32_t *cp2 = cp1 + w + toskew;
    uint32_t *cp3 = cp2 + w + toskew;
    const tmsize_t incr = 3 * (tmsize_t)w + 4 * (tmsize_t)toskew;

    (void)y;
    /* adjust fromskew */
    const tmsize_t fromskewLocal =
        (tmsize_t)(fromskew / 4) * (tmsize_t)(4 * 4 + 2);
    if ((h & 3) == 0 && (w & 3) == 0)
    {
        for (; h >= 4; h -= 4)
        {
            x = w >> 2;
            do
            {
                int32_t Cb = pp[16];
                int32_t Cr = pp[17];

                YCbCrtoRGB(cp[0], pp[0]);
                YCbCrtoRGB(cp[1], pp[1]);
                YCbCrtoRGB(cp[2], pp[2]);
                YCbCrtoRGB(cp[3], pp[3]);
                YCbCrtoRGB(cp1[0], pp[4]);
                YCbCrtoRGB(cp1[1], pp[5]);
                YCbCrtoRGB(cp1[2], pp[6]);
                YCbCrtoRGB(cp1[3], pp[7]);
                YCbCrtoRGB(cp2[0], pp[8]);
                YCbCrtoRGB(cp2[1], pp[9]);
                YCbCrtoRGB(cp2[2], pp[10]);
                YCbCrtoRGB(cp2[3], pp[11]);
                YCbCrtoRGB(cp3[0], pp[12]);
                YCbCrtoRGB(cp3[1], pp[13]);
                YCbCrtoRGB(cp3[2], pp[14]);
                YCbCrtoRGB(cp3[3], pp[15]);

                cp += 4;
                cp1 += 4;
                cp2 += 4;
                cp3 += 4;
                pp += 18;
            } while (--x);
            cp += incr;
            cp1 += incr;
            cp2 += incr;
            cp3 += incr;
            pp += fromskewLocal;
        }
    }
    else
    {
        while (h > 0)
        {
            for (x = w; x > 0;)
            {
                int32_t Cb = pp[16];
                int32_t Cr = pp[17];
                switch (x)
                {
                    default:
                        switch (h)
                        {
                            default:
                                YCbCrtoRGB(cp3[3], pp[15]);
                                TIFF_FALLTHROUGH;
                            case 3:
                                YCbCrtoRGB(cp2[3], pp[11]);
                                TIFF_FALLTHROUGH;
                            case 2:
                                YCbCrtoRGB(cp1[3], pp[7]);
                                TIFF_FALLTHROUGH;
                            case 1:
                                YCbCrtoRGB(cp[3], pp[3]);
                        }
                        TIFF_FALLTHROUGH;
                    case 3:
                        switch (h)
                        {
                            default:
                                YCbCrtoRGB(cp3[2], pp[14]);
                                TIFF_FALLTHROUGH;
                            case 3:
                                YCbCrtoRGB(cp2[2], pp[10]);
                                TIFF_FALLTHROUGH;
                            case 2:
                                YCbCrtoRGB(cp1[2], pp[6]);
                                TIFF_FALLTHROUGH;
                            case 1:
                                YCbCrtoRGB(cp[2], pp[2]);
                        }
                        TIFF_FALLTHROUGH;
                    case 2:
                        switch (h)
                        {
                            default:
                                YCbCrtoRGB(cp3[1], pp[13]);
                                TIFF_FALLTHROUGH;
                            case 3:
                                YCbCrtoRGB(cp2[1], pp[9]);
                                TIFF_FALLTHROUGH;
                            case 2:
                                YCbCrtoRGB(cp1[1], pp[5]);
                                TIFF_FALLTHROUGH;
                            case 1:
                                YCbCrtoRGB(cp[1], pp[1]);
                        }
                        TIFF_FALLTHROUGH;
                    case 1:
                        switch (h)
                        {
                            default:
                                YCbCrtoRGB(cp3[0], pp[12]);
                                TIFF_FALLTHROUGH;
                            case 3:
                                YCbCrtoRGB(cp2[0], pp[8]);
                                TIFF_FALLTHROUGH;
                            case 2:
                                YCbCrtoRGB(cp1[0], pp[4]);
                                TIFF_FALLTHROUGH;
                            case 1:
                                YCbCrtoRGB(cp[0], pp[0]);
                        }
                }
                if (x < 4)
                {
                    cp += x;
                    cp1 += x;
                    cp2 += x;
                    cp3 += x;
                    x = 0;
                }
                else
                {
                    cp += 4;
                    cp1 += 4;
                    cp2 += 4;
                    cp3 += 4;
                    x -= 4;
                }
                pp += 18;
            }
            if (h <= 4)
            {
                break;
            }
            h -= 4;
            cp += incr;
            cp1 += incr;
            cp2 += incr;
            cp3 += incr;
            pp += fromskewLocal;
        }
    }
}

/*
 * 8-bit packed YCbCr samples w/ 4,2 subsampling => RGB
 */
/**
 * @brief Pack contig8bitYCbCr42tile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed YCbCr samples w/ 4,2 subsampling => RGB. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitYCbCr42tile)
{
    uint32_t *cp1 = cp + w + toskew;
    const tmsize_t incr = 2 * (tmsize_t)toskew + (tmsize_t)w;

    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)(fromskew / 4) * (tmsize_t)(4 * 2 + 2);
    if ((w & 3) == 0 && (h & 1) == 0)
    {
        for (; h >= 2; h -= 2)
        {
            x = w >> 2;
            do
            {
                int32_t Cb = pp[8];
                int32_t Cr = pp[9];

                YCbCrtoRGB(cp[0], pp[0]);
                YCbCrtoRGB(cp[1], pp[1]);
                YCbCrtoRGB(cp[2], pp[2]);
                YCbCrtoRGB(cp[3], pp[3]);
                YCbCrtoRGB(cp1[0], pp[4]);
                YCbCrtoRGB(cp1[1], pp[5]);
                YCbCrtoRGB(cp1[2], pp[6]);
                YCbCrtoRGB(cp1[3], pp[7]);

                cp += 4;
                cp1 += 4;
                pp += 10;
            } while (--x);
            cp += incr;
            cp1 += incr;
            pp += fromskewLocal;
        }
    }
    else
    {
        while (h > 0)
        {
            for (x = w; x > 0;)
            {
                int32_t Cb = pp[8];
                int32_t Cr = pp[9];
                switch (x)
                {
                    default:
                        switch (h)
                        {
                            default:
                                YCbCrtoRGB(cp1[3], pp[7]);
                                TIFF_FALLTHROUGH;
                            case 1:
                                YCbCrtoRGB(cp[3], pp[3]);
                        }
                        TIFF_FALLTHROUGH;
                    case 3:
                        switch (h)
                        {
                            default:
                                YCbCrtoRGB(cp1[2], pp[6]);
                                TIFF_FALLTHROUGH;
                            case 1:
                                YCbCrtoRGB(cp[2], pp[2]);
                        }
                        TIFF_FALLTHROUGH;
                    case 2:
                        switch (h)
                        {
                            default:
                                YCbCrtoRGB(cp1[1], pp[5]);
                                TIFF_FALLTHROUGH;
                            case 1:
                                YCbCrtoRGB(cp[1], pp[1]);
                        }
                        TIFF_FALLTHROUGH;
                    case 1:
                        switch (h)
                        {
                            default:
                                YCbCrtoRGB(cp1[0], pp[4]);
                                TIFF_FALLTHROUGH;
                            case 1:
                                YCbCrtoRGB(cp[0], pp[0]);
                        }
                }
                if (x < 4)
                {
                    cp += x;
                    cp1 += x;
                    x = 0;
                }
                else
                {
                    cp += 4;
                    cp1 += 4;
                    x -= 4;
                }
                pp += 10;
            }
            if (h <= 2)
            {
                break;
            }
            h -= 2;
            cp += incr;
            cp1 += incr;
            pp += fromskewLocal;
        }
    }
}

/*
 * 8-bit packed YCbCr samples w/ 4,1 subsampling => RGB
 */
/**
 * @brief Pack contig8bitYCbCr41tile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed YCbCr samples w/ 4,1 subsampling => RGB. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitYCbCr41tile)
{
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)(fromskew / 4) * (tmsize_t)(4 * 1 + 2);
    do
    {
        x = w >> 2;
        while (x > 0)
        {
            int32_t Cb = pp[4];
            int32_t Cr = pp[5];

            YCbCrtoRGB(cp[0], pp[0]);
            YCbCrtoRGB(cp[1], pp[1]);
            YCbCrtoRGB(cp[2], pp[2]);
            YCbCrtoRGB(cp[3], pp[3]);

            cp += 4;
            pp += 6;
            x--;
        }

        if ((w & 3) != 0)
        {
            int32_t Cb = pp[4];
            int32_t Cr = pp[5];

            switch ((w & 3))
            {
                case 3:
                    YCbCrtoRGB(cp[2], pp[2]);
                    TIFF_FALLTHROUGH;
                case 2:
                    YCbCrtoRGB(cp[1], pp[1]);
                    TIFF_FALLTHROUGH;
                case 1:
                    YCbCrtoRGB(cp[0], pp[0]);
                    break;
                default:
                    break;
            }

            cp += (w & 3);
            pp += 6;
        }

        cp += toskew;
        pp += fromskewLocal;
    } while (--h);
}

/*
 * 8-bit packed YCbCr samples w/ 2,2 subsampling => RGB
 */
/**
 * @brief Pack contig8bitYCbCr22tile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed YCbCr samples w/ 2,2 subsampling => RGB. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitYCbCr22tile)
{
    uint32_t *cp2;
    const tmsize_t incr = 2 * (tmsize_t)toskew + (tmsize_t)w;
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)(fromskew / 2) * (tmsize_t)(2 * 2 + 2);
    cp2 = cp + w + toskew;
    while (h >= 2)
    {
        x = w;
        while (x >= 2)
        {
            uint32_t Cb = pp[4];
            uint32_t Cr = pp[5];
            YCbCrtoRGB(cp[0], pp[0]);
            YCbCrtoRGB(cp[1], pp[1]);
            YCbCrtoRGB(cp2[0], pp[2]);
            YCbCrtoRGB(cp2[1], pp[3]);
            cp += 2;
            cp2 += 2;
            pp += 6;
            x -= 2;
        }
        if (x == 1)
        {
            uint32_t Cb = pp[4];
            uint32_t Cr = pp[5];
            YCbCrtoRGB(cp[0], pp[0]);
            YCbCrtoRGB(cp2[0], pp[2]);
            cp++;
            cp2++;
            pp += 6;
        }
        cp += incr;
        cp2 += incr;
        pp += fromskewLocal;
        h -= 2;
    }
    if (h == 1)
    {
        x = w;
        while (x >= 2)
        {
            uint32_t Cb = pp[4];
            uint32_t Cr = pp[5];
            YCbCrtoRGB(cp[0], pp[0]);
            YCbCrtoRGB(cp[1], pp[1]);
            cp += 2;
            cp2 += 2;
            pp += 6;
            x -= 2;
        }
        if (x == 1)
        {
            uint32_t Cb = pp[4];
            uint32_t Cr = pp[5];
            YCbCrtoRGB(cp[0], pp[0]);
        }
    }
}

/*
 * 8-bit packed YCbCr samples w/ 2,1 subsampling => RGB
 */
/**
 * @brief Pack contig8bitYCbCr21tile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed YCbCr samples w/ 2,1 subsampling => RGB. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitYCbCr21tile)
{
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)(fromskew / 2) * (tmsize_t)(2 * 1 + 2);
    do
    {
        x = w >> 1;
        while (x > 0)
        {
            int32_t Cb = pp[2];
            int32_t Cr = pp[3];

            YCbCrtoRGB(cp[0], pp[0]);
            YCbCrtoRGB(cp[1], pp[1]);

            cp += 2;
            pp += 4;
            x--;
        }

        if ((w & 1) != 0)
        {
            int32_t Cb = pp[2];
            int32_t Cr = pp[3];

            YCbCrtoRGB(cp[0], pp[0]);

            cp += 1;
            pp += 4;
        }

        cp += toskew;
        pp += fromskewLocal;
    } while (--h);
}

/*
 * 8-bit packed YCbCr samples w/ 1,2 subsampling => RGB
 */
/**
 * @brief Pack contig8bitYCbCr12tile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed YCbCr samples w/ 1,2 subsampling => RGB. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitYCbCr12tile)
{
    uint32_t *cp2;
    const tmsize_t incr = 2 * (tmsize_t)toskew + (tmsize_t)w;
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)(fromskew / 1) * (tmsize_t)(1 * 2 + 2);
    cp2 = cp + w + toskew;
    while (h >= 2)
    {
        x = w;
        do
        {
            uint32_t Cb = pp[2];
            uint32_t Cr = pp[3];
            YCbCrtoRGB(cp[0], pp[0]);
            YCbCrtoRGB(cp2[0], pp[1]);
            cp++;
            cp2++;
            pp += 4;
        } while (--x);
        cp += incr;
        cp2 += incr;
        pp += fromskewLocal;
        h -= 2;
    }
    if (h == 1)
    {
        x = w;
        do
        {
            uint32_t Cb = pp[2];
            uint32_t Cr = pp[3];
            YCbCrtoRGB(cp[0], pp[0]);
            cp++;
            pp += 4;
        } while (--x);
    }
}

/*
 * 8-bit packed YCbCr samples w/ no subsampling => RGB
 */
/**
 * @brief Pack contig8bitYCbCr11tile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed YCbCr samples w/ no subsampling => RGB. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source row adjustment in pixels (sample groups);
 * scaled by this packer for byte/word/subsampling layout.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] pp Borrowed contiguous decoded samples with the selected
 * format, padded groups, and alignment (uint16_t for sixteen-bit samples).
 */
DECLAREContigPutFunc(putcontig8bitYCbCr11tile)
{
    (void)y;
    const tmsize_t fromskewLocal =
        (tmsize_t)(fromskew / 1) * (tmsize_t)(1 * 1 + 2);
    do
    {
        x = w; /* was x = w>>1; patched 2000/09/25 warmerda@home.com */
        do
        {
            int32_t Cb = pp[1];
            int32_t Cr = pp[2];

            YCbCrtoRGB(*cp++, pp[0]);

            pp += 3;
        } while (--x);
        cp += toskew;
        pp += fromskewLocal;
    } while (--h);
}

/*
 * 8-bit packed YCbCr samples w/ no subsampling => RGB
 */
/**
 * @brief Pack separate8bitYCbCr11tile samples into RGBA words.
 * @ingroup libtiff_private_rgba
 *
 * 8-bit packed YCbCr samples w/ no subsampling => RGB. Inputs and destination
 * must not overlap. Assumes prior geometry, capacity, sample-format and table
 * validation; no bounds checking or status result. Converts into numeric
 * 0xAABBGGRR words with opaque alpha. No allocation, I/O, diagnostics, retained
 * pointers, or ownership transfer.
 *
 * @param[in] img Borrowed initialised conversion state with the maps/format
 * selected for this packer.
 * @param[out] cp Borrowed writable output region covering w by h pixels and
 * all signed row steps.
 * @param[in] x Horizontal coordinate or scratch loop value; default packers
 * do not retain it.
 * @param[in] y Vertical coordinate; default packers do not retain it.
 * @param[in] w Positive visible width compatible with the selected
 * sampling/packing case.
 * @param[in] h Positive visible row count, with full padded sampling groups
 * available in input.
 * @param[in] fromskew Source pixels to skip after each row; added unscaled
 * to every plane cursor, since each plane holds one sample per pixel.
 * @param[in] toskew Signed destination adjustment in uint32_t pixels after
 * each visible row.
 * @param[in] r Borrowed non-NULL Y plane of 8-bit samples.
 * @param[in] g Borrowed non-NULL Cb plane.
 * @param[in] b Borrowed non-NULL Cr plane.
 * @param[in] a Not used by this packer; NULL when img->alpha is zero.
 */
DECLARESepPutFunc(putseparate8bitYCbCr11tile)
{
    (void)y;
    (void)a;
    /* TODO: naming of input vars is still off, change obfuscating declaration
     * inside define, or resolve obfuscation */
    for (; h > 0; --h)
    {
        x = w;
        do
        {
            uint32_t dr, dg, db;
            TIFFYCbCrtoRGB(img->ycbcr, *r++, *g++, *b++, &dr, &dg, &db);
            *cp++ = PACK(dr, dg, db);
        } while (--x);
        SKEW(r, g, b, fromskew);
        cp += toskew;
    }
}
#undef YCbCrtoRGB

/**
 * @brief Check a reference endpoint against conversion integer bounds.
 * @ingroup libtiff_private_rgba
 *
 * Strict comparisons also reject NaN. Pure arithmetic without side effects,
 * allocation, diagnostics, or ownership effects.
 *
 * @param[in] f Reference endpoint value.
 * @return One inside the accepted open interval, zero otherwise.
 */
static int isInRefBlackWhiteRange(float f)
{
    return (f > (float)(-0x7FFFFFFF + 128) && f < (float)0x7FFFFFFF);
}

/**
 * @brief Allocate and initialise RGBA YCbCr contribution tables.
 * @ingroup libtiff_private_rgba
 *
 * Reuses or allocates the correctly sized trailing-table block, fetches
 * defaulted coefficients/endpoints, rejects NaN coefficients, a green
 * coefficient that compares exactly equal to zero (TIFF_FLOAT_EQ is an exact
 * test, so a tiny nonzero value is accepted) and out-of-range
 * ReferenceBlackWhite endpoints, then initialises tables. On later failure the
 * allocation remains reader-owned for End; no pixel I/O.
 * Getters/diagnostics can invoke callbacks.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One on setup, zero on invalid coefficients or endpoints, or on
 * allocation failure.
 */
static int initYCbCrConversion(TIFFRGBAImage *img)
{
    static const char module[] = "initYCbCrConversion";

    float *luma, *refBlackWhite;

    if (img->ycbcr == NULL)
    {
        /* Not TIFFYCbCrToRGBAlloc(): the per-handle allocation limits apply,
         * and TIFFRGBAImageEnd() releases it with _TIFFfreeExt(). */
        img->ycbcr = (TIFFYCbCrToRGB *)_TIFFmallocExt(
            img->tif, TIFF_YCBCRTORGB_BLOCK_SIZE);
        if (img->ycbcr == NULL)
        {
            TIFFErrorExtR(img->tif, module,
                          "No space for YCbCr->RGB conversion state");
            return 0;
        }
    }

    TIFFGetFieldDefaulted(img->tif, TIFFTAG_YCBCRCOEFFICIENTS, &luma);
    TIFFGetFieldDefaulted(img->tif, TIFFTAG_REFERENCEBLACKWHITE,
                          &refBlackWhite);

    /* Do some validation to avoid later issues. Detect NaN for now */
    /* and also if lumaGreen is zero since we divide by it later */
    if (isnan(luma[0]) || isnan(luma[1]) || TIFF_FLOAT_EQ(luma[1], 0.0f) ||
        isnan(luma[2]))
    {
        TIFFErrorExtR(img->tif, module,
                      "Invalid values for YCbCrCoefficients tag");
        return 0;
    }

    if (!isInRefBlackWhiteRange(refBlackWhite[0]) ||
        !isInRefBlackWhiteRange(refBlackWhite[1]) ||
        !isInRefBlackWhiteRange(refBlackWhite[2]) ||
        !isInRefBlackWhiteRange(refBlackWhite[3]) ||
        !isInRefBlackWhiteRange(refBlackWhite[4]) ||
        !isInRefBlackWhiteRange(refBlackWhite[5]))
    {
        TIFFErrorExtR(img->tif, module,
                      "Invalid values for ReferenceBlackWhite tag");
        return 0;
    }

    if (TIFFYCbCrToRGBInit(img->ycbcr, luma, refBlackWhite) < 0)
    {
        return 0;
    }
    return 1;
}

/**
 * @brief Invert a 3x3 matrix.
 * @ingroup libtiff_private_rgba
 *
 * The matrices are nine-element arrays stored row by row, indexed
 * [row * 3 + column].  Pure arithmetic; no allocation, I/O or diagnostics.
 *
 * @param[in] m Nine-element array holding the matrix to invert.
 * @param[out] inv Nine-element array receiving the inverse when one is
 * returned.
 * @return One with inv set, zero if m is singular or not finite.
 */
static int invert3x3(const double *m, double *inv)
{
    const double c00 = m[4] * m[8] - m[5] * m[7];
    const double c01 = m[5] * m[6] - m[3] * m[8];
    const double c02 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c00 + m[1] * c01 + m[2] * c02;

    if (!isfinite(det) || !(fabs(det) > 1e-12))
    {
        return 0;
    }
    inv[0] = c00 / det;
    inv[1] = (m[2] * m[7] - m[1] * m[8]) / det;
    inv[2] = (m[1] * m[5] - m[2] * m[4]) / det;
    inv[3] = c01 / det;
    inv[4] = (m[0] * m[8] - m[2] * m[6]) / det;
    inv[5] = (m[2] * m[3] - m[0] * m[5]) / det;
    inv[6] = c02 / det;
    inv[7] = (m[1] * m[6] - m[0] * m[7]) / det;
    inv[8] = (m[0] * m[4] - m[1] * m[3]) / det;
    return 1;
}

/**
 * @brief Adapt a display description to a reference white (Bradford).
 * @ingroup libtiff_private_rgba
 *
 * CIE L*a*b* values are relative to the reference white, but the display's
 * XYZ-to-RGB matrix maps its own white, the XYZ that gives each channel its
 * reference-white luminance (D65 for sRGB), to neutral.  Without
 * adaptation, the reference white is shown as that colour on the display
 * (#1031: a warm cast for the D50 default).  Copies display to adapted and
 * replaces its matrix by the display matrix times the Bradford transform
 * from refWhite to the display's white, so that the reference white, and
 * every neutral L*a*b* value, comes out neutral: exactly but for the
 * rounding of the matrix to float, which can put the three channels either
 * side of a table step.  The neutral packers (putCIELab8()) take the green
 * value for all three in that case.
 *
 * Pure arithmetic; no allocation, I/O or diagnostics.
 *
 * @param[in] display Display description to adapt.
 * @param[in] refWhite Reference white XYZ.
 * @param[out] adapted Receives the adapted copy of display when one is
 * returned.
 * @return One with adapted set, zero if the adaptation is not defined (a
 * singular display matrix, or a reference white with a cone response that
 * is not positive).
 */
static int cielabAdaptDisplay(const TIFFDisplay *display,
                              const float refWhite[3], TIFFDisplay *adapted)
{
    /* Bradford cone response matrix.  All matrices here are stored row by
     * row in nine-element arrays, indexed [row * 3 + column]. */
    static const double bradford[9] = {0.8951, 0.2664, -0.1614, -0.7502, 1.7135,
                                       0.0367, 0.0389, -0.0685, 1.0296};
    double mat[9];
    double matInv[9];
    double bradfordInv[9];
    double dstWhite[3];
    double srcCone[3];
    double dstCone[3];
    double adapt[9];
    int i;
    int j;
    int k;

    for (i = 0; i < 3; i++)
    {
        for (j = 0; j < 3; j++)
        {
            mat[i * 3 + j] = (double)display->d_mat[i][j];
        }
    }
    if (!invert3x3(mat, matInv) || !invert3x3(bradford, bradfordInv))
    {
        return 0;
    }
    /* The display's white: the XYZ giving each channel its reference-white
     * luminance. */
    for (i = 0; i < 3; i++)
    {
        dstWhite[i] = matInv[i * 3 + 0] * (double)display->d_YCR +
                      matInv[i * 3 + 1] * (double)display->d_YCG +
                      matInv[i * 3 + 2] * (double)display->d_YCB;
    }
    for (i = 0; i < 3; i++)
    {
        srcCone[i] = 0;
        dstCone[i] = 0;
        for (j = 0; j < 3; j++)
        {
            srcCone[i] += bradford[i * 3 + j] * (double)refWhite[j];
            dstCone[i] += bradford[i * 3 + j] * dstWhite[j];
        }
        if (!(srcCone[i] > 0) || !(dstCone[i] > 0) || !isfinite(srcCone[i]))
        {
            return 0;
        }
    }
    /* adapt = bradfordInv * diag(dstCone / srcCone) * bradford */
    for (i = 0; i < 3; i++)
    {
        for (j = 0; j < 3; j++)
        {
            adapt[i * 3 + j] = 0;
            for (k = 0; k < 3; k++)
            {
                adapt[i * 3 + j] += bradfordInv[i * 3 + k] *
                                    (dstCone[k] / srcCone[k]) *
                                    bradford[k * 3 + j];
            }
        }
    }
    *adapted = *display;
    for (i = 0; i < 3; i++)
    {
        for (j = 0; j < 3; j++)
        {
            double v = 0;
            for (k = 0; k < 3; k++)
            {
                v += mat[i * 3 + k] * adapt[k * 3 + j];
            }
            adapted->d_mat[i][j] = (float)v;
        }
    }
    return 1;
}

/**
 * @brief Prepare Lab state and select an 8- or 16-bit packer.
 * @ingroup libtiff_private_rgba
 *
 * Fetches the white point and rejects it only when y compares exactly equal
 * to zero or is NaN (TIFF_FLOAT_EQ is an exact test; x is not checked).
 * Converts it to XYZ with Y=100, allocates/reuses reader-owned state and
 * initialises the sRGB display tables, with the display matrix adapted to
 * the reference white (cielabAdaptDisplay()).  Selects the neutral packers,
 * which make the channels of a* = b* = 0 pixels equal, for the adapted
 * conversion, and the plain ones when the adaptation is not defined and
 * the conversion is unadapted. Getters/diagnostics can invoke
 * callbacks; no pixel I/O. If the colour initialiser refuses the reference
 * white (not finite: a WhitePoint set on the handle with y near zero), frees
 * and clears img->cielab. State is otherwise released by End.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return Borrowed static packer callback, or NULL for unsupported
 * depth/detected setup failure; code remains live with the library.
 */
static tileContigRoutine initCIELabConversion(TIFFRGBAImage *img)
{
    static const char module[] = "initCIELabConversion";

    float *whitePoint;
    float refWhite[3];

    TIFFGetFieldDefaulted(img->tif, TIFFTAG_WHITEPOINT, &whitePoint);
    if (TIFF_FLOAT_EQ(whitePoint[1], 0.0f))
    {
        TIFFErrorExtR(img->tif, module, "Invalid value for WhitePoint tag.");
        return NULL;
    }

    if (!img->cielab)
    {
        img->cielab = (TIFFCIELabToRGB *)_TIFFmallocExt(
            img->tif, sizeof(TIFFCIELabToRGB));
        if (!img->cielab)
        {
            TIFFErrorExtR(img->tif, module,
                          "No space for CIE L*a*b*->RGB conversion state.");
            return NULL;
        }
    }

    refWhite[1] = 100.0f;
    refWhite[0] = whitePoint[0] / whitePoint[1] * refWhite[1];
    refWhite[2] =
        (1.0f - whitePoint[0] - whitePoint[1]) / whitePoint[1] * refWhite[1];
    /* Convert for the sRGB display description, adapted to the reference
     * white.  Without an adaptation (an implausible white point), convert
     * unadapted, and do not make neutral pixels equal. */
    TIFFDisplay display;
    const int adapted = cielabAdaptDisplay(&display_sRGB, refWhite, &display);
    if (!adapted)
    {
        display = display_sRGB;
    }
    if (TIFFCIELabToRGBInit(img->cielab, &display, refWhite) < 0)
    {
        TIFFErrorExtR(img->tif, module,
                      "Failed to initialize CIE L*a*b*->RGB conversion state.");
        /* TIFFRGBAImageEnd() frees img->cielab too. */
        _TIFFfreeExt(img->tif, img->cielab);
        img->cielab = NULL;
        return NULL;
    }

    if (img->bitspersample == 8)
    {
        return adapted ? putcontig8bitCIELab8Neutral : putcontig8bitCIELab8;
    }
    else if (img->bitspersample == 16)
    {
        return adapted ? putcontig8bitCIELab16Neutral : putcontig8bitCIELab16;
    }
    return NULL;
}

/*
 * Greyscale images with less than 8 bits/sample are handled
 * with a table to avoid lots of shifts and masks.  The table
 * is setup so that put*bwtile (below) can retrieve 8/bitspersample
 * pixel values simply by indexing into the table with one
 * number.
 */
/**
 * @brief Build byte-indexed packed grayscale expansion tables.
 * @ingroup libtiff_private_rgba
 *
 * Requires a valid Map and supported bit depth. Allocates combined
 * pointer/pixel storage owned by img until End; existing BWmap must be NULL
 * to avoid leaks. Diagnostics report allocation failure, leaving NULL. No
 * pixel I/O.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One on table construction, zero on allocation failure.
 */
static int makebwmap(TIFFRGBAImage *img)
{
    static const char module[] = "makebwmap";
    TIFFRGBValue *Map = img->Map;
    int bitspersample = img->bitspersample;
    int nsamples = 8 / bitspersample;
    int i;
    uint32_t *p;

    if (nsamples == 0)
    {
        nsamples = 1;
    }

    img->BWmap = (uint32_t **)_TIFFmallocExt(
        img->tif, (tmsize_t)256 * (tmsize_t)sizeof(uint32_t *) +
                      (tmsize_t)256 * nsamples * (tmsize_t)sizeof(uint32_t));
    if (img->BWmap == NULL)
    {
        TIFFErrorExtR(img->tif, module, "%s: No space for B&W mapping table",
                      TIFFFileName(img->tif));
        return 0;
    }
    p = (uint32_t *)(img->BWmap + 256);
    for (i = 0; i < 256; i++)
    {
        TIFFRGBValue c;
        img->BWmap[i] = p;
        switch (bitspersample)
        {
#define GREY(x)                                                                \
    do                                                                         \
    {                                                                          \
        c = Map[x];                                                            \
        *p++ = PACK(c, c, c);                                                  \
    } while (0)
            case 1:
                GREY(i >> 7);
                GREY((i >> 6) & 1);
                GREY((i >> 5) & 1);
                GREY((i >> 4) & 1);
                GREY((i >> 3) & 1);
                GREY((i >> 2) & 1);
                GREY((i >> 1) & 1);
                GREY(i & 1);
                break;
            case 2:
                GREY(i >> 6);
                GREY((i >> 4) & 3);
                GREY((i >> 2) & 3);
                GREY(i & 3);
                break;
            case 4:
                GREY(i >> 4);
                GREY(i & 0xf);
                break;
            case 8:
            case 16:
                GREY(i);
                break;
            default:
                break;
        }
#undef GREY
    }
    return 1;
}

/*
 * Construct a mapping table to convert from the range
 * of the data samples to [0,255] --for display.  This
 * process also handles inverting B&W images when needed.
 */
/**
 * @brief Build sample scaling and grayscale unpacking maps.
 * @ingroup libtiff_private_rgba
 *
 * Allocates reader-owned Map, maps to 0..255 with inversion for miniswhite,
 * treats sixteen-bit input via eight-bit reduction, and optionally builds
 * BWmap then releases Map. Requires supported nonzero bit depth and fresh
 * pointers. Allocation failures can retain partial state for End;
 * diagnostics can run. No pixel I/O.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One after map setup, zero on allocation/helper failure.
 */
static int setupMap(TIFFRGBAImage *img)
{
    static const char module[] = "setupMap";
    int32_t x, range;

    range = (int32_t)((1U << img->bitspersample) - 1U);

    /* treat 16 bit the same as eight bit */
    if (img->bitspersample == 16)
    {
        range = 255;
    }

    img->Map = (TIFFRGBValue *)_TIFFmallocExt(
        img->tif, ((tmsize_t)range + 1) * (tmsize_t)sizeof(TIFFRGBValue));
    if (img->Map == NULL)
    {
        TIFFErrorExtR(img->tif, module,
                      "%s: No space for photometric conversion table",
                      TIFFFileName(img->tif));
        return 0;
    }
    if (img->photometric == PHOTOMETRIC_MINISWHITE)
    {
        for (x = 0; x <= range; x++)
        {
            img->Map[x] = (TIFFRGBValue)(((range - x) * 255) / range);
        }
    }
    else
    {
        for (x = 0; x <= range; x++)
        {
            img->Map[x] = (TIFFRGBValue)((x * 255) / range);
        }
    }
    if (img->bitspersample <= 16 &&
        (img->photometric == PHOTOMETRIC_MINISBLACK ||
         img->photometric == PHOTOMETRIC_MINISWHITE))
    {
        /*
         * Use photometric mapping table to construct
         * unpacking tables for samples <= 8 bits.
         */
        if (!makebwmap(img))
        {
            return 0;
        }
        /* no longer need Map, free it */
        _TIFFfreeExt(img->tif, img->Map);
        img->Map = NULL;
    }
    return 1;
}

/**
 * @brief Infer whether copied palette entries use eight or sixteen bits.
 * @ingroup libtiff_private_rgba
 *
 * Scans all three copied arrays for entries >=256, using the recorded
 * ColorMap length (td_colormap_count) with which they were copied. No mutation,
 * allocation, I/O, diagnostics or ownership transfer.
 *
 * @param[in] img Non-NULL caller-owned RGBA state; only its copied colormap
 * arrays and bit depth are read.
 * @return Sixteen if any entry is >=256, otherwise eight.
 */
static int checkcmap(TIFFRGBAImage *img)
{
    uint16_t *r = img->redcmap;
    uint16_t *g = img->greencmap;
    uint16_t *b = img->bluecmap;
    /* The three copies were made with td_colormap_count entries each in
     * TIFFRGBAImageBegin(); that is how many there are to look at. */
    uint32_t n = img->tif->tif_dir.td_colormap_count;

    while (n > 0)
    {
        n--;
        if (*r++ >= 256 || *g++ >= 256 || *b++ >= 256)
        {
            return 16;
        }
    }
    return 8;
}

/**
 * @brief Reduce all copied palette entries to their high byte.
 * @ingroup libtiff_private_rgba
 *
 * Mutates reader-owned copied arrays in place, covering the recorded
 * ColorMap length (td_colormap_count) with which they were copied. No
 * allocation, I/O, diagnostics, ownership change or error status.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 */
static void cvtcmap(TIFFRGBAImage *img)
{
    uint16_t *r = img->redcmap;
    uint16_t *g = img->greencmap;
    uint16_t *b = img->bluecmap;
    uint32_t i;

    for (i = img->tif->tif_dir.td_colormap_count; i > 0;)
    {
        --i;
#define CVT(x) ((uint16_t)((x) >> 8))
        r[i] = CVT(r[i]);
        g[i] = CVT(g[i]);
        b[i] = CVT(b[i]);
#undef CVT
    }
}

/*
 * Palette images with <= 8 bits/sample are handled
 * with a table to avoid lots of shifts and masks.  The table
 * is setup so that put*cmaptile (below) can retrieve 8/bitspersample
 * pixel values simply by indexing into the table with one
 * number.
 */
/**
 * @brief Build byte-indexed packed palette expansion tables.
 * @ingroup libtiff_private_rgba
 *
 * Requires valid eight-bit palette entries and bit depth 1/2/4/8. Allocates
 * combined pointer/pixel storage owned by img until End; PALmap must
 * initially be NULL. Reports allocation failure; no pixel I/O.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One on construction, zero on allocation failure.
 */
static int makecmap(TIFFRGBAImage *img)
{
    static const char module[] = "makecmap";
    int bitspersample = img->bitspersample;
    int nsamples = 8 / bitspersample;
    uint16_t *r = img->redcmap;
    uint16_t *g = img->greencmap;
    uint16_t *b = img->bluecmap;
    uint32_t *p;
    int i;

    img->PALmap = (uint32_t **)_TIFFmallocExt(
        img->tif, (tmsize_t)256 * (tmsize_t)sizeof(uint32_t *) +
                      (tmsize_t)256 * nsamples * (tmsize_t)sizeof(uint32_t));
    if (img->PALmap == NULL)
    {
        TIFFErrorExtR(img->tif, module,
                      "%s: No space for Palette mapping table",
                      TIFFFileName(img->tif));
        return 0;
    }
    p = (uint32_t *)(img->PALmap + 256);
    for (i = 0; i < 256; i++)
    {
        TIFFRGBValue c;
        img->PALmap[i] = p;
#define CMAP(x)                                                                \
    do                                                                         \
    {                                                                          \
        c = (TIFFRGBValue)(x);                                                 \
        *p++ = PACK(r[c] & 0xff, g[c] & 0xff, b[c] & 0xff);                    \
    } while (0)
        switch (bitspersample)
        {
            case 1:
                CMAP(i >> 7);
                CMAP((i >> 6) & 1);
                CMAP((i >> 5) & 1);
                CMAP((i >> 4) & 1);
                CMAP((i >> 3) & 1);
                CMAP((i >> 2) & 1);
                CMAP((i >> 1) & 1);
                CMAP(i & 1);
                break;
            case 2:
                CMAP(i >> 6);
                CMAP((i >> 4) & 3);
                CMAP((i >> 2) & 3);
                CMAP(i & 3);
                break;
            case 4:
                CMAP(i >> 4);
                CMAP(i & 0xf);
                break;
            case 8:
                CMAP(i);
                break;
            default:
                break;
        }
#undef CMAP
    }
    return 1;
}

/*
 * Construct any mapping table used
 * by the associated put routine.
 */
/**
 * @brief Build the lookup maps needed by a selected photometric case.
 * @ingroup libtiff_private_rgba
 *
 * Builds a sample scaling Map through setupMap() for grayscale images and
 * for RGB, YCbCr and Separated images that are not 8-bit (grayscale also
 * gets BWmap, and its Map is then released). For palette images, reduces
 * 16-bit colormap entries to 8 bits or warns when assuming an old eight-bit
 * palette, and builds PALmap only when bitspersample is at most 8. Allocations
 * and copied palette changes remain reader-owned until End, including partial
 * failure state. No pixel I/O.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One after applicable map setup, zero on helper failure.
 */
static int buildMap(TIFFRGBAImage *img)
{
    static const char module[] = "buildMap";
    switch (img->photometric)
    {
        case PHOTOMETRIC_RGB:
        case PHOTOMETRIC_YCBCR:
        case PHOTOMETRIC_SEPARATED:
            if (img->bitspersample == 8)
            {
                break;
            }
            TIFF_FALLTHROUGH;
        case PHOTOMETRIC_MINISBLACK:
        case PHOTOMETRIC_MINISWHITE:
            if (!setupMap(img))
            {
                return 0;
            }
            break;
        case PHOTOMETRIC_PALETTE:
            /*
             * Convert 16-bit colormap to 8-bit (unless it looks
             * like an old-style 8-bit colormap).
             */
            if (checkcmap(img) == 16)
            {
                cvtcmap(img);
            }
            else
            {
                TIFFWarningExtR(img->tif, module, "%s: Assuming 8-bit colormap",
                                TIFFFileName(img->tif));
            }
            /*
             * Use mapping table and colormap to construct
             * unpacking tables for samples < 8 bits.
             */
            if (img->bitspersample <= 8 && !makecmap(img))
            {
                return 0;
            }
            break;
        default:
            break;
    }
    return 1;
}

/**
 * @brief Select the contiguous put routine for a YCbCr subsampling.
 * @ingroup libtiff_private_rgba
 *
 * The 6.0 specification says that subsampling factors must be 1, 2 or 4,
 * and that vertical subsampling must not exceed horizontal subsampling, so
 * the supported pairs are enumerated.  The (1, 2) case is also supported
 * to accommodate some OJPEG files.  This table is the single definition of
 * the supported contiguous subsamplings, shared by checkYCbCrSupport() and
 * PickContigCase().  Pure lookup; no allocation, I/O or diagnostics.
 *
 * @param[in] hor Horizontal subsampling factor.
 * @param[in] ver Vertical subsampling factor.
 * @return Borrowed static 8-bit contiguous put routine, or NULL if the
 * subsampling is not supported.
 */
static tileContigRoutine ycbcrContigPutRoutine(uint16_t hor, uint16_t ver)
{
    switch (((uint32_t)hor << 4) | ver)
    {
        case 0x44:
            return putcontig8bitYCbCr44tile;
        case 0x42:
            return putcontig8bitYCbCr42tile;
        case 0x41:
            return putcontig8bitYCbCr41tile;
        case 0x22:
            return putcontig8bitYCbCr22tile;
        case 0x21:
            return putcontig8bitYCbCr21tile;
        case 0x12:
            return putcontig8bitYCbCr12tile;
        case 0x11:
            return putcontig8bitYCbCr11tile;
        default:
            return NULL;
    }
}

/**
 * @brief Select the separate-plane put routine for a YCbCr subsampling.
 * @ingroup libtiff_private_rgba
 *
 * Only unsubsampled (1, 1) separate-plane data is supported.  This is the
 * single definition of the supported separate-plane subsamplings, shared by
 * checkYCbCrSupport() and PickSeparateCase().  Pure lookup; no allocation,
 * I/O or diagnostics.
 *
 * @param[in] hor Horizontal subsampling factor.
 * @param[in] ver Vertical subsampling factor.
 * @return Borrowed static 8-bit separate-plane put routine, or NULL if the
 * subsampling is not supported.
 */
static tileSeparateRoutine ycbcrSeparatePutRoutine(uint16_t hor, uint16_t ver)
{
    if (hor == 1 && ver == 1)
    {
        return putseparate8bitYCbCr11tile;
    }
    return NULL;
}

/**
 * @brief Decide whether JPEG-compressed YCbCr needs the RGBA conversion.
 * @ingroup libtiff_private_rgba
 *
 * libjpeg's YCbCr to RGB conversion (JPEGCOLORMODE_RGB) uses the JFIF
 * equations: the luma coefficients 0.299, 0.587 and 0.114, and full-range
 * samples, that is ReferenceBlackWhite 0, 255, 128, 255, 128, 255, which is
 * also the default for YCbCr.  An image whose YCbCrCoefficients differ from
 * those by more than 0.0005, or whose ReferenceBlackWhite differs by more
 * than 0.5, must instead be read raw (JPEGCOLORMODE_RAW) and converted by
 * the put routines, which apply the tags.  Those tolerances are tiff2pdf's,
 * which passes data within them to DCTDecode as JFIF; within them, the
 * RGB differs from that of the literal tags by about one level at most.
 *
 * Only contiguous JPEG-compressed data with 8-bit samples, three samples
 * per pixel and a subsampling that has a put routine qualifies, and only
 * with tags that TIFFYCbCrToRGBInit() accepts: finite coefficients with a
 * positive green coefficient, and ReferenceBlackWhite values within its
 * range.  Anything else is left to libjpeg, which ignores the tags, as
 * before, so that no image which could be read becomes unreadable.  Reads
 * directory fields only; no allocation, I/O or diagnostics.
 *
 * @param[in] tif Non-NULL open handle whose current directory has YCbCr
 * photometric interpretation.
 * @return One if the RGBA interface must convert the image itself, zero if
 * libjpeg may convert it.
 */
static int jpegYCbCrNeedsNativeConversion(TIFF *tif)
{
    static const float jfifLuma[3] = {0.299f, 0.587f, 0.114f};
    static const float jfifRefBlackWhite[6] = {0.0f,   255.0f, 128.0f,
                                               255.0f, 128.0f, 255.0f};
    TIFFDirectory *td = &tif->tif_dir;
    float *luma = NULL;
    float *refBlackWhite = NULL;
    uint16_t hor = 0;
    uint16_t ver = 0;
    int i;

    if (td->td_compression != COMPRESSION_JPEG ||
        td->td_planarconfig != PLANARCONFIG_CONTIG ||
        td->td_bitspersample != 8 || td->td_samplesperpixel != 3)
    {
        return 0;
    }
    TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING, &hor, &ver);
    if (ycbcrContigPutRoutine(hor, ver) == NULL)
    {
        return 0;
    }
    if (!TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRCOEFFICIENTS, &luma) ||
        !TIFFGetFieldDefaulted(tif, TIFFTAG_REFERENCEBLACKWHITE,
                               &refBlackWhite) ||
        luma == NULL || refBlackWhite == NULL)
    {
        return 0;
    }
    /* The checks of TIFFYCbCrToRGBInit(); the range check also rejects
     * NaN and infinities. */
    if (!isfinite(luma[0]) || !isfinite(luma[1]) || !isfinite(luma[2]) ||
        !(luma[1] > 0.0f))
    {
        return 0;
    }
    for (i = 0; i < 6; i++)
    {
        if (!isInRefBlackWhiteRange(refBlackWhite[i]))
        {
            return 0;
        }
    }
    for (i = 0; i < 3; i++)
    {
        if (fabsf(luma[i] - jfifLuma[i]) > 0.0005f)
        {
            return 1;
        }
    }
    for (i = 0; i < 6; i++)
    {
        if (fabsf(refBlackWhite[i] - jfifRefBlackWhite[i]) > 0.5f)
        {
            return 1;
        }
    }
    return 0;
}

/**
 * @brief Check whether the RGBA interface can convert a YCbCr image.
 * @ingroup libtiff_private_rgba
 *
 * Called by TIFFRGBAImageOK(), and so also by TIFFRGBAImageBegin(), so
 * that OK predicts the put routine selection made by PickContigCase() and
 * PickSeparateCase().  Contiguous JPEG-compressed data that libjpeg may
 * convert (see jpegYCbCrNeedsNativeConversion()) is accepted without
 * further checks, because Begin has libjpeg convert it to RGB; such data
 * with other colour tags is read raw, and checked as the other codecs'
 * data is.  Otherwise the image must have 8-bit samples and three samples per
 * pixel, and its subsampling must have a put routine for its planar
 * configuration.  An image smaller than one subsampling block is accepted:
 * Technical Note #2 does not constrain the image size, and its samples are
 * padded to whole blocks.  The YCbCr coefficient and
 * ReferenceBlackWhite values are validated later, when the conversion
 * tables are built.  Reads directory fields only; no allocation, I/O or
 * diagnostics through the error handler.
 *
 * @param[in] tif Non-NULL open handle whose current directory has YCbCr
 * photometric interpretation.
 * @param[out] emsg Writable buffer of at least EMSG_BUF_SIZE bytes; on
 * rejection it receives a null-terminated reason.
 * @return One if the layout is supported, zero otherwise.
 */
static int checkYCbCrSupport(TIFF *tif, char emsg[EMSG_BUF_SIZE])
{
    TIFFDirectory *td = &tif->tif_dir;
    uint16_t hor;
    uint16_t ver;
    int isContig;

    if (td->td_planarconfig == PLANARCONFIG_CONTIG &&
        td->td_compression == COMPRESSION_JPEG &&
        !jpegYCbCrNeedsNativeConversion(tif))
    {
        return 1;
    }
    if (td->td_bitspersample != 8 || td->td_samplesperpixel != 3)
    {
        snprintf(emsg, EMSG_BUF_SIZE,
                 "Sorry, can not handle YCbCr image with %s=%" PRIu16
                 " and %s=%" PRIu16,
                 "Bits/sample", td->td_bitspersample, "Samples/pixel",
                 td->td_samplesperpixel);
        return 0;
    }
    TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING, &hor, &ver);
    isContig = td->td_planarconfig != PLANARCONFIG_SEPARATE;
    if (isContig ? ycbcrContigPutRoutine(hor, ver) == NULL
                 : ycbcrSeparatePutRoutine(hor, ver) == NULL)
    {
        snprintf(emsg, EMSG_BUF_SIZE,
                 "Sorry, can not handle YCbCr image with subsampling "
                 "(%" PRIu16 ",%" PRIu16 ") and %s=%" PRIu16,
                 hor, ver, "Planarconfiguration", td->td_planarconfig);
        return 0;
    }
    return 1;
}

/*
 * Select the appropriate conversion routine for packed data.
 */
/**
 * @brief Select contiguous get/put callbacks for the conversion.
 * @ingroup libtiff_private_rgba
 *
 * Examines photometric, channel count, depth, alpha and YCbCr subsampling;
 * can build reader-owned maps/conversion state and diagnose failure.
 * Supports enumerated subsampling pairs, at any image size. Updates
 * callbacks before returning; partial allocations remain for End. No pixel
 * reads.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One if both callbacks selected, zero on unsupported layout or
 * helper failure.
 */
static int PickContigCase(TIFFRGBAImage *img)
{
    img->get = TIFFIsTiled(img->tif) ? gtTileContig : gtStripContig;
    img->put.contig = NULL;
    switch (img->photometric)
    {
        case PHOTOMETRIC_RGB:
            switch (img->bitspersample)
            {
                case 8:
                    if (img->alpha == EXTRASAMPLE_ASSOCALPHA &&
                        img->samplesperpixel >= 4)
                    {
                        img->put.contig = putRGBAAcontig8bittile;
                    }
                    else if (img->alpha == EXTRASAMPLE_UNASSALPHA &&
                             img->samplesperpixel >= 4)
                    {
                        if (BuildMapUaToAa(img))
                        {
                            img->put.contig = putRGBUAcontig8bittile;
                        }
                    }
                    else if (img->samplesperpixel >= 3)
                    {
                        img->put.contig = putRGBcontig8bittile;
                    }
                    break;
                case 16:
                    if (img->alpha == EXTRASAMPLE_ASSOCALPHA &&
                        img->samplesperpixel >= 4)
                    {
                        if (BuildMapBitdepth16To8(img))
                        {
                            img->put.contig = putRGBAAcontig16bittile;
                        }
                    }
                    else if (img->alpha == EXTRASAMPLE_UNASSALPHA &&
                             img->samplesperpixel >= 4)
                    {
                        if (BuildMapBitdepth16To8(img) && BuildMapUaToAa(img))
                        {
                            img->put.contig = putRGBUAcontig16bittile;
                        }
                    }
                    else if (img->samplesperpixel >= 3 &&
                             BuildMapBitdepth16To8(img))
                    {
                        img->put.contig = putRGBcontig16bittile;
                    }
                    break;
                default:
                    break;
            }
            break;
        case PHOTOMETRIC_SEPARATED:
            if (img->samplesperpixel >= 4 && buildMap(img) &&
                img->bitspersample == 8)
            {
                if (!img->Map)
                {
                    img->put.contig = putRGBcontig8bitCMYKtile;
                }
                else
                {
                    img->put.contig = putRGBcontig8bitCMYKMaptile;
                }
            }
            break;
        case PHOTOMETRIC_PALETTE:
            if (buildMap(img))
            {
                switch (img->bitspersample)
                {
                    case 8:
                        img->put.contig = put8bitcmaptile;
                        break;
                    case 4:
                        img->put.contig = put4bitcmaptile;
                        break;
                    case 2:
                        img->put.contig = put2bitcmaptile;
                        break;
                    case 1:
                        img->put.contig = put1bitcmaptile;
                        break;
                    default:
                        break;
                }
            }
            break;
        case PHOTOMETRIC_MINISWHITE:
        case PHOTOMETRIC_MINISBLACK:
            if (buildMap(img))
            {
                switch (img->bitspersample)
                {
                    case 16:
                        img->put.contig = put16bitbwtile;
                        break;
                    case 8:
                        if (img->alpha && img->samplesperpixel == 2)
                        {
                            img->put.contig = putagreytile;
                        }
                        else
                        {
                            img->put.contig = putgreytile;
                        }
                        break;
                    case 4:
                        img->put.contig = put4bitbwtile;
                        break;
                    case 2:
                        img->put.contig = put2bitbwtile;
                        break;
                    case 1:
                        img->put.contig = put1bitbwtile;
                        break;
                    default:
                        break;
                }
            }
            break;
        case PHOTOMETRIC_YCBCR:
            if ((img->bitspersample == 8) && (img->samplesperpixel == 3) &&
                initYCbCrConversion(img) != 0)
            {
                uint16_t SubsamplingHor;
                uint16_t SubsamplingVer;
                TIFFGetFieldDefaulted(img->tif, TIFFTAG_YCBCRSUBSAMPLING,
                                      &SubsamplingHor, &SubsamplingVer);
                img->put.contig =
                    ycbcrContigPutRoutine(SubsamplingHor, SubsamplingVer);
            }
            break;
        case PHOTOMETRIC_CIELAB:
            if (img->samplesperpixel == 3 && buildMap(img))
            {
                if (img->bitspersample == 8 || img->bitspersample == 16)
                {
                    img->put.contig = initCIELabConversion(img);
                }
                break;
            }
            break;
        default:
            break;
    }
    return ((img->get != NULL) && (img->put.contig != NULL));
}

/*
 * Select the appropriate conversion routine for unpacked data.
 *
 * NB: we assume that unpacked single channel data is directed
 *	 to the "packed routines.
 */
/**
 * @brief Select separate-plane get/put callbacks for the conversion.
 * @ingroup libtiff_private_rgba
 *
 * Supports enumerated grayscale/RGB/CMYK and 1x1 YCbCr cases, with
 * applicable alpha/depth maps. CMYK uses the fourth plane through the alpha
 * input slot. Updates callbacks and can allocate or diagnose; partial state
 * remains for End. No pixel reads.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One if both callbacks selected, zero on unsupported layout or
 * helper failure.
 */
static int PickSeparateCase(TIFFRGBAImage *img)
{
    img->get = TIFFIsTiled(img->tif) ? gtTileSeparate : gtStripSeparate;
    img->put.separate = NULL;
    switch (img->photometric)
    {
        case PHOTOMETRIC_MINISWHITE:
        case PHOTOMETRIC_MINISBLACK:
            /* greyscale images processed pretty much as RGB by gtTileSeparate
             */
        case PHOTOMETRIC_RGB:
            switch (img->bitspersample)
            {
                case 8:
                    if (img->alpha == EXTRASAMPLE_ASSOCALPHA)
                    {
                        img->put.separate = putRGBAAseparate8bittile;
                    }
                    else if (img->alpha == EXTRASAMPLE_UNASSALPHA)
                    {
                        if (BuildMapUaToAa(img))
                        {
                            img->put.separate = putRGBUAseparate8bittile;
                        }
                    }
                    else
                    {
                        img->put.separate = putRGBseparate8bittile;
                    }
                    break;
                case 16:
                    if (img->alpha == EXTRASAMPLE_ASSOCALPHA)
                    {
                        if (BuildMapBitdepth16To8(img))
                        {
                            img->put.separate = putRGBAAseparate16bittile;
                        }
                    }
                    else if (img->alpha == EXTRASAMPLE_UNASSALPHA)
                    {
                        if (BuildMapBitdepth16To8(img) && BuildMapUaToAa(img))
                        {
                            img->put.separate = putRGBUAseparate16bittile;
                        }
                    }
                    else
                    {
                        if (BuildMapBitdepth16To8(img))
                        {
                            img->put.separate = putRGBseparate16bittile;
                        }
                    }
                    break;
                default:
                    break;
            }
            break;
        case PHOTOMETRIC_SEPARATED:
            if (img->bitspersample == 8 && img->samplesperpixel == 4)
            {
                /* Not alpha, but seems like the only way to get 4th band */
                img->alpha = 1;
                img->put.separate = putCMYKseparate8bittile;
            }
            break;
        case PHOTOMETRIC_YCBCR:
            if ((img->bitspersample == 8) && (img->samplesperpixel == 3) &&
                initYCbCrConversion(img) != 0)
            {
                uint16_t hs, vs;
                TIFFGetFieldDefaulted(img->tif, TIFFTAG_YCBCRSUBSAMPLING, &hs,
                                      &vs);
                img->put.separate = ycbcrSeparatePutRoutine(hs, vs);
            }
            break;
        default:
            break;
    }
    return ((img->get != NULL) && (img->put.separate != NULL));
}

/**
 * @brief Build the unassociated-to-associated eight-bit channel map.
 * @ingroup libtiff_private_rgba
 *
 * Requires UaToAa NULL, allocates 65536 reader-owned bytes indexed by
 * (alpha<<8)|value, and stores (value*alpha+127)/255. Released by End.
 * Reports allocation failure; no pixel I/O.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One on construction, zero on allocation failure.
 */
static int BuildMapUaToAa(TIFFRGBAImage *img)
{
    static const char module[] = "BuildMapUaToAa";
    uint8_t *m;
    uint16_t na, nv;
    assert(img->UaToAa == NULL);
    img->UaToAa = (uint8_t *)_TIFFmallocExt(img->tif, 65536);
    if (img->UaToAa == NULL)
    {
        TIFFErrorExtR(img->tif, module, "Out of memory");
        return 0;
    }
    m = img->UaToAa;
    for (na = 0; na < 256; na++)
    {
        for (nv = 0; nv < 256; nv++)
        {
            *m++ = (uint8_t)((nv * na + 127) / 255);
        }
    }
    return 1;
}

/**
 * @brief Build rounded sixteen-to-eight-bit sample reduction.
 * @ingroup libtiff_private_rgba
 *
 * Requires Bitdepth16To8 NULL; allocates 65536 reader-owned bytes storing
 * (value+128)/257. Released by End. Reports allocation failure; no pixel
 * I/O.
 *
 * @param[in,out] img Non-NULL caller-owned RGBA state; its borrowed handle
 * must remain live.
 * @return One on construction, zero on allocation failure.
 */
static int BuildMapBitdepth16To8(TIFFRGBAImage *img)
{
    static const char module[] = "BuildMapBitdepth16To8";
    uint8_t *m;
    uint32_t n;
    assert(img->Bitdepth16To8 == NULL);
    img->Bitdepth16To8 = (uint8_t *)_TIFFmallocExt(img->tif, 65536);
    if (img->Bitdepth16To8 == NULL)
    {
        TIFFErrorExtR(img->tif, module, "Out of memory");
        return 0;
    }
    m = img->Bitdepth16To8;
    for (n = 0; n < 65536; n++)
    {
        *m++ = (uint8_t)((n + 128) / 257);
    }
    return 1;
}

/*
 * Read a whole strip off data from the file, and convert to RGBA form.
 * If this is the last strip, then it will only contain the portion of
 * the strip that is actually within the image space.  The result is
 * organized in bottom to top form.
 */

int TIFFReadRGBAStrip(TIFF *tif, uint32_t row, uint32_t *raster)

{
    return TIFFReadRGBAStripExt(tif, row, raster, 0);
}

int TIFFReadRGBAStripExt(TIFF *tif, uint32_t row, uint32_t *raster,
                         int stop_on_error)

{
    static const char module[] = "TIFFReadRGBAStripExt";
    char emsg[EMSG_BUF_SIZE] = "";
    TIFFRGBAImage img;
    int ok;
    uint32_t rowsperstrip, rows_to_read;

    if (TIFFIsTiled(tif))
    {
        TIFFErrorExtR(tif, module,
                      "%s: Can't use TIFFReadRGBAStrip() with tiled file.",
                      TIFFFileName(tif));
        return 0;
    }

    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rowsperstrip);

    if (rowsperstrip == 0)
    {
        TIFFErrorExtR(tif, module, "%s: rowsperstrip is zero",
                      TIFFFileName(tif));
        return 0;
    }

    if ((row % rowsperstrip) != 0)
    {
        TIFFErrorExtR(
            tif, module,
            "%s: Row passed to TIFFReadRGBAStrip() must be first in a strip.",
            TIFFFileName(tif));
        return 0;
    }

    if (TIFFRGBAImageBegin(&img, tif, stop_on_error, emsg))
    {
        if (row >= img.height)
        {
            TIFFErrorExtR(tif, module,
                          "%s: Invalid row passed to TIFFReadRGBAStrip().",
                          TIFFFileName(tif));
            TIFFRGBAImageEnd(&img);
            return 0;
        }

        img.row_offset = (int)row;
        img.col_offset = 0;

        if (row + rowsperstrip > img.height)
        {
            rows_to_read = img.height - row;
        }
        else
        {
            rows_to_read = rowsperstrip;
        }

        ok = TIFFRGBAImageGet(&img, raster, img.width, rows_to_read);

        TIFFRGBAImageEnd(&img);
    }
    else
    {
        TIFFErrorExtR(tif, module, "%s: %s", TIFFFileName(tif), emsg);
        ok = 0;
    }

    return ok;
}

/*
 * Read a whole tile off data from the file, and convert to RGBA form.
 * The returned RGBA data is organized from bottom to top of tile,
 * and may include zeroed areas if the tile extends off the image.
 */

int TIFFReadRGBATile(TIFF *tif, uint32_t col, uint32_t row, uint32_t *raster)

{
    return TIFFReadRGBATileExt(tif, col, row, raster, 0);
}

int TIFFReadRGBATileExt(TIFF *tif, uint32_t col, uint32_t row, uint32_t *raster,
                        int stop_on_error)
{
    static const char module[] = "TIFFReadRGBATileExt";
    char emsg[EMSG_BUF_SIZE] = "";
    TIFFRGBAImage img;
    int ok;
    uint32_t tile_xsize, tile_ysize;
    uint32_t read_xsize, read_ysize;
    uint32_t i_row;

    /*
     * Verify that our request is legal - on a tile file, and on a
     * tile boundary.
     */

    if (!TIFFIsTiled(tif))
    {
        TIFFErrorExtR(tif, module,
                      "%s: Can't use TIFFReadRGBATile() with striped file.",
                      TIFFFileName(tif));
        return 0;
    }

    TIFFGetFieldDefaulted(tif, TIFFTAG_TILEWIDTH, &tile_xsize);
    TIFFGetFieldDefaulted(tif, TIFFTAG_TILELENGTH, &tile_ysize);
    if (tile_xsize == 0 || tile_ysize == 0)
    {
        TIFFErrorExtR(tif, module, "%s: tile_xsize or tile_ysize is zero",
                      TIFFFileName(tif));
        return 0;
    }

    if ((col % tile_xsize) != 0 || (row % tile_ysize) != 0)
    {
        TIFFErrorExtR(tif, module,
                      "%s: Row/col passed to TIFFReadRGBATile() must be top"
                      "left corner of a tile.",
                      TIFFFileName(tif));
        return 0;
    }

    /*
     * Setup the RGBA reader.
     */

    if (!TIFFRGBAImageBegin(&img, tif, stop_on_error, emsg))
    {
        TIFFErrorExtR(tif, module, "%s: %s", TIFFFileName(tif), emsg);
        return 0;
    }

    if (col >= img.width || row >= img.height)
    {
        TIFFErrorExtR(tif, module,
                      "%s: Invalid row/col passed to TIFFReadRGBATile().",
                      TIFFFileName(tif));
        TIFFRGBAImageEnd(&img);
        return 0;
    }

    /*
     * The TIFFRGBAImageGet() function doesn't allow us to get off the
     * edge of the image, even to fill an otherwise valid tile.  So we
     * figure out how much we can read, and fix up the tile buffer to
     * a full tile configuration afterwards.
     */

    if (row + tile_ysize > img.height)
    {
        read_ysize = img.height - row;
    }
    else
    {
        read_ysize = tile_ysize;
    }

    if (col + tile_xsize > img.width)
    {
        read_xsize = img.width - col;
    }
    else
    {
        read_xsize = tile_xsize;
    }

    /*
     * Read the chunk of imagery.
     */

    img.row_offset = (int)row;
    img.col_offset = (int)col;

    ok = TIFFRGBAImageGet(&img, raster, read_xsize, read_ysize);

    TIFFRGBAImageEnd(&img);

    /*
     * If our read was incomplete we will need to fix up the tile by
     * shifting the data around as if a full tile of data is being returned.
     *
     * This is all the more complicated because the image is organized in
     * bottom to top format.
     */

    if (read_xsize == tile_xsize && read_ysize == tile_ysize)
    {
        return ok;
    }

    for (i_row = 0; i_row < read_ysize; i_row++)
    {
        memmove(raster + (size_t)(tile_ysize - i_row - 1) * tile_xsize,
                raster + (size_t)(read_ysize - i_row - 1) * read_xsize,
                read_xsize * sizeof(uint32_t));
        _TIFFmemset(
            raster + (size_t)(tile_ysize - i_row - 1) * tile_xsize + read_xsize,
            0,
            (tmsize_t)sizeof(uint32_t) * (tmsize_t)(tile_xsize - read_xsize));
    }

    for (i_row = read_ysize; i_row < tile_ysize; i_row++)
    {
        _TIFFmemset(raster + (size_t)(tile_ysize - i_row - 1) * tile_xsize, 0,
                    (tmsize_t)sizeof(uint32_t) * (tmsize_t)tile_xsize);
    }

    return ok;
}

/**
 * @def GREY(x)
 * @brief Append a grayscale-map entry to the expansion table.
 * @ingroup libtiff_private_rgba
 *
 * Looks up x in the enclosing Map, stores it in the local c and appends
 * PACK(c, c, c) at the local cursor p. x is evaluated once. Defined inside
 * makebwmap() only.
 *
 * @param[in] x Sample value used as the Map index.
 */
/**
 * @def CVT(x)
 * @brief Reduce a palette entry to its high byte.
 * @ingroup libtiff_private_rgba
 *
 * Evaluates x once and returns its high byte as uint16_t; used by
 * cvtcmap() to reduce 16-bit colormap entries.
 *
 * @param[in] x Sixteen-bit colormap entry.
 * @return x >> 8.
 */
/**
 * @def CMAP(x)
 * @brief Append a palette-map entry to the expansion table.
 * @ingroup libtiff_private_rgba
 *
 * Stores x in the local c and appends the packed low bytes of the
 * colormap entries r[c], g[c] and b[c] at the local cursor p. x is
 * evaluated once. Defined inside makecmap() only.
 *
 * @param[in] x Palette index.
 */
