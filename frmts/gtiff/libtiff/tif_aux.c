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
 * TIFF Library.
 *
 * Auxiliary Support Routines.
 */
/**
 * @file tif_aux.c
 * @brief Implement checked shared helpers and directory-default queries.
 */

#include "tif_predict.h"
#include "tiffiop.h"
#include <float.h>
#include <math.h>

uint32_t _TIFFMultiply32(TIFF *tif, uint32_t first, uint32_t second,
                         const char *where)
{
    return _TIFFMultiply32Ext(tif, first, second, where, NULL);
}

uint64_t _TIFFMultiply64(TIFF *tif, uint64_t first, uint64_t second,
                         const char *where)
{
    if (second && first > UINT64_MAX / second)
    {
        TIFFErrorExtR(tif, where, "Integer overflow in %s", where);
        return 0;
    }

    return first * second;
}

uint32_t _TIFFParseUInt32(const char *str, uint32_t default_value,
                          uint32_t max_value)
{
    uint32_t val = 0;

    if (str == NULL)
    {
        return default_value;
    }
    while (*str == ' ' || *str == '\t' || *str == '\n' || *str == '\v' ||
           *str == '\f' || *str == '\r')
    {
        str++;
    }
    if (*str == '+')
    {
        str++;
    }
    if (*str < '0' || *str > '9')
    {
        return default_value;
    }
    do
    {
        const uint32_t digit = (uint32_t)(*str - '0');
        if (digit > max_value || val > (max_value - digit) / 10)
        {
            return default_value;
        }
        val = val * 10 + digit;
        str++;
    } while (*str >= '0' && *str <= '9');
    if (*str != '\0')
    {
        return default_value;
    }
    return val;
}

uint64_t _TIFFAdd64(TIFF *tif, uint64_t first, uint64_t second,
                    const char *where)
{
    return _TIFFAdd64Ext(tif, first, second, where, NULL);
}

tmsize_t _TIFFMultiplySSize(TIFF *tif, tmsize_t first, tmsize_t second,
                            const char *where)
{
    /* A zero operand is usually a size that has already failed and been
     * reported, so return 0 silently, as _TIFFMultiply32/64() do. */
    if (first == 0 || second == 0)
    {
        return 0;
    }
    if (first < 0 || second < 0)
    {
        if (tif != NULL && where != NULL)
        {
            TIFFErrorExtR(tif, where,
                          "Invalid argument to _TIFFMultiplySSize() in %s",
                          where);
        }
        return 0;
    }

    if (first > TIFF_TMSIZE_T_MAX / second)
    {
        if (tif != NULL && where != NULL)
        {
            TIFFErrorExtR(tif, where, "Integer overflow in %s", where);
        }
        return 0;
    }
    return first * second;
}

tmsize_t _TIFFAddSSize(TIFF *tif, tmsize_t first, tmsize_t second,
                       const char *where)
{
    if (first < 0 || second < 0)
    {
        if (tif != NULL && where != NULL)
        {
            TIFFErrorExtR(tif, where,
                          "Invalid argument to _TIFFAddSSize() in %s", where);
        }
        return 0;
    }

    if (first > TIFF_TMSIZE_T_MAX - second)
    {
        if (tif != NULL && where != NULL)
        {
            TIFFErrorExtR(tif, where, "Integer overflow in %s", where);
        }
        return 0;
    }
    return first + second;
}

tmsize_t _TIFFCastUInt64ToSSize(TIFF *tif, uint64_t val, const char *module)
{
    if (val > (uint64_t)TIFF_TMSIZE_T_MAX)
    {
        if (tif != NULL && module != NULL)
        {
            TIFFErrorExtR(tif, module, "Integer overflow");
        }
        return 0;
    }
    return (tmsize_t)val;
}

uint32_t _TIFFCastUInt64ToUInt32(TIFF *tif, uint64_t val, const char *module)
{
    return _TIFFCastUInt64ToUInt32Ext(tif, val, module, NULL);
}

/*
 * The *Ext() variants of the checked arithmetic functions behave like the
 * functions they extend, and additionally set *pOverflowed to true on overflow
 * when pOverflowed is not NULL. *pOverflowed is never reset to false, so
 * several operations can share one flag that is tested once. This tells an
 * overflow apart from a genuine 0 result without re-testing the operands.
 */

uint32_t _TIFFMultiply32Ext(TIFF *tif, uint32_t first, uint32_t second,
                            const char *where, bool *pOverflowed)
{
    if (second && first > UINT32_MAX / second)
    {
        TIFFErrorExtR(tif, where, "Integer overflow in %s", where);
        if (pOverflowed != NULL)
        {
            *pOverflowed = true;
        }
        return 0;
    }

    return first * second;
}

uint64_t _TIFFAdd64Ext(TIFF *tif, uint64_t first, uint64_t second,
                       const char *where, bool *pOverflowed)
{
    if (first > UINT64_MAX - second)
    {
        if (tif != NULL && where != NULL)
        {
            TIFFErrorExtR(tif, where, "Integer overflow in %s", where);
        }
        if (pOverflowed != NULL)
        {
            *pOverflowed = true;
        }
        return 0;
    }

    return first + second;
}

uint32_t _TIFFCastUInt64ToUInt32Ext(TIFF *tif, uint64_t val, const char *module,
                                    bool *pOverflowed)
{
    if (val > UINT32_MAX)
    {
        if (tif != NULL && module != NULL)
        {
            TIFFErrorExtR(tif, module, "Integer overflow");
        }
        if (pOverflowed != NULL)
        {
            *pOverflowed = true;
        }
        return 0;
    }
    return (uint32_t)val;
}

tmsize_t _TIFFComputeRowOffset(TIFF *tif, tmsize_t rowstride, uint32_t row,
                               const char *where)
{
    if (row == 0)
    {
        return 0;
    }
    return _TIFFMultiplySSize(tif, rowstride, (tmsize_t)row, where);
}

uint64_t _TIFFComputeBitOffset(TIFF *tif, uint32_t col, uint16_t spp,
                               uint16_t bps, const char *where)
{
    uint64_t samples = _TIFFMultiply64(tif, col, spp, where);
    if (samples == 0 && col != 0)
    {
        return 0;
    }
    return _TIFFMultiply64(tif, samples, bps, where);
}

/*
 * Returns 0 on overflow or invalid zero-sized row inputs. Callers that
 * intentionally allow empty rows should not use this helper directly.
 */
uint64_t _TIFFComputeRowSize64(TIFF *tif, uint32_t width, uint16_t spp,
                               uint16_t bps, const char *where)
{
    uint64_t samples = _TIFFMultiply64(tif, width, spp, where);
    uint64_t bits;
    if (samples == 0)
    {
        return 0;
    }

    bits = _TIFFMultiply64(tif, samples, bps, where);
    if (bits == 0)
    {
        return 0;
    }

    return TIFFhowmany8_64(bits);
}

void *_TIFFCheckRealloc(TIFF *tif, void *buffer, tmsize_t nmemb,
                        tmsize_t elem_size, const char *what)
{
    static const char module[] = "_TIFFCheckRealloc";
    void *cp = NULL;
    tmsize_t count = _TIFFMultiplySSize(tif, nmemb, elem_size, NULL);
    /*
     * Check for integer overflow.
     */
    if (count != 0)
    {
        cp = _TIFFreallocExt(tif, buffer, count);
    }

    if (cp == NULL)
    {
        TIFFErrorExtR(tif, module,
                      "%s: Failed to allocate memory for %s "
                      "(%" TIFF_SSIZE_FORMAT " elements of %" TIFF_SSIZE_FORMAT
                      " bytes each)",
                      tif->tif_name, what, nmemb, elem_size);
    }

    return cp;
}

void *_TIFFCheckMalloc(TIFF *tif, tmsize_t nmemb, tmsize_t elem_size,
                       const char *what)
{
    return _TIFFCheckRealloc(tif, NULL, nmemb, elem_size, what);
}

/**
 * @brief Allocate and cache default gamma transfer tables.
 * @ingroup libtiff_private_tag_access
 *
 * Requires empty transfer-function slots; clears all three slots on entry
 * without freeing old allocations. Builds 2^BitsPerSample entries using
 * gamma 2.2 and allocates one or three identical arrays according to
 * colour-channel count. Rejects more than 24 bits. On partial allocation
 * failure frees all new arrays and leaves slots NULL. Clears
 * td_transferfunction_count on entry and records the curve length only once
 * every curve is in place. The directory owns successful arrays and releases
 * them in TIFFFreeDirectory(). Does not mark tag presence. Caller adds the
 * ordinary no-space diagnostic; allocation policy may report separately.
 *
 * @param[in,out] tif Non-NULL live TIFF handle; accessed without internal
 * locking.
 * @param[in,out] td Non-NULL directory with empty transfer-function slots
 * and consistent sample counts.
 * @return One on success, zero for unsupported bit depth or allocation
 * failure.
 */
static int TIFFDefaultTransferFunction(TIFF *tif, TIFFDirectory *td)
{
    uint16_t **tf = td->td_transferfunction;
    tmsize_t i, n, nbytes;

    tf[0] = tf[1] = tf[2] = 0;
    /*
     * The curves below are computed in place rather than copied from a
     * caller array, so this is the one place outside setTransferFunction()
     * in tif_dir.c that writes td_transferfunction_count.  It is kept in
     * step with the allocation here: cleared before anything is allocated,
     * and set only once every curve is in place.  FIELD_TRANSFERFUNCTION is
     * deliberately not set - this is a default value, not a tag the caller
     * supplied.
     */
    td->td_transferfunction_count = 0;
    // Do not try to generate a default TransferFunction beyond 24 bits.
    // This otherwise leads to insane amounts, resulting in denial of service
    // See https://github.com/OSGeo/gdal/issues/10875
    if (td->td_bitspersample > 24)
    {
        return 0;
    }

    n = (tmsize_t)(1ULL << td->td_bitspersample);
    nbytes = (tmsize_t)((uint64_t)n * sizeof(uint16_t));
    tf[0] = (uint16_t *)_TIFFmallocExt(tif, nbytes);
    if (tf[0] == NULL)
    {
        return 0;
    }
    tf[0][0] = 0;
    for (i = 1; i < n; i++)
    {
        double t = (double)i / ((double)n - 1.);
        tf[0][i] = (uint16_t)floor(65535. * pow(t, 2.2) + .5);
    }

    if (td->td_samplesperpixel - td->td_extrasamples > 1)
    {
        tf[1] = (uint16_t *)_TIFFmallocExt(tif, nbytes);
        if (tf[1] == NULL)
        {
            goto bad;
        }
        _TIFFmemcpy(tf[1], tf[0], nbytes);
        tf[2] = (uint16_t *)_TIFFmallocExt(tif, nbytes);
        if (tf[2] == NULL)
        {
            goto bad;
        }
        _TIFFmemcpy(tf[2], tf[0], nbytes);
    }
    td->td_transferfunction_count = (uint32_t)n;
    return 1;

bad:
    if (tf[0])
    {
        _TIFFfreeExt(tif, tf[0]);
    }
    if (tf[1])
    {
        _TIFFfreeExt(tif, tf[1]);
    }
    if (tf[2])
    {
        _TIFFfreeExt(tif, tf[2]);
    }
    tf[0] = tf[1] = tf[2] = 0;
    return 0;
}

/**
 * @brief Allocate and cache six default reference levels.
 * @ingroup libtiff_private_tag_access
 *
 * Requires an empty reference array slot; allocates handle-owned floats
 * without setting tag presence. YCbCr uses {0,255,128,255,128,255}; other
 * photometrics use zero and the bit-depth maximum per channel, capped at
 * UINT64_MAX for 64 or more bits. Does not free an existing array.
 * Allocation-policy diagnostics can occur; exhaustion otherwise returns
 * zero silently.
 *
 * @param[in,out] tif Non-NULL live TIFF handle; accessed without internal
 * locking.
 * @param[in,out] td Non-NULL directory with an empty reference slot and
 * current bit depth/photometric.
 * @return One on success, zero on allocation failure; successful storage
 * belongs to td until replacement/directory cleanup.
 */
static int TIFFDefaultRefBlackWhite(TIFF *tif, TIFFDirectory *td)
{
    int i;

    td->td_refblackwhite = (float *)_TIFFmallocExt(tif, 6 * sizeof(float));
    if (td->td_refblackwhite == NULL)
    {
        return 0;
    }
    if (td->td_photometric == PHOTOMETRIC_YCBCR)
    {
        /*
         * YCbCr (Class Y) images must have the ReferenceBlackWhite
         * tag set. Fix the broken images, which lacks that tag.
         */
        td->td_refblackwhite[0] = 0.0f;
        td->td_refblackwhite[1] = td->td_refblackwhite[3] =
            td->td_refblackwhite[5] = 255.0f;
        td->td_refblackwhite[2] = td->td_refblackwhite[4] = 128.0f;
    }
    else
    {
        /*
         * Assume RGB (Class R)
         */
        for (i = 0; i < 3; i++)
        {
            td->td_refblackwhite[2 * i + 0] = 0;
            if (td->td_bitspersample < 64)
            {
                td->td_refblackwhite[2 * i + 1] =
                    (float)((1ULL << td->td_bitspersample) - 1ULL);
            }
            else
            {
                td->td_refblackwhite[2 * i + 1] = (float)UINT64_MAX;
            }
        }
    }
    return 1;
}

/*
 * Like TIFFGetField, but return any default
 * value if the tag is not present in the directory.
 *
 * NB:	We use the value in the directory, rather than
 *	explicit values so that defaults exist only one
 *	place in the library -- in TIFFDefaultDirectory.
 */
int TIFFVGetFieldDefaulted(TIFF *tif, uint32_t tag, va_list ap)
{
    static const char module[] = "TIFFVGetFieldDefaulted";
    TIFFDirectory *td = &tif->tif_dir;
    va_list ap_copy;
    int status;

    /* A tag method may consume arguments before returning zero, so the
     * defaults below must read from the caller's untouched list (#1161). */
    va_copy(ap_copy, ap);
    status = TIFFVGetField(tif, tag, ap_copy);
    va_end(ap_copy);
    if (status)
    {
        return (1);
    }
    switch (tag)
    {
        case TIFFTAG_SUBFILETYPE:
            *va_arg(ap, uint32_t *) = td->td_subfiletype;
            return (1);
        case TIFFTAG_COMPRESSION:
            *va_arg(ap, uint16_t *) = td->td_compression;
            return (1);
        case TIFFTAG_BITSPERSAMPLE:
            *va_arg(ap, uint16_t *) = td->td_bitspersample;
            return (1);
        case TIFFTAG_THRESHHOLDING:
            *va_arg(ap, uint16_t *) = td->td_threshholding;
            return (1);
        case TIFFTAG_FILLORDER:
            *va_arg(ap, uint16_t *) = td->td_fillorder;
            return (1);
        case TIFFTAG_ORIENTATION:
            *va_arg(ap, uint16_t *) = td->td_orientation;
            return (1);
        case TIFFTAG_SAMPLESPERPIXEL:
            *va_arg(ap, uint16_t *) = td->td_samplesperpixel;
            return (1);
        case TIFFTAG_ROWSPERSTRIP:
            *va_arg(ap, uint32_t *) = td->td_rowsperstrip;
            return (1);
        case TIFFTAG_MINSAMPLEVALUE:
            *va_arg(ap, uint16_t *) = td->td_minsamplevalue;
            return (1);
        case TIFFTAG_MAXSAMPLEVALUE:
        {
            uint16_t maxsamplevalue;
            /* td_bitspersample=1 is always set in TIFFDefaultDirectory().
             * Therefore, td_maxsamplevalue has to be re-calculated in
             * TIFFGetFieldDefaulted(). */
            if (td->td_bitspersample > 0)
            {
                /* This shift operation into a uint16_t limits the value to
                 * 65535 even if td_bitspersamle is > 16 */
                if (td->td_bitspersample <= 16)
                {
                    maxsamplevalue = (uint16_t)((1U << td->td_bitspersample) -
                                                1); /* 2**(BitsPerSample) - 1 */
                }
                else
                {
                    maxsamplevalue = 65535;
                }
            }
            else
            {
                maxsamplevalue = 0;
            }
            *va_arg(ap, uint16_t *) = maxsamplevalue;
            return (1);
        }
        case TIFFTAG_PLANARCONFIG:
            *va_arg(ap, uint16_t *) = td->td_planarconfig;
            return (1);
        case TIFFTAG_RESOLUTIONUNIT:
            *va_arg(ap, uint16_t *) = td->td_resolutionunit;
            return (1);
        case TIFFTAG_PREDICTOR:
        {
            /* Only an active predictor codec's state is predictor state:
             * with another codec, tif_data holds that codec's state (#1160). */
            uint16_t predictor;
            if (!_TIFFPredictorDefault(tif, &predictor))
            {
                TIFFErrorExtR(tif, module,
                              "%s: Cannot get \"Predictor\" tag as plugin is "
                              "not configured",
                              tif->tif_name);
                *va_arg(ap, uint16_t *) = 0;
                return 0;
            }
            *va_arg(ap, uint16_t *) = predictor;
            return 1;
        }
        case TIFFTAG_DOTRANGE:
            *va_arg(ap, uint16_t *) = 0;
            if (td->td_bitspersample <= 16)
            {
                *va_arg(ap, uint16_t *) =
                    (uint16_t)((1U << td->td_bitspersample) - 1);
            }
            else
            {
                *va_arg(ap, uint16_t *) = 65535;
            }
            return (1);
        case TIFFTAG_INKSET:
            *va_arg(ap, uint16_t *) = INKSET_CMYK;
            return 1;
        case TIFFTAG_NUMBEROFINKS:
            *va_arg(ap, uint16_t *) = 4;
            return (1);
        case TIFFTAG_EXTRASAMPLES:
            *va_arg(ap, uint16_t *) = td->td_extrasamples;
            *va_arg(ap, const uint16_t **) = td->td_sampleinfo;
            return (1);
        case TIFFTAG_MATTEING:
            *va_arg(ap, uint16_t *) =
                (td->td_extrasamples == 1 && td->td_sampleinfo &&
                 td->td_sampleinfo[0] == EXTRASAMPLE_ASSOCALPHA);
            return (1);
        case TIFFTAG_TILEDEPTH:
            *va_arg(ap, uint32_t *) = td->td_tiledepth;
            return (1);
        case TIFFTAG_DATATYPE:
        {
            /* As TIFFGetField(): the same mapping from SampleFormat, and no
             * value for the complex formats (#1152). */
            uint16_t datatype;
            if (!_TIFFSampleFormatToDataType(td->td_sampleformat, &datatype))
            {
                return (0);
            }
            *va_arg(ap, uint16_t *) = datatype;
            return (1);
        }
        case TIFFTAG_SAMPLEFORMAT:
            *va_arg(ap, uint16_t *) = td->td_sampleformat;
            return (1);
        case TIFFTAG_IMAGEDEPTH:
            *va_arg(ap, uint32_t *) = td->td_imagedepth;
            return (1);
        case TIFFTAG_YCBCRCOEFFICIENTS:
        {
            /* defaults are from CCIR Recommendation 601-1 */
            static const float ycbcrcoeffs[] = {0.299f, 0.587f, 0.114f};
            *va_arg(ap, const float **) = ycbcrcoeffs;
            return 1;
        }
        case TIFFTAG_YCBCRSUBSAMPLING:
            *va_arg(ap, uint16_t *) = td->td_ycbcrsubsampling[0];
            *va_arg(ap, uint16_t *) = td->td_ycbcrsubsampling[1];
            return (1);
        case TIFFTAG_YCBCRPOSITIONING:
            *va_arg(ap, uint16_t *) = td->td_ycbcrpositioning;
            return (1);
        case TIFFTAG_WHITEPOINT:
        {
            /* TIFF 6.0 specification tells that it is no default
               value for the WhitePoint, but AdobePhotoshop TIFF
               Technical Note tells that it should be CIE D50. */
            static const float whitepoint[] = {
                D50_X0 / (D50_X0 + D50_Y0 + D50_Z0),
                D50_Y0 / (D50_X0 + D50_Y0 + D50_Z0)};
            *va_arg(ap, const float **) = whitepoint;
            return 1;
        }
        case TIFFTAG_TRANSFERFUNCTION:
        {
            const int three = td->td_samplesperpixel - td->td_extrasamples > 1;
            /* A default built earlier no longer fits when BitsPerSample or
             * the number of colour samples changed since: discard it and
             * build it again (#1156). Only a generated default: a curve the
             * application set is kept, also when a tag method declined to
             * return it. */
            if (!TIFFFieldSet(tif, FIELD_TRANSFERFUNCTION) &&
                td->td_transferfunction[0] &&
                (td->td_bitspersample > 24 ||
                 td->td_transferfunction_count != (uint32_t)1U
                                                      << td->td_bitspersample ||
                 (three && td->td_transferfunction[1] == NULL)))
            {
                for (int i = 0; i < 3; i++)
                {
                    _TIFFfreeExt(tif, td->td_transferfunction[i]);
                    td->td_transferfunction[i] = NULL;
                }
                td->td_transferfunction_count = 0;
            }
            if (!td->td_transferfunction[0] &&
                !TIFFDefaultTransferFunction(tif, td))
            {
                TIFFErrorExtR(tif, module,
                              "%s: No space for \"TransferFunction\" tag",
                              tif->tif_name);
                return (0);
            }
            /* One output for one colour sample, three otherwise: unlike
             * TIFFGetField(), the default does not touch the second and
             * third outputs of a single curve, and callers may pass only one
             * (see tag-arguments.md). */
            *va_arg(ap, const uint16_t **) = td->td_transferfunction[0];
            if (three)
            {
                *va_arg(ap, const uint16_t **) = td->td_transferfunction[1];
                *va_arg(ap, const uint16_t **) = td->td_transferfunction[2];
            }
            return (1);
        }
        case TIFFTAG_REFERENCEBLACKWHITE:
            if (!td->td_refblackwhite && !TIFFDefaultRefBlackWhite(tif, td))
            {
                return (0);
            }
            *va_arg(ap, const float **) = td->td_refblackwhite;
            return (1);
        default:
            break;
    }
    return 0;
}

/*
 * Like TIFFGetField, but return any default
 * value if the tag is not present in the directory.
 */
int TIFFGetFieldDefaulted(TIFF *tif, uint32_t tag, ...)
{
    int ok;
    va_list ap;

    va_start(ap, tag);
    ok = TIFFVGetFieldDefaulted(tif, tag, ap);
    va_end(ap);
    return (ok);
}

float _TIFFClampDoubleToFloat(double val)
{
    if (val > (double)FLT_MAX)
    {
        return FLT_MAX;
    }
    if (val < -(double)FLT_MAX)
    {
        return -FLT_MAX;
    }
    return (float)val;
}

uint32_t _TIFFClampDoubleToUInt32(double val)
{
    if (val < 0)
    {
        return 0;
    }
    if (val > 0xFFFFFFFFU || isnan(val))
    {
        return 0xFFFFFFFFU;
    }
    return (uint32_t)val;
}

int _TIFFSeekOK(TIFF *tif, toff_t off)
{
    /* Huge offsets, especially -1 / UINT64_MAX, can cause issues */
    /* See http://bugzilla.maptools.org/show_bug.cgi?id=2726 */
    return off <= (~(uint64_t)0) / 2 && TIFFSeekFile(tif, off, SEEK_SET) == off;
}
