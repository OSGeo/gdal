/******************************************************************************
 *
 * Project:  GDAL Core
 * Purpose:  GeoTIFF thread safe reader using libertiff library.
 * Author:   Even Rouault <even dot rouault at spatialys.com>
 *
 ******************************************************************************
 * Copyright (c) 2024, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#include <cinttypes>  // PRId64
#include <cmath>

#include "../gtiff/libtiff/tif_config.h"
#include "tiff_common.h"

// Use code from internal libtiff for LZW, PackBits and LERC codecs
#define TIFFInitLZW LIBERTIFF_TIFFInitLZW
#define TIFFInitPackBits LIBERTIFF_TIFFInitPackBits
#define TIFFInitLERC LIBERTIFF_TIFFInitLERC
#define _TIFFmallocExt LIBERTIFF_TIFFmallocExt
#define _TIFFreallocExt LIBERTIFF_TIFFreallocExt
#define _TIFFcallocExt LIBERTIFF_TIFFcallocExt
#define _TIFFfreeExt LIBERTIFF_TIFFfreeExt
#define _TIFFCheckMalloc LIBERTIFF__TIFFCheckMalloc
#define _TIFFmemset LIBERTIFF_TIFFmemset
#define _TIFFmemcpy LIBERTIFF_TIFFmemcpy
#define TIFFPredictorInit LIBERTIFF_TIFFPredictorInit
#define TIFFPredictorCleanup LIBERTIFF_TIFFPredictorCleanup
#define _TIFFSetDefaultCompressionState LIBERTIFF_TIFFSetDefaultCompressionState
#define TIFFFlushData1 LIBERTIFF_TIFFFlushData1_dummy
#define TIFFWarningExtR LIBERTIFF_TIFFWarningExtR
#define TIFFErrorExtR LIBERTIFF_TIFFErrorExtR
#define TIFFTileRowSize LIBERTIFF_TIFFTileRowSize_dummy
#define TIFFScanlineSize LIBERTIFF_TIFFScanlineSize_dummy
#define TIFFSetField LIBERTIFF_TIFFSetField_dummy
#define _TIFFMergeFields LIBERTIFF_TIFFMergeFields_dummy
#define _TIFFMultiply32 LIBERTIFF__TIFFMultiply32
#define _TIFFMultiply32Ext LIBERTIFF__TIFFMultiply32Ext
#define TIFFScanlineSize64 LIBERTIFF_TIFFScanlineSize64
#define register

#ifdef isinf
#undef isinf
#endif
#define isinf std::isinf

extern "C"
{
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wzero-as-null-pointer-constant"
#pragma clang diagnostic ignored "-Wdocumentation-unknown-command"
#endif

#define LZW_READ_ONLY
#include "tif_lzw.c"

#define PACKBITS_READ_ONLY
#include "tif_packbits.c"

#ifdef LERC_SUPPORT
#define LERC_READ_ONLY
#include "tif_lerc.c"
#endif

#ifdef __clang__
#pragma clang diagnostic pop
#endif

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#undef TIFF_TMSIZE_T_MAX
#define TIFF_TMSIZE_T_MAX static_cast<tmsize_t>(SIZE_MAX >> 1)

    void *LIBERTIFF_TIFFmallocExt(TIFF *, tmsize_t s)
    {
        (void)PRId64;  // to justify include cinttypes
        return malloc(s);
    }

    void *LIBERTIFF_TIFFreallocExt(TIFF *, void *p, tmsize_t s)
    {
        return realloc(p, s);
    }

    void *LIBERTIFF_TIFFcallocExt(TIFF *, tmsize_t nmemb, tmsize_t siz)
    {
        return calloc(nmemb, siz);
    }

    void LIBERTIFF_TIFFfreeExt(TIFF *, void *ptr)
    {
        free(ptr);
    }

    static tmsize_t LIBERTIFF__TIFFMultiplySSize(TIFF *tif, tmsize_t first,
                                                 tmsize_t second,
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
                LIBERTIFF_TIFFErrorExtR(
                    tif, where,
                    "Invalid argument to _TIFFMultiplySSize() in %s", where);
            }
            return 0;
        }

        if (first > TIFF_TMSIZE_T_MAX / second)
        {
            if (tif != NULL && where != NULL)
            {
                LIBERTIFF_TIFFErrorExtR(tif, where, "Integer overflow in %s",
                                        where);
            }
            return 0;
        }
        return first * second;
    }

    static void *LIBERTIFF__TIFFCheckRealloc(TIFF *tif, void *buffer,
                                             tmsize_t nmemb, tmsize_t elem_size,
                                             const char *what)
    {
        static const char module[] = "_TIFFCheckRealloc";
        void *cp = NULL;
        tmsize_t count =
            LIBERTIFF__TIFFMultiplySSize(tif, nmemb, elem_size, NULL);
        /*
         * Check for integer overflow.
         */
        if (count != 0)
        {
            cp = LIBERTIFF_TIFFreallocExt(tif, buffer, count);
        }

        if (cp == NULL)
        {
            LIBERTIFF_TIFFErrorExtR(tif, module,
                                    "%s: Failed to allocate memory for %s "
                                    "(%" TIFF_SSIZE_FORMAT
                                    " elements of %" TIFF_SSIZE_FORMAT
                                    " bytes each)",
                                    tif->tif_name, what, nmemb, elem_size);
        }

        return cp;
    }

    void *LIBERTIFF__TIFFCheckMalloc(TIFF *tif, tmsize_t nmemb,
                                     tmsize_t elem_size, const char *what)
    {
        return LIBERTIFF__TIFFCheckRealloc(tif, NULL, nmemb, elem_size, what);
    }

    void LIBERTIFF_TIFFmemset(void *ptr, int v, tmsize_t s)
    {
        memset(ptr, v, s);
    }

    void LIBERTIFF_TIFFmemcpy(void *d, const void *s, tmsize_t c)
    {
        memcpy(d, s, c);
    }

    void LIBERTIFF_TIFFSetDefaultCompressionState(TIFF *)
    {
    }

    int LIBERTIFF_TIFFSetField_dummy(TIFF *, uint32_t, ...)
    {
        return 1;
    }

    int LIBERTIFF_TIFFMergeFields_dummy(TIFF *, const TIFFField[], uint32_t)
    {
        return 1;
    }

    int LIBERTIFF_TIFFPredictorInit(TIFF *)
    {
        return 0;
    }

    int LIBERTIFF_TIFFPredictorCleanup(TIFF *)
    {
        return 0;
    }

    void LIBERTIFF_TIFFWarningExtR(TIFF *, const char *pszModule,
                                   const char *fmt, ...)
    {
        char *pszModFmt =
            gdal::tiff_common::PrepareTIFFErrorFormat(pszModule, fmt);
        va_list ap;
        va_start(ap, fmt);
        CPLErrorV(CE_Warning, CPLE_AppDefined, pszModFmt, ap);
        va_end(ap);
        CPLFree(pszModFmt);
    }

    void LIBERTIFF_TIFFErrorExtR(TIFF *, const char *pszModule, const char *fmt,
                                 ...)
    {
        char *pszModFmt =
            gdal::tiff_common::PrepareTIFFErrorFormat(pszModule, fmt);
        va_list ap;
        va_start(ap, fmt);
        CPLErrorV(CE_Failure, CPLE_AppDefined, pszModFmt, ap);
        va_end(ap);
        CPLFree(pszModFmt);
    }

    uint32_t LIBERTIFF__TIFFMultiply32(TIFF *tif, uint32_t first,
                                       uint32_t second, const char *where)
    {
        return LIBERTIFF__TIFFMultiply32Ext(tif, first, second, where, NULL);
    }

    uint32_t LIBERTIFF__TIFFMultiply32Ext(TIFF *tif, uint32_t first,
                                          uint32_t second, const char *where,
                                          bool *pOverflowed)
    {
        if (second && first > UINT32_MAX / second)
        {
            TIFFErrorExtR(tif, where, "Integer overflow in %s", where);
            if (pOverflowed != NULL)
                *pOverflowed = true;
            return 0;
        }

        return first * second;
    }

    uint64_t LIBERTIFF_TIFFScanlineSize64(TIFF *tif)
    {
        TIFFDirectory *td = &tif->tif_dir;
        return (static_cast<uint64_t>(td->td_imagewidth) *
                    td->td_bitspersample +
                7) /
               8;
    }
}
#undef isTiled
#undef isinf
