/******************************************************************************
 *
 * Project:  GDAL Core
 * Purpose:  Statistics related methods of GDALRasterBand
 * Author:   Frank Warmerdam, warmerdam@pobox.com
 *
 ******************************************************************************
 * Copyright (c) 1998, Frank Warmerdam
 * Copyright (c) 2007-2026, Even Rouault <even dot rouault at spatialys dot com>
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#include "cpl_port.h"
#include "cpl_error.h"
#include "cpl_float.h"
#include "cpl_multiproc.h"
#include "cpl_worker_thread_pool.h"

#include "gdal_cpp_functions.h"
#include "gdal_minmax_element.hpp"
#include "gdal_rasterband.h"
#include "gdal_rasterblock.h"
#include "gdal_thread_pool.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>
#include <type_traits>

#ifdef USE_NEON_OPTIMIZATIONS
#include "include_sse2neon.h"
#endif

#if defined(__AVX2__) || defined(__FMA__)
#include <immintrin.h>
#endif

/************************************************************************/
/*                     ComputeFloat16NoDataValue()                      */
/************************************************************************/

static inline void ComputeFloat16NoDataValue(GDALDataType eDataType,
                                             double dfNoDataValue,
                                             int &bGotNoDataValue,
                                             GFloat16 &hfNoDataValue,
                                             bool &bGotFloat16NoDataValue)
{
    if (eDataType == GDT_Float16 && bGotNoDataValue)
    {
        dfNoDataValue = GDALAdjustNoDataCloseToFloatMax(dfNoDataValue);
        if (GDALIsValueInRange<GFloat16>(dfNoDataValue))
        {
            hfNoDataValue = static_cast<GFloat16>(dfNoDataValue);
            bGotFloat16NoDataValue = true;
            bGotNoDataValue = false;
        }
    }
}

/************************************************************************/
/*                      ComputeFloatNoDataValue()                       */
/************************************************************************/

static inline void ComputeFloatNoDataValue(GDALDataType eDataType,
                                           double dfNoDataValue,
                                           int &bGotNoDataValue,
                                           float &fNoDataValue,
                                           bool &bGotFloatNoDataValue)
{
    if (eDataType == GDT_Float32 && bGotNoDataValue)
    {
        dfNoDataValue = GDALAdjustNoDataCloseToFloatMax(dfNoDataValue);
        if (GDALIsValueInRange<float>(dfNoDataValue))
        {
            fNoDataValue = static_cast<float>(dfNoDataValue);
            bGotFloatNoDataValue = true;
            bGotNoDataValue = false;
        }
    }
    else if (eDataType == GDT_Int16 && bGotNoDataValue &&
             GDALIsValueExactAs<int16_t>(dfNoDataValue))
    {
        fNoDataValue = static_cast<float>(dfNoDataValue);
        bGotFloatNoDataValue = true;
    }
    else if (eDataType == GDT_UInt16 && bGotNoDataValue &&
             GDALIsValueExactAs<uint16_t>(dfNoDataValue))
    {
        fNoDataValue = static_cast<float>(dfNoDataValue);
        bGotFloatNoDataValue = true;
    }
    else if (eDataType == GDT_Float16 && bGotNoDataValue &&
             GDALIsValueExactAs<GFloat16>(dfNoDataValue))
    {
        fNoDataValue = static_cast<float>(dfNoDataValue);
        bGotFloatNoDataValue = true;
    }
}

/************************************************************************/
/*                       struct GDALNoDataValues                        */
/************************************************************************/

/**
 * \brief No-data-values for all types
 *
 * The functions below pass various no-data-values around. To avoid
 * long argument lists, this struct collects the no-data-values for
 * all types into a single, convenient place.
 **/

struct GDALNoDataValues
{
    int bGotNoDataValue;
    double dfNoDataValue;

    bool bGotInt64NoDataValue;
    int64_t nInt64NoDataValue;

    bool bGotUInt64NoDataValue;
    uint64_t nUInt64NoDataValue;

    bool bGotFloatNoDataValue;
    float fNoDataValue;

    bool bGotFloat16NoDataValue;
    GFloat16 hfNoDataValue;

    GDALNoDataValues(GDALRasterBand *poRasterBand, GDALDataType eDataType)
        : bGotNoDataValue(FALSE), dfNoDataValue(0.0),
          bGotInt64NoDataValue(false), nInt64NoDataValue(0),
          bGotUInt64NoDataValue(false), nUInt64NoDataValue(0),
          bGotFloatNoDataValue(false), fNoDataValue(0.0f),
          bGotFloat16NoDataValue(false), hfNoDataValue(GFloat16(0.0f))
    {
        if (eDataType == GDT_Int64)
        {
            int nGot = false;
            nInt64NoDataValue = poRasterBand->GetNoDataValueAsInt64(&nGot);
            bGotInt64NoDataValue = CPL_TO_BOOL(nGot);
            if (bGotInt64NoDataValue)
            {
                dfNoDataValue = static_cast<double>(nInt64NoDataValue);
                bGotNoDataValue =
                    nInt64NoDataValue <=
                        std::numeric_limits<int64_t>::max() - 1024 &&
                    static_cast<int64_t>(dfNoDataValue) == nInt64NoDataValue;
            }
            else
                dfNoDataValue = poRasterBand->GetNoDataValue(&bGotNoDataValue);
        }
        else if (eDataType == GDT_UInt64)
        {
            int nGot = false;
            nUInt64NoDataValue = poRasterBand->GetNoDataValueAsUInt64(&nGot);
            bGotUInt64NoDataValue = CPL_TO_BOOL(nGot);
            if (bGotUInt64NoDataValue)
            {
                dfNoDataValue = static_cast<double>(nUInt64NoDataValue);
                bGotNoDataValue =
                    nUInt64NoDataValue <=
                        std::numeric_limits<uint64_t>::max() - 2048 &&
                    static_cast<uint64_t>(dfNoDataValue) == nUInt64NoDataValue;
            }
            else
                dfNoDataValue = poRasterBand->GetNoDataValue(&bGotNoDataValue);
        }
        else
        {
            dfNoDataValue = poRasterBand->GetNoDataValue(&bGotNoDataValue);
            bGotNoDataValue = bGotNoDataValue && !std::isnan(dfNoDataValue);

            ComputeFloatNoDataValue(eDataType, dfNoDataValue, bGotNoDataValue,
                                    fNoDataValue, bGotFloatNoDataValue);

            ComputeFloat16NoDataValue(eDataType, dfNoDataValue, bGotNoDataValue,
                                      hfNoDataValue, bGotFloat16NoDataValue);
        }
    }
};

/************************************************************************/
/*                           ARE_REAL_EQUAL()                           */
/************************************************************************/

inline bool ARE_REAL_EQUAL(GFloat16 dfVal1, GFloat16 dfVal2, int ulp = 2)
{
    using std::abs;
    return dfVal1 == dfVal2 || /* Should cover infinity */
           abs(dfVal1 - dfVal2) < cpl::NumericLimits<GFloat16>::epsilon() *
                                      abs(dfVal1 + dfVal2) * ulp;
}

/************************************************************************/
/*                            GetHistogram()                            */
/************************************************************************/

/**
 * \brief Compute raster histogram.
 *
 * Note that the bucket size is (dfMax-dfMin) / nBuckets.
 *
 * For example to compute a simple 256 entry histogram of eight bit data,
 * the following would be suitable.  The unusual bounds are to ensure that
 * bucket boundaries don't fall right on integer values causing possible errors
 * due to rounding after scaling.
\code{.cpp}
    GUIntBig anHistogram[256];

    poBand->GetHistogram( -0.5, 255.5, 256, anHistogram, FALSE, FALSE,
                          GDALDummyProgress, nullptr );
\endcode
 *
 * Note that setting bApproxOK will generally result in a subsampling of the
 * file, and will utilize overviews if available.  It should generally
 * produce a representative histogram for the data that is suitable for use
 * in generating histogram based luts for instance.  Generally bApproxOK is
 * much faster than an exactly computed histogram.
 *
 * This method is the same as the C functions GDALGetRasterHistogram() and
 * GDALGetRasterHistogramEx().
 *
 * @param dfMin the lower bound of the histogram.
 * @param dfMax the upper bound of the histogram.
 * @param nBuckets the number of buckets in panHistogram.
 * @param panHistogram array into which the histogram totals are placed.
 * @param bIncludeOutOfRange if TRUE values below the histogram range will
 * mapped into panHistogram[0], and values above will be mapped into
 * panHistogram[nBuckets-1] otherwise out of range values are discarded.
 * @param bApproxOK TRUE if an approximate, or incomplete histogram OK.
 * @param pfnProgress function to report progress to completion.
 * @param pProgressData application data to pass to pfnProgress.
 *
 * @return CE_None on success, or CE_Failure if something goes wrong.
 */

CPLErr GDALRasterBand::GetHistogram(double dfMin, double dfMax, int nBuckets,
                                    GUIntBig *panHistogram,
                                    int bIncludeOutOfRange, int bApproxOK,
                                    GDALProgressFunc pfnProgress,
                                    void *pProgressData)

{
    CPLAssert(nullptr != panHistogram);

    if (pfnProgress == nullptr)
        pfnProgress = GDALDummyProgress;

    /* -------------------------------------------------------------------- */
    /*      If we have overviews, use them for the histogram.               */
    /* -------------------------------------------------------------------- */
    if (bApproxOK && GetOverviewCount() > 0 && !HasArbitraryOverviews())
    {
        // FIXME: should we use the most reduced overview here or use some
        // minimum number of samples like GDALRasterBand::ComputeStatistics()
        // does?
        GDALRasterBand *poBestOverview = GetRasterSampleOverview(0);

        if (poBestOverview != this)
        {
            return poBestOverview->GetHistogram(
                dfMin, dfMax, nBuckets, panHistogram, bIncludeOutOfRange,
                bApproxOK, pfnProgress, pProgressData);
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Read actual data and build histogram.                           */
    /* -------------------------------------------------------------------- */
    if (!pfnProgress(0.0, "Compute Histogram", pProgressData))
    {
        ReportError(CE_Failure, CPLE_UserInterrupt, "User terminated");
        return CE_Failure;
    }

    // Written this way to deal with NaN
    if (!(dfMax > dfMin))
    {
        ReportError(CE_Failure, CPLE_IllegalArg,
                    "dfMax should be strictly greater than dfMin");
        return CE_Failure;
    }

    GDALRasterIOExtraArg sExtraArg;
    INIT_RASTERIO_EXTRA_ARG(sExtraArg);

    const double dfScale = nBuckets / (dfMax - dfMin);
    if (dfScale == 0 || !std::isfinite(dfScale))
    {
        ReportError(CE_Failure, CPLE_IllegalArg,
                    "dfMin and dfMax should be finite values such that "
                    "nBuckets / (dfMax - dfMin) is non-zero");
        return CE_Failure;
    }
    memset(panHistogram, 0, sizeof(GUIntBig) * nBuckets);

    GDALNoDataValues sNoDataValues(this, eDataType);
    GDALRasterBand *poMaskBand = nullptr;
    if (!sNoDataValues.bGotNoDataValue)
    {
        const int l_nMaskFlags = GetMaskFlags();
        if (l_nMaskFlags != GMF_ALL_VALID &&
            GetColorInterpretation() != GCI_AlphaBand)
        {
            poMaskBand = GetMaskBand();
        }
    }

    bool bSignedByte = false;
    if (eDataType == GDT_UInt8)
    {
        EnablePixelTypeSignedByteWarning(false);
        const char *pszPixelType =
            GetMetadataItem("PIXELTYPE", GDAL_MDD_IMAGE_STRUCTURE);
        EnablePixelTypeSignedByteWarning(true);
        bSignedByte =
            pszPixelType != nullptr && EQUAL(pszPixelType, "SIGNEDBYTE");
    }

    if (bApproxOK && HasArbitraryOverviews())
    {
        /* --------------------------------------------------------------------
         */
        /*      Figure out how much the image should be reduced to get an */
        /*      approximate value. */
        /* --------------------------------------------------------------------
         */
        const double dfReduction =
            std::sqrt(static_cast<double>(nRasterXSize) * nRasterYSize /
                      GDALSTAT_APPROX_NUMSAMPLES);

        int nXReduced = nRasterXSize;
        int nYReduced = nRasterYSize;
        if (dfReduction > 1.0)
        {
            nXReduced = static_cast<int>(nRasterXSize / dfReduction);
            nYReduced = static_cast<int>(nRasterYSize / dfReduction);

            // Catch the case of huge resizing ratios here
            if (nXReduced == 0)
                nXReduced = 1;
            if (nYReduced == 0)
                nYReduced = 1;
        }

        void *pData = VSI_MALLOC3_VERBOSE(GDALGetDataTypeSizeBytes(eDataType),
                                          nXReduced, nYReduced);
        if (!pData)
            return CE_Failure;

        const CPLErr eErr =
            IRasterIO(GF_Read, 0, 0, nRasterXSize, nRasterYSize, pData,
                      nXReduced, nYReduced, eDataType, 0, 0, &sExtraArg);
        if (eErr != CE_None)
        {
            CPLFree(pData);
            return eErr;
        }

        GByte *pabyMaskData = nullptr;
        if (poMaskBand)
        {
            pabyMaskData =
                static_cast<GByte *>(VSI_MALLOC2_VERBOSE(nXReduced, nYReduced));
            if (!pabyMaskData)
            {
                CPLFree(pData);
                return CE_Failure;
            }

            if (poMaskBand->RasterIO(GF_Read, 0, 0, nRasterXSize, nRasterYSize,
                                     pabyMaskData, nXReduced, nYReduced,
                                     GDT_UInt8, 0, 0, nullptr) != CE_None)
            {
                CPLFree(pData);
                CPLFree(pabyMaskData);
                return CE_Failure;
            }
        }

        // This isn't the fastest way to do this, but is easier for now.
        for (int iY = 0; iY < nYReduced; iY++)
        {
            for (int iX = 0; iX < nXReduced; iX++)
            {
                const int iOffset = iX + iY * nXReduced;
                double dfValue = 0.0;

                if (pabyMaskData && pabyMaskData[iOffset] == 0)
                    continue;

                switch (eDataType)
                {
                    case GDT_UInt8:
                    {
                        if (bSignedByte)
                            dfValue =
                                static_cast<signed char *>(pData)[iOffset];
                        else
                            dfValue = static_cast<GByte *>(pData)[iOffset];
                        break;
                    }
                    case GDT_Int8:
                        dfValue = static_cast<GInt8 *>(pData)[iOffset];
                        break;
                    case GDT_UInt16:
                        dfValue = static_cast<GUInt16 *>(pData)[iOffset];
                        break;
                    case GDT_Int16:
                        dfValue = static_cast<GInt16 *>(pData)[iOffset];
                        break;
                    case GDT_UInt32:
                        dfValue = static_cast<GUInt32 *>(pData)[iOffset];
                        break;
                    case GDT_Int32:
                        dfValue = static_cast<GInt32 *>(pData)[iOffset];
                        break;
                    case GDT_UInt64:
                        dfValue = static_cast<double>(
                            static_cast<GUInt64 *>(pData)[iOffset]);
                        break;
                    case GDT_Int64:
                        dfValue = static_cast<double>(
                            static_cast<GInt64 *>(pData)[iOffset]);
                        break;
                    case GDT_Float16:
                    {
                        using namespace std;
                        const GFloat16 hfValue =
                            static_cast<GFloat16 *>(pData)[iOffset];
                        if (isnan(hfValue) ||
                            (sNoDataValues.bGotFloat16NoDataValue &&
                             ARE_REAL_EQUAL(hfValue,
                                            sNoDataValues.hfNoDataValue)))
                            continue;
                        dfValue = hfValue;
                        break;
                    }
                    case GDT_Float32:
                    {
                        const float fValue =
                            static_cast<float *>(pData)[iOffset];
                        if (std::isnan(fValue) ||
                            (sNoDataValues.bGotFloatNoDataValue &&
                             ARE_REAL_EQUAL(fValue,
                                            sNoDataValues.fNoDataValue)))
                            continue;
                        dfValue = double(fValue);
                        break;
                    }
                    case GDT_Float64:
                        dfValue = static_cast<double *>(pData)[iOffset];
                        if (std::isnan(dfValue))
                            continue;
                        break;
                    case GDT_CInt16:
                    {
                        const double dfReal =
                            static_cast<GInt16 *>(pData)[iOffset * 2];
                        const double dfImag =
                            static_cast<GInt16 *>(pData)[iOffset * 2 + 1];
                        if (std::isnan(dfReal) || std::isnan(dfImag))
                            continue;
                        dfValue = std::sqrt(dfReal * dfReal + dfImag * dfImag);
                    }
                    break;
                    case GDT_CInt32:
                    {
                        const double dfReal =
                            static_cast<GInt32 *>(pData)[iOffset * 2];
                        const double dfImag =
                            static_cast<GInt32 *>(pData)[iOffset * 2 + 1];
                        if (std::isnan(dfReal) || std::isnan(dfImag))
                            continue;
                        dfValue = std::sqrt(dfReal * dfReal + dfImag * dfImag);
                    }
                    break;
                    case GDT_CFloat16:
                    {
                        const double dfReal =
                            static_cast<GFloat16 *>(pData)[iOffset * 2];
                        const double dfImag =
                            static_cast<GFloat16 *>(pData)[iOffset * 2 + 1];
                        if (std::isnan(dfReal) || std::isnan(dfImag))
                            continue;
                        dfValue = std::sqrt(dfReal * dfReal + dfImag * dfImag);
                        break;
                    }
                    case GDT_CFloat32:
                    {
                        const double dfReal =
                            double(static_cast<float *>(pData)[iOffset * 2]);
                        const double dfImag = double(
                            static_cast<float *>(pData)[iOffset * 2 + 1]);
                        if (std::isnan(dfReal) || std::isnan(dfImag))
                            continue;
                        dfValue = std::sqrt(dfReal * dfReal + dfImag * dfImag);
                        break;
                    }
                    case GDT_CFloat64:
                    {
                        const double dfReal =
                            static_cast<double *>(pData)[iOffset * 2];
                        const double dfImag =
                            static_cast<double *>(pData)[iOffset * 2 + 1];
                        if (std::isnan(dfReal) || std::isnan(dfImag))
                            continue;
                        dfValue = std::sqrt(dfReal * dfReal + dfImag * dfImag);
                        break;
                    }
                    case GDT_Unknown:
                    case GDT_TypeCount:
                        CPLAssert(false);
                }

                if (eDataType != GDT_Float16 && eDataType != GDT_Float32 &&
                    sNoDataValues.bGotNoDataValue &&
                    (GDALDataTypeIsInteger(eDataType)
                         ? dfValue == sNoDataValues.dfNoDataValue
                         : ARE_REAL_EQUAL(dfValue,
                                          sNoDataValues.dfNoDataValue)))
                    continue;

                // Given that dfValue and dfMin are not NaN, and dfScale > 0 and
                // finite, the result of the multiplication cannot be NaN
                const double dfIndex = std::floor((dfValue - dfMin) * dfScale);

                if (dfIndex < 0)
                {
                    if (bIncludeOutOfRange)
                        panHistogram[0]++;
                }
                else if (dfIndex >= nBuckets)
                {
                    if (bIncludeOutOfRange)
                        ++panHistogram[nBuckets - 1];
                }
                else
                {
                    ++panHistogram[static_cast<int>(dfIndex)];
                }
            }
        }

        CPLFree(pData);
        CPLFree(pabyMaskData);
    }
    else  // No arbitrary overviews.
    {
        if (!InitBlockInfo())
            return CE_Failure;

        /* --------------------------------------------------------------------
         */
        /*      Figure out the ratio of blocks we will read to get an */
        /*      approximate value. */
        /* --------------------------------------------------------------------
         */

        int nSampleRate = 1;
        if (bApproxOK)
        {
            nSampleRate = static_cast<int>(
                std::max(1.0, std::sqrt(static_cast<double>(nBlocksPerRow) *
                                        nBlocksPerColumn)));
            // We want to avoid probing only the first column of blocks for
            // a square shaped raster, because it is not unlikely that it may
            // be padding only (#6378).
            if (nSampleRate == nBlocksPerRow && nBlocksPerRow > 1)
                nSampleRate += 1;
        }

        GByte *pabyMaskData = nullptr;
        if (poMaskBand)
        {
            pabyMaskData = static_cast<GByte *>(
                VSI_MALLOC2_VERBOSE(nBlockXSize, nBlockYSize));
            if (!pabyMaskData)
            {
                return CE_Failure;
            }
        }

        /* --------------------------------------------------------------------
         */
        /*      Read the blocks, and add to histogram. */
        /* --------------------------------------------------------------------
         */
        for (GIntBig iSampleBlock = 0;
             iSampleBlock <
             static_cast<GIntBig>(nBlocksPerRow) * nBlocksPerColumn;
             iSampleBlock += nSampleRate)
        {
            if (!pfnProgress(
                    static_cast<double>(iSampleBlock) /
                        (static_cast<double>(nBlocksPerRow) * nBlocksPerColumn),
                    "Compute Histogram", pProgressData))
            {
                CPLFree(pabyMaskData);
                return CE_Failure;
            }

            const int iYBlock = static_cast<int>(iSampleBlock / nBlocksPerRow);
            const int iXBlock = static_cast<int>(iSampleBlock % nBlocksPerRow);

            int nXCheck = 0, nYCheck = 0;
            GetActualBlockSize(iXBlock, iYBlock, &nXCheck, &nYCheck);

            if (poMaskBand &&
                poMaskBand->RasterIO(GF_Read, iXBlock * nBlockXSize,
                                     iYBlock * nBlockYSize, nXCheck, nYCheck,
                                     pabyMaskData, nXCheck, nYCheck, GDT_UInt8,
                                     0, nBlockXSize, nullptr) != CE_None)
            {
                CPLFree(pabyMaskData);
                return CE_Failure;
            }

            GDALRasterBlock *poBlock = GetLockedBlockRef(iXBlock, iYBlock);
            if (poBlock == nullptr)
            {
                CPLFree(pabyMaskData);
                return CE_Failure;
            }

            void *pData = poBlock->GetDataRef();

            // this is a special case for a common situation.
            if (eDataType == GDT_UInt8 && !bSignedByte && dfScale == 1.0 &&
                (dfMin >= -0.5 && dfMin <= 0.5) && nYCheck == nBlockYSize &&
                nXCheck == nBlockXSize && nBuckets == 256)
            {
                const GPtrDiff_t nPixels =
                    static_cast<GPtrDiff_t>(nXCheck) * nYCheck;
                GByte *pabyData = static_cast<GByte *>(pData);

                for (GPtrDiff_t i = 0; i < nPixels; i++)
                {
                    if (pabyMaskData && pabyMaskData[i] == 0)
                        continue;
                    if (!(sNoDataValues.bGotNoDataValue &&
                          (pabyData[i] ==
                           static_cast<GByte>(sNoDataValues.dfNoDataValue))))
                    {
                        panHistogram[pabyData[i]]++;
                    }
                }

                poBlock->DropLock();
                continue;  // To next sample block.
            }

            // This isn't the fastest way to do this, but is easier for now.
            for (int iY = 0; iY < nYCheck; iY++)
            {
                for (int iX = 0; iX < nXCheck; iX++)
                {
                    const GPtrDiff_t iOffset =
                        iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;

                    if (pabyMaskData && pabyMaskData[iOffset] == 0)
                        continue;

                    double dfValue = 0.0;

                    switch (eDataType)
                    {
                        case GDT_UInt8:
                        {
                            if (bSignedByte)
                                dfValue =
                                    static_cast<signed char *>(pData)[iOffset];
                            else
                                dfValue = static_cast<GByte *>(pData)[iOffset];
                            break;
                        }
                        case GDT_Int8:
                            dfValue = static_cast<GInt8 *>(pData)[iOffset];
                            break;
                        case GDT_UInt16:
                            dfValue = static_cast<GUInt16 *>(pData)[iOffset];
                            break;
                        case GDT_Int16:
                            dfValue = static_cast<GInt16 *>(pData)[iOffset];
                            break;
                        case GDT_UInt32:
                            dfValue = static_cast<GUInt32 *>(pData)[iOffset];
                            break;
                        case GDT_Int32:
                            dfValue = static_cast<GInt32 *>(pData)[iOffset];
                            break;
                        case GDT_UInt64:
                            dfValue = static_cast<double>(
                                static_cast<GUInt64 *>(pData)[iOffset]);
                            break;
                        case GDT_Int64:
                            dfValue = static_cast<double>(
                                static_cast<GInt64 *>(pData)[iOffset]);
                            break;
                        case GDT_Float16:
                        {
                            using namespace std;
                            const GFloat16 hfValue =
                                static_cast<GFloat16 *>(pData)[iOffset];
                            if (isnan(hfValue) ||
                                (sNoDataValues.bGotFloat16NoDataValue &&
                                 ARE_REAL_EQUAL(hfValue,
                                                sNoDataValues.hfNoDataValue)))
                                continue;
                            dfValue = hfValue;
                            break;
                        }
                        case GDT_Float32:
                        {
                            const float fValue =
                                static_cast<float *>(pData)[iOffset];
                            if (std::isnan(fValue) ||
                                (sNoDataValues.bGotFloatNoDataValue &&
                                 ARE_REAL_EQUAL(fValue,
                                                sNoDataValues.fNoDataValue)))
                                continue;
                            dfValue = double(fValue);
                            break;
                        }
                        case GDT_Float64:
                            dfValue = static_cast<double *>(pData)[iOffset];
                            if (std::isnan(dfValue))
                                continue;
                            break;
                        case GDT_CInt16:
                        {
                            double dfReal =
                                static_cast<GInt16 *>(pData)[iOffset * 2];
                            double dfImag =
                                static_cast<GInt16 *>(pData)[iOffset * 2 + 1];
                            dfValue =
                                std::sqrt(dfReal * dfReal + dfImag * dfImag);
                            break;
                        }
                        case GDT_CInt32:
                        {
                            double dfReal =
                                static_cast<GInt32 *>(pData)[iOffset * 2];
                            double dfImag =
                                static_cast<GInt32 *>(pData)[iOffset * 2 + 1];
                            dfValue =
                                std::sqrt(dfReal * dfReal + dfImag * dfImag);
                            break;
                        }
                        case GDT_CFloat16:
                        {
                            double dfReal =
                                static_cast<GFloat16 *>(pData)[iOffset * 2];
                            double dfImag =
                                static_cast<GFloat16 *>(pData)[iOffset * 2 + 1];
                            if (std::isnan(dfReal) || std::isnan(dfImag))
                                continue;
                            dfValue =
                                std::sqrt(dfReal * dfReal + dfImag * dfImag);
                            break;
                        }
                        case GDT_CFloat32:
                        {
                            double dfReal = double(
                                static_cast<float *>(pData)[iOffset * 2]);
                            double dfImag = double(
                                static_cast<float *>(pData)[iOffset * 2 + 1]);
                            if (std::isnan(dfReal) || std::isnan(dfImag))
                                continue;
                            dfValue =
                                std::sqrt(dfReal * dfReal + dfImag * dfImag);
                            break;
                        }
                        case GDT_CFloat64:
                        {
                            double dfReal =
                                static_cast<double *>(pData)[iOffset * 2];
                            double dfImag =
                                static_cast<double *>(pData)[iOffset * 2 + 1];
                            if (std::isnan(dfReal) || std::isnan(dfImag))
                                continue;
                            dfValue =
                                std::sqrt(dfReal * dfReal + dfImag * dfImag);
                            break;
                        }
                        case GDT_Unknown:
                        case GDT_TypeCount:
                            CPLAssert(false);
                            CPLFree(pabyMaskData);
                            return CE_Failure;
                    }

                    if (eDataType != GDT_Float16 && eDataType != GDT_Float32 &&
                        sNoDataValues.bGotNoDataValue &&
                        (GDALDataTypeIsInteger(eDataType)
                             ? dfValue == sNoDataValues.dfNoDataValue
                             : ARE_REAL_EQUAL(dfValue,
                                              sNoDataValues.dfNoDataValue)))
                        continue;

                    // Given that dfValue and dfMin are not NaN, and dfScale > 0
                    // and finite, the result of the multiplication cannot be
                    // NaN
                    const double dfIndex =
                        std::floor((dfValue - dfMin) * dfScale);

                    if (dfIndex < 0)
                    {
                        if (bIncludeOutOfRange)
                            panHistogram[0]++;
                    }
                    else if (dfIndex >= nBuckets)
                    {
                        if (bIncludeOutOfRange)
                            ++panHistogram[nBuckets - 1];
                    }
                    else
                    {
                        ++panHistogram[static_cast<int>(dfIndex)];
                    }
                }
            }

            poBlock->DropLock();
        }

        CPLFree(pabyMaskData);
    }

    pfnProgress(1.0, "Compute Histogram", pProgressData);

    return CE_None;
}

/************************************************************************/
/*                       GDALGetRasterHistogram()                       */
/************************************************************************/

/**
 * \brief Compute raster histogram.
 *
 * Use GDALGetRasterHistogramEx() instead to get correct counts for values
 * exceeding 2 billion.
 *
 * @see GDALRasterBand::GetHistogram()
 * @see GDALGetRasterHistogramEx()
 */

CPLErr CPL_STDCALL GDALGetRasterHistogram(GDALRasterBandH hBand, double dfMin,
                                          double dfMax, int nBuckets,
                                          int *panHistogram,
                                          int bIncludeOutOfRange, int bApproxOK,
                                          GDALProgressFunc pfnProgress,
                                          void *pProgressData)

{
    VALIDATE_POINTER1(hBand, "GDALGetRasterHistogram", CE_Failure);
    VALIDATE_POINTER1(panHistogram, "GDALGetRasterHistogram", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);

    GUIntBig *panHistogramTemp =
        static_cast<GUIntBig *>(VSIMalloc2(sizeof(GUIntBig), nBuckets));
    if (panHistogramTemp == nullptr)
    {
        poBand->ReportError(CE_Failure, CPLE_OutOfMemory,
                            "Out of memory in GDALGetRasterHistogram().");
        return CE_Failure;
    }

    CPLErr eErr = poBand->GetHistogram(dfMin, dfMax, nBuckets, panHistogramTemp,
                                       bIncludeOutOfRange, bApproxOK,
                                       pfnProgress, pProgressData);

    if (eErr == CE_None)
    {
        for (int i = 0; i < nBuckets; i++)
        {
            if (panHistogramTemp[i] > INT_MAX)
            {
                CPLError(CE_Warning, CPLE_AppDefined,
                         "Count for bucket %d, which is " CPL_FRMT_GUIB
                         " exceeds maximum 32 bit value",
                         i, panHistogramTemp[i]);
                panHistogram[i] = INT_MAX;
            }
            else
            {
                panHistogram[i] = static_cast<int>(panHistogramTemp[i]);
            }
        }
    }

    CPLFree(panHistogramTemp);

    return eErr;
}

/************************************************************************/
/*                      GDALGetRasterHistogramEx()                      */
/************************************************************************/

/**
 * \brief Compute raster histogram.
 *
 * @see GDALRasterBand::GetHistogram()
 *
 */

CPLErr CPL_STDCALL GDALGetRasterHistogramEx(
    GDALRasterBandH hBand, double dfMin, double dfMax, int nBuckets,
    GUIntBig *panHistogram, int bIncludeOutOfRange, int bApproxOK,
    GDALProgressFunc pfnProgress, void *pProgressData)

{
    VALIDATE_POINTER1(hBand, "GDALGetRasterHistogramEx", CE_Failure);
    VALIDATE_POINTER1(panHistogram, "GDALGetRasterHistogramEx", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);

    return poBand->GetHistogram(dfMin, dfMax, nBuckets, panHistogram,
                                bIncludeOutOfRange, bApproxOK, pfnProgress,
                                pProgressData);
}

/************************************************************************/
/*                        GetDefaultHistogram()                         */
/************************************************************************/

/**
 * \brief Fetch default raster histogram.
 *
 * The default method in GDALRasterBand will compute a default histogram. This
 * method is overridden by derived classes (such as GDALPamRasterBand,
 * VRTDataset, HFADataset...) that may be able to fetch efficiently an already
 * stored histogram.
 *
 * This method is the same as the C functions GDALGetDefaultHistogram() and
 * GDALGetDefaultHistogramEx().
 *
 * @param pdfMin pointer to double value that will contain the lower bound of
 * the histogram.
 * @param pdfMax pointer to double value that will contain the upper bound of
 * the histogram.
 * @param pnBuckets pointer to int value that will contain the number of buckets
 * in *ppanHistogram.
 * @param ppanHistogram pointer to array into which the histogram totals are
 * placed. To be freed with VSIFree
 * @param bForce TRUE to force the computation. If FALSE and no default
 * histogram is available, the method will return CE_Warning
 * @param pfnProgress function to report progress to completion.
 * @param pProgressData application data to pass to pfnProgress.
 *
 * @return CE_None on success, CE_Failure if something goes wrong, or
 * CE_Warning if no default histogram is available.
 */

CPLErr GDALRasterBand::GetDefaultHistogram(double *pdfMin, double *pdfMax,
                                           int *pnBuckets,
                                           GUIntBig **ppanHistogram, int bForce,
                                           GDALProgressFunc pfnProgress,
                                           void *pProgressData)

{
    CPLAssert(nullptr != pnBuckets);
    CPLAssert(nullptr != ppanHistogram);
    CPLAssert(nullptr != pdfMin);
    CPLAssert(nullptr != pdfMax);

    *pnBuckets = 0;
    *ppanHistogram = nullptr;

    if (!bForce)
        return CE_Warning;

    int nBuckets = 256;

    bool bSignedByte = false;
    if (eDataType == GDT_UInt8)
    {
        EnablePixelTypeSignedByteWarning(false);
        const char *pszPixelType =
            GetMetadataItem("PIXELTYPE", GDAL_MDD_IMAGE_STRUCTURE);
        EnablePixelTypeSignedByteWarning(true);
        bSignedByte =
            pszPixelType != nullptr && EQUAL(pszPixelType, "SIGNEDBYTE");
    }

    if (GetRasterDataType() == GDT_UInt8 && !bSignedByte)
    {
        *pdfMin = -0.5;
        *pdfMax = 255.5;
    }
    else if (GetRasterDataType() == GDT_Int8)
    {
        *pdfMin = -128 - 0.5;
        *pdfMax = 127 + 0.5;
    }
    else
    {

        const CPLErr eErr =
            GetStatistics(TRUE, TRUE, pdfMin, pdfMax, nullptr, nullptr);
        if (eErr != CE_None)
            return eErr;
        if (*pdfMin == *pdfMax)
        {
            nBuckets = 1;
            *pdfMin -= 0.5;
            *pdfMax += 0.5;
        }
        else
        {
            const double dfHalfBucket =
                (*pdfMax - *pdfMin) / (2 * (nBuckets - 1));
            *pdfMin -= dfHalfBucket;
            *pdfMax += dfHalfBucket;
        }
    }

    *ppanHistogram =
        static_cast<GUIntBig *>(VSICalloc(sizeof(GUIntBig), nBuckets));
    if (*ppanHistogram == nullptr)
    {
        ReportError(CE_Failure, CPLE_OutOfMemory,
                    "Out of memory in GetDefaultHistogram().");
        return CE_Failure;
    }

    *pnBuckets = nBuckets;
    CPLErr eErr = GetHistogram(*pdfMin, *pdfMax, *pnBuckets, *ppanHistogram,
                               TRUE, FALSE, pfnProgress, pProgressData);
    if (eErr != CE_None)
    {
        *pnBuckets = 0;
    }
    return eErr;
}

/************************************************************************/
/*                      GDALGetDefaultHistogram()                       */
/************************************************************************/

/**
 * \brief Fetch default raster histogram.
 *
 * Use GDALGetRasterHistogramEx() instead to get correct counts for values
 * exceeding 2 billion.
 *
 * @see GDALRasterBand::GDALGetDefaultHistogram()
 * @see GDALGetRasterHistogramEx()
 */

CPLErr CPL_STDCALL GDALGetDefaultHistogram(GDALRasterBandH hBand,
                                           double *pdfMin, double *pdfMax,
                                           int *pnBuckets, int **ppanHistogram,
                                           int bForce,
                                           GDALProgressFunc pfnProgress,
                                           void *pProgressData)

{
    VALIDATE_POINTER1(hBand, "GDALGetDefaultHistogram", CE_Failure);
    VALIDATE_POINTER1(pdfMin, "GDALGetDefaultHistogram", CE_Failure);
    VALIDATE_POINTER1(pdfMax, "GDALGetDefaultHistogram", CE_Failure);
    VALIDATE_POINTER1(pnBuckets, "GDALGetDefaultHistogram", CE_Failure);
    VALIDATE_POINTER1(ppanHistogram, "GDALGetDefaultHistogram", CE_Failure);

    GDALRasterBand *const poBand = GDALRasterBand::FromHandle(hBand);
    GUIntBig *panHistogramTemp = nullptr;
    CPLErr eErr = poBand->GetDefaultHistogram(pdfMin, pdfMax, pnBuckets,
                                              &panHistogramTemp, bForce,
                                              pfnProgress, pProgressData);
    if (eErr == CE_None)
    {
        const int nBuckets = *pnBuckets;
        *ppanHistogram = static_cast<int *>(VSIMalloc2(sizeof(int), nBuckets));
        if (*ppanHistogram == nullptr)
        {
            poBand->ReportError(CE_Failure, CPLE_OutOfMemory,
                                "Out of memory in GDALGetDefaultHistogram().");
            VSIFree(panHistogramTemp);
            return CE_Failure;
        }

        for (int i = 0; i < nBuckets; ++i)
        {
            if (panHistogramTemp[i] > INT_MAX)
            {
                CPLError(CE_Warning, CPLE_AppDefined,
                         "Count for bucket %d, which is " CPL_FRMT_GUIB
                         " exceeds maximum 32 bit value",
                         i, panHistogramTemp[i]);
                (*ppanHistogram)[i] = INT_MAX;
            }
            else
            {
                (*ppanHistogram)[i] = static_cast<int>(panHistogramTemp[i]);
            }
        }

        CPLFree(panHistogramTemp);
    }
    else
    {
        *ppanHistogram = nullptr;
    }

    return eErr;
}

/************************************************************************/
/*                     GDALGetDefaultHistogramEx()                      */
/************************************************************************/

/**
 * \brief Fetch default raster histogram.
 *
 * @see GDALRasterBand::GetDefaultHistogram()
 *
 */

CPLErr CPL_STDCALL
GDALGetDefaultHistogramEx(GDALRasterBandH hBand, double *pdfMin, double *pdfMax,
                          int *pnBuckets, GUIntBig **ppanHistogram, int bForce,
                          GDALProgressFunc pfnProgress, void *pProgressData)

{
    VALIDATE_POINTER1(hBand, "GDALGetDefaultHistogram", CE_Failure);
    VALIDATE_POINTER1(pdfMin, "GDALGetDefaultHistogram", CE_Failure);
    VALIDATE_POINTER1(pdfMax, "GDALGetDefaultHistogram", CE_Failure);
    VALIDATE_POINTER1(pnBuckets, "GDALGetDefaultHistogram", CE_Failure);
    VALIDATE_POINTER1(ppanHistogram, "GDALGetDefaultHistogram", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);
    return poBand->GetDefaultHistogram(pdfMin, pdfMax, pnBuckets, ppanHistogram,
                                       bForce, pfnProgress, pProgressData);
}

/************************************************************************/
/*                           GetStatistics()                            */
/************************************************************************/

/**
 * \brief Fetch image statistics.
 *
 * Returns the minimum, maximum, mean and standard deviation of all
 * pixel values in this band.  If approximate statistics are sufficient,
 * the bApproxOK flag can be set to true in which case overviews, or a
 * subset of image tiles may be used in computing the statistics.
 *
 * If bForce is FALSE results will only be returned if it can be done
 * quickly (i.e. without scanning the image, typically by using pre-existing
 * STATISTICS_xxx metadata items). If bForce is FALSE and results cannot be
 * returned efficiently, the method will return CE_Warning but no warning will
 * be issued. This is a non-standard use of the CE_Warning return value
 * to indicate "nothing done".
 *
 * If bForce is TRUE, and results are quickly available without scanning the
 * image, they will be used. If bForce is TRUE and results are not quickly
 * available, GetStatistics() forwards the computation to ComputeStatistics(),
 * which will scan the image.
 *
 * To always force recomputation of statistics, use ComputeStatistics() instead
 * of this method.
 *
 * Note that file formats using PAM (Persistent Auxiliary Metadata) services
 * will generally cache statistics in the .pam file allowing fast fetch
 * after the first request.
 *
 * This method is the same as the C function GDALGetRasterStatistics().
 *
 * @param bApproxOK If TRUE statistics may be computed based on overviews
 * or a subset of all tiles.
 *
 * @param bForce If FALSE statistics will only be returned if it can
 * be done without rescanning the image. If TRUE, statistics computation will
 * be forced if pre-existing values are not quickly available.
 *
 * @param pdfMin Location into which to load image minimum (may be NULL).
 *
 * @param pdfMax Location into which to load image maximum (may be NULL).-
 *
 * @param pdfMean Location into which to load image mean (may be NULL).
 *
 * @param pdfStdDev Location into which to load image standard deviation
 * (may be NULL).
 *
 * @return CE_None on success, CE_Warning if no values returned,
 * CE_Failure if an error occurs.
 */

CPLErr GDALRasterBand::GetStatistics(int bApproxOK, int bForce, double *pdfMin,
                                     double *pdfMax, double *pdfMean,
                                     double *pdfStdDev)

{
    /* -------------------------------------------------------------------- */
    /*      Do we already have metadata items for the requested values?     */
    /* -------------------------------------------------------------------- */
    if ((pdfMin == nullptr ||
         GetMetadataItem("STATISTICS_MINIMUM") != nullptr) &&
        (pdfMax == nullptr ||
         GetMetadataItem("STATISTICS_MAXIMUM") != nullptr) &&
        (pdfMean == nullptr || GetMetadataItem("STATISTICS_MEAN") != nullptr) &&
        (pdfStdDev == nullptr ||
         GetMetadataItem("STATISTICS_STDDEV") != nullptr))
    {
        if (!(GetMetadataItem("STATISTICS_APPROXIMATE") && !bApproxOK))
        {
            if (pdfMin != nullptr)
                *pdfMin = CPLAtofM(GetMetadataItem("STATISTICS_MINIMUM"));
            if (pdfMax != nullptr)
                *pdfMax = CPLAtofM(GetMetadataItem("STATISTICS_MAXIMUM"));
            if (pdfMean != nullptr)
                *pdfMean = CPLAtofM(GetMetadataItem("STATISTICS_MEAN"));
            if (pdfStdDev != nullptr)
                *pdfStdDev = CPLAtofM(GetMetadataItem("STATISTICS_STDDEV"));

            return CE_None;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Does the driver already know the min/max?                       */
    /* -------------------------------------------------------------------- */
    if (bApproxOK && pdfMean == nullptr && pdfStdDev == nullptr)
    {
        int bSuccessMin = FALSE;
        int bSuccessMax = FALSE;

        const double dfMin = GetMinimum(&bSuccessMin);
        const double dfMax = GetMaximum(&bSuccessMax);

        if (bSuccessMin && bSuccessMax)
        {
            if (pdfMin != nullptr)
                *pdfMin = dfMin;
            if (pdfMax != nullptr)
                *pdfMax = dfMax;
            return CE_None;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Either return without results, or force computation.            */
    /* -------------------------------------------------------------------- */
    if (!bForce)
        return CE_Warning;
    else
        return ComputeStatistics(bApproxOK, pdfMin, pdfMax, pdfMean, pdfStdDev,
                                 GDALDummyProgress, nullptr, nullptr);
}

/************************************************************************/
/*                      GDALGetRasterStatistics()                       */
/************************************************************************/

/**
 * \brief Fetch image statistics.
 *
 * @see GDALRasterBand::GetStatistics()
 */

CPLErr CPL_STDCALL GDALGetRasterStatistics(GDALRasterBandH hBand, int bApproxOK,
                                           int bForce, double *pdfMin,
                                           double *pdfMax, double *pdfMean,
                                           double *pdfStdDev)

{
    VALIDATE_POINTER1(hBand, "GDALGetRasterStatistics", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);
    return poBand->GetStatistics(bApproxOK, bForce, pdfMin, pdfMax, pdfMean,
                                 pdfStdDev);
}

/************************************************************************/
/*                             GDALUInt128                              */
/************************************************************************/

#ifdef HAVE_UINT128_T
class GDALUInt128
{
    __uint128_t val;

    explicit GDALUInt128(__uint128_t valIn) : val(valIn)
    {
    }

  public:
    static GDALUInt128 Mul(GUIntBig first, GUIntBig second)
    {
        // Evaluates to just a single mul on x86_64
        return GDALUInt128(static_cast<__uint128_t>(first) * second);
    }

    GDALUInt128 operator-(const GDALUInt128 &other) const
    {
        return GDALUInt128(val - other.val);
    }

    operator double() const
    {
        return static_cast<double>(val);
    }
};
#else

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

class GDALUInt128
{
    GUIntBig low, high;

    GDALUInt128(GUIntBig lowIn, GUIntBig highIn) : low(lowIn), high(highIn)
    {
    }

  public:
    static GDALUInt128 Mul(GUIntBig first, GUIntBig second)
    {
#if defined(_MSC_VER) && defined(_M_X64)
        GUIntBig highRes;
        GUIntBig lowRes = _umul128(first, second, &highRes);
        return GDALUInt128(lowRes, highRes);
#else
        const GUInt32 firstLow = static_cast<GUInt32>(first);
        const GUInt32 firstHigh = static_cast<GUInt32>(first >> 32);
        const GUInt32 secondLow = static_cast<GUInt32>(second);
        const GUInt32 secondHigh = static_cast<GUInt32>(second >> 32);
        GUIntBig highRes = 0;
        const GUIntBig firstLowSecondHigh =
            static_cast<GUIntBig>(firstLow) * secondHigh;
        const GUIntBig firstHighSecondLow =
            static_cast<GUIntBig>(firstHigh) * secondLow;
        const GUIntBig middleTerm = firstLowSecondHigh + firstHighSecondLow;
        if (middleTerm < firstLowSecondHigh)  // check for overflow
            highRes += static_cast<GUIntBig>(1) << 32;
        const GUIntBig firstLowSecondLow =
            static_cast<GUIntBig>(firstLow) * secondLow;
        GUIntBig lowRes = firstLowSecondLow + (middleTerm << 32);
        if (lowRes < firstLowSecondLow)  // check for overflow
            highRes++;
        highRes +=
            (middleTerm >> 32) + static_cast<GUIntBig>(firstHigh) * secondHigh;
        return GDALUInt128(lowRes, highRes);
#endif
    }

    GDALUInt128 operator-(const GDALUInt128 &other) const
    {
        GUIntBig highRes = high - other.high;
        GUIntBig lowRes = low - other.low;
        if (lowRes > low)  // check for underflow
            --highRes;
        return GDALUInt128(lowRes, highRes);
    }

    operator double() const
    {
        const double twoPow64 = 18446744073709551616.0;
        return high * twoPow64 + low;
    }
};
#endif

/************************************************************************/
/*                     ComputeStatisticsInternal()                      */
/************************************************************************/

// Just to make coverity scan happy w.r.t overflow_before_widen, but otherwise
// not needed.
#define static_cast_for_coverity_scan static_cast

// The rationale for below optimizations is detailed in statistics.txt

// Use with T = GByte or GUInt16 only !
template <class T, bool COMPUTE_OTHER_STATS>
struct ComputeStatisticsInternalGeneric
{
    static void f(int nXCheck, int nBlockXSize, int nYCheck, const T *pData,
                  bool bHasNoData, GUInt32 nNoDataValue, GUInt32 &nMin,
                  GUInt32 &nMax, GUIntBig &nSum, GUIntBig &nSumSquare,
                  GUIntBig &nSampleCount, GUIntBig &nValidCount)
    {
        static_assert(std::is_same_v<T, GByte> || std::is_same_v<T, GUInt16>,
                      "bad type for T");
        if (bHasNoData)
        {
            // General case
            for (int iY = 0; iY < nYCheck; iY++)
            {
                for (int iX = 0; iX < nXCheck; iX++)
                {
                    const GPtrDiff_t iOffset =
                        iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                    const GUInt32 nValue = pData[iOffset];
                    if (nValue == nNoDataValue)
                        continue;
                    if (nValue < nMin)
                        nMin = nValue;
                    if (nValue > nMax)
                        nMax = nValue;
                    if constexpr (COMPUTE_OTHER_STATS)
                    {
                        nValidCount++;
                        nSum += nValue;
                        nSumSquare +=
                            static_cast_for_coverity_scan<GUIntBig>(nValue) *
                            nValue;
                    }
                }
            }
            if constexpr (COMPUTE_OTHER_STATS)
            {
                nSampleCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
            }
        }
        else if (nMin == std::numeric_limits<T>::lowest() &&
                 nMax == std::numeric_limits<T>::max())
        {
            if constexpr (COMPUTE_OTHER_STATS)
            {
                // Optimization when there is no nodata and we know we have already
                // reached the min and max
                for (int iY = 0; iY < nYCheck; iY++)
                {
                    int iX;
                    for (iX = 0; iX + 3 < nXCheck; iX += 4)
                    {
                        const GPtrDiff_t iOffset =
                            iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                        const GUIntBig nValue = pData[iOffset];
                        const GUIntBig nValue2 = pData[iOffset + 1];
                        const GUIntBig nValue3 = pData[iOffset + 2];
                        const GUIntBig nValue4 = pData[iOffset + 3];
                        nSum += nValue;
                        nSumSquare += nValue * nValue;
                        nSum += nValue2;
                        nSumSquare += nValue2 * nValue2;
                        nSum += nValue3;
                        nSumSquare += nValue3 * nValue3;
                        nSum += nValue4;
                        nSumSquare += nValue4 * nValue4;
                    }
                    for (; iX < nXCheck; ++iX)
                    {
                        const GPtrDiff_t iOffset =
                            iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                        const GUIntBig nValue = pData[iOffset];
                        nSum += nValue;
                        nSumSquare += nValue * nValue;
                    }
                }
                nSampleCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
                nValidCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
            }
        }
        else
        {
            for (int iY = 0; iY < nYCheck; iY++)
            {
                int iX;
                for (iX = 0; iX + 1 < nXCheck; iX += 2)
                {
                    const GPtrDiff_t iOffset =
                        iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                    const GUInt32 nValue = pData[iOffset];
                    const GUInt32 nValue2 = pData[iOffset + 1];
                    if (nValue < nValue2)
                    {
                        if (nValue < nMin)
                            nMin = nValue;
                        if (nValue2 > nMax)
                            nMax = nValue2;
                    }
                    else
                    {
                        if (nValue2 < nMin)
                            nMin = nValue2;
                        if (nValue > nMax)
                            nMax = nValue;
                    }
                    if constexpr (COMPUTE_OTHER_STATS)
                    {
                        nSum += nValue;
                        nSumSquare +=
                            static_cast_for_coverity_scan<GUIntBig>(nValue) *
                            nValue;
                        nSum += nValue2;
                        nSumSquare +=
                            static_cast_for_coverity_scan<GUIntBig>(nValue2) *
                            nValue2;
                    }
                }
                if (iX < nXCheck)
                {
                    const GPtrDiff_t iOffset =
                        iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                    const GUInt32 nValue = pData[iOffset];
                    if (nValue < nMin)
                        nMin = nValue;
                    if (nValue > nMax)
                        nMax = nValue;
                    if (COMPUTE_OTHER_STATS)
                    {
                        nSum += nValue;
                        nSumSquare +=
                            static_cast_for_coverity_scan<GUIntBig>(nValue) *
                            nValue;
                    }
                }
            }
            if constexpr (COMPUTE_OTHER_STATS)
            {
                nSampleCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
                nValidCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
            }
        }
    }
};

// Specialization for Byte that is mostly 32 bit friendly as it avoids
// using 64bit accumulators in internal loops. This also slightly helps in
// 64bit mode.
template <bool COMPUTE_OTHER_STATS>
struct ComputeStatisticsInternalGeneric<GByte, COMPUTE_OTHER_STATS>
{
    static void f(int nXCheck, int nBlockXSize, int nYCheck, const GByte *pData,
                  bool bHasNoData, GUInt32 nNoDataValue, GUInt32 &nMin,
                  GUInt32 &nMax, GUIntBig &nSum, GUIntBig &nSumSquare,
                  GUIntBig &nSampleCount, GUIntBig &nValidCount)
    {
        int nOuterLoops = nXCheck / 65536;
        if (nXCheck % 65536)
            nOuterLoops++;

        if (bHasNoData)
        {
            // General case
            for (int iY = 0; iY < nYCheck; iY++)
            {
                int iX = 0;
                for (int k = 0; k < nOuterLoops; k++)
                {
                    int iMax = iX + 65536;
                    if (iMax > nXCheck)
                        iMax = nXCheck;
                    GUInt32 nSum32bit = 0;
                    GUInt32 nSumSquare32bit = 0;
                    GUInt32 nValidCount32bit = 0;
                    GUInt32 nSampleCount32bit = 0;
                    for (; iX < iMax; iX++)
                    {
                        const GPtrDiff_t iOffset =
                            iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                        const GUInt32 nValue = pData[iOffset];

                        nSampleCount32bit++;
                        if (nValue == nNoDataValue)
                            continue;
                        if (nValue < nMin)
                            nMin = nValue;
                        if (nValue > nMax)
                            nMax = nValue;
                        if constexpr (COMPUTE_OTHER_STATS)
                        {
                            nValidCount32bit++;
                            nSum32bit += nValue;
                            nSumSquare32bit += nValue * nValue;
                        }
                    }
                    if constexpr (COMPUTE_OTHER_STATS)
                    {
                        nSampleCount += nSampleCount32bit;
                        nValidCount += nValidCount32bit;
                        nSum += nSum32bit;
                        nSumSquare += nSumSquare32bit;
                    }
                }
            }
        }
        else if (nMin == 0 && nMax == 255)
        {
            if constexpr (COMPUTE_OTHER_STATS)
            {
                // Optimization when there is no nodata and we know we have already
                // reached the min and max
                for (int iY = 0; iY < nYCheck; iY++)
                {
                    int iX = 0;
                    for (int k = 0; k < nOuterLoops; k++)
                    {
                        int iMax = iX + 65536;
                        if (iMax > nXCheck)
                            iMax = nXCheck;
                        GUInt32 nSum32bit = 0;
                        GUInt32 nSumSquare32bit = 0;
                        for (; iX + 3 < iMax; iX += 4)
                        {
                            const GPtrDiff_t iOffset =
                                iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                            const GUInt32 nValue = pData[iOffset];
                            const GUInt32 nValue2 = pData[iOffset + 1];
                            const GUInt32 nValue3 = pData[iOffset + 2];
                            const GUInt32 nValue4 = pData[iOffset + 3];
                            nSum32bit += nValue;
                            nSumSquare32bit += nValue * nValue;
                            nSum32bit += nValue2;
                            nSumSquare32bit += nValue2 * nValue2;
                            nSum32bit += nValue3;
                            nSumSquare32bit += nValue3 * nValue3;
                            nSum32bit += nValue4;
                            nSumSquare32bit += nValue4 * nValue4;
                        }
                        nSum += nSum32bit;
                        nSumSquare += nSumSquare32bit;
                    }
                    for (; iX < nXCheck; ++iX)
                    {
                        const GPtrDiff_t iOffset =
                            iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                        const GUIntBig nValue = pData[iOffset];
                        nSum += nValue;
                        nSumSquare += nValue * nValue;
                    }
                }
                nSampleCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
                nValidCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
            }
        }
        else
        {
            for (int iY = 0; iY < nYCheck; iY++)
            {
                int iX = 0;
                for (int k = 0; k < nOuterLoops; k++)
                {
                    int iMax = iX + 65536;
                    if (iMax > nXCheck)
                        iMax = nXCheck;
                    GUInt32 nSum32bit = 0;
                    GUInt32 nSumSquare32bit = 0;
                    for (; iX + 1 < iMax; iX += 2)
                    {
                        const GPtrDiff_t iOffset =
                            iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                        const GUInt32 nValue = pData[iOffset];
                        const GUInt32 nValue2 = pData[iOffset + 1];
                        if (nValue < nValue2)
                        {
                            if (nValue < nMin)
                                nMin = nValue;
                            if (nValue2 > nMax)
                                nMax = nValue2;
                        }
                        else
                        {
                            if (nValue2 < nMin)
                                nMin = nValue2;
                            if (nValue > nMax)
                                nMax = nValue;
                        }
                        if constexpr (COMPUTE_OTHER_STATS)
                        {
                            nSum32bit += nValue;
                            nSumSquare32bit += nValue * nValue;
                            nSum32bit += nValue2;
                            nSumSquare32bit += nValue2 * nValue2;
                        }
                    }
                    if constexpr (COMPUTE_OTHER_STATS)
                    {
                        nSum += nSum32bit;
                        nSumSquare += nSumSquare32bit;
                    }
                }
                if (iX < nXCheck)
                {
                    const GPtrDiff_t iOffset =
                        iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                    const GUInt32 nValue = pData[iOffset];
                    if (nValue < nMin)
                        nMin = nValue;
                    if (nValue > nMax)
                        nMax = nValue;
                    if constexpr (COMPUTE_OTHER_STATS)
                    {
                        nSum += nValue;
                        nSumSquare +=
                            static_cast_for_coverity_scan<GUIntBig>(nValue) *
                            nValue;
                    }
                }
            }
            if constexpr (COMPUTE_OTHER_STATS)
            {
                nSampleCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
                nValidCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
            }
        }
    }
};

template <class T, bool COMPUTE_OTHER_STATS> struct ComputeStatisticsInternal
{
    static void f(int nXCheck, int nBlockXSize, int nYCheck, const T *pData,
                  bool bHasNoData, GUInt32 nNoDataValue, GUInt32 &nMin,
                  GUInt32 &nMax, GUIntBig &nSum, GUIntBig &nSumSquare,
                  GUIntBig &nSampleCount, GUIntBig &nValidCount)
    {
        ComputeStatisticsInternalGeneric<T, COMPUTE_OTHER_STATS>::f(
            nXCheck, nBlockXSize, nYCheck, pData, bHasNoData, nNoDataValue,
            nMin, nMax, nSum, nSumSquare, nSampleCount, nValidCount);
    }
};

constexpr int ALIGNMENT_AVX2_OPTIM = 32;

#if (defined(__x86_64__) || defined(_M_X64) ||                                 \
     defined(USE_NEON_OPTIMIZATIONS)) &&                                       \
    (defined(__GNUC__) || defined(_MSC_VER))

#include "gdal_avx2_emulation.hpp"

#define ZERO256 GDALmm256_setzero_si256()

template <bool COMPUTE_MIN, bool COMPUTE_MAX, bool COMPUTE_OTHER_STATS>
static void
ComputeStatisticsByteNoNodata(GPtrDiff_t nBlockPixels,
                              // assumed to be aligned on 256 bits
                              const GByte *pData, GUInt32 &nMin, GUInt32 &nMax,
                              GUIntBig &nSum, GUIntBig &nSumSquare,
                              GUIntBig &nSampleCount, GUIntBig &nValidCount)
{
    // 32-byte alignment may not be enforced by linker, so do it at hand
    GByte aby32ByteUnaligned[ALIGNMENT_AVX2_OPTIM + ALIGNMENT_AVX2_OPTIM +
                             ALIGNMENT_AVX2_OPTIM +
                             (COMPUTE_OTHER_STATS
                                  ? ALIGNMENT_AVX2_OPTIM + ALIGNMENT_AVX2_OPTIM
                                  : 0)];
    GByte *paby32ByteAligned =
        aby32ByteUnaligned +
        (ALIGNMENT_AVX2_OPTIM -
         (reinterpret_cast<GUIntptr_t>(aby32ByteUnaligned) %
          ALIGNMENT_AVX2_OPTIM));
    GByte *pabyMin = paby32ByteAligned;
    GByte *pabyMax = paby32ByteAligned + ALIGNMENT_AVX2_OPTIM;
    GUInt32 *panSum = COMPUTE_OTHER_STATS
                          ? reinterpret_cast<GUInt32 *>(
                                paby32ByteAligned + ALIGNMENT_AVX2_OPTIM * 2)
                          : nullptr;
    GUInt32 *panSumSquare =
        COMPUTE_OTHER_STATS ? reinterpret_cast<GUInt32 *>(
                                  paby32ByteAligned + ALIGNMENT_AVX2_OPTIM * 3)
                            : nullptr;

    CPLAssert((reinterpret_cast<uintptr_t>(pData) % ALIGNMENT_AVX2_OPTIM) == 0);

    GPtrDiff_t i = 0;
    // Make sure that sumSquare can fit on uint32
    // * 8 since we can hold 8 sums per vector register
    const int nMaxIterationsPerInnerLoop =
        8 * ((std::numeric_limits<GUInt32>::max() / (255 * 255)) & ~31);
    GPtrDiff_t nOuterLoops = nBlockPixels / nMaxIterationsPerInnerLoop;
    if ((nBlockPixels % nMaxIterationsPerInnerLoop) != 0)
        nOuterLoops++;

    GDALm256i ymm_min =
        GDALmm256_load_si256(reinterpret_cast<const GDALm256i *>(pData + i));
    GDALm256i ymm_max = ymm_min;
    [[maybe_unused]] const auto ymm_mask_8bits = GDALmm256_set1_epi16(0xFF);

    for (GPtrDiff_t k = 0; k < nOuterLoops; k++)
    {
        const auto iMax =
            std::min(nBlockPixels, i + nMaxIterationsPerInnerLoop);

        // holds 4 uint32 sums in [0], [2], [4] and [6]
        [[maybe_unused]] GDALm256i ymm_sum = ZERO256;
        [[maybe_unused]] GDALm256i ymm_sumsquare =
            ZERO256;  // holds 8 uint32 sums
        for (; i + 31 < iMax; i += 32)
        {
            const GDALm256i ymm = GDALmm256_load_si256(
                reinterpret_cast<const GDALm256i *>(pData + i));
            if (COMPUTE_MIN)
            {
                ymm_min = GDALmm256_min_epu8(ymm_min, ymm);
            }
            if (COMPUTE_MAX)
            {
                ymm_max = GDALmm256_max_epu8(ymm_max, ymm);
            }

            if constexpr (COMPUTE_OTHER_STATS)
            {
                // Extract even-8bit values
                const GDALm256i ymm_even =
                    GDALmm256_and_si256(ymm, ymm_mask_8bits);
                // Compute square of those 16 values as 32 bit result
                // and add adjacent pairs
                const GDALm256i ymm_even_square =
                    GDALmm256_madd_epi16(ymm_even, ymm_even);
                // Add to the sumsquare accumulator
                ymm_sumsquare =
                    GDALmm256_add_epi32(ymm_sumsquare, ymm_even_square);

                // Extract odd-8bit values
                const GDALm256i ymm_odd = GDALmm256_srli_epi16(ymm, 8);
                const GDALm256i ymm_odd_square =
                    GDALmm256_madd_epi16(ymm_odd, ymm_odd);
                ymm_sumsquare =
                    GDALmm256_add_epi32(ymm_sumsquare, ymm_odd_square);

                // Now compute the sums
                ymm_sum = GDALmm256_add_epi32(ymm_sum,
                                              GDALmm256_sad_epu8(ymm, ZERO256));
            }
        }

        if constexpr (COMPUTE_OTHER_STATS)
        {
            GDALmm256_store_si256(reinterpret_cast<GDALm256i *>(panSum),
                                  ymm_sum);
            GDALmm256_store_si256(reinterpret_cast<GDALm256i *>(panSumSquare),
                                  ymm_sumsquare);

            nSum += panSum[0] + panSum[2] + panSum[4] + panSum[6];
            nSumSquare += static_cast<GUIntBig>(panSumSquare[0]) +
                          panSumSquare[1] + panSumSquare[2] + panSumSquare[3] +
                          panSumSquare[4] + panSumSquare[5] + panSumSquare[6] +
                          panSumSquare[7];
        }
    }

    if constexpr (COMPUTE_MIN)
    {
        GDALmm256_store_si256(reinterpret_cast<GDALm256i *>(pabyMin), ymm_min);
    }
    if constexpr (COMPUTE_MAX)
    {
        GDALmm256_store_si256(reinterpret_cast<GDALm256i *>(pabyMax), ymm_max);
    }
    if constexpr (COMPUTE_MIN || COMPUTE_MAX)
    {
        for (int j = 0; j < 32; j++)
        {
            if constexpr (COMPUTE_MIN)
            {
                if (pabyMin[j] < nMin)
                    nMin = pabyMin[j];
            }
            if constexpr (COMPUTE_MAX)
            {
                if (pabyMax[j] > nMax)
                    nMax = pabyMax[j];
            }
        }
    }

    for (; i < nBlockPixels; i++)
    {
        const GUInt32 nValue = pData[i];
        if constexpr (COMPUTE_MIN)
        {
            if (nValue < nMin)
                nMin = nValue;
        }
        if constexpr (COMPUTE_MAX)
        {
            if (nValue > nMax)
                nMax = nValue;
        }
        if constexpr (COMPUTE_OTHER_STATS)
        {
            nSum += nValue;
            nSumSquare +=
                static_cast_for_coverity_scan<GUIntBig>(nValue) * nValue;
        }
    }

    if constexpr (COMPUTE_OTHER_STATS)
    {
        nSampleCount += static_cast<GUIntBig>(nBlockPixels);
        nValidCount += static_cast<GUIntBig>(nBlockPixels);
    }
}

// SSE2/AVX2 optimization for GByte case
// In pure SSE2, this relies on gdal_avx2_emulation.hpp. There is no
// penaly in using the emulation, because, given the mm256 intrinsics used here,
// there are strictly equivalent to 2 parallel SSE2 streams.
template <bool COMPUTE_OTHER_STATS>
struct ComputeStatisticsInternal<GByte, COMPUTE_OTHER_STATS>
{
    static void f(int nXCheck, int nBlockXSize, int nYCheck,
                  // assumed to be aligned on 256 bits
                  const GByte *pData, bool bHasNoData, GUInt32 nNoDataValue,
                  GUInt32 &nMin, GUInt32 &nMax, GUIntBig &nSum,
                  GUIntBig &nSumSquare, GUIntBig &nSampleCount,
                  GUIntBig &nValidCount)
    {
        const auto nBlockPixels = static_cast<GPtrDiff_t>(nXCheck) * nYCheck;
        if (bHasNoData && nXCheck == nBlockXSize && nBlockPixels >= 32 &&
            nMin <= nMax)
        {
            // 32-byte alignment may not be enforced by linker, so do it at hand
            GByte aby32ByteUnaligned[32 + 32 + 32 + 32 + 32];
            GByte *paby32ByteAligned =
                aby32ByteUnaligned +
                (32 - (reinterpret_cast<GUIntptr_t>(aby32ByteUnaligned) % 32));
            GByte *pabyMin = paby32ByteAligned;
            GByte *pabyMax = paby32ByteAligned + 32;
            GUInt32 *panSum =
                reinterpret_cast<GUInt32 *>(paby32ByteAligned + 32 * 2);
            GUInt32 *panSumSquare =
                reinterpret_cast<GUInt32 *>(paby32ByteAligned + 32 * 3);

            CPLAssert((reinterpret_cast<uintptr_t>(pData) % 32) == 0);

            GPtrDiff_t i = 0;
            // Make sure that sumSquare can fit on uint32
            // * 8 since we can hold 8 sums per vector register
            const int nMaxIterationsPerInnerLoop =
                8 * ((std::numeric_limits<GUInt32>::max() / (255 * 255)) & ~31);
            auto nOuterLoops = nBlockPixels / nMaxIterationsPerInnerLoop;
            if ((nBlockPixels % nMaxIterationsPerInnerLoop) != 0)
                nOuterLoops++;

            const GDALm256i ymm_nodata =
                GDALmm256_set1_epi8(static_cast<GByte>(nNoDataValue));
            // any non noData value in [min,max] would do.
            const GDALm256i ymm_neutral =
                GDALmm256_set1_epi8(static_cast<GByte>(nMin));
            GDALm256i ymm_min = ymm_neutral;
            GDALm256i ymm_max = ymm_neutral;
            [[maybe_unused]] const auto ymm_mask_8bits =
                GDALmm256_set1_epi16(0xFF);

            const GUInt32 nMinThreshold = (nNoDataValue == 0) ? 1 : 0;
            const GUInt32 nMaxThreshold = (nNoDataValue == 255) ? 254 : 255;
            const bool bComputeMinMax =
                nMin > nMinThreshold || nMax < nMaxThreshold;

            for (GPtrDiff_t k = 0; k < nOuterLoops; k++)
            {
                const auto iMax =
                    std::min(nBlockPixels, i + nMaxIterationsPerInnerLoop);

                // holds 4 uint32 sums in [0], [2], [4] and [6]
                [[maybe_unused]] GDALm256i ymm_sum = ZERO256;
                // holds 8 uint32 sums
                [[maybe_unused]] GDALm256i ymm_sumsquare = ZERO256;
                // holds 4 uint32 sums in [0], [2], [4] and [6]
                [[maybe_unused]] GDALm256i ymm_count_nodata_mul_255 = ZERO256;
                const auto iInit = i;
                for (; i + 31 < iMax; i += 32)
                {
                    const GDALm256i ymm = GDALmm256_load_si256(
                        reinterpret_cast<const GDALm256i *>(pData + i));

                    // Check which values are nodata
                    const GDALm256i ymm_eq_nodata =
                        GDALmm256_cmpeq_epi8(ymm, ymm_nodata);
                    if constexpr (COMPUTE_OTHER_STATS)
                    {
                        // Count how many values are nodata (due to cmpeq
                        // putting 255 when condition is met, this will actually
                        // be 255 times the number of nodata value, spread in 4
                        // 64 bits words). We can use add_epi32 as the counter
                        // will not overflow uint32
                        ymm_count_nodata_mul_255 = GDALmm256_add_epi32(
                            ymm_count_nodata_mul_255,
                            GDALmm256_sad_epu8(ymm_eq_nodata, ZERO256));
                    }
                    // Replace all nodata values by zero for the purpose of sum
                    // and sumquare.
                    const GDALm256i ymm_nodata_by_zero =
                        GDALmm256_andnot_si256(ymm_eq_nodata, ymm);
                    if (bComputeMinMax)
                    {
                        // Replace all nodata values by a neutral value for the
                        // purpose of min and max.
                        const GDALm256i ymm_nodata_by_neutral =
                            GDALmm256_or_si256(
                                GDALmm256_and_si256(ymm_eq_nodata, ymm_neutral),
                                ymm_nodata_by_zero);

                        ymm_min =
                            GDALmm256_min_epu8(ymm_min, ymm_nodata_by_neutral);
                        ymm_max =
                            GDALmm256_max_epu8(ymm_max, ymm_nodata_by_neutral);
                    }

                    if constexpr (COMPUTE_OTHER_STATS)
                    {
                        // Extract even-8bit values
                        const GDALm256i ymm_even = GDALmm256_and_si256(
                            ymm_nodata_by_zero, ymm_mask_8bits);
                        // Compute square of those 16 values as 32 bit result
                        // and add adjacent pairs
                        const GDALm256i ymm_even_square =
                            GDALmm256_madd_epi16(ymm_even, ymm_even);
                        // Add to the sumsquare accumulator
                        ymm_sumsquare =
                            GDALmm256_add_epi32(ymm_sumsquare, ymm_even_square);

                        // Extract odd-8bit values
                        const GDALm256i ymm_odd =
                            GDALmm256_srli_epi16(ymm_nodata_by_zero, 8);
                        const GDALm256i ymm_odd_square =
                            GDALmm256_madd_epi16(ymm_odd, ymm_odd);
                        ymm_sumsquare =
                            GDALmm256_add_epi32(ymm_sumsquare, ymm_odd_square);

                        // Now compute the sums
                        ymm_sum = GDALmm256_add_epi32(
                            ymm_sum,
                            GDALmm256_sad_epu8(ymm_nodata_by_zero, ZERO256));
                    }
                }

                if constexpr (COMPUTE_OTHER_STATS)
                {
                    GUInt32 *panCoutNoDataMul255 = panSum;
                    GDALmm256_store_si256(
                        reinterpret_cast<GDALm256i *>(panCoutNoDataMul255),
                        ymm_count_nodata_mul_255);

                    nSampleCount += (i - iInit);

                    nValidCount +=
                        (i - iInit) -
                        (panCoutNoDataMul255[0] + panCoutNoDataMul255[2] +
                         panCoutNoDataMul255[4] + panCoutNoDataMul255[6]) /
                            255;

                    GDALmm256_store_si256(reinterpret_cast<GDALm256i *>(panSum),
                                          ymm_sum);
                    GDALmm256_store_si256(
                        reinterpret_cast<GDALm256i *>(panSumSquare),
                        ymm_sumsquare);
                    nSum += panSum[0] + panSum[2] + panSum[4] + panSum[6];
                    nSumSquare += static_cast<GUIntBig>(panSumSquare[0]) +
                                  panSumSquare[1] + panSumSquare[2] +
                                  panSumSquare[3] + panSumSquare[4] +
                                  panSumSquare[5] + panSumSquare[6] +
                                  panSumSquare[7];
                }
            }

            if (bComputeMinMax)
            {
                GDALmm256_store_si256(reinterpret_cast<GDALm256i *>(pabyMin),
                                      ymm_min);
                GDALmm256_store_si256(reinterpret_cast<GDALm256i *>(pabyMax),
                                      ymm_max);
                for (int j = 0; j < 32; j++)
                {
                    if (pabyMin[j] < nMin)
                        nMin = pabyMin[j];
                    if (pabyMax[j] > nMax)
                        nMax = pabyMax[j];
                }
            }

            if constexpr (COMPUTE_OTHER_STATS)
            {
                nSampleCount += nBlockPixels - i;
            }
            for (; i < nBlockPixels; i++)
            {
                const GUInt32 nValue = pData[i];
                if (nValue == nNoDataValue)
                    continue;
                if (nValue < nMin)
                    nMin = nValue;
                if (nValue > nMax)
                    nMax = nValue;
                if constexpr (COMPUTE_OTHER_STATS)
                {
                    nValidCount++;
                    nSum += nValue;
                    nSumSquare +=
                        static_cast_for_coverity_scan<GUIntBig>(nValue) *
                        nValue;
                }
            }
        }
        else if (!bHasNoData && nXCheck == nBlockXSize && nBlockPixels >= 32)
        {
            if (nMin > 0)
            {
                if (nMax < 255)
                {
                    ComputeStatisticsByteNoNodata<true, true,
                                                  COMPUTE_OTHER_STATS>(
                        nBlockPixels, pData, nMin, nMax, nSum, nSumSquare,
                        nSampleCount, nValidCount);
                }
                else
                {
                    ComputeStatisticsByteNoNodata<true, false,
                                                  COMPUTE_OTHER_STATS>(
                        nBlockPixels, pData, nMin, nMax, nSum, nSumSquare,
                        nSampleCount, nValidCount);
                }
            }
            else
            {
                if (nMax < 255)
                {
                    ComputeStatisticsByteNoNodata<false, true,
                                                  COMPUTE_OTHER_STATS>(
                        nBlockPixels, pData, nMin, nMax, nSum, nSumSquare,
                        nSampleCount, nValidCount);
                }
                else
                {
                    ComputeStatisticsByteNoNodata<false, false,
                                                  COMPUTE_OTHER_STATS>(
                        nBlockPixels, pData, nMin, nMax, nSum, nSumSquare,
                        nSampleCount, nValidCount);
                }
            }
        }
        else if (!COMPUTE_OTHER_STATS && !bHasNoData && nXCheck >= 32 &&
                 (nBlockXSize % 32) == 0)
        {
            for (int iY = 0; iY < nYCheck; iY++)
            {
                ComputeStatisticsByteNoNodata<true, true, COMPUTE_OTHER_STATS>(
                    nXCheck, pData + static_cast<size_t>(iY) * nBlockXSize,
                    nMin, nMax, nSum, nSumSquare, nSampleCount, nValidCount);
            }
        }
        else
        {
            ComputeStatisticsInternalGeneric<GByte, COMPUTE_OTHER_STATS>::f(
                nXCheck, nBlockXSize, nYCheck, pData, bHasNoData, nNoDataValue,
                nMin, nMax, nSum, nSumSquare, nSampleCount, nValidCount);
        }
    }
};

CPL_NOSANITIZE_UNSIGNED_INT_OVERFLOW
static void UnshiftSumSquare(GUIntBig &nSumSquare, GUIntBig nSumThis,
                             GUIntBig i)
{
    nSumSquare += 32768 * (2 * nSumThis - i * 32768);
}

// AVX2/SSE2 optimization for GUInt16 case
template <bool COMPUTE_OTHER_STATS>
struct ComputeStatisticsInternal<GUInt16, COMPUTE_OTHER_STATS>
{
    static void f(int nXCheck, int nBlockXSize, int nYCheck,
                  // assumed to be aligned on 128 bits
                  const GUInt16 *pData, bool bHasNoData, GUInt32 nNoDataValue,
                  GUInt32 &nMin, GUInt32 &nMax, GUIntBig &nSum,
                  GUIntBig &nSumSquare, GUIntBig &nSampleCount,
                  GUIntBig &nValidCount)
    {
        const auto nBlockPixels = static_cast<GPtrDiff_t>(nXCheck) * nYCheck;
        if (!bHasNoData && nXCheck == nBlockXSize && nBlockPixels >= 16)
        {
            CPLAssert((reinterpret_cast<uintptr_t>(pData) % 16) == 0);

            GPtrDiff_t i = 0;
            // In SSE2, min_epu16 and max_epu16 do not exist, so shift from
            // UInt16 to SInt16 to be able to use min_epi16 and max_epi16.
            // Furthermore the shift is also needed to use madd_epi16
            const GDALm256i ymm_m32768 = GDALmm256_set1_epi16(-32768);
            GDALm256i ymm_min = GDALmm256_load_si256(
                reinterpret_cast<const GDALm256i *>(pData + i));
            ymm_min = GDALmm256_add_epi16(ymm_min, ymm_m32768);
            GDALm256i ymm_max = ymm_min;
            [[maybe_unused]] GDALm256i ymm_sumsquare =
                ZERO256;  // holds 4 uint64 sums

            // Make sure that sum can fit on uint32
            // * 8 since we can hold 8 sums per vector register
            const int nMaxIterationsPerInnerLoop =
                8 * ((std::numeric_limits<GUInt32>::max() / 65535) & ~15);
            GPtrDiff_t nOuterLoops = nBlockPixels / nMaxIterationsPerInnerLoop;
            if ((nBlockPixels % nMaxIterationsPerInnerLoop) != 0)
                nOuterLoops++;

            const bool bComputeMinMax = nMin > 0 || nMax < 65535;
            [[maybe_unused]] const auto ymm_mask_16bits =
                GDALmm256_set1_epi32(0xFFFF);
            [[maybe_unused]] const auto ymm_mask_32bits =
                GDALmm256_set1_epi64x(0xFFFFFFFF);

            GUIntBig nSumThis = 0;
            for (int k = 0; k < nOuterLoops; k++)
            {
                const auto iMax =
                    std::min(nBlockPixels, i + nMaxIterationsPerInnerLoop);

                [[maybe_unused]] GDALm256i ymm_sum =
                    ZERO256;  // holds 8 uint32 sums
                for (; i + 15 < iMax; i += 16)
                {
                    const GDALm256i ymm = GDALmm256_load_si256(
                        reinterpret_cast<const GDALm256i *>(pData + i));
                    const GDALm256i ymm_shifted =
                        GDALmm256_add_epi16(ymm, ymm_m32768);
                    if (bComputeMinMax)
                    {
                        ymm_min = GDALmm256_min_epi16(ymm_min, ymm_shifted);
                        ymm_max = GDALmm256_max_epi16(ymm_max, ymm_shifted);
                    }

                    if constexpr (COMPUTE_OTHER_STATS)
                    {
                        // Note: the int32 range can overflow for (0-32768)^2 +
                        // (0-32768)^2 = 0x80000000, but as we know the result
                        // is positive, this is OK as we interpret is a uint32.
                        const GDALm256i ymm_square =
                            GDALmm256_madd_epi16(ymm_shifted, ymm_shifted);
                        ymm_sumsquare = GDALmm256_add_epi64(
                            ymm_sumsquare,
                            GDALmm256_and_si256(ymm_square, ymm_mask_32bits));
                        ymm_sumsquare = GDALmm256_add_epi64(
                            ymm_sumsquare,
                            GDALmm256_srli_epi64(ymm_square, 32));

                        // Now compute the sums
                        ymm_sum = GDALmm256_add_epi32(
                            ymm_sum, GDALmm256_and_si256(ymm, ymm_mask_16bits));
                        ymm_sum = GDALmm256_add_epi32(
                            ymm_sum, GDALmm256_srli_epi32(ymm, 16));
                    }
                }

                if constexpr (COMPUTE_OTHER_STATS)
                {
                    GUInt32 anSum[8];
                    GDALmm256_storeu_si256(reinterpret_cast<GDALm256i *>(anSum),
                                           ymm_sum);
                    nSumThis += static_cast<GUIntBig>(anSum[0]) + anSum[1] +
                                anSum[2] + anSum[3] + anSum[4] + anSum[5] +
                                anSum[6] + anSum[7];
                }
            }

            if (bComputeMinMax)
            {
                GUInt16 anMin[16];
                GUInt16 anMax[16];

                // Unshift the result
                ymm_min = GDALmm256_sub_epi16(ymm_min, ymm_m32768);
                ymm_max = GDALmm256_sub_epi16(ymm_max, ymm_m32768);
                GDALmm256_storeu_si256(reinterpret_cast<GDALm256i *>(anMin),
                                       ymm_min);
                GDALmm256_storeu_si256(reinterpret_cast<GDALm256i *>(anMax),
                                       ymm_max);
                for (int j = 0; j < 16; j++)
                {
                    if (anMin[j] < nMin)
                        nMin = anMin[j];
                    if (anMax[j] > nMax)
                        nMax = anMax[j];
                }
            }

            if constexpr (COMPUTE_OTHER_STATS)
            {
                GUIntBig anSumSquare[4];
                GDALmm256_storeu_si256(
                    reinterpret_cast<GDALm256i *>(anSumSquare), ymm_sumsquare);
                nSumSquare += anSumSquare[0] + anSumSquare[1] + anSumSquare[2] +
                              anSumSquare[3];

                // Unshift the sum of squares
                UnshiftSumSquare(nSumSquare, nSumThis,
                                 static_cast<GUIntBig>(i));

                nSum += nSumThis;

                for (; i < nBlockPixels; i++)
                {
                    const GUInt32 nValue = pData[i];
                    if (nValue < nMin)
                        nMin = nValue;
                    if (nValue > nMax)
                        nMax = nValue;
                    nSum += nValue;
                    nSumSquare +=
                        static_cast_for_coverity_scan<GUIntBig>(nValue) *
                        nValue;
                }

                nSampleCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
                nValidCount += static_cast<GUIntBig>(nXCheck) * nYCheck;
            }
        }
        else
        {
            ComputeStatisticsInternalGeneric<GUInt16, COMPUTE_OTHER_STATS>::f(
                nXCheck, nBlockXSize, nYCheck, pData, bHasNoData, nNoDataValue,
                nMin, nMax, nSum, nSumSquare, nSampleCount, nValidCount);
        }
    }
};

#endif
// (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) ||
// defined(_MSC_VER))

/************************************************************************/
/*                           GetPixelValue()                            */
/************************************************************************/

static inline double GetPixelValue(GDALDataType eDataType, bool bSignedByte,
                                   const void *pData, GPtrDiff_t iOffset,
                                   const GDALNoDataValues &sNoDataValues,
                                   bool &bValid)
{
    bValid = true;
    double dfValue = 0;
    switch (eDataType)
    {
        case GDT_UInt8:
        {
            if (bSignedByte)
                dfValue = static_cast<const signed char *>(pData)[iOffset];
            else
                dfValue = static_cast<const GByte *>(pData)[iOffset];
            break;
        }
        case GDT_Int8:
            dfValue = static_cast<const GInt8 *>(pData)[iOffset];
            break;
        case GDT_UInt16:
            dfValue = static_cast<const GUInt16 *>(pData)[iOffset];
            break;
        case GDT_Int16:
            dfValue = static_cast<const GInt16 *>(pData)[iOffset];
            break;
        case GDT_UInt32:
            dfValue = static_cast<const GUInt32 *>(pData)[iOffset];
            break;
        case GDT_Int32:
            dfValue = static_cast<const GInt32 *>(pData)[iOffset];
            break;
        case GDT_UInt64:
            dfValue = static_cast<double>(
                static_cast<const std::uint64_t *>(pData)[iOffset]);
            break;
        case GDT_Int64:
            dfValue = static_cast<double>(
                static_cast<const std::int64_t *>(pData)[iOffset]);
            break;
        case GDT_Float16:
        {
            using namespace std;
            const GFloat16 hfValue =
                static_cast<const GFloat16 *>(pData)[iOffset];
            if (isnan(hfValue) ||
                (sNoDataValues.bGotFloat16NoDataValue &&
                 ARE_REAL_EQUAL(hfValue, sNoDataValues.hfNoDataValue)))
            {
                bValid = false;
                return 0.0;
            }
            dfValue = hfValue;
            return dfValue;
        }
        case GDT_Float32:
        {
            const float fValue = static_cast<const float *>(pData)[iOffset];
            if (std::isnan(fValue) ||
                (sNoDataValues.bGotFloatNoDataValue &&
                 ARE_REAL_EQUAL(fValue, sNoDataValues.fNoDataValue)))
            {
                bValid = false;
                return 0.0;
            }
            dfValue = double(fValue);
            return dfValue;
        }
        case GDT_Float64:
            dfValue = static_cast<const double *>(pData)[iOffset];
            if (std::isnan(dfValue))
            {
                bValid = false;
                return 0.0;
            }
            break;
        case GDT_CInt16:
            dfValue = static_cast<const GInt16 *>(pData)[iOffset * 2];
            break;
        case GDT_CInt32:
            dfValue = static_cast<const GInt32 *>(pData)[iOffset * 2];
            break;
        case GDT_CFloat16:
            dfValue = static_cast<const GFloat16 *>(pData)[iOffset * 2];
            if (std::isnan(dfValue))
            {
                bValid = false;
                return 0.0;
            }
            break;
        case GDT_CFloat32:
            dfValue = double(static_cast<const float *>(pData)[iOffset * 2]);
            if (std::isnan(dfValue))
            {
                bValid = false;
                return 0.0;
            }
            break;
        case GDT_CFloat64:
            dfValue = static_cast<const double *>(pData)[iOffset * 2];
            if (std::isnan(dfValue))
            {
                bValid = false;
                return 0.0;
            }
            break;
        case GDT_Unknown:
        case GDT_TypeCount:
            CPLAssert(false);
            break;
    }

    if (sNoDataValues.bGotNoDataValue &&
        (GDALDataTypeIsInteger(eDataType)
             ? dfValue == sNoDataValues.dfNoDataValue
             : ARE_REAL_EQUAL(dfValue, sNoDataValues.dfNoDataValue)))
    {
        bValid = false;
        return 0.0;
    }
    return dfValue;
}

/************************************************************************/
/*                          SetValidPercent()                           */
/************************************************************************/

//! @cond Doxygen_Suppress
/**
 * \brief Set percentage of valid (not nodata) pixels.
 *
 * Stores the percentage of valid pixels in the metadata item
 * STATISTICS_VALID_PERCENT
 *
 * @param nSampleCount Number of sampled pixels.
 *
 * @param nValidCount Number of valid pixels.
 */

void GDALRasterBand::SetValidPercent(GUIntBig nSampleCount,
                                     GUIntBig nValidCount)
{
    if (nValidCount == 0)
    {
        SetMetadataItem("STATISTICS_VALID_PERCENT", "0");
    }
    else if (nValidCount == nSampleCount)
    {
        SetMetadataItem("STATISTICS_VALID_PERCENT", "100");
    }
    else /* nValidCount < nSampleCount */
    {
        char szValue[128] = {0};

        /* percentage is only an indicator: limit precision */
        CPLsnprintf(szValue, sizeof(szValue), "%.4g",
                    100. * static_cast<double>(nValidCount) / nSampleCount);

        if (EQUAL(szValue, "100"))
        {
            /* don't set 100 percent valid
             * because some of the sampled pixels were nodata */
            SetMetadataItem("STATISTICS_VALID_PERCENT", "99.999");
        }
        else
        {
            SetMetadataItem("STATISTICS_VALID_PERCENT", szValue);
        }
    }
}

//! @endcond

#if defined(__x86_64__) || defined(_M_X64) || defined(USE_NEON_OPTIMIZATIONS)

#ifdef __AVX2__

#define set1_ps _mm256_set1_ps
#define loadu_ps _mm256_loadu_ps
#define or_ps _mm256_or_ps
#define min_ps _mm256_min_ps
#define max_ps _mm256_max_ps
#define cmpeq_ps(x, y) _mm256_cmp_ps((x), (y), _CMP_EQ_OQ)
#define cmpneq_ps(x, y) _mm256_cmp_ps((x), (y), _CMP_NEQ_OQ)
#define cmpunord_ps(x, y) _mm256_cmp_ps((x), (y), _CMP_UNORD_Q)
#define movemask_ps _mm256_movemask_ps
#define storeu_ps _mm256_storeu_ps
#define cvtps_lo_pd(x) _mm256_cvtps_pd(_mm256_extractf128_ps((x), 0))
#define cvtps_hi_pd(x) _mm256_cvtps_pd(_mm256_extractf128_ps((x), 1))

#define unpacklo_ps _mm256_unpacklo_ps
#define castps_pd _mm256_castps_pd

inline __m256 dup_hi_ps(__m256 x)
{
    const __m256i idx = _mm256_set_epi32(7, 7, 6, 6, 5, 5, 4, 4);
    return _mm256_permutevar8x32_ps(x, idx);
}

#define setzero_pd _mm256_setzero_pd
#define set1_pd _mm256_set1_pd
#define loadu_pd _mm256_loadu_pd
#define or_pd _mm256_or_pd
#define min_pd _mm256_min_pd
#define max_pd _mm256_max_pd
#define cmpeq_pd(x, y) _mm256_cmp_pd((x), (y), _CMP_EQ_OQ)
#define cmpneq_pd(x, y) _mm256_cmp_pd((x), (y), _CMP_NEQ_OQ)
#define cmpunord_pd(x, y) _mm256_cmp_pd((x), (y), _CMP_UNORD_Q)
#define movemask_pd _mm256_movemask_pd
#define add_pd _mm256_add_pd
#define sub_pd _mm256_sub_pd
#define mul_pd _mm256_mul_pd
#define div_pd _mm256_div_pd
#define storeu_pd _mm256_storeu_pd
#define cvtsd_f64(x) _mm_cvtsd_f64(_mm256_castpd256_pd128((x)))
#define blendv_pd _mm256_blendv_pd
#ifdef __FMA__
#define fmadd_pd _mm256_fmadd_pd
#else
#define fmadd_pd(a, b, c) add_pd(mul_pd((a), (b)), (c))
#endif

#else

#define set1_ps _mm_set1_ps
#define loadu_ps _mm_loadu_ps
#define or_ps _mm_or_ps
#define min_ps _mm_min_ps
#define max_ps _mm_max_ps
#define cmpeq_ps _mm_cmpeq_ps
#define cmpneq_ps _mm_cmpneq_ps
#define cmpunord_ps _mm_cmpunord_ps
#define movemask_ps _mm_movemask_ps
#define storeu_ps _mm_storeu_ps
#define cvtps_lo_pd(x) _mm_cvtps_pd((x))
#define cvtps_hi_pd(x) _mm_cvtps_pd(_mm_movehl_ps((x), (x)))
#define unpacklo_ps _mm_unpacklo_ps
#define castps_pd _mm_castps_pd
#define dup_hi_ps(x) _mm_unpackhi_ps((x), (x))

#define setzero_pd _mm_setzero_pd
#define set1_pd _mm_set1_pd
#define loadu_pd _mm_loadu_pd
#define or_pd _mm_or_pd
#define min_pd _mm_min_pd
#define max_pd _mm_max_pd
#define cmpeq_pd _mm_cmpeq_pd
#define cmpneq_pd _mm_cmpneq_pd
#define cmpunord_pd _mm_cmpunord_pd
#define movemask_pd _mm_movemask_pd
#define add_pd _mm_add_pd
#define sub_pd _mm_sub_pd
#define mul_pd _mm_mul_pd
#define div_pd _mm_div_pd
#define storeu_pd _mm_storeu_pd
#define cvtsd_f64 _mm_cvtsd_f64
#ifdef __FMA__
#define fmadd_pd _mm_fmadd_pd
#else
#define fmadd_pd(a, b, c) add_pd(mul_pd((a), (b)), (c))
#endif

inline __m128d blendv_pd(__m128d a, __m128d b, __m128d mask)
{
#if defined(__SSE4_1__) || defined(__AVX__) || defined(USE_NEON_OPTIMIZATIONS)
    return _mm_blendv_pd(a, b, mask);
#else
    return _mm_or_pd(_mm_andnot_pd(mask, a), _mm_and_pd(mask, b));
#endif
}
#endif

#define dup_lo_ps(x) unpacklo_ps((x), (x))

/************************************************************************/
/*                   ComputeStatisticsFloat32_SSE2()                    */
/************************************************************************/

template <bool HAS_NAN, bool CHECK_MIN_NOT_SAME_AS_MAX, bool HAS_NODATA>
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int ComputeStatisticsFloat32_SSE2(const float *const pafData,
                                         [[maybe_unused]] float fNoDataValue,
                                         int iX, int nCount, float &fMin,
                                         float &fMax, double &dfBlockMean,
                                         double &dfBlockM2,
                                         double &dfBlockValidCount)
{
    auto vValidCount = setzero_pd();
    const auto vOne = set1_pd(1);
    [[maybe_unused]] const auto vNoData = set1_ps(fNoDataValue);

    auto vMin = set1_ps(fMin);
    auto vMax = set1_ps(fMax);

    auto vMean_lo = setzero_pd();
    auto vM2_lo = setzero_pd();

    auto vMean_hi = setzero_pd();
    auto vM2_hi = setzero_pd();

    constexpr int VALS_PER_LOOP =
        static_cast<int>(sizeof(vOne) / sizeof(float));
    for (; iX <= nCount - VALS_PER_LOOP; iX += VALS_PER_LOOP)
    {
        const auto vValues = loadu_ps(pafData + iX);

        if constexpr (HAS_NAN)
        {
            auto isNaNOrNoData = cmpunord_ps(vValues, vValues);
            if constexpr (HAS_NODATA)
            {
                isNaNOrNoData =
                    or_ps(isNaNOrNoData, cmpeq_ps(vValues, vNoData));
            }
            if (movemask_ps(isNaNOrNoData))
            {
                break;
            }
        }
        else if constexpr (HAS_NODATA)
        {
            if (movemask_ps(cmpeq_ps(vValues, vNoData)))
            {
                break;
            }
        }

        vMin = min_ps(vMin, vValues);
        vMax = max_ps(vMax, vValues);

        const auto vValues_lo = cvtps_lo_pd(vValues);
        const auto vValues_hi = cvtps_hi_pd(vValues);
        [[maybe_unused]] const auto vMinNotSameAsMax = cmpneq_ps(vMin, vMax);

        vValidCount = add_pd(vValidCount, vOne);
        const auto vInvValidCount = div_pd(vOne, vValidCount);

        const auto vDelta_lo = sub_pd(vValues_lo, vMean_lo);
        const auto vNewMean_lo = fmadd_pd(vDelta_lo, vInvValidCount, vMean_lo);
        if constexpr (CHECK_MIN_NOT_SAME_AS_MAX)
        {
            const auto vMinNotSameAsMax_lo =
                castps_pd(dup_lo_ps(vMinNotSameAsMax));
            vMean_lo = blendv_pd(vValues_lo, vNewMean_lo, vMinNotSameAsMax_lo);
            const auto vNewM2_lo =
                fmadd_pd(vDelta_lo, sub_pd(vValues_lo, vMean_lo), vM2_lo);
            vM2_lo = blendv_pd(vM2_lo, vNewM2_lo, vMinNotSameAsMax_lo);
        }
        else
        {
            vMean_lo = vNewMean_lo;
            vM2_lo = fmadd_pd(vDelta_lo, sub_pd(vValues_lo, vMean_lo), vM2_lo);
        }

        const auto vDelta_hi = sub_pd(vValues_hi, vMean_hi);
        const auto vNewMean_hi = fmadd_pd(vDelta_hi, vInvValidCount, vMean_hi);
        if constexpr (CHECK_MIN_NOT_SAME_AS_MAX)
        {
            const auto vMinNotSameAsMax_hi =
                castps_pd(dup_hi_ps(vMinNotSameAsMax));
            vMean_hi = blendv_pd(vValues_hi, vNewMean_hi, vMinNotSameAsMax_hi);
            const auto vNewM2_hi =
                fmadd_pd(vDelta_hi, sub_pd(vValues_hi, vMean_hi), vM2_hi);
            vM2_hi = blendv_pd(vM2_hi, vNewM2_hi, vMinNotSameAsMax_hi);
        }
        else
        {
            vMean_hi = vNewMean_hi;
            vM2_hi = fmadd_pd(vDelta_hi, sub_pd(vValues_hi, vMean_hi), vM2_hi);
        }
    }
    const double dfValidVectorCount = cvtsd_f64(vValidCount);
    if (dfValidVectorCount > 0)
    {
        float afMin[VALS_PER_LOOP], afMax[VALS_PER_LOOP];
        storeu_ps(afMin, vMin);
        storeu_ps(afMax, vMax);
        for (int i = 0; i < VALS_PER_LOOP; ++i)
        {
            fMin = std::min(fMin, afMin[i]);
            fMax = std::max(fMax, afMax[i]);
        }

        double adfMean[VALS_PER_LOOP], adfM2[VALS_PER_LOOP];
        storeu_pd(adfMean, vMean_lo);
        storeu_pd(adfM2, vM2_lo);
        storeu_pd(adfMean + VALS_PER_LOOP / 2, vMean_hi);
        storeu_pd(adfM2 + VALS_PER_LOOP / 2, vM2_hi);
        for (int i = 0; i < VALS_PER_LOOP; ++i)
        {
            const auto dfNewValidCount = dfBlockValidCount + dfValidVectorCount;
            dfBlockM2 += adfM2[i];
            if (adfMean[i] != dfBlockMean)
            {
                const double dfDelta = adfMean[i] - dfBlockMean;
                dfBlockMean += dfDelta * dfValidVectorCount / dfNewValidCount;
                dfBlockM2 += dfDelta * dfDelta * dfBlockValidCount *
                             dfValidVectorCount / dfNewValidCount;
            }
            dfBlockValidCount = dfNewValidCount;
        }
    }

    return iX;
}

/************************************************************************/
/*                   ComputeStatisticsFloat64_SSE2()                    */
/************************************************************************/

template <bool CHECK_MIN_NOT_SAME_AS_MAX, bool HAS_NODATA>
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static int ComputeStatisticsFloat64_SSE2(const double *padfData,
                                         [[maybe_unused]] double dfNoDataValue,
                                         int iX, int nCount, double &dfMin,
                                         double &dfMax, double &dfBlockMean,
                                         double &dfBlockM2,
                                         double &dfBlockValidCount)
{
    auto vValidCount = setzero_pd();
    const auto vOne = set1_pd(1);
    [[maybe_unused]] const auto vNoData = set1_pd(dfNoDataValue);

    auto vMin_lo = set1_pd(dfMin);
    auto vMax_lo = set1_pd(dfMax);
    auto vMean_lo = setzero_pd();
    auto vM2_lo = setzero_pd();

    auto vMin_hi = vMin_lo;
    auto vMax_hi = vMax_lo;
    auto vMean_hi = setzero_pd();
    auto vM2_hi = setzero_pd();

    constexpr int VALS_PER_LOOP =
        2 * static_cast<int>(sizeof(vOne) / sizeof(double));
    for (; iX <= nCount - VALS_PER_LOOP; iX += VALS_PER_LOOP)
    {
        const auto vValues_lo = loadu_pd(padfData + iX);
        const auto vValues_hi = loadu_pd(padfData + iX + VALS_PER_LOOP / 2);
        // Check if there's at least one NaN in both vectors
        auto isNaNOrNoData = cmpunord_pd(vValues_lo, vValues_hi);
        if constexpr (HAS_NODATA)
        {
            isNaNOrNoData =
                or_pd(isNaNOrNoData, or_pd(cmpeq_pd(vValues_lo, vNoData),
                                           cmpeq_pd(vValues_hi, vNoData)));
        }
        if (movemask_pd(isNaNOrNoData))
        {
            break;
        }

        vValidCount = add_pd(vValidCount, vOne);
        const auto vInvValidCount = div_pd(vOne, vValidCount);

        vMin_lo = min_pd(vMin_lo, vValues_lo);
        vMax_lo = max_pd(vMax_lo, vValues_lo);
        const auto vDelta_lo = sub_pd(vValues_lo, vMean_lo);
        const auto vNewMean_lo = fmadd_pd(vDelta_lo, vInvValidCount, vMean_lo);
        if constexpr (CHECK_MIN_NOT_SAME_AS_MAX)
        {
            const auto vMinNotSameAsMax_lo = cmpneq_pd(vMin_lo, vMax_lo);
            vMean_lo = blendv_pd(vMin_lo, vNewMean_lo, vMinNotSameAsMax_lo);
            const auto vNewM2_lo =
                fmadd_pd(vDelta_lo, sub_pd(vValues_lo, vMean_lo), vM2_lo);
            vM2_lo = blendv_pd(vM2_lo, vNewM2_lo, vMinNotSameAsMax_lo);
        }
        else
        {
            vMean_lo = vNewMean_lo;
            vM2_lo = fmadd_pd(vDelta_lo, sub_pd(vValues_lo, vMean_lo), vM2_lo);
        }

        vMin_hi = min_pd(vMin_hi, vValues_hi);
        vMax_hi = max_pd(vMax_hi, vValues_hi);
        const auto vDelta_hi = sub_pd(vValues_hi, vMean_hi);
        const auto vNewMean_hi = fmadd_pd(vDelta_hi, vInvValidCount, vMean_hi);
        if constexpr (CHECK_MIN_NOT_SAME_AS_MAX)
        {
            const auto vMinNotSameAsMax_hi = cmpneq_pd(vMin_hi, vMax_hi);
            vMean_hi = blendv_pd(vMin_hi, vNewMean_hi, vMinNotSameAsMax_hi);
            const auto vNewM2_hi =
                fmadd_pd(vDelta_hi, sub_pd(vValues_hi, vMean_hi), vM2_hi);
            vM2_hi = blendv_pd(vM2_hi, vNewM2_hi, vMinNotSameAsMax_hi);
        }
        else
        {
            vMean_hi = vNewMean_hi;
            vM2_hi = fmadd_pd(vDelta_hi, sub_pd(vValues_hi, vMean_hi), vM2_hi);
        }
    }
    const double dfValidVectorCount = cvtsd_f64(vValidCount);
    if (dfValidVectorCount > 0)
    {
        double adfMin[VALS_PER_LOOP], adfMax[VALS_PER_LOOP],
            adfMean[VALS_PER_LOOP], adfM2[VALS_PER_LOOP];
        storeu_pd(adfMin, vMin_lo);
        storeu_pd(adfMax, vMax_lo);
        storeu_pd(adfMean, vMean_lo);
        storeu_pd(adfM2, vM2_lo);
        storeu_pd(adfMin + VALS_PER_LOOP / 2, vMin_hi);
        storeu_pd(adfMax + VALS_PER_LOOP / 2, vMax_hi);
        storeu_pd(adfMean + VALS_PER_LOOP / 2, vMean_hi);
        storeu_pd(adfM2 + VALS_PER_LOOP / 2, vM2_hi);

        for (int i = 0; i < VALS_PER_LOOP; ++i)
        {
            dfMin = std::min(dfMin, adfMin[i]);
            dfMax = std::max(dfMax, adfMax[i]);
            const auto dfNewValidCount = dfBlockValidCount + dfValidVectorCount;
            dfBlockM2 += adfM2[i];
            if (adfMean[i] != dfBlockMean)
            {
                const double dfDelta = adfMean[i] - dfBlockMean;
                dfBlockMean += dfDelta * dfValidVectorCount / dfNewValidCount;
                dfBlockM2 += dfDelta * dfDelta * dfBlockValidCount *
                             dfValidVectorCount / dfNewValidCount;
            }
            dfBlockValidCount = dfNewValidCount;
        }
    }

    return iX;
}

#endif

/************************************************************************/
/*                   ComputeBlockStatisticsFloat32()                    */
/************************************************************************/

template <bool HAS_NAN, bool HAS_NODATA>
static void ComputeBlockStatisticsFloat32(
    const float *const pafSrcData, const int nBlockXSize, const int nXCheck,
    const int nYCheck, const GDALNoDataValues &sNoDataValues, float &fMinInOut,
    float &fMaxInOut, double &dfBlockMeanInOut, double &dfBlockM2InOut,
    double &dfBlockValidCountInOut)
{
    float fMin = fMinInOut;
    float fMax = fMaxInOut;
    double dfBlockMean = dfBlockMeanInOut;
    double dfBlockM2 = dfBlockM2InOut;
    double dfBlockValidCount = dfBlockValidCountInOut;

    for (int iY = 0; iY < nYCheck; iY++)
    {
        const int iOffset = iY * nBlockXSize;
        if (dfBlockValidCount > 0 && fMin != fMax)
        {
            int iX = 0;
#if defined(__x86_64__) || defined(_M_X64) || defined(USE_NEON_OPTIMIZATIONS)
            iX = ComputeStatisticsFloat32_SSE2<HAS_NAN,
                                               /* bCheckMinEqMax = */ false,
                                               HAS_NODATA>(
                pafSrcData + iOffset, sNoDataValues.fNoDataValue, iX, nXCheck,
                fMin, fMax, dfBlockMean, dfBlockM2, dfBlockValidCount);
#endif
            for (; iX < nXCheck; iX++)
            {
                const float fValue = pafSrcData[iOffset + iX];
                if constexpr (HAS_NAN)
                {
                    if (std::isnan(fValue))
                        continue;
                }
                if constexpr (HAS_NODATA)
                {
                    if (fValue == sNoDataValues.fNoDataValue)
                        continue;
                }
                fMin = std::min(fMin, fValue);
                fMax = std::max(fMax, fValue);
                dfBlockValidCount += 1.0;
                const double dfValue = static_cast<double>(fValue);
                const double dfDelta = dfValue - dfBlockMean;
                dfBlockMean += dfDelta / dfBlockValidCount;
                dfBlockM2 += dfDelta * (dfValue - dfBlockMean);
            }
        }
        else
        {
            int iX = 0;
            if (dfBlockValidCount == 0)
            {
                while (iX < nXCheck)
                {
                    const float fValue = pafSrcData[iOffset + iX];
                    ++iX;
                    if constexpr (HAS_NAN)
                    {
                        if (std::isnan(fValue))
                            continue;
                    }
                    if constexpr (HAS_NODATA)
                    {
                        if (fValue == sNoDataValues.fNoDataValue)
                            continue;
                    }
                    fMin = std::min(fMin, fValue);
                    fMax = std::max(fMax, fValue);
                    dfBlockValidCount = 1;
                    dfBlockMean = static_cast<double>(fValue);
                    break;
                }
            }
#if defined(__x86_64__) || defined(_M_X64) || defined(USE_NEON_OPTIMIZATIONS)
            iX = ComputeStatisticsFloat32_SSE2<HAS_NAN,
                                               /* bCheckMinEqMax = */ true,
                                               HAS_NODATA>(
                pafSrcData + iOffset, sNoDataValues.fNoDataValue, iX, nXCheck,
                fMin, fMax, dfBlockMean, dfBlockM2, dfBlockValidCount);
#endif
            for (; iX < nXCheck; iX++)
            {
                const float fValue = pafSrcData[iOffset + iX];
                if constexpr (HAS_NAN)
                {
                    if (std::isnan(fValue))
                        continue;
                }
                if constexpr (HAS_NODATA)
                {
                    if (fValue == sNoDataValues.fNoDataValue)
                        continue;
                }
                fMin = std::min(fMin, fValue);
                fMax = std::max(fMax, fValue);
                dfBlockValidCount += 1.0;
                if (fMin != fMax)
                {
                    const double dfValue = static_cast<double>(fValue);
                    const double dfDelta = dfValue - dfBlockMean;
                    dfBlockMean += dfDelta / dfBlockValidCount;
                    dfBlockM2 += dfDelta * (dfValue - dfBlockMean);
                }
            }
        }
    }

    fMinInOut = fMin;
    fMaxInOut = fMax;
    dfBlockMeanInOut = dfBlockMean;
    dfBlockM2InOut = dfBlockM2;
    dfBlockValidCountInOut = dfBlockValidCount;
}

/************************************************************************/
/*                        StatisticsTaskFloat32                         */
/************************************************************************/

namespace
{
struct StatisticsTaskFloat32
{
    double dfBlockMean = 0;
    double dfBlockM2 = 0;
    double dfBlockValidCount = 0;
    GDALDataType eDataType = GDT_Unknown;
    bool bHasNoData = false;
    GDALNoDataValues *psNoDataValues = nullptr;
    const float *pafSrcData = nullptr;
    float fMin = std::numeric_limits<float>::infinity();
    float fMax = -std::numeric_limits<float>::infinity();
    int nChunkXSize = 0;
    int nXCheck = 0;
    int nYCheck = 0;

    void Perform()
    {
        if (GDALDataTypeIsInteger(eDataType))
        {
            if (bHasNoData)
            {
                ComputeBlockStatisticsFloat32</* HAS_NAN = */ false,
                                              /* HAS_NODATA = */ true>(
                    pafSrcData, nChunkXSize, nXCheck, nYCheck, *psNoDataValues,
                    fMin, fMax, dfBlockMean, dfBlockM2, dfBlockValidCount);
            }
            else
            {
                ComputeBlockStatisticsFloat32</* HAS_NAN = */ false,
                                              /* HAS_NODATA = */ false>(
                    pafSrcData, nChunkXSize, nXCheck, nYCheck, *psNoDataValues,
                    fMin, fMax, dfBlockMean, dfBlockM2, dfBlockValidCount);
            }
        }
        else
        {
            if (bHasNoData)
            {
                ComputeBlockStatisticsFloat32</* HAS_NAN = */ true,
                                              /* HAS_NODATA = */ true>(
                    pafSrcData, nChunkXSize, nXCheck, nYCheck, *psNoDataValues,
                    fMin, fMax, dfBlockMean, dfBlockM2, dfBlockValidCount);
            }
            else
            {
                ComputeBlockStatisticsFloat32</* HAS_NAN = */ true,
                                              /* HAS_NODATA = */ false>(
                    pafSrcData, nChunkXSize, nXCheck, nYCheck, *psNoDataValues,
                    fMin, fMax, dfBlockMean, dfBlockM2, dfBlockValidCount);
            }
        }
    }
};
}  // namespace

/************************************************************************/
/*                         ComputeStatistics()                          */
/************************************************************************/

/**
 * \brief Compute image statistics.
 *
 * Returns the minimum, maximum, mean and standard deviation of all
 * pixel values in this band.  If approximate statistics are sufficient,
 * the bApproxOK flag can be set to true in which case overviews, or a
 * subset of image tiles may be used in computing the statistics.
 *
 * Once computed, the statistics will generally be "set" back on the
 * raster band using SetStatistics().
 *
 * Cached statistics can be cleared with GDALDataset::ClearStatistics().
 *
 * This method is the same as the C functions GDALComputeRasterStatistics()
 * and GDALComputeRasterStatisticsEx().
 *
 * @param bApproxOK If TRUE statistics may be computed based on overviews
 * or a subset of all tiles.
 *
 * @param pdfMin Location into which to load image minimum (may be NULL).
 *
 * @param pdfMax Location into which to load image maximum (may be NULL).-
 *
 * @param pdfMean Location into which to load image mean (may be NULL).
 *
 * @param pdfStdDev Location into which to load image standard deviation
 * (may be NULL).
 *
 * @param pfnProgress a function to call to report progress, or NULL.
 *
 * @param pProgressData application data to pass to the progress function.
 *
 * @param papszOptions (added in 3.14) NULL, or NULL terminated list of options.
 *                     Currently supported option is SET_STATISTICS=FALSE to
 *                     avoid setting statistics in metadata items.
 *
 * @return CE_None on success, or CE_Failure if an error occurs or processing
 * is terminated by the user.
 */

CPLErr GDALRasterBand::ComputeStatistics(int bApproxOK, double *pdfMin,
                                         double *pdfMax, double *pdfMean,
                                         double *pdfStdDev,
                                         GDALProgressFunc pfnProgress,
                                         void *pProgressData,
                                         CSLConstList papszOptions)

{
    if (pfnProgress == nullptr)
        pfnProgress = GDALDummyProgress;

    const bool bSetStatistics =
        CPLFetchBool(papszOptions, "SET_STATISTICS", true);

    /* -------------------------------------------------------------------- */
    /*      If we have overview bands, use them for statistics.             */
    /* -------------------------------------------------------------------- */
    if (bApproxOK && GetOverviewCount() > 0 && !HasArbitraryOverviews())
    {
        GDALRasterBand *poBand =
            GetRasterSampleOverview(GDALSTAT_APPROX_NUMSAMPLES);

        if (poBand != this)
        {
            CPLErr eErr = poBand->ComputeStatistics(
                FALSE, pdfMin, pdfMax, pdfMean, pdfStdDev, pfnProgress,
                pProgressData, papszOptions);
            if (eErr == CE_None && bSetStatistics)
            {
                if (pdfMin && pdfMax && pdfMean && pdfStdDev)
                {
                    SetMetadataItem("STATISTICS_APPROXIMATE", "YES");
                    SetStatistics(*pdfMin, *pdfMax, *pdfMean, *pdfStdDev);
                }

                /* transfer metadata from overview band to this */
                const char *pszPercentValid =
                    poBand->GetMetadataItem("STATISTICS_VALID_PERCENT");

                if (pszPercentValid != nullptr)
                {
                    SetMetadataItem("STATISTICS_VALID_PERCENT",
                                    pszPercentValid);
                }
            }
            return eErr;
        }
    }

    if (!pfnProgress(0.0, "Compute Statistics", pProgressData))
    {
        ReportError(CE_Failure, CPLE_UserInterrupt, "User terminated");
        return CE_Failure;
    }

    /* -------------------------------------------------------------------- */
    /*      Read actual data and compute statistics.                        */
    /* -------------------------------------------------------------------- */
    // Using Welford algorithm:
    // http://en.wikipedia.org/wiki/Algorithms_for_calculating_variance
    // to compute standard deviation in a more numerically robust way than
    // the difference of the sum of square values with the square of the sum.
    // dfMean and dfM2 are updated at each sample.
    // dfM2 is the sum of square of differences to the current mean.
    double dfMin = std::numeric_limits<double>::infinity();
    double dfMax = -std::numeric_limits<double>::infinity();
    double dfMean = 0.0;
    double dfM2 = 0.0;

    GDALRasterIOExtraArg sExtraArg;
    INIT_RASTERIO_EXTRA_ARG(sExtraArg);

    GDALNoDataValues sNoDataValues(this, eDataType);
    GDALRasterBand *poMaskBand = nullptr;
    if (!sNoDataValues.bGotNoDataValue)
    {
        const int l_nMaskFlags = GetMaskFlags();
        if (l_nMaskFlags != GMF_ALL_VALID &&
            GetColorInterpretation() != GCI_AlphaBand)
        {
            poMaskBand = GetMaskBand();
        }
    }

    bool bSignedByte = false;
    if (eDataType == GDT_UInt8)
    {
        EnablePixelTypeSignedByteWarning(false);
        const char *pszPixelType =
            GetMetadataItem("PIXELTYPE", GDAL_MDD_IMAGE_STRUCTURE);
        EnablePixelTypeSignedByteWarning(true);
        bSignedByte =
            pszPixelType != nullptr && EQUAL(pszPixelType, "SIGNEDBYTE");
    }

    GUIntBig nSampleCount = 0;
    GUIntBig nValidCount = 0;

    if (bApproxOK && HasArbitraryOverviews())
    {
        /* --------------------------------------------------------------------
         */
        /*      Figure out how much the image should be reduced to get an */
        /*      approximate value. */
        /* --------------------------------------------------------------------
         */
        double dfReduction =
            std::sqrt(static_cast<double>(nRasterXSize) * nRasterYSize /
                      GDALSTAT_APPROX_NUMSAMPLES);

        int nXReduced = nRasterXSize;
        int nYReduced = nRasterYSize;
        if (dfReduction > 1.0)
        {
            nXReduced = static_cast<int>(nRasterXSize / dfReduction);
            nYReduced = static_cast<int>(nRasterYSize / dfReduction);

            // Catch the case of huge resizing ratios here
            if (nXReduced == 0)
                nXReduced = 1;
            if (nYReduced == 0)
                nYReduced = 1;
        }

        void *pData = CPLMalloc(cpl::fits_on<int>(
            GDALGetDataTypeSizeBytes(eDataType) * nXReduced * nYReduced));

        const CPLErr eErr =
            IRasterIO(GF_Read, 0, 0, nRasterXSize, nRasterYSize, pData,
                      nXReduced, nYReduced, eDataType, 0, 0, &sExtraArg);
        if (eErr != CE_None)
        {
            CPLFree(pData);
            return eErr;
        }

        GByte *pabyMaskData = nullptr;
        if (poMaskBand)
        {
            pabyMaskData =
                static_cast<GByte *>(VSI_MALLOC2_VERBOSE(nXReduced, nYReduced));
            if (!pabyMaskData)
            {
                CPLFree(pData);
                return CE_Failure;
            }

            if (poMaskBand->RasterIO(GF_Read, 0, 0, nRasterXSize, nRasterYSize,
                                     pabyMaskData, nXReduced, nYReduced,
                                     GDT_UInt8, 0, 0, nullptr) != CE_None)
            {
                CPLFree(pData);
                CPLFree(pabyMaskData);
                return CE_Failure;
            }
        }

        /* this isn't the fastest way to do this, but is easier for now */
        for (int iY = 0; iY < nYReduced; iY++)
        {
            for (int iX = 0; iX < nXReduced; iX++)
            {
                const int iOffset = iX + iY * nXReduced;
                if (pabyMaskData && pabyMaskData[iOffset] == 0)
                    continue;

                bool bValid = true;
                double dfValue = GetPixelValue(eDataType, bSignedByte, pData,
                                               iOffset, sNoDataValues, bValid);
                if (!bValid)
                    continue;

                dfMin = std::min(dfMin, dfValue);
                dfMax = std::max(dfMax, dfValue);

                nValidCount++;
                if (dfMin == dfMax)
                {
                    if (nValidCount == 1)
                        dfMean = dfMin;
                }
                else
                {
                    const double dfDelta = dfValue - dfMean;
                    dfMean += dfDelta / nValidCount;
                    dfM2 += dfDelta * (dfValue - dfMean);
                }
            }
        }

        nSampleCount = static_cast<GUIntBig>(nXReduced) * nYReduced;

        CPLFree(pData);
        CPLFree(pabyMaskData);
    }

    else  // No arbitrary overviews.
    {
        if (!InitBlockInfo())
            return CE_Failure;

        /* --------------------------------------------------------------------
         */
        /*      Figure out the ratio of blocks we will read to get an */
        /*      approximate value. */
        /* --------------------------------------------------------------------
         */
        int nSampleRate = 1;
        if (bApproxOK)
        {
            nSampleRate = static_cast<int>(
                std::max(1.0, std::sqrt(static_cast<double>(nBlocksPerRow) *
                                        nBlocksPerColumn)));
            // We want to avoid probing only the first column of blocks for
            // a square shaped raster, because it is not unlikely that it may
            // be padding only (#6378)
            if (nSampleRate == nBlocksPerRow && nBlocksPerRow > 1)
                nSampleRate += 1;
        }
        if (nSampleRate == 1)
            bApproxOK = false;

        // Particular case for GDT_UInt8 and GUInt16 that only use integral types
        // for each block, and possibly for the whole raster.
        if (!poMaskBand && ((eDataType == GDT_UInt8 && !bSignedByte) ||
                            eDataType == GDT_UInt16))
        {
            // We can do integer computation on the whole raster in the Byte case
            // only if the number of pixels explored is lower than
            // GUINTBIG_MAX / (255*255), so that nSumSquare can fit on a uint64.
            // Should be 99.99999% of cases.
            // For GUInt16, this limits to raster of 4 giga pixels

            const bool bIntegerStats =
                ((eDataType == GDT_UInt8 &&
                  static_cast<GUIntBig>(nBlocksPerRow) * nBlocksPerColumn /
                          nSampleRate <
                      GUINTBIG_MAX / (255U * 255U) /
                          (static_cast<GUInt64>(nBlockXSize) *
                           static_cast<GUInt64>(nBlockYSize))) ||
                 (eDataType == GDT_UInt16 &&
                  static_cast<GUIntBig>(nBlocksPerRow) * nBlocksPerColumn /
                          nSampleRate <
                      GUINTBIG_MAX / (65535U * 65535U) /
                          (static_cast<GUInt64>(nBlockXSize) *
                           static_cast<GUInt64>(nBlockYSize)))) &&
                // Can be set to NO for easier debugging of the !bIntegerStats
                // case which requires huge rasters to trigger
                CPLTestBool(
                    CPLGetConfigOption("GDAL_STATS_USE_INTEGER_STATS", "YES"));

            const GUInt32 nMaxValueType =
                (eDataType == GDT_UInt8) ? 255 : 65535;
            GUInt32 nMin = nMaxValueType;
            GUInt32 nMax = 0;
            GUIntBig nSum = 0;
            GUIntBig nSumSquare = 0;
            // If no valid nodata, map to invalid value (256 for Byte)
            const GUInt32 nNoDataValue =
                (sNoDataValues.bGotNoDataValue &&
                 sNoDataValues.dfNoDataValue >= 0 &&
                 sNoDataValues.dfNoDataValue <= nMaxValueType &&
                 std::fabs(sNoDataValues.dfNoDataValue -
                           static_cast<GUInt32>(sNoDataValues.dfNoDataValue +
                                                1e-10)) < 1e-10)
                    ? static_cast<GUInt32>(sNoDataValues.dfNoDataValue + 1e-10)
                    : nMaxValueType + 1;

            int nChunkXSize = nBlockXSize;
            int nChunkYSize = nBlockYSize;
            int nChunksPerRow = nBlocksPerRow;
            int nChunksPerCol = nBlocksPerColumn;

            // We do not due multi-threaded statistics computation currently
            // in this code path, but we optimize the requested chunk size
            // to allow for example multi-threaded decoding in the GeoTIFF
            // driver
            int nThreads = 1;
            if (nChunkYSize > 1)
            {
                nThreads = GDALGetNumThreads(CPLGetNumCPUs(),
                                             /* bDefaultToAllCPUs = */ false);
            }

            int nNewChunkXSize = nChunkXSize;
            const int nDTSize = GDALGetDataTypeSizeBytes(eDataType);
            if (!bApproxOK && nThreads > 1 &&
                MayMultiBlockReadingBeMultiThreaded())
            {
                const int64_t nRAMAmount = CPLGetUsablePhysicalRAM() / 10;
                const size_t nChunkPixels =
                    static_cast<size_t>(nChunkXSize) * nChunkYSize;
                if (nRAMAmount > 0 &&
                    nChunkPixels <=
                        std::numeric_limits<size_t>::max() / nDTSize)
                {
                    const size_t nBlockSize = nDTSize * nChunkPixels;
                    const int64_t nBlockCount = nRAMAmount / nBlockSize;
                    if (nBlockCount >= 2)
                    {
                        nNewChunkXSize = static_cast<int>(std::min<int64_t>(
                            nChunkXSize * std::min<int64_t>(
                                              nBlockCount,
                                              (std::numeric_limits<int>::max() -
                                               ALIGNMENT_AVX2_OPTIM) /
                                                  nChunkPixels),
                            nRasterXSize));

                        CPLAssert(nChunkXSize <
                                  std::numeric_limits<int>::max() /
                                      nChunkYSize);
                    }
                }
            }

            std::unique_ptr<GByte, VSIFreeReleaser> pabyTempUnaligned;
            GByte *pabyTemp = nullptr;
            if (nNewChunkXSize != nBlockXSize)
            {
                pabyTempUnaligned.reset(static_cast<GByte *>(
                    VSIMalloc(nDTSize * nNewChunkXSize * nChunkYSize +
                              ALIGNMENT_AVX2_OPTIM)));
                if (pabyTempUnaligned)
                {
                    pabyTemp = reinterpret_cast<GByte *>(
                        reinterpret_cast<uintptr_t>(pabyTempUnaligned.get()) +
                        (ALIGNMENT_AVX2_OPTIM -
                         (reinterpret_cast<uintptr_t>(pabyTempUnaligned.get()) %
                          ALIGNMENT_AVX2_OPTIM)));
                    nChunkXSize = nNewChunkXSize;
                    nChunksPerRow =
                        cpl::div_round_up(nRasterXSize, nChunkXSize);
                }
            }

            for (GIntBig iSampleBlock = 0;
                 iSampleBlock <
                 static_cast<GIntBig>(nChunksPerRow) * nChunksPerCol;
                 iSampleBlock += nSampleRate)
            {
                const int iYBlock =
                    static_cast<int>(iSampleBlock / nChunksPerRow);
                const int iXBlock =
                    static_cast<int>(iSampleBlock % nChunksPerRow);

                const int nXCheck =
                    std::min(nRasterXSize - nChunkXSize * iXBlock, nChunkXSize);
                const int nYCheck =
                    std::min(nRasterYSize - nChunkYSize * iYBlock, nChunkYSize);

                GDALRasterBlock *poBlock = nullptr;
                if (pabyTemp)
                {
                    if (RasterIO(GF_Read, iXBlock * nChunkXSize,
                                 iYBlock * nChunkYSize, nXCheck, nYCheck,
                                 pabyTemp, nXCheck, nYCheck, eDataType, 0,
                                 static_cast<GSpacing>(nChunkXSize) * nDTSize,
                                 nullptr) != CE_None)
                    {
                        return CE_Failure;
                    }
                }
                else
                {
                    poBlock = GetLockedBlockRef(iXBlock, iYBlock);
                    if (poBlock == nullptr)
                    {
                        return CE_Failure;
                    }
                }

                const void *const pData =
                    poBlock ? poBlock->GetDataRef() : pabyTemp;

                GUIntBig nBlockSum = 0;
                GUIntBig nBlockSumSquare = 0;
                GUIntBig nBlockSampleCount = 0;
                GUIntBig nBlockValidCount = 0;
                GUIntBig &nBlockSumRef = bIntegerStats ? nSum : nBlockSum;
                GUIntBig &nBlockSumSquareRef =
                    bIntegerStats ? nSumSquare : nBlockSumSquare;
                GUIntBig &nBlockSampleCountRef =
                    bIntegerStats ? nSampleCount : nBlockSampleCount;
                GUIntBig &nBlockValidCountRef =
                    bIntegerStats ? nValidCount : nBlockValidCount;

                if (eDataType == GDT_UInt8)
                {
                    ComputeStatisticsInternal<
                        GByte, /* COMPUTE_OTHER_STATS = */ true>::
                        f(nXCheck, nChunkXSize, nYCheck,
                          static_cast<const GByte *>(pData),
                          nNoDataValue <= nMaxValueType, nNoDataValue, nMin,
                          nMax, nBlockSumRef, nBlockSumSquareRef,
                          nBlockSampleCountRef, nBlockValidCountRef);
                }
                else
                {
                    ComputeStatisticsInternal<
                        GUInt16, /* COMPUTE_OTHER_STATS = */ true>::
                        f(nXCheck, nChunkXSize, nYCheck,
                          static_cast<const GUInt16 *>(pData),
                          nNoDataValue <= nMaxValueType, nNoDataValue, nMin,
                          nMax, nBlockSumRef, nBlockSumSquareRef,
                          nBlockSampleCountRef, nBlockValidCountRef);
                }

                if (poBlock)
                    poBlock->DropLock();

                if (!bIntegerStats)
                {
                    nSampleCount += nBlockSampleCount;
                    if (nBlockValidCount)
                    {
                        // Update the global mean and M2 (the difference of the
                        // square to the mean) from the values of the block
                        // using https://en.wikipedia.org/wiki/Algorithms_for_calculating_variance#Parallel_algorithm
                        const double dfBlockValidCount =
                            static_cast<double>(nBlockValidCount);
                        const double dfBlockMean =
                            static_cast<double>(nBlockSum) / dfBlockValidCount;
                        const double dfBlockM2 =
                            static_cast<double>(
                                GDALUInt128::Mul(nBlockSumSquare,
                                                 nBlockValidCount) -
                                GDALUInt128::Mul(nBlockSum, nBlockSum)) /
                            dfBlockValidCount;
                        const double dfDelta = dfBlockMean - dfMean;
                        const auto nNewValidCount =
                            nValidCount + nBlockValidCount;
                        const double dfNewValidCount =
                            static_cast<double>(nNewValidCount);
                        dfMean +=
                            dfDelta * (dfBlockValidCount / dfNewValidCount);
                        dfM2 +=
                            dfBlockM2 + dfDelta * dfDelta *
                                            static_cast<double>(nValidCount) *
                                            dfBlockValidCount / dfNewValidCount;
                        nValidCount = nNewValidCount;
                    }
                }

                if (!pfnProgress(static_cast<double>(iSampleBlock) /
                                     (static_cast<double>(nChunksPerRow) *
                                      nChunksPerCol),
                                 "Compute Statistics", pProgressData))
                {
                    ReportError(CE_Failure, CPLE_UserInterrupt,
                                "User terminated");
                    return CE_Failure;
                }
            }

            if (!pfnProgress(1.0, "Compute Statistics", pProgressData))
            {
                ReportError(CE_Failure, CPLE_UserInterrupt, "User terminated");
                return CE_Failure;
            }

            double dfStdDev = 0;
            if (bIntegerStats)
            {
                if (nValidCount)
                    dfMean = static_cast<double>(nSum) / nValidCount;

                // To avoid potential precision issues when doing the difference,
                // we need to do that computation on 128 bit rather than casting
                // to double
                const GDALUInt128 nTmpForStdDev(
                    GDALUInt128::Mul(nSumSquare, nValidCount) -
                    GDALUInt128::Mul(nSum, nSum));
                dfStdDev = nValidCount > 0
                               ? std::sqrt(static_cast<double>(nTmpForStdDev)) /
                                     nValidCount
                               : 0.0;
            }
            else if (nValidCount > 0)
            {
                dfStdDev = std::sqrt(dfM2 / static_cast<double>(nValidCount));
            }

            /// Save computed information
            if (bSetStatistics)
            {
                if (nValidCount > 0)
                {
                    if (bApproxOK)
                    {
                        SetMetadataItem("STATISTICS_APPROXIMATE", "YES");
                    }
                    else if (GetMetadataItem("STATISTICS_APPROXIMATE"))
                    {
                        SetMetadataItem("STATISTICS_APPROXIMATE", nullptr);
                    }
                    SetStatistics(nMin, nMax, dfMean, dfStdDev);
                }

                SetValidPercent(nSampleCount, nValidCount);
            }

            /* --------------------------------------------------------------------
             */
            /*      Record results. */
            /* --------------------------------------------------------------------
             */
            if (pdfMin != nullptr)
                *pdfMin = nValidCount ? nMin : 0;
            if (pdfMax != nullptr)
                *pdfMax = nValidCount ? nMax : 0;

            if (pdfMean != nullptr)
                *pdfMean = dfMean;

            if (pdfStdDev != nullptr)
                *pdfStdDev = dfStdDev;

            if (nValidCount > 0)
                return CE_None;

            ReportError(CE_Failure, CPLE_AppDefined,
                        "Failed to compute statistics, no valid pixels found "
                        "in sampling.");
            return CE_Failure;
        }

        GByte *pabyMaskData = nullptr;
        if (poMaskBand)
        {
            pabyMaskData = static_cast<GByte *>(
                VSI_MALLOC2_VERBOSE(nBlockXSize, nBlockYSize));
            if (!pabyMaskData)
            {
                return CE_Failure;
            }
        }

        float fMin = std::numeric_limits<float>::infinity();
        float fMax = -std::numeric_limits<float>::infinity();
        bool bFloat32Optim =
            (eDataType == GDT_Int16 || eDataType == GDT_UInt16 ||
             eDataType == GDT_Float16 || eDataType == GDT_Float32) &&
            !pabyMaskData &&
            nBlockXSize < std::numeric_limits<int>::max() / nBlockYSize &&
            CPLTestBool(
                CPLGetConfigOption("GDAL_STATS_USE_FLOAT32_OPTIM", "YES"));
        std::unique_ptr<float, VSIFreeReleaser> pafTemp;

        int nChunkXSize = nBlockXSize;
        int nChunkYSize = nBlockYSize;
        int nChunksPerRow = nBlocksPerRow;
        int nChunksPerCol = nBlocksPerColumn;

#define nBlockXSize use_nChunkXSize_instead
#define nBlockYSize use_nChunkYSize_instead
#define nBlocksPerRow use_nChunksPerRow_instead
#define nBlocksPerColumn use_nChunksPerCol_instead

        int nThreads = 1;
        CPLWorkerThreadPool *psThreadPool = nullptr;
        if (bFloat32Optim)
        {
            if (nChunkYSize > 1)
            {
                nThreads = GDALGetNumThreads(CPLGetNumCPUs(),
                                             /* bDefaultToAllCPUs = */ false);
                psThreadPool = GDALGetGlobalThreadPool(nThreads);
            }

            int nNewChunkXSize = nChunkXSize;
            if (!bApproxOK && nThreads > 1 &&
                MayMultiBlockReadingBeMultiThreaded())
            {
                const int64_t nRAMAmount = CPLGetUsablePhysicalRAM() / 10;
                const size_t nChunkPixels =
                    static_cast<size_t>(nChunkXSize) * nChunkYSize;
                if (nRAMAmount > 0 &&
                    nChunkPixels <=
                        std::numeric_limits<size_t>::max() / sizeof(float))
                {
                    const size_t nBlockSizeAsFloat32 =
                        sizeof(float) * nChunkPixels;
                    const int64_t nBlockCount =
                        nRAMAmount / nBlockSizeAsFloat32;
                    if (nBlockCount >= 2)
                    {
                        nNewChunkXSize = static_cast<int>(std::min<int64_t>(
                            nChunkXSize * std::min<int64_t>(
                                              nBlockCount,
                                              std::numeric_limits<int>::max() /
                                                  nChunkPixels),
                            nRasterXSize));

                        CPLAssert(nChunkXSize <
                                  std::numeric_limits<int>::max() /
                                      nChunkYSize);
                    }
                }
            }
            if (eDataType != GDT_Float32 || nNewChunkXSize != nChunkXSize)
            {
                pafTemp.reset(static_cast<float *>(
                    VSIMalloc(sizeof(float) * nNewChunkXSize * nChunkYSize)));
                bFloat32Optim = pafTemp != nullptr;
                if (bFloat32Optim)
                {
                    nChunkXSize = nNewChunkXSize;
                    nChunksPerRow =
                        cpl::div_round_up(nRasterXSize, nChunkXSize);
                }
            }
            CPLDebug("GDAL", "Using %d x %d chunks for statistics computation",
                     nChunkXSize, nChunkYSize);
        }

#if defined(__x86_64__) || defined(_M_X64) || defined(USE_NEON_OPTIMIZATIONS)
        const bool bFloat64Optim =
            eDataType == GDT_Float64 && !pabyMaskData &&
            nChunkXSize < std::numeric_limits<int>::max() / nChunkYSize &&
            CPLTestBool(
                CPLGetConfigOption("GDAL_STATS_USE_FLOAT64_OPTIM", "YES"));
#endif

        std::vector<StatisticsTaskFloat32> tasksFloat32;

        for (GIntBig iSampleBlock = 0;
             iSampleBlock < static_cast<GIntBig>(nChunksPerRow) * nChunksPerCol;
             iSampleBlock += nSampleRate)
        {
            const int iYBlock = static_cast<int>(iSampleBlock / nChunksPerRow);
            const int iXBlock = static_cast<int>(iSampleBlock % nChunksPerRow);

            const int nXCheck =
                std::min(nRasterXSize - nChunkXSize * iXBlock, nChunkXSize);
            const int nYCheck =
                std::min(nRasterYSize - nChunkYSize * iYBlock, nChunkYSize);

            if (poMaskBand &&
                poMaskBand->RasterIO(GF_Read, iXBlock * nChunkXSize,
                                     iYBlock * nChunkYSize, nXCheck, nYCheck,
                                     pabyMaskData, nXCheck, nYCheck, GDT_UInt8,
                                     0, nChunkXSize, nullptr) != CE_None)
            {
                CPLFree(pabyMaskData);
                return CE_Failure;
            }

            GDALRasterBlock *poBlock = nullptr;
            if (pafTemp)
            {
                if (RasterIO(GF_Read, iXBlock * nChunkXSize,
                             iYBlock * nChunkYSize, nXCheck, nYCheck,
                             pafTemp.get(), nXCheck, nYCheck, GDT_Float32, 0,
                             static_cast<GSpacing>(nChunkXSize * sizeof(float)),
                             nullptr) != CE_None)
                {
                    CPLFree(pabyMaskData);
                    return CE_Failure;
                }
            }
            else
            {
                poBlock = GetLockedBlockRef(iXBlock, iYBlock);
                if (poBlock == nullptr)
                {
                    CPLFree(pabyMaskData);
                    return CE_Failure;
                }
            }

            const void *const pData =
                poBlock ? poBlock->GetDataRef() : pafTemp.get();

            if (bFloat32Optim)
            {
                const float *const pafSrcData =
                    static_cast<const float *>(pData);

                const bool bHasNoData = sNoDataValues.bGotFloatNoDataValue &&
                                        !std::isnan(sNoDataValues.fNoDataValue);
                const int nTasks = std::min(nYCheck, nThreads);
                const int nRowsPerTask = cpl::div_round_up(nYCheck, nTasks);
                tasksFloat32.clear();
                for (int i = 0; i < nTasks; ++i)
                {
                    StatisticsTaskFloat32 task;
                    task.eDataType = eDataType;
                    task.bHasNoData = bHasNoData;
                    task.psNoDataValues = &sNoDataValues;
                    task.nChunkXSize = nChunkXSize;
                    task.fMin = fMin;
                    task.fMax = fMax;
                    task.pafSrcData = pafSrcData + static_cast<size_t>(i) *
                                                       nRowsPerTask *
                                                       nChunkXSize;
                    task.nXCheck = nXCheck;
                    task.nYCheck =
                        std::min(nRowsPerTask, nYCheck - i * nRowsPerTask);
                    tasksFloat32.emplace_back(std::move(task));
                }
                if (psThreadPool)
                {
                    auto poJobQueue = psThreadPool->CreateJobQueue();
                    for (auto &task : tasksFloat32)
                    {
                        poJobQueue->SubmitJob([&task]() { task.Perform(); });
                    }
                    poJobQueue->WaitCompletion();
                }
                else
                {
                    tasksFloat32[0].Perform();
                }

                for (const auto &task : tasksFloat32)
                {
                    if (task.dfBlockValidCount > 0)
                    {
                        fMin = std::min(fMin, task.fMin);
                        fMax = std::max(fMax, task.fMax);

                        // Update the global mean and M2 (the difference of the
                        // square to the mean) from the values of the block
                        // using https://en.wikipedia.org/wiki/Algorithms_for_calculating_variance#Parallel_algorithm
                        const auto nNewValidCount =
                            nValidCount +
                            static_cast<int>(task.dfBlockValidCount);
                        dfM2 += task.dfBlockM2;
                        if (task.dfBlockMean != dfMean)
                        {
                            if (nValidCount == 0)
                            {
                                dfMean = task.dfBlockMean;
                            }
                            else
                            {
                                const double dfDelta =
                                    task.dfBlockMean - dfMean;
                                const double dfNewValidCount =
                                    static_cast<double>(nNewValidCount);
                                dfMean += dfDelta * (task.dfBlockValidCount /
                                                     dfNewValidCount);
                                dfM2 += dfDelta * dfDelta *
                                        static_cast<double>(nValidCount) *
                                        task.dfBlockValidCount /
                                        dfNewValidCount;
                            }
                        }
                        nValidCount = nNewValidCount;
                    }
                }
            }

#if defined(__x86_64__) || defined(_M_X64) || defined(USE_NEON_OPTIMIZATIONS)
            else if (bFloat64Optim)
            {
                const bool bHasNoData =
                    sNoDataValues.bGotNoDataValue &&
                    !std::isnan(sNoDataValues.dfNoDataValue);
                double dfBlockMean = 0;
                double dfBlockM2 = 0;
                double dfBlockValidCount = 0;
                for (int iY = 0; iY < nYCheck; iY++)
                {
                    const int iOffset = iY * nChunkXSize;
                    if (dfBlockValidCount != 0 && dfMin != dfMax)
                    {
                        int iX = 0;
                        if (bHasNoData)
                        {
                            iX = ComputeStatisticsFloat64_SSE2<
                                /* bCheckMinEqMax = */ false,
                                /* bHasNoData = */ true>(
                                static_cast<const double *>(pData) + iOffset,
                                sNoDataValues.dfNoDataValue, iX, nXCheck, dfMin,
                                dfMax, dfBlockMean, dfBlockM2,
                                dfBlockValidCount);
                        }
                        else
                        {
                            iX = ComputeStatisticsFloat64_SSE2<
                                /* bCheckMinEqMax = */ false,
                                /* bHasNoData = */ false>(
                                static_cast<const double *>(pData) + iOffset,
                                sNoDataValues.dfNoDataValue, iX, nXCheck, dfMin,
                                dfMax, dfBlockMean, dfBlockM2,
                                dfBlockValidCount);
                        }
                        for (; iX < nXCheck; iX++)
                        {
                            const double dfValue = static_cast<const double *>(
                                pData)[iOffset + iX];
                            if (std::isnan(dfValue) ||
                                (bHasNoData &&
                                 dfValue == sNoDataValues.dfNoDataValue))
                                continue;
                            dfMin = std::min(dfMin, dfValue);
                            dfMax = std::max(dfMax, dfValue);
                            dfBlockValidCount += 1.0;
                            const double dfDelta = dfValue - dfBlockMean;
                            dfBlockMean += dfDelta / dfBlockValidCount;
                            dfBlockM2 += dfDelta * (dfValue - dfBlockMean);
                        }
                    }
                    else
                    {
                        int iX = 0;
                        if (dfBlockValidCount == 0)
                        {
                            for (; iX < nXCheck; iX++)
                            {
                                const double dfValue =
                                    static_cast<const double *>(
                                        pData)[iOffset + iX];
                                if (std::isnan(dfValue) ||
                                    (bHasNoData &&
                                     dfValue == sNoDataValues.dfNoDataValue))
                                    continue;
                                dfMin = std::min(dfMin, dfValue);
                                dfMax = std::max(dfMax, dfValue);
                                dfBlockValidCount = 1;
                                dfBlockMean = dfValue;
                                iX++;
                                break;
                            }
                        }
                        if (bHasNoData)
                        {
                            iX = ComputeStatisticsFloat64_SSE2<
                                /* bCheckMinEqMax = */ true,
                                /* bHasNoData = */ true>(
                                static_cast<const double *>(pData) + iOffset,
                                sNoDataValues.dfNoDataValue, iX, nXCheck, dfMin,
                                dfMax, dfBlockMean, dfBlockM2,
                                dfBlockValidCount);
                        }
                        else
                        {
                            iX = ComputeStatisticsFloat64_SSE2<
                                /* bCheckMinEqMax = */ true,
                                /* bHasNoData = */ false>(
                                static_cast<const double *>(pData) + iOffset,
                                sNoDataValues.dfNoDataValue, iX, nXCheck, dfMin,
                                dfMax, dfBlockMean, dfBlockM2,
                                dfBlockValidCount);
                        }
                        for (; iX < nXCheck; iX++)
                        {
                            const double dfValue = static_cast<const double *>(
                                pData)[iOffset + iX];
                            if (std::isnan(dfValue) ||
                                (bHasNoData &&
                                 dfValue == sNoDataValues.dfNoDataValue))
                                continue;
                            dfMin = std::min(dfMin, dfValue);
                            dfMax = std::max(dfMax, dfValue);
                            dfBlockValidCount += 1.0;
                            if (dfMin != dfMax)
                            {
                                const double dfDelta = dfValue - dfBlockMean;
                                dfBlockMean += dfDelta / dfBlockValidCount;
                                dfBlockM2 += dfDelta * (dfValue - dfBlockMean);
                            }
                        }
                    }
                }

                if (dfBlockValidCount > 0)
                {
                    // Update the global mean and M2 (the difference of the
                    // square to the mean) from the values of the block
                    // using https://en.wikipedia.org/wiki/Algorithms_for_calculating_variance#Parallel_algorithm
                    const auto nNewValidCount =
                        nValidCount + static_cast<int>(dfBlockValidCount);
                    dfM2 += dfBlockM2;
                    if (dfBlockMean != dfMean)
                    {
                        if (nValidCount == 0)
                        {
                            dfMean = dfBlockMean;
                        }
                        else
                        {
                            const double dfDelta = dfBlockMean - dfMean;
                            const double dfNewValidCount =
                                static_cast<double>(nNewValidCount);
                            dfMean +=
                                dfDelta * (dfBlockValidCount / dfNewValidCount);
                            dfM2 += dfDelta * dfDelta *
                                    static_cast<double>(nValidCount) *
                                    dfBlockValidCount / dfNewValidCount;
                        }
                    }
                    nValidCount = nNewValidCount;
                }
            }
#endif  // #if defined(__x86_64__) || defined(_M_X64) || defined(USE_NEON_OPTIMIZATIONS)

            else
            {
                // This isn't the fastest way to do this, but is easier for now.
                for (int iY = 0; iY < nYCheck; iY++)
                {
                    if (nValidCount && dfMin != dfMax)
                    {
                        for (int iX = 0; iX < nXCheck; iX++)
                        {
                            const GPtrDiff_t iOffset =
                                iX + static_cast<GPtrDiff_t>(iY) * nChunkXSize;
                            if (pabyMaskData && pabyMaskData[iOffset] == 0)
                                continue;

                            bool bValid = true;
                            double dfValue =
                                GetPixelValue(eDataType, bSignedByte, pData,
                                              iOffset, sNoDataValues, bValid);

                            if (!bValid)
                                continue;

                            dfMin = std::min(dfMin, dfValue);
                            dfMax = std::max(dfMax, dfValue);

                            nValidCount++;
                            const double dfDelta = dfValue - dfMean;
                            dfMean += dfDelta / nValidCount;
                            dfM2 += dfDelta * (dfValue - dfMean);
                        }
                    }
                    else
                    {
                        int iX = 0;
                        if (nValidCount == 0)
                        {
                            for (; iX < nXCheck; iX++)
                            {
                                const GPtrDiff_t iOffset =
                                    iX +
                                    static_cast<GPtrDiff_t>(iY) * nChunkXSize;
                                if (pabyMaskData && pabyMaskData[iOffset] == 0)
                                    continue;

                                bool bValid = true;
                                double dfValue = GetPixelValue(
                                    eDataType, bSignedByte, pData, iOffset,
                                    sNoDataValues, bValid);

                                if (!bValid)
                                    continue;

                                dfMin = dfValue;
                                dfMax = dfValue;
                                dfMean = dfValue;
                                nValidCount = 1;
                                iX++;
                                break;
                            }
                        }
                        for (; iX < nXCheck; iX++)
                        {
                            const GPtrDiff_t iOffset =
                                iX + static_cast<GPtrDiff_t>(iY) * nChunkXSize;
                            if (pabyMaskData && pabyMaskData[iOffset] == 0)
                                continue;

                            bool bValid = true;
                            double dfValue =
                                GetPixelValue(eDataType, bSignedByte, pData,
                                              iOffset, sNoDataValues, bValid);

                            if (!bValid)
                                continue;

                            dfMin = std::min(dfMin, dfValue);
                            dfMax = std::max(dfMax, dfValue);

                            nValidCount++;
                            if (dfMin != dfMax)
                            {
                                const double dfDelta = dfValue - dfMean;
                                dfMean += dfDelta / nValidCount;
                                dfM2 += dfDelta * (dfValue - dfMean);
                            }
                        }
                    }
                }
            }

            nSampleCount += static_cast<GUIntBig>(nXCheck) * nYCheck;

            if (poBlock)
                poBlock->DropLock();

            if (!pfnProgress(
                    static_cast<double>(iSampleBlock) /
                        (static_cast<double>(nChunksPerRow) * nChunksPerCol),
                    "Compute Statistics", pProgressData))
            {
                ReportError(CE_Failure, CPLE_UserInterrupt, "User terminated");
                CPLFree(pabyMaskData);
                return CE_Failure;
            }
        }

#undef nBlockXSize
#undef nBlockYSize
#undef nBlocksPerRow
#undef nBlocksPerColumn

        if (bFloat32Optim)
        {
            dfMin = static_cast<double>(fMin);
            dfMax = static_cast<double>(fMax);
        }
        CPLFree(pabyMaskData);
    }

    if (!pfnProgress(1.0, "Compute Statistics", pProgressData))
    {
        ReportError(CE_Failure, CPLE_UserInterrupt, "User terminated");
        return CE_Failure;
    }

    /* -------------------------------------------------------------------- */
    /*      Save computed information.                                      */
    /* -------------------------------------------------------------------- */
    const double dfStdDev =
        nValidCount > 0 ? std::sqrt(dfM2 / nValidCount) : 0.0;

    if (nValidCount > 0)
    {
        if (bSetStatistics)
        {
            if (bApproxOK)
            {
                SetMetadataItem("STATISTICS_APPROXIMATE", "YES");
            }
            else if (GetMetadataItem("STATISTICS_APPROXIMATE"))
            {
                SetMetadataItem("STATISTICS_APPROXIMATE", nullptr);
            }
            SetStatistics(dfMin, dfMax, dfMean, dfStdDev);
        }
    }
    else
    {
        dfMin = 0.0;
        dfMax = 0.0;
    }

    if (bSetStatistics)
        SetValidPercent(nSampleCount, nValidCount);

    /* -------------------------------------------------------------------- */
    /*      Record results.                                                 */
    /* -------------------------------------------------------------------- */
    if (pdfMin != nullptr)
        *pdfMin = dfMin;
    if (pdfMax != nullptr)
        *pdfMax = dfMax;

    if (pdfMean != nullptr)
        *pdfMean = dfMean;

    if (pdfStdDev != nullptr)
        *pdfStdDev = dfStdDev;

    if (nValidCount > 0)
        return CE_None;

    ReportError(
        CE_Failure, CPLE_AppDefined,
        "Failed to compute statistics, no valid pixels found in sampling.");
    return CE_Failure;
}

/************************************************************************/
/*                    GDALComputeRasterStatistics()                     */
/************************************************************************/

/**
 * \brief Compute image statistics.
 *
 * @see GDALComputeRasterStatisticsEx()
 * @see GDALRasterBand::ComputeStatistics()
 */

CPLErr CPL_STDCALL GDALComputeRasterStatistics(GDALRasterBandH hBand,
                                               int bApproxOK, double *pdfMin,
                                               double *pdfMax, double *pdfMean,
                                               double *pdfStdDev,
                                               GDALProgressFunc pfnProgress,
                                               void *pProgressData)

{
    VALIDATE_POINTER1(hBand, "GDALComputeRasterStatistics", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);

    return poBand->ComputeStatistics(bApproxOK, pdfMin, pdfMax, pdfMean,
                                     pdfStdDev, pfnProgress, pProgressData,
                                     nullptr);
}

/************************************************************************/
/*                   GDALComputeRasterStatisticsEx()                    */
/************************************************************************/

/**
 * \brief Compute image statistics.
 *
 * @see GDALRasterBand::ComputeStatistics()
 *
 * @since 3.14
 */

CPLErr GDALComputeRasterStatisticsEx(GDALRasterBandH hBand, int bApproxOK,
                                     double *pdfMin, double *pdfMax,
                                     double *pdfMean, double *pdfStdDev,
                                     GDALProgressFunc pfnProgress,
                                     void *pProgressData,
                                     CSLConstList papszOptions)

{
    VALIDATE_POINTER1(hBand, "GDALComputeRasterStatisticsEx", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);

    return poBand->ComputeStatistics(bApproxOK, pdfMin, pdfMax, pdfMean,
                                     pdfStdDev, pfnProgress, pProgressData,
                                     papszOptions);
}

/************************************************************************/
/*                           SetStatistics()                            */
/************************************************************************/

/**
 * \brief Set statistics on band.
 *
 * This method can be used to store min/max/mean/standard deviation
 * statistics on a raster band.
 *
 * The default implementation stores them as metadata, and will only work
 * on formats that can save arbitrary metadata.  This method cannot detect
 * whether metadata will be properly saved and so may return CE_None even
 * if the statistics will never be saved.
 *
 * This method is the same as the C function GDALSetRasterStatistics().
 *
 * @param dfMin minimum pixel value.
 *
 * @param dfMax maximum pixel value.
 *
 * @param dfMean mean (average) of all pixel values.
 *
 * @param dfStdDev Standard deviation of all pixel values.
 *
 * @return CE_None on success or CE_Failure on failure.
 */

CPLErr GDALRasterBand::SetStatistics(double dfMin, double dfMax, double dfMean,
                                     double dfStdDev)

{
    char szValue[128] = {0};

    CPLsnprintf(szValue, sizeof(szValue), "%.14g", dfMin);
    SetMetadataItem("STATISTICS_MINIMUM", szValue);

    CPLsnprintf(szValue, sizeof(szValue), "%.14g", dfMax);
    SetMetadataItem("STATISTICS_MAXIMUM", szValue);

    CPLsnprintf(szValue, sizeof(szValue), "%.14g", dfMean);
    SetMetadataItem("STATISTICS_MEAN", szValue);

    CPLsnprintf(szValue, sizeof(szValue), "%.14g", dfStdDev);
    SetMetadataItem("STATISTICS_STDDEV", szValue);

    return CE_None;
}

/************************************************************************/
/*                      GDALSetRasterStatistics()                       */
/************************************************************************/

/**
 * \brief Set statistics on band.
 *
 * @see GDALRasterBand::SetStatistics()
 */

CPLErr CPL_STDCALL GDALSetRasterStatistics(GDALRasterBandH hBand, double dfMin,
                                           double dfMax, double dfMean,
                                           double dfStdDev)

{
    VALIDATE_POINTER1(hBand, "GDALSetRasterStatistics", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);
    return poBand->SetStatistics(dfMin, dfMax, dfMean, dfStdDev);
}

/************************************************************************/
/*                        ComputeRasterMinMax()                         */
/************************************************************************/

template <class T, bool HAS_NODATA>
static void ComputeMinMax(const T *buffer, size_t nElts, T nodataValue, T *pMin,
                          T *pMax)
{
    T min0 = *pMin;
    T max0 = *pMax;
    T min1 = *pMin;
    T max1 = *pMax;
    size_t i;
    for (i = 0; i + 1 < nElts; i += 2)
    {
        if (!HAS_NODATA || buffer[i] != nodataValue)
        {
            min0 = std::min(min0, buffer[i]);
            max0 = std::max(max0, buffer[i]);
        }
        if (!HAS_NODATA || buffer[i + 1] != nodataValue)
        {
            min1 = std::min(min1, buffer[i + 1]);
            max1 = std::max(max1, buffer[i + 1]);
        }
    }
    T min = std::min(min0, min1);
    T max = std::max(max0, max1);
    if (i < nElts)
    {
        if (!HAS_NODATA || buffer[i] != nodataValue)
        {
            min = std::min(min, buffer[i]);
            max = std::max(max, buffer[i]);
        }
    }
    *pMin = min;
    *pMax = max;
}

template <GDALDataType eDataType, bool bSignedByte>
static void
ComputeMinMaxGeneric(const void *pData, int nXCheck, int nYCheck,
                     int nBlockXSize, const GDALNoDataValues &sNoDataValues,
                     const GByte *pabyMaskData, double &dfMin, double &dfMax)
{
    double dfLocalMin = dfMin;
    double dfLocalMax = dfMax;

    for (int iY = 0; iY < nYCheck; iY++)
    {
        for (int iX = 0; iX < nXCheck; iX++)
        {
            const GPtrDiff_t iOffset =
                iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
            if (pabyMaskData && pabyMaskData[iOffset] == 0)
                continue;
            bool bValid = true;
            double dfValue = GetPixelValue(eDataType, bSignedByte, pData,
                                           iOffset, sNoDataValues, bValid);
            if (!bValid)
                continue;

            dfLocalMin = std::min(dfLocalMin, dfValue);
            dfLocalMax = std::max(dfLocalMax, dfValue);
        }
    }

    dfMin = dfLocalMin;
    dfMax = dfLocalMax;
}

static void ComputeMinMaxGeneric(const void *pData, GDALDataType eDataType,
                                 bool bSignedByte, int nXCheck, int nYCheck,
                                 int nBlockXSize,
                                 const GDALNoDataValues &sNoDataValues,
                                 const GByte *pabyMaskData, double &dfMin,
                                 double &dfMax)
{
    switch (eDataType)
    {
        case GDT_Unknown:
            CPLAssert(false);
            break;
        case GDT_UInt8:
            if (bSignedByte)
            {
                ComputeMinMaxGeneric<GDT_UInt8, true>(
                    pData, nXCheck, nYCheck, nBlockXSize, sNoDataValues,
                    pabyMaskData, dfMin, dfMax);
            }
            else
            {
                ComputeMinMaxGeneric<GDT_UInt8, false>(
                    pData, nXCheck, nYCheck, nBlockXSize, sNoDataValues,
                    pabyMaskData, dfMin, dfMax);
            }
            break;
        case GDT_Int8:
            ComputeMinMaxGeneric<GDT_Int8, false>(pData, nXCheck, nYCheck,
                                                  nBlockXSize, sNoDataValues,
                                                  pabyMaskData, dfMin, dfMax);
            break;
        case GDT_UInt16:
            ComputeMinMaxGeneric<GDT_UInt16, false>(pData, nXCheck, nYCheck,
                                                    nBlockXSize, sNoDataValues,
                                                    pabyMaskData, dfMin, dfMax);
            break;
        case GDT_Int16:
            ComputeMinMaxGeneric<GDT_Int16, false>(pData, nXCheck, nYCheck,
                                                   nBlockXSize, sNoDataValues,
                                                   pabyMaskData, dfMin, dfMax);
            break;
        case GDT_UInt32:
            ComputeMinMaxGeneric<GDT_UInt32, false>(pData, nXCheck, nYCheck,
                                                    nBlockXSize, sNoDataValues,
                                                    pabyMaskData, dfMin, dfMax);
            break;
        case GDT_Int32:
            ComputeMinMaxGeneric<GDT_Int32, false>(pData, nXCheck, nYCheck,
                                                   nBlockXSize, sNoDataValues,
                                                   pabyMaskData, dfMin, dfMax);
            break;
        case GDT_UInt64:
            ComputeMinMaxGeneric<GDT_UInt64, false>(pData, nXCheck, nYCheck,
                                                    nBlockXSize, sNoDataValues,
                                                    pabyMaskData, dfMin, dfMax);
            break;
        case GDT_Int64:
            ComputeMinMaxGeneric<GDT_Int64, false>(pData, nXCheck, nYCheck,
                                                   nBlockXSize, sNoDataValues,
                                                   pabyMaskData, dfMin, dfMax);
            break;
        case GDT_Float16:
            ComputeMinMaxGeneric<GDT_Float16, false>(
                pData, nXCheck, nYCheck, nBlockXSize, sNoDataValues,
                pabyMaskData, dfMin, dfMax);
            break;
        case GDT_Float32:
            ComputeMinMaxGeneric<GDT_Float32, false>(
                pData, nXCheck, nYCheck, nBlockXSize, sNoDataValues,
                pabyMaskData, dfMin, dfMax);
            break;
        case GDT_Float64:
            ComputeMinMaxGeneric<GDT_Float64, false>(
                pData, nXCheck, nYCheck, nBlockXSize, sNoDataValues,
                pabyMaskData, dfMin, dfMax);
            break;
        case GDT_CInt16:
            ComputeMinMaxGeneric<GDT_CInt16, false>(pData, nXCheck, nYCheck,
                                                    nBlockXSize, sNoDataValues,
                                                    pabyMaskData, dfMin, dfMax);
            break;
        case GDT_CInt32:
            ComputeMinMaxGeneric<GDT_CInt32, false>(pData, nXCheck, nYCheck,
                                                    nBlockXSize, sNoDataValues,
                                                    pabyMaskData, dfMin, dfMax);
            break;
        case GDT_CFloat16:
            ComputeMinMaxGeneric<GDT_CFloat16, false>(
                pData, nXCheck, nYCheck, nBlockXSize, sNoDataValues,
                pabyMaskData, dfMin, dfMax);
            break;
        case GDT_CFloat32:
            ComputeMinMaxGeneric<GDT_CFloat32, false>(
                pData, nXCheck, nYCheck, nBlockXSize, sNoDataValues,
                pabyMaskData, dfMin, dfMax);
            break;
        case GDT_CFloat64:
            ComputeMinMaxGeneric<GDT_CFloat64, false>(
                pData, nXCheck, nYCheck, nBlockXSize, sNoDataValues,
                pabyMaskData, dfMin, dfMax);
            break;
        case GDT_TypeCount:
            CPLAssert(false);
            break;
    }
}

static bool ComputeMinMaxGenericIterBlocks(
    GDALRasterBand *poBand, GDALDataType eDataType, bool bSignedByte,
    GIntBig nTotalBlocks, int nSampleRate, int nBlocksPerRow,
    const GDALNoDataValues &sNoDataValues, GDALRasterBand *poMaskBand,
    double &dfMin, double &dfMax)

{
    GByte *pabyMaskData = nullptr;
    int nBlockXSize, nBlockYSize;
    poBand->GetBlockSize(&nBlockXSize, &nBlockYSize);

    if (poMaskBand)
    {
        pabyMaskData =
            static_cast<GByte *>(VSI_MALLOC2_VERBOSE(nBlockXSize, nBlockYSize));
        if (!pabyMaskData)
        {
            return false;
        }
    }

    for (GIntBig iSampleBlock = 0; iSampleBlock < nTotalBlocks;
         iSampleBlock += nSampleRate)
    {
        const int iYBlock = static_cast<int>(iSampleBlock / nBlocksPerRow);
        const int iXBlock = static_cast<int>(iSampleBlock % nBlocksPerRow);

        int nXCheck = 0, nYCheck = 0;
        poBand->GetActualBlockSize(iXBlock, iYBlock, &nXCheck, &nYCheck);

        if (poMaskBand &&
            poMaskBand->RasterIO(GF_Read, iXBlock * nBlockXSize,
                                 iYBlock * nBlockYSize, nXCheck, nYCheck,
                                 pabyMaskData, nXCheck, nYCheck, GDT_UInt8, 0,
                                 nBlockXSize, nullptr) != CE_None)
        {
            CPLFree(pabyMaskData);
            return false;
        }

        GDALRasterBlock *poBlock = poBand->GetLockedBlockRef(iXBlock, iYBlock);
        if (poBlock == nullptr)
        {
            CPLFree(pabyMaskData);
            return false;
        }

        void *const pData = poBlock->GetDataRef();

        ComputeMinMaxGeneric(pData, eDataType, bSignedByte, nXCheck, nYCheck,
                             nBlockXSize, sNoDataValues, pabyMaskData, dfMin,
                             dfMax);

        poBlock->DropLock();
    }

    CPLFree(pabyMaskData);
    return true;
}

/**
 * \brief Compute the min/max values for a band.
 *
 * If approximate is OK, then the band's GetMinimum()/GetMaximum() will
 * be trusted.  If it doesn't work, a subsample of blocks will be read to
 * get an approximate min/max.  If the band has a nodata value it will
 * be excluded from the minimum and maximum.
 *
 * If bApprox is FALSE, then all pixels will be read and used to compute
 * an exact range.
 *
 * This method is the same as the C function GDALComputeRasterMinMax().
 *
 * @param bApproxOK TRUE if an approximate (faster) answer is OK, otherwise
 * FALSE.
 * @param adfMinMax the array in which the minimum (adfMinMax[0]) and the
 * maximum (adfMinMax[1]) are returned.
 *
 * @return CE_None on success or CE_Failure on failure.
 */

CPLErr GDALRasterBand::ComputeRasterMinMax(int bApproxOK, double *adfMinMax)
{
    /* -------------------------------------------------------------------- */
    /*      Does the driver already know the min/max?                       */
    /* -------------------------------------------------------------------- */
    if (bApproxOK)
    {
        int bSuccessMin = FALSE;
        int bSuccessMax = FALSE;

        double dfMin = GetMinimum(&bSuccessMin);
        double dfMax = GetMaximum(&bSuccessMax);

        if (bSuccessMin && bSuccessMax)
        {
            adfMinMax[0] = dfMin;
            adfMinMax[1] = dfMax;
            return CE_None;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      If we have overview bands, use them for min/max.                */
    /* -------------------------------------------------------------------- */
    // cppcheck-suppress knownConditionTrueFalse
    if (bApproxOK && GetOverviewCount() > 0 && !HasArbitraryOverviews())
    {
        GDALRasterBand *poBand =
            GetRasterSampleOverview(GDALSTAT_APPROX_NUMSAMPLES);

        if (poBand != this)
            return poBand->ComputeRasterMinMax(FALSE, adfMinMax);
    }

    /* -------------------------------------------------------------------- */
    /*      Read actual data and compute minimum and maximum.               */
    /* -------------------------------------------------------------------- */
    GDALNoDataValues sNoDataValues(this, eDataType);
    GDALRasterBand *poMaskBand = nullptr;
    if (!sNoDataValues.bGotNoDataValue)
    {
        const int l_nMaskFlags = GetMaskFlags();
        if (l_nMaskFlags != GMF_ALL_VALID &&
            GetColorInterpretation() != GCI_AlphaBand)
        {
            poMaskBand = GetMaskBand();
        }
    }

    if (!bApproxOK &&
        (eDataType == GDT_Int8 || eDataType == GDT_Int16 ||
         eDataType == GDT_UInt32 || eDataType == GDT_Int32 ||
         eDataType == GDT_UInt64 || eDataType == GDT_Int64 ||
         eDataType == GDT_Float16 || eDataType == GDT_Float32 ||
         eDataType == GDT_Float64) &&
        !poMaskBand)
    {
        CPLErr eErr = ComputeRasterMinMaxLocation(
            &adfMinMax[0], &adfMinMax[1], nullptr, nullptr, nullptr, nullptr);
        if (eErr == CE_Warning)
        {
            ReportError(CE_Failure, CPLE_AppDefined,
                        "Failed to compute min/max, no valid pixels found in "
                        "sampling.");
            eErr = CE_Failure;
        }
        return eErr;
    }

    bool bSignedByte = false;
    if (eDataType == GDT_UInt8)
    {
        EnablePixelTypeSignedByteWarning(false);
        const char *pszPixelType =
            GetMetadataItem("PIXELTYPE", GDAL_MDD_IMAGE_STRUCTURE);
        EnablePixelTypeSignedByteWarning(true);
        bSignedByte =
            pszPixelType != nullptr && EQUAL(pszPixelType, "SIGNEDBYTE");
    }

    GDALRasterIOExtraArg sExtraArg;
    INIT_RASTERIO_EXTRA_ARG(sExtraArg);

    GUInt32 nMin = (eDataType == GDT_UInt8)
                       ? 255
                       : 65535;  // used for GByte & GUInt16 cases
    GUInt32 nMax = 0;            // used for GByte & GUInt16 cases
    GInt16 nMinInt16 =
        std::numeric_limits<GInt16>::max();  // used for GInt16 case
    GInt16 nMaxInt16 =
        std::numeric_limits<GInt16>::lowest();  // used for GInt16 case
    double dfMin =
        std::numeric_limits<double>::infinity();  // used for generic code path
    double dfMax =
        -std::numeric_limits<double>::infinity();  // used for generic code path
    const bool bUseOptimizedPath =
        !poMaskBand && ((eDataType == GDT_UInt8 && !bSignedByte) ||
                        eDataType == GDT_Int16 || eDataType == GDT_UInt16);

    const auto ComputeMinMaxForBlock =
        [this, bSignedByte, &sNoDataValues, &nMin, &nMax, &nMinInt16,
         &nMaxInt16](const void *pData, int nXCheck, int nBufferWidth,
                     int nYCheck)
    {
        if (eDataType == GDT_UInt8 && !bSignedByte)
        {
            const bool bHasNoData =
                sNoDataValues.bGotNoDataValue &&
                GDALIsValueInRange<GByte>(sNoDataValues.dfNoDataValue) &&
                static_cast<GByte>(sNoDataValues.dfNoDataValue) ==
                    sNoDataValues.dfNoDataValue;
            const GUInt32 nNoDataValue =
                bHasNoData ? static_cast<GByte>(sNoDataValues.dfNoDataValue)
                           : 0;
            GUIntBig nSum, nSumSquare, nSampleCount, nValidCount;  // unused
            ComputeStatisticsInternal<GByte,
                                      /* COMPUTE_OTHER_STATS = */ false>::
                f(nXCheck, nBufferWidth, nYCheck,
                  static_cast<const GByte *>(pData), bHasNoData, nNoDataValue,
                  nMin, nMax, nSum, nSumSquare, nSampleCount, nValidCount);
        }
        else if (eDataType == GDT_UInt16)
        {
            const bool bHasNoData =
                sNoDataValues.bGotNoDataValue &&
                GDALIsValueInRange<GUInt16>(sNoDataValues.dfNoDataValue) &&
                static_cast<GUInt16>(sNoDataValues.dfNoDataValue) ==
                    sNoDataValues.dfNoDataValue;
            const GUInt32 nNoDataValue =
                bHasNoData ? static_cast<GUInt16>(sNoDataValues.dfNoDataValue)
                           : 0;
            GUIntBig nSum, nSumSquare, nSampleCount, nValidCount;  // unused
            ComputeStatisticsInternal<GUInt16,
                                      /* COMPUTE_OTHER_STATS = */ false>::
                f(nXCheck, nBufferWidth, nYCheck,
                  static_cast<const GUInt16 *>(pData), bHasNoData, nNoDataValue,
                  nMin, nMax, nSum, nSumSquare, nSampleCount, nValidCount);
        }
        else if (eDataType == GDT_Int16)
        {
            const bool bHasNoData =
                sNoDataValues.bGotNoDataValue &&
                GDALIsValueInRange<int16_t>(sNoDataValues.dfNoDataValue) &&
                static_cast<int16_t>(sNoDataValues.dfNoDataValue) ==
                    sNoDataValues.dfNoDataValue;
            if (bHasNoData)
            {
                const int16_t nNoDataValue =
                    static_cast<int16_t>(sNoDataValues.dfNoDataValue);
                for (int iY = 0; iY < nYCheck; iY++)
                {
                    ComputeMinMax<int16_t, true>(
                        static_cast<const int16_t *>(pData) +
                            static_cast<size_t>(iY) * nBufferWidth,
                        nXCheck, nNoDataValue, &nMinInt16, &nMaxInt16);
                }
            }
            else
            {
                for (int iY = 0; iY < nYCheck; iY++)
                {
                    ComputeMinMax<int16_t, false>(
                        static_cast<const int16_t *>(pData) +
                            static_cast<size_t>(iY) * nBufferWidth,
                        nXCheck, 0, &nMinInt16, &nMaxInt16);
                }
            }
        }
    };

    if (bApproxOK && HasArbitraryOverviews())
    {
        /* --------------------------------------------------------------------
         */
        /*      Figure out how much the image should be reduced to get an */
        /*      approximate value. */
        /* --------------------------------------------------------------------
         */
        double dfReduction =
            std::sqrt(static_cast<double>(nRasterXSize) * nRasterYSize /
                      GDALSTAT_APPROX_NUMSAMPLES);

        int nXReduced = nRasterXSize;
        int nYReduced = nRasterYSize;
        if (dfReduction > 1.0)
        {
            nXReduced = static_cast<int>(nRasterXSize / dfReduction);
            nYReduced = static_cast<int>(nRasterYSize / dfReduction);

            // Catch the case of huge resizing ratios here
            if (nXReduced == 0)
                nXReduced = 1;
            if (nYReduced == 0)
                nYReduced = 1;
        }

        void *const pData = CPLMalloc(cpl::fits_on<int>(
            GDALGetDataTypeSizeBytes(eDataType) * nXReduced * nYReduced));

        const CPLErr eErr =
            IRasterIO(GF_Read, 0, 0, nRasterXSize, nRasterYSize, pData,
                      nXReduced, nYReduced, eDataType, 0, 0, &sExtraArg);
        if (eErr != CE_None)
        {
            CPLFree(pData);
            return eErr;
        }

        GByte *pabyMaskData = nullptr;
        if (poMaskBand)
        {
            pabyMaskData =
                static_cast<GByte *>(VSI_MALLOC2_VERBOSE(nXReduced, nYReduced));
            if (!pabyMaskData)
            {
                CPLFree(pData);
                return CE_Failure;
            }

            if (poMaskBand->RasterIO(GF_Read, 0, 0, nRasterXSize, nRasterYSize,
                                     pabyMaskData, nXReduced, nYReduced,
                                     GDT_UInt8, 0, 0, nullptr) != CE_None)
            {
                CPLFree(pData);
                CPLFree(pabyMaskData);
                return CE_Failure;
            }
        }

        if (bUseOptimizedPath)
        {
            ComputeMinMaxForBlock(pData, nXReduced, nXReduced, nYReduced);
        }
        else
        {
            ComputeMinMaxGeneric(pData, eDataType, bSignedByte, nXReduced,
                                 nYReduced, nXReduced, sNoDataValues,
                                 pabyMaskData, dfMin, dfMax);
        }

        CPLFree(pData);
        CPLFree(pabyMaskData);
    }

    else  // No arbitrary overviews
    {
        if (!InitBlockInfo())
            return CE_Failure;

        /* --------------------------------------------------------------------
         */
        /*      Figure out the ratio of blocks we will read to get an */
        /*      approximate value. */
        /* --------------------------------------------------------------------
         */
        int nSampleRate = 1;

        if (bApproxOK)
        {
            nSampleRate = static_cast<int>(
                std::max(1.0, std::sqrt(static_cast<double>(nBlocksPerRow) *
                                        nBlocksPerColumn)));
            // We want to avoid probing only the first column of blocks for
            // a square shaped raster, because it is not unlikely that it may
            // be padding only (#6378).
            if (nSampleRate == nBlocksPerRow && nBlocksPerRow > 1)
                nSampleRate += 1;
        }

        if (bUseOptimizedPath)
        {
            for (GIntBig iSampleBlock = 0;
                 iSampleBlock <
                 static_cast<GIntBig>(nBlocksPerRow) * nBlocksPerColumn;
                 iSampleBlock += nSampleRate)
            {
                const int iYBlock =
                    static_cast<int>(iSampleBlock / nBlocksPerRow);
                const int iXBlock =
                    static_cast<int>(iSampleBlock % nBlocksPerRow);

                GDALRasterBlock *poBlock = GetLockedBlockRef(iXBlock, iYBlock);
                if (poBlock == nullptr)
                    return CE_Failure;

                void *const pData = poBlock->GetDataRef();

                int nXCheck = 0, nYCheck = 0;
                GetActualBlockSize(iXBlock, iYBlock, &nXCheck, &nYCheck);

                ComputeMinMaxForBlock(pData, nXCheck, nBlockXSize, nYCheck);

                poBlock->DropLock();

                if (eDataType == GDT_UInt8 && !bSignedByte && nMin == 0 &&
                    nMax == 255)
                    break;
            }
        }
        else
        {
            const GIntBig nTotalBlocks =
                static_cast<GIntBig>(nBlocksPerRow) * nBlocksPerColumn;
            if (!ComputeMinMaxGenericIterBlocks(
                    this, eDataType, bSignedByte, nTotalBlocks, nSampleRate,
                    nBlocksPerRow, sNoDataValues, poMaskBand, dfMin, dfMax))
            {
                return CE_Failure;
            }
        }
    }

    if (bUseOptimizedPath)
    {
        if ((eDataType == GDT_UInt8 && !bSignedByte) || eDataType == GDT_UInt16)
        {
            dfMin = nMin;
            dfMax = nMax;
        }
        else if (eDataType == GDT_Int16)
        {
            dfMin = nMinInt16;
            dfMax = nMaxInt16;
        }
    }

    if (dfMin > dfMax)
    {
        adfMinMax[0] = 0;
        adfMinMax[1] = 0;
        ReportError(
            CE_Failure, CPLE_AppDefined,
            "Failed to compute min/max, no valid pixels found in sampling.");
        return CE_Failure;
    }

    adfMinMax[0] = dfMin;
    adfMinMax[1] = dfMax;

    return CE_None;
}

/************************************************************************/
/*                      GDALComputeRasterMinMax()                       */
/************************************************************************/

/**
 * \brief Compute the min/max values for a band.
 *
 * @see GDALRasterBand::ComputeRasterMinMax()
 *
 * @note Prior to GDAL 3.6, this function returned void
 */

CPLErr CPL_STDCALL GDALComputeRasterMinMax(GDALRasterBandH hBand, int bApproxOK,
                                           double adfMinMax[2])

{
    VALIDATE_POINTER1(hBand, "GDALComputeRasterMinMax", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);
    return poBand->ComputeRasterMinMax(bApproxOK, adfMinMax);
}

/************************************************************************/
/*                    ComputeRasterMinMaxLocation()                     */
/************************************************************************/

/**
 * \brief Compute the min/max values for a band, and their location.
 *
 * Pixels whose value matches the nodata value or are masked by the mask
 * band are ignored.
 *
 * If the minimum or maximum value is hit in several locations, it is not
 * specified which one will be returned.
 *
 * @param[out] pdfMin Pointer to the minimum value.
 * @param[out] pdfMax Pointer to the maximum value.
 * @param[out] pnMinX Pointer to the column where the minimum value is hit.
 * @param[out] pnMinY Pointer to the line where the minimum value is hit.
 * @param[out] pnMaxX Pointer to the column where the maximum value is hit.
 * @param[out] pnMaxY Pointer to the line where the maximum value is hit.
 *
 * @return CE_None in case of success, CE_Warning if there are no valid values,
 *         CE_Failure in case of error.
 *
 * @since GDAL 3.11
 */

CPLErr GDALRasterBand::ComputeRasterMinMaxLocation(double *pdfMin,
                                                   double *pdfMax, int *pnMinX,
                                                   int *pnMinY, int *pnMaxX,
                                                   int *pnMaxY)
{
    int nMinX = -1;
    int nMinY = -1;
    int nMaxX = -1;
    int nMaxY = -1;
    double dfMin = std::numeric_limits<double>::infinity();
    double dfMax = -std::numeric_limits<double>::infinity();
    if (pdfMin)
        *pdfMin = dfMin;
    if (pdfMax)
        *pdfMax = dfMax;
    if (pnMinX)
        *pnMinX = nMinX;
    if (pnMinY)
        *pnMinY = nMinY;
    if (pnMaxX)
        *pnMaxX = nMaxX;
    if (pnMaxY)
        *pnMaxY = nMaxY;

    if (GDALDataTypeIsComplex(eDataType))
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "Complex data type not supported");
        return CE_Failure;
    }

    if (!InitBlockInfo())
        return CE_Failure;

    GDALNoDataValues sNoDataValues(this, eDataType);
    GDALRasterBand *poMaskBand = nullptr;
    if (!sNoDataValues.bGotNoDataValue)
    {
        const int l_nMaskFlags = GetMaskFlags();
        if (l_nMaskFlags != GMF_ALL_VALID &&
            GetColorInterpretation() != GCI_AlphaBand)
        {
            poMaskBand = GetMaskBand();
        }
    }

    bool bSignedByte = false;
    if (eDataType == GDT_UInt8)
    {
        EnablePixelTypeSignedByteWarning(false);
        const char *pszPixelType =
            GetMetadataItem("PIXELTYPE", GDAL_MDD_IMAGE_STRUCTURE);
        EnablePixelTypeSignedByteWarning(true);
        bSignedByte =
            pszPixelType != nullptr && EQUAL(pszPixelType, "SIGNEDBYTE");
    }

    GByte *pabyMaskData = nullptr;
    if (poMaskBand)
    {
        pabyMaskData =
            static_cast<GByte *>(VSI_MALLOC2_VERBOSE(nBlockXSize, nBlockYSize));
        if (!pabyMaskData)
        {
            return CE_Failure;
        }
    }

    const GIntBig nTotalBlocks =
        static_cast<GIntBig>(nBlocksPerRow) * nBlocksPerColumn;
    bool bNeedsMin = pdfMin || pnMinX || pnMinY;
    bool bNeedsMax = pdfMax || pnMaxX || pnMaxY;
    for (GIntBig iBlock = 0; iBlock < nTotalBlocks; ++iBlock)
    {
        const int iYBlock = static_cast<int>(iBlock / nBlocksPerRow);
        const int iXBlock = static_cast<int>(iBlock % nBlocksPerRow);

        int nXCheck = 0, nYCheck = 0;
        GetActualBlockSize(iXBlock, iYBlock, &nXCheck, &nYCheck);

        if (poMaskBand &&
            poMaskBand->RasterIO(GF_Read, iXBlock * nBlockXSize,
                                 iYBlock * nBlockYSize, nXCheck, nYCheck,
                                 pabyMaskData, nXCheck, nYCheck, GDT_UInt8, 0,
                                 nBlockXSize, nullptr) != CE_None)
        {
            CPLFree(pabyMaskData);
            return CE_Failure;
        }

        GDALRasterBlock *poBlock = GetLockedBlockRef(iXBlock, iYBlock);
        if (poBlock == nullptr)
        {
            CPLFree(pabyMaskData);
            return CE_Failure;
        }

        void *const pData = poBlock->GetDataRef();

        if (poMaskBand || nYCheck < nBlockYSize || nXCheck < nBlockXSize)
        {
            for (int iY = 0; iY < nYCheck; ++iY)
            {
                for (int iX = 0; iX < nXCheck; ++iX)
                {
                    const GPtrDiff_t iOffset =
                        iX + static_cast<GPtrDiff_t>(iY) * nBlockXSize;
                    if (pabyMaskData && pabyMaskData[iOffset] == 0)
                        continue;
                    bool bValid = true;
                    double dfValue =
                        GetPixelValue(eDataType, bSignedByte, pData, iOffset,
                                      sNoDataValues, bValid);
                    if (!bValid)
                        continue;
                    if (dfValue < dfMin)
                    {
                        dfMin = dfValue;
                        nMinX = iXBlock * nBlockXSize + iX;
                        nMinY = iYBlock * nBlockYSize + iY;
                    }
                    if (dfValue > dfMax)
                    {
                        dfMax = dfValue;
                        nMaxX = iXBlock * nBlockXSize + iX;
                        nMaxY = iYBlock * nBlockYSize + iY;
                    }
                }
            }
        }
        else
        {
            size_t pos_min = 0;
            size_t pos_max = 0;
            const auto eEffectiveDT = bSignedByte ? GDT_Int8 : eDataType;
            if (bNeedsMin && bNeedsMax)
            {
                std::tie(pos_min, pos_max) = gdal::minmax_element(
                    pData, static_cast<size_t>(nBlockXSize) * nBlockYSize,
                    eEffectiveDT, CPL_TO_BOOL(sNoDataValues.bGotNoDataValue),
                    sNoDataValues.dfNoDataValue);
            }
            else if (bNeedsMin)
            {
                pos_min = gdal::min_element(
                    pData, static_cast<size_t>(nBlockXSize) * nBlockYSize,
                    eEffectiveDT, CPL_TO_BOOL(sNoDataValues.bGotNoDataValue),
                    sNoDataValues.dfNoDataValue);
            }
            else if (bNeedsMax)
            {
                pos_max = gdal::max_element(
                    pData, static_cast<size_t>(nBlockXSize) * nBlockYSize,
                    eEffectiveDT, CPL_TO_BOOL(sNoDataValues.bGotNoDataValue),
                    sNoDataValues.dfNoDataValue);
            }

            if (bNeedsMin)
            {
                const int nMinXBlock = static_cast<int>(pos_min % nBlockXSize);
                const int nMinYBlock = static_cast<int>(pos_min / nBlockXSize);
                bool bValid = true;
                const double dfMinValueBlock =
                    GetPixelValue(eDataType, bSignedByte, pData, pos_min,
                                  sNoDataValues, bValid);
                if (bValid && (dfMinValueBlock < dfMin || nMinX < 0))
                {
                    dfMin = dfMinValueBlock;
                    nMinX = iXBlock * nBlockXSize + nMinXBlock;
                    nMinY = iYBlock * nBlockYSize + nMinYBlock;
                }
            }

            if (bNeedsMax)
            {
                const int nMaxXBlock = static_cast<int>(pos_max % nBlockXSize);
                const int nMaxYBlock = static_cast<int>(pos_max / nBlockXSize);
                bool bValid = true;
                const double dfMaxValueBlock =
                    GetPixelValue(eDataType, bSignedByte, pData, pos_max,
                                  sNoDataValues, bValid);
                if (bValid && (dfMaxValueBlock > dfMax || nMaxX < 0))
                {
                    dfMax = dfMaxValueBlock;
                    nMaxX = iXBlock * nBlockXSize + nMaxXBlock;
                    nMaxY = iYBlock * nBlockYSize + nMaxYBlock;
                }
            }
        }

        poBlock->DropLock();

        if (eDataType == GDT_UInt8)
        {
            if (bNeedsMin && dfMin == 0)
            {
                bNeedsMin = false;
            }
            if (bNeedsMax && dfMax == 255)
            {
                bNeedsMax = false;
            }
            if (!bNeedsMin && !bNeedsMax)
            {
                break;
            }
        }
    }

    CPLFree(pabyMaskData);

    if (pdfMin)
        *pdfMin = dfMin;
    if (pdfMax)
        *pdfMax = dfMax;
    if (pnMinX)
        *pnMinX = nMinX;
    if (pnMinY)
        *pnMinY = nMinY;
    if (pnMaxX)
        *pnMaxX = nMaxX;
    if (pnMaxY)
        *pnMaxY = nMaxY;
    return ((bNeedsMin && nMinX < 0) || (bNeedsMax && nMaxX < 0)) ? CE_Warning
                                                                  : CE_None;
}

/************************************************************************/
/*                  GDALComputeRasterMinMaxLocation()                   */
/************************************************************************/

/**
 * \brief Compute the min/max values for a band, and their location.
 *
 * @see GDALRasterBand::ComputeRasterMinMax()
 * @since GDAL 3.11
 */

CPLErr GDALComputeRasterMinMaxLocation(GDALRasterBandH hBand, double *pdfMin,
                                       double *pdfMax, int *pnMinX, int *pnMinY,
                                       int *pnMaxX, int *pnMaxY)

{
    VALIDATE_POINTER1(hBand, "GDALComputeRasterMinMaxLocation", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);
    return poBand->ComputeRasterMinMaxLocation(pdfMin, pdfMax, pnMinX, pnMinY,
                                               pnMaxX, pnMaxY);
}

/************************************************************************/
/*                        SetDefaultHistogram()                         */
/************************************************************************/

/* FIXME : add proper documentation */
/**
 * \brief Set default histogram.
 *
 * This method is the same as the C function GDALSetDefaultHistogram() and
 * GDALSetDefaultHistogramEx()
 */
CPLErr GDALRasterBand::SetDefaultHistogram(double /* dfMin */,
                                           double /* dfMax */,
                                           int /* nBuckets */,
                                           GUIntBig * /* panHistogram */)

{
    if (!(GetMOFlags() & GMO_IGNORE_UNIMPLEMENTED))
        ReportError(CE_Failure, CPLE_NotSupported,
                    "SetDefaultHistogram() not implemented for this format.");

    return CE_Failure;
}

/************************************************************************/
/*                      GDALSetDefaultHistogram()                       */
/************************************************************************/

/**
 * \brief Set default histogram.
 *
 * Use GDALSetRasterHistogramEx() instead to be able to set counts exceeding
 * 2 billion.
 *
 * @see GDALRasterBand::SetDefaultHistogram()
 * @see GDALSetRasterHistogramEx()
 */

CPLErr CPL_STDCALL GDALSetDefaultHistogram(GDALRasterBandH hBand, double dfMin,
                                           double dfMax, int nBuckets,
                                           int *panHistogram)

{
    VALIDATE_POINTER1(hBand, "GDALSetDefaultHistogram", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);

    GUIntBig *panHistogramTemp =
        static_cast<GUIntBig *>(VSIMalloc2(sizeof(GUIntBig), nBuckets));
    if (panHistogramTemp == nullptr)
    {
        poBand->ReportError(CE_Failure, CPLE_OutOfMemory,
                            "Out of memory in GDALSetDefaultHistogram().");
        return CE_Failure;
    }

    for (int i = 0; i < nBuckets; ++i)
    {
        panHistogramTemp[i] = static_cast<GUIntBig>(panHistogram[i]);
    }

    const CPLErr eErr =
        poBand->SetDefaultHistogram(dfMin, dfMax, nBuckets, panHistogramTemp);

    CPLFree(panHistogramTemp);

    return eErr;
}

/************************************************************************/
/*                     GDALSetDefaultHistogramEx()                      */
/************************************************************************/

/**
 * \brief Set default histogram.
 *
 * @see GDALRasterBand::SetDefaultHistogram()
 *
 */

CPLErr CPL_STDCALL GDALSetDefaultHistogramEx(GDALRasterBandH hBand,
                                             double dfMin, double dfMax,
                                             int nBuckets,
                                             GUIntBig *panHistogram)

{
    VALIDATE_POINTER1(hBand, "GDALSetDefaultHistogramEx", CE_Failure);

    GDALRasterBand *poBand = GDALRasterBand::FromHandle(hBand);
    return poBand->SetDefaultHistogram(dfMin, dfMax, nBuckets, panHistogram);
}
