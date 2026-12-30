/******************************************************************************
 *
 * Project:  GDAL
 * Purpose:  Zarr driver
 * Author:   Even Rouault <even dot rouault at spatialys.com>
 *
 ******************************************************************************
 * Copyright (c) 2021, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#include "zarr.h"
#include "zarrdrivercore.h"
#include "vsikerchunk.h"

#include "cpl_minixml.h"

#include "gdalalgorithm.h"
#include "gdal_frmts.h"

#include <algorithm>
#include <cassert>
#include <cinttypes>
#include <cmath>
#include <limits>
#include <future>
#include <mutex>

#ifdef HAVE_BLOSC
#include <blosc.h>
#endif

/************************************************************************/
/*                            ZarrDataset()                             */
/************************************************************************/

ZarrDataset::ZarrDataset(const std::shared_ptr<ZarrGroupBase> &poRootGroup)
    : m_poRootGroup(poRootGroup)
{
}

/************************************************************************/
/*                            OpenMultidim()                            */
/************************************************************************/

GDALDataset *ZarrDataset::OpenMultidim(const char *pszFilename,
                                       bool bUpdateMode,
                                       CSLConstList papszOpenOptionsIn)
{
    CPLString osFilename(pszFilename);
    if (osFilename.back() == '/')
        osFilename.pop_back();

    auto poSharedResource = ZarrSharedResource::Create(osFilename, bUpdateMode);
    poSharedResource->SetOpenOptions(papszOpenOptionsIn);

    auto poRG = poSharedResource->GetRootGroup();
    if (!poRG)
    {
        // Kerchunk Parquet auto-detection: OpenRootGroup found a
        // .zmetadata with record_size, signaling a redirect.
        const auto &osKerchunkPath = poSharedResource->GetKerchunkParquetPath();
        if (!osKerchunkPath.empty())
            return OpenMultidim(osKerchunkPath.c_str(), bUpdateMode,
                                papszOpenOptionsIn);
        return nullptr;
    }
    return std::make_unique<ZarrDataset>(poRG).release();
}

/************************************************************************/
/*                            ExploreGroup()                            */
/************************************************************************/

static bool ExploreGroup(const std::shared_ptr<GDALGroup> &poGroup,
                         std::vector<std::string> &aosArrays, int nRecCount)
{
    if (nRecCount == 32)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "Too deep recursion level in ExploreGroup()");
        return false;
    }
    const auto aosGroupArrayNames = poGroup->GetMDArrayNames();
    for (const auto &osArrayName : aosGroupArrayNames)
    {
        std::string osArrayFullname = poGroup->GetFullName();
        if (osArrayName != "/")
        {
            if (osArrayFullname != "/")
                osArrayFullname += '/';
            osArrayFullname += osArrayName;
        }
        aosArrays.emplace_back(std::move(osArrayFullname));
        if (aosArrays.size() == 10000)
        {
            CPLError(CE_Failure, CPLE_NotSupported,
                     "Too many arrays found by ExploreGroup()");
            return false;
        }
    }

    const auto aosSubGroups = poGroup->GetGroupNames();
    for (const auto &osSubGroup : aosSubGroups)
    {
        const auto poSubGroup = poGroup->OpenGroup(osSubGroup);
        if (poSubGroup)
        {
            if (!ExploreGroup(poSubGroup, aosArrays, nRecCount + 1))
                return false;
        }
    }
    return true;
}

/************************************************************************/
/*                          GetMetadataItem()                           */
/************************************************************************/

const char *ZarrDataset::GetMetadataItem(const char *pszName,
                                         const char *pszDomain)
{
    if (pszDomain != nullptr && EQUAL(pszDomain, GDAL_MDD_SUBDATASETS))
        return m_aosSubdatasets.FetchNameValue(pszName);
    if (pszDomain != nullptr && EQUAL(pszDomain, GDAL_MDD_IMAGE_STRUCTURE))
        return GDALDataset::GetMetadataItem(pszName, pszDomain);
    return nullptr;
}

/************************************************************************/
/*                            GetMetadata()                             */
/************************************************************************/

CSLConstList ZarrDataset::GetMetadata(const char *pszDomain)
{
    if (pszDomain != nullptr && EQUAL(pszDomain, GDAL_MDD_SUBDATASETS))
        return m_aosSubdatasets.List();
    if (pszDomain != nullptr && EQUAL(pszDomain, GDAL_MDD_IMAGE_STRUCTURE))
        return GDALDataset::GetMetadata(pszDomain);
    return nullptr;
}

/************************************************************************/
/*                          IBuildOverviews()                           */
/************************************************************************/

CPLErr ZarrDataset::IBuildOverviews(const char *pszResampling, int nOverviews,
                                    const int *panOverviewList,
                                    int /* nListBands */,
                                    const int * /*panBandList*/,
                                    GDALProgressFunc pfnProgress,
                                    void *pProgressData,
                                    CSLConstList papszOptions)
{
    for (int i = 0; i < nBands; ++i)
    {
        auto poBand = cpl::down_cast<ZarrRasterBand *>(papoBands[i]);
        for (auto &[_, value] : poBand->m_oMapOverview)
        {
            poBand->m_aoOverviewOld.push_back(std::move(value));
        }
        poBand->m_oMapOverview.clear();
    }

    if (m_poSingleArray)
    {
        return m_poSingleArray->BuildOverviews(pszResampling, nOverviews,
                                               panOverviewList, pfnProgress,
                                               pProgressData, papszOptions);
    }
    else
    {
        CPLErr eErr = CE_None;
        for (int i = 0; i < nBands && eErr == CE_None; ++i)
        {
            std::unique_ptr<void, decltype(&GDALDestroyScaledProgress)>
                pScaledProgress(
                    GDALCreateScaledProgress(static_cast<double>(i) /
                                                 static_cast<double>(nBands),
                                             static_cast<double>(i + 1) /
                                                 static_cast<double>(nBands),
                                             pfnProgress, pProgressData),
                    GDALDestroyScaledProgress);
            eErr = cpl::down_cast<ZarrRasterBand *>(papoBands[i])
                       ->m_poArray->BuildOverviews(
                           pszResampling, nOverviews, panOverviewList,
                           pScaledProgress ? GDALScaledProgress : nullptr,
                           pScaledProgress.get(), papszOptions);
        }
        return eErr;
    }
}

/************************************************************************/
/*                       GetXYDimensionIndices()                        */
/************************************************************************/

static void GetXYDimensionIndices(const std::shared_ptr<GDALMDArray> &poArray,
                                  const GDALOpenInfo *poOpenInfo, size_t &iXDim,
                                  size_t &iYDim)
{
    const size_t nDims = poArray->GetDimensionCount();
    iYDim = nDims >= 2 ? nDims - 2 : 0;
    iXDim = nDims >= 2 ? nDims - 1 : 0;

    if (nDims >= 2)
    {
        const char *pszDimX =
            CSLFetchNameValue(poOpenInfo->papszOpenOptions, "DIM_X");
        const char *pszDimY =
            CSLFetchNameValue(poOpenInfo->papszOpenOptions, "DIM_Y");
        bool bFoundX = false;
        bool bFoundY = false;
        const auto &apoDims = poArray->GetDimensions();
        for (size_t i = 0; i < nDims; ++i)
        {
            if (pszDimX && apoDims[i]->GetName() == pszDimX)
            {
                bFoundX = true;
                iXDim = i;
            }
            else if (pszDimY && apoDims[i]->GetName() == pszDimY)
            {
                bFoundY = true;
                iYDim = i;
            }
            else if (!pszDimX &&
                     (apoDims[i]->GetType() == GDAL_DIM_TYPE_HORIZONTAL_X ||
                      apoDims[i]->GetName() == "X"))
                iXDim = i;
            else if (!pszDimY &&
                     (apoDims[i]->GetType() == GDAL_DIM_TYPE_HORIZONTAL_Y ||
                      apoDims[i]->GetName() == "Y"))
                iYDim = i;
        }
        if (pszDimX)
        {
            if (!bFoundX && CPLGetValueType(pszDimX) == CPL_VALUE_INTEGER)
            {
                const int nTmp = atoi(pszDimX);
                if (nTmp >= 0 && nTmp <= static_cast<int>(nDims))
                {
                    iXDim = nTmp;
                    bFoundX = true;
                }
            }
            if (!bFoundX)
            {
                CPLError(CE_Warning, CPLE_AppDefined,
                         "Cannot find dimension DIM_X=%s", pszDimX);
            }
        }
        if (pszDimY)
        {
            if (!bFoundY && CPLGetValueType(pszDimY) == CPL_VALUE_INTEGER)
            {
                const int nTmp = atoi(pszDimY);
                if (nTmp >= 0 && nTmp <= static_cast<int>(nDims))
                {
                    iYDim = nTmp;
                    bFoundY = true;
                }
            }
            if (!bFoundY)
            {
                CPLError(CE_Warning, CPLE_AppDefined,
                         "Cannot find dimension DIM_Y=%s", pszDimY);
            }
        }
    }
}

/************************************************************************/
/*                       GetExtraDimSampleCount()                       */
/************************************************************************/

static uint64_t
GetExtraDimSampleCount(const std::shared_ptr<GDALMDArray> &poArray,
                       size_t iXDim, size_t iYDim)
{
    uint64_t nExtraDimSamples = 1;
    const auto &apoDims = poArray->GetDimensions();
    for (size_t i = 0; i < apoDims.size(); ++i)
    {
        if (i != iXDim && i != iYDim)
            nExtraDimSamples *= apoDims[i]->GetSize();
    }
    return nExtraDimSamples;
}

/************************************************************************/
/*                        PrefetchCoordArrays()                         */
/************************************************************************/

// Warm g_oCoordCache by reading X and Y coordinate arrays in parallel.
// For remote datasets this avoids sequential HTTP round-trips in
// GuessGeoTransform() (can save ~800 ms).  Each ZarrArray has its own
// mutex and VSI opens independent handles, so sibling reads are safe.
static void PrefetchCoordArrays(const std::shared_ptr<GDALMDArray> &poArray,
                                size_t iXDim, size_t iYDim)
{
    const auto nDimCount = poArray->GetDimensionCount();
    if (nDimCount < 2 || iXDim >= nDimCount || iYDim >= nDimCount)
        return;
    const auto &dims = poArray->GetDimensions();
    auto poVarX = dims[iXDim]->GetIndexingVariable();
    auto poVarY = dims[iYDim]->GetIndexingVariable();
    if (!poVarX || poVarX->GetDimensionCount() != 1 || !poVarY ||
        poVarY->GetDimensionCount() != 1)
        return;
    if (VSIIsLocal(poVarX->GetFilename().c_str()))
        return;

    double dfXStart = 0, dfXSpacing = 0, dfYStart = 0, dfYSpacing = 0;
    auto futureX =
        std::async(std::launch::async, [&poVarX, &dfXStart, &dfXSpacing]()
                   { return poVarX->IsRegularlySpaced(dfXStart, dfXSpacing); });
    CPL_IGNORE_RET_VAL(poVarY->IsRegularlySpaced(dfYStart, dfYSpacing));
    CPL_IGNORE_RET_VAL(futureX.get());
}

/************************************************************************/
/*                                Open()                                */
/************************************************************************/

GDALDataset *ZarrDataset::Open(GDALOpenInfo *poOpenInfo)
{
    if (!ZARRDriverIdentify(poOpenInfo))
    {
        return nullptr;
    }

    // Used by gdal_translate kerchunk_ref.json kerchunk_parq.parq -of ZARR -co CONVERT_TO_KERCHUNK_PARQUET_REFERENCE=YES
    if (STARTS_WITH(poOpenInfo->pszFilename, "ZARR_DUMMY:"))
    {
        class ZarrDummyDataset final : public GDALDataset
        {
          public:
            ZarrDummyDataset()
            {
                nRasterXSize = 0;
                nRasterYSize = 0;
            }
        };

        auto poDS = std::make_unique<ZarrDummyDataset>();
        poDS->SetDescription(poOpenInfo->pszFilename + strlen("ZARR_DUMMY:"));
        return poDS.release();
    }

    const bool bKerchunkCached = CPLFetchBool(poOpenInfo->papszOpenOptions,
                                              "CACHE_KERCHUNK_JSON", false);

    if (ZARRIsLikelyKerchunkJSONRef(poOpenInfo))
    {
        GDALOpenInfo oOpenInfo(std::string("ZARR:\"")
                                   .append(bKerchunkCached
                                               ? JSON_REF_CACHED_FS_PREFIX
                                               : JSON_REF_FS_PREFIX)
                                   .append("{")
                                   .append(poOpenInfo->pszFilename)
                                   .append("}\"")
                                   .c_str(),
                               GA_ReadOnly);
        oOpenInfo.nOpenFlags = poOpenInfo->nOpenFlags;
        oOpenInfo.papszOpenOptions = poOpenInfo->papszOpenOptions;
        return Open(&oOpenInfo);
    }
    else if (STARTS_WITH(poOpenInfo->pszFilename, JSON_REF_FS_PREFIX) ||
             STARTS_WITH(poOpenInfo->pszFilename, JSON_REF_CACHED_FS_PREFIX))
    {
        GDALOpenInfo oOpenInfo(
            std::string("ZARR:").append(poOpenInfo->pszFilename).c_str(),
            GA_ReadOnly);
        oOpenInfo.nOpenFlags = poOpenInfo->nOpenFlags;
        oOpenInfo.papszOpenOptions = poOpenInfo->papszOpenOptions;
        return Open(&oOpenInfo);
    }

    CPLString osFilename(poOpenInfo->pszFilename);
    if (!poOpenInfo->bIsDirectory)
    {
        osFilename = CPLGetPathSafe(osFilename);
    }
    CPLString osArrayOfInterest;
    std::vector<uint64_t> anExtraDimIndices;
    if (STARTS_WITH(poOpenInfo->pszFilename, "ZARR:"))
    {
        const CPLStringList aosTokens(CSLTokenizeString2(
            poOpenInfo->pszFilename, ":", CSLT_HONOURSTRINGS));
        if (aosTokens.size() < 2)
            return nullptr;
        osFilename = aosTokens[1];

        if (!cpl::starts_with(osFilename, JSON_REF_FS_PREFIX) &&
            !cpl::starts_with(osFilename, JSON_REF_CACHED_FS_PREFIX) &&
            CPLGetExtensionSafe(osFilename) == "json")
        {
            VSIStatBufL sStat;
            if (VSIStatL(osFilename.c_str(), &sStat) == 0 &&
                !VSI_ISDIR(sStat.st_mode))
            {
                osFilename =
                    std::string(bKerchunkCached ? JSON_REF_CACHED_FS_PREFIX
                                                : JSON_REF_FS_PREFIX)
                        .append("{")
                        .append(osFilename)
                        .append("}");
            }
        }

        std::string osErrorMsg;
        if (osFilename == "http" || osFilename == "https")
        {
            osErrorMsg = "There is likely a quoting error of the whole "
                         "connection string, and the filename should "
                         "likely be prefixed with /vsicurl/";
        }
        else if (osFilename == "/vsicurl/http" ||
                 osFilename == "/vsicurl/https")
        {
            osErrorMsg = "There is likely a quoting error of the whole "
                         "connection string.";
        }
        else if (cpl::starts_with(osFilename, "http://") ||
                 cpl::starts_with(osFilename, "https://"))
        {
            osErrorMsg =
                "The filename should likely be prefixed with /vsicurl/";
        }
        if (!osErrorMsg.empty())
        {
            CPLError(CE_Failure, CPLE_AppDefined, "%s", osErrorMsg.c_str());
            return nullptr;
        }
        if (aosTokens.size() >= 3)
        {
            osArrayOfInterest = aosTokens[2];
            for (int i = 3; i < aosTokens.size(); ++i)
            {
                anExtraDimIndices.push_back(
                    static_cast<uint64_t>(CPLAtoGIntBig(aosTokens[i])));
            }
        }
    }

    auto poDSMultiDim = std::unique_ptr<GDALDataset>(
        OpenMultidim(osFilename.c_str(), poOpenInfo->eAccess == GA_Update,
                     poOpenInfo->papszOpenOptions));
    if (poDSMultiDim == nullptr ||
        (poOpenInfo->nOpenFlags & GDAL_OF_MULTIDIM_RASTER) != 0)
    {
        return poDSMultiDim.release();
    }

    auto poRG = poDSMultiDim->GetRootGroup();

    auto poDS = std::make_unique<ZarrDataset>(nullptr);
    std::shared_ptr<GDALMDArray> poMainArray;
    std::vector<std::string> aosArrays;
    std::string osMainArray;
    const bool bMultiband = CPLTestBool(
        CSLFetchNameValueDef(poOpenInfo->papszOpenOptions, "MULTIBAND", "YES"));
    size_t iXDim = 0;
    size_t iYDim = 0;

    if (!osArrayOfInterest.empty())
    {
        poMainArray = osArrayOfInterest == "/"
                          ? poRG->OpenMDArray("/")
                          : poRG->OpenMDArrayFromFullname(osArrayOfInterest);
        if (poMainArray == nullptr)
            return nullptr;
        GetXYDimensionIndices(poMainArray, poOpenInfo, iXDim, iYDim);

        if (poMainArray->GetDimensionCount() > 2)
        {
            if (anExtraDimIndices.empty())
            {
                const uint64_t nExtraDimSamples =
                    GetExtraDimSampleCount(poMainArray, iXDim, iYDim);
                if (bMultiband)
                {
                    if (nExtraDimSamples > 65536)  // arbitrary limit
                    {
                        if (poMainArray->GetDimensionCount() == 3)
                        {
                            CPLError(CE_Warning, CPLE_AppDefined,
                                     "Too many samples along the > 2D "
                                     "dimensions of %s. "
                                     "Use ZARR:\"%s\":%s:{i} syntax",
                                     osArrayOfInterest.c_str(),
                                     osFilename.c_str(),
                                     osArrayOfInterest.c_str());
                        }
                        else
                        {
                            CPLError(CE_Warning, CPLE_AppDefined,
                                     "Too many samples along the > 2D "
                                     "dimensions of %s. "
                                     "Use ZARR:\"%s\":%s:{i}:{j} syntax",
                                     osArrayOfInterest.c_str(),
                                     osFilename.c_str(),
                                     osArrayOfInterest.c_str());
                        }
                        return nullptr;
                    }
                }
                else if (nExtraDimSamples != 1)
                {
                    CPLError(CE_Failure, CPLE_AppDefined,
                             "Indices of extra dimensions must be specified");
                    return nullptr;
                }
            }
            else if (anExtraDimIndices.size() !=
                     poMainArray->GetDimensionCount() - 2)
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Wrong number of indices of extra dimensions");
                return nullptr;
            }
            else
            {
                for (const auto idx : anExtraDimIndices)
                {
                    poMainArray = poMainArray->at(idx);
                    if (poMainArray == nullptr)
                        return nullptr;
                }
                GetXYDimensionIndices(poMainArray, poOpenInfo, iXDim, iYDim);
            }
        }
        else if (!anExtraDimIndices.empty())
        {
            CPLError(CE_Failure, CPLE_AppDefined, "Unexpected extra indices");
            return nullptr;
        }
    }
    else
    {
        ExploreGroup(poRG, aosArrays, 0);
        if (aosArrays.empty())
            return nullptr;

        const bool bListAllArrays = CPLTestBool(CSLFetchNameValueDef(
            poOpenInfo->papszOpenOptions, "LIST_ALL_ARRAYS", "NO"));

        if (!bListAllArrays)
        {
            if (aosArrays.size() == 1)
            {
                poMainArray = poRG->OpenMDArrayFromFullname(aosArrays[0]);
                if (poMainArray)
                    osMainArray = poMainArray->GetFullName();
            }
            else  // at least 2 arrays
            {
                for (const auto &osArrayName : aosArrays)
                {
                    auto poArray = poRG->OpenMDArrayFromFullname(osArrayName);
                    if (poArray && poArray->GetDimensionCount() >= 2 &&
                        !cpl::contains(osArrayName, "/ovr_"))
                    {
                        if (osMainArray.empty())
                        {
                            poMainArray = std::move(poArray);
                            osMainArray = osArrayName;
                        }
                        else
                        {
                            poMainArray.reset();
                            osMainArray.clear();
                            break;
                        }
                    }
                }
            }

            if (poMainArray)
                GetXYDimensionIndices(poMainArray, poOpenInfo, iXDim, iYDim);
        }

        int iCountSubDS = 1;

        if (poMainArray && poMainArray->GetDimensionCount() > 2)
        {
            const auto &apoDims = poMainArray->GetDimensions();
            const uint64_t nExtraDimSamples =
                GetExtraDimSampleCount(poMainArray, iXDim, iYDim);
            if (nExtraDimSamples > 65536)  // arbitrary limit
            {
                if (apoDims.size() == 3)
                {
                    CPLError(
                        CE_Warning, CPLE_AppDefined,
                        "Too many samples along the > 2D dimensions of %s. "
                        "Use ZARR:\"%s\":%s:{i} syntax",
                        osMainArray.c_str(), osFilename.c_str(),
                        osMainArray.c_str());
                }
                else
                {
                    CPLError(
                        CE_Warning, CPLE_AppDefined,
                        "Too many samples along the > 2D dimensions of %s. "
                        "Use ZARR:\"%s\":%s:{i}:{j} syntax",
                        osMainArray.c_str(), osFilename.c_str(),
                        osMainArray.c_str());
                }
            }
            else if (nExtraDimSamples > 1 && bMultiband)
            {
                // nothing to do
            }
            else if (nExtraDimSamples > 1 && apoDims.size() == 3)
            {
                for (int i = 0; i < static_cast<int>(nExtraDimSamples); ++i)
                {
                    poDS->m_aosSubdatasets.AddString(CPLSPrintf(
                        "SUBDATASET_%d_NAME=ZARR:\"%s\":%s:%d", iCountSubDS,
                        osFilename.c_str(), osMainArray.c_str(), i));
                    poDS->m_aosSubdatasets.AddString(CPLSPrintf(
                        "SUBDATASET_%d_DESC=Array %s at index %d of %s",
                        iCountSubDS, osMainArray.c_str(), i,
                        apoDims[0]->GetName().c_str()));
                    ++iCountSubDS;
                }
            }
            else if (nExtraDimSamples > 1)
            {
                int nDimIdxI = 0;
                int nDimIdxJ = 0;
                for (int i = 0; i < static_cast<int>(nExtraDimSamples); ++i)
                {
                    poDS->m_aosSubdatasets.AddString(
                        CPLSPrintf("SUBDATASET_%d_NAME=ZARR:\"%s\":%s:%d:%d",
                                   iCountSubDS, osFilename.c_str(),
                                   osMainArray.c_str(), nDimIdxI, nDimIdxJ));
                    poDS->m_aosSubdatasets.AddString(
                        CPLSPrintf("SUBDATASET_%d_DESC=Array %s at "
                                   "index %d of %s and %d of %s",
                                   iCountSubDS, osMainArray.c_str(), nDimIdxI,
                                   apoDims[0]->GetName().c_str(), nDimIdxJ,
                                   apoDims[1]->GetName().c_str()));
                    ++iCountSubDS;
                    ++nDimIdxJ;
                    if (nDimIdxJ == static_cast<int>(apoDims[1]->GetSize()))
                    {
                        nDimIdxJ = 0;
                        ++nDimIdxI;
                    }
                }
            }
        }

        if (bListAllArrays || aosArrays.size() >= 2)
        {
            for (size_t i = 0; i < aosArrays.size(); ++i)
            {
                auto poArray = poRG->OpenMDArrayFromFullname(aosArrays[i]);
                if (poArray && (bListAllArrays || aosArrays[i].find("/ovr_") ==
                                                      std::string::npos))
                {
                    bool bAddSubDS = false;
                    if (bListAllArrays)
                    {
                        bAddSubDS = true;
                    }
                    else if (poArray->GetDimensionCount() >= 2)
                    {
                        bAddSubDS = true;
                    }
                    if (bAddSubDS)
                    {
                        std::string osDim;
                        const auto &apoDims = poArray->GetDimensions();
                        for (const auto &poDim : apoDims)
                        {
                            if (!osDim.empty())
                                osDim += 'x';
                            osDim += CPLSPrintf(
                                "%" PRIu64,
                                static_cast<uint64_t>(poDim->GetSize()));
                        }

                        std::string osDataType;
                        if (poArray->GetDataType().GetClass() == GEDTC_STRING)
                        {
                            osDataType = "string type";
                        }
                        else if (poArray->GetDataType().GetClass() ==
                                 GEDTC_NUMERIC)
                        {
                            osDataType = GDALGetDataTypeName(
                                poArray->GetDataType().GetNumericDataType());
                        }
                        else
                        {
                            osDataType = "compound type";
                        }

                        poDS->m_aosSubdatasets.AddString(CPLSPrintf(
                            "SUBDATASET_%d_NAME=ZARR:\"%s\":%s", iCountSubDS,
                            osFilename.c_str(), aosArrays[i].c_str()));
                        poDS->m_aosSubdatasets.AddString(CPLSPrintf(
                            "SUBDATASET_%d_DESC=[%s] %s (%s)", iCountSubDS,
                            osDim.c_str(), aosArrays[i].c_str(),
                            osDataType.c_str()));
                        ++iCountSubDS;
                    }
                }
            }
        }
    }

    if (poMainArray && (bMultiband || poMainArray->GetDimensionCount() <= 2))
    {
        PrefetchCoordArrays(poMainArray, iXDim, iYDim);

        // Pass papszOpenOptions for LOAD_EXTRA_DIM_METADATA_DELAY
        auto poNewDS =
            std::unique_ptr<GDALDataset>(poMainArray->AsClassicDataset(
                iXDim, iYDim, poRG, poOpenInfo->papszOpenOptions));
        if (!poNewDS)
            return nullptr;

        if (poMainArray->GetDimensionCount() >= 2)
        {
            // If we have 3 arrays, check that the 2 ones that are not the main
            // 2D array are indexing variables of its dimensions. If so, don't
            // expose them as subdatasets
            if (aosArrays.size() == 3)
            {
                std::vector<std::string> aosOtherArrays;
                for (size_t i = 0; i < aosArrays.size(); ++i)
                {
                    if (aosArrays[i] != osMainArray)
                    {
                        aosOtherArrays.emplace_back(aosArrays[i]);
                    }
                }
                bool bMatchFound[] = {false, false};
                for (int i = 0; i < 2; i++)
                {
                    auto poIndexingVar =
                        poMainArray->GetDimensions()[i == 0 ? iXDim : iYDim]
                            ->GetIndexingVariable();
                    if (poIndexingVar)
                    {
                        for (int j = 0; j < 2; j++)
                        {
                            if (aosOtherArrays[j] ==
                                poIndexingVar->GetFullName())
                            {
                                bMatchFound[i] = true;
                                break;
                            }
                        }
                    }
                }
                if (bMatchFound[0] && bMatchFound[1])
                {
                    poDS->m_aosSubdatasets.Clear();
                }
            }
        }
        if (!poDS->m_aosSubdatasets.empty())
        {
            poNewDS->SetMetadata(poDS->m_aosSubdatasets.List(),
                                 GDAL_MDD_SUBDATASETS);
        }
        return poNewDS.release();
    }

    return poDS.release();
}

/************************************************************************/
/*                         ZarrDatasetDelete()                          */
/************************************************************************/

static CPLErr ZarrDatasetDelete(const char *pszFilename)
{
    if (STARTS_WITH(pszFilename, "ZARR:"))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Delete() only supported on ZARR connection names "
                 "not starting with the ZARR: prefix");
        return CE_Failure;
    }
    return VSIRmdirRecursive(pszFilename) == 0 ? CE_None : CE_Failure;
}

/************************************************************************/
/*                         ZarrDatasetRename()                          */
/************************************************************************/

static CPLErr ZarrDatasetRename(const char *pszNewName, const char *pszOldName)
{
    if (STARTS_WITH(pszNewName, "ZARR:") || STARTS_WITH(pszOldName, "ZARR:"))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Rename() only supported on ZARR connection names "
                 "not starting with the ZARR: prefix");
        return CE_Failure;
    }
    return VSIRename(pszOldName, pszNewName) == 0 ? CE_None : CE_Failure;
}

/************************************************************************/
/*                        ZarrDatasetCopyFiles()                        */
/************************************************************************/

static CPLErr ZarrDatasetCopyFiles(const char *pszNewName,
                                   const char *pszOldName)
{
    if (STARTS_WITH(pszNewName, "ZARR:") || STARTS_WITH(pszOldName, "ZARR:"))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "CopyFiles() only supported on ZARR connection names "
                 "not starting with the ZARR: prefix");
        return CE_Failure;
    }
    // VSISync() returns true in case of success
    return VSISync((std::string(pszOldName) + '/').c_str(), pszNewName, nullptr,
                   nullptr, nullptr, nullptr)
               ? CE_None
               : CE_Failure;
}

/************************************************************************/
/*                       ZarrDriverClearCaches()                        */
/************************************************************************/

static void ZarrDriverClearCaches(GDALDriver *)
{
    ZarrClearCoordinateCache();
    ZarrClearShardIndexCache();
}

/************************************************************************/
/*                             ZarrDriver()                             */
/************************************************************************/

class ZarrDriver final : public GDALDriver
{
    std::recursive_mutex m_oMutex{};
    bool m_bMetadataInitialized = false;
    void InitMetadata();

  public:
    const char *GetMetadataItem(const char *pszName,
                                const char *pszDomain) override;

    CSLConstList GetMetadata(const char *pszDomain) override
    {
        std::lock_guard oLock(m_oMutex);
        InitMetadata();
        return GDALDriver::GetMetadata(pszDomain);
    }
};

const char *ZarrDriver::GetMetadataItem(const char *pszName,
                                        const char *pszDomain)
{
    std::lock_guard oLock(m_oMutex);
    if (EQUAL(pszName, "COMPRESSORS") || EQUAL(pszName, "BLOSC_COMPRESSORS") ||
        EQUAL(pszName, GDAL_DMD_CREATIONOPTIONLIST) ||
        EQUAL(pszName, GDAL_DMD_MULTIDIM_ARRAY_CREATIONOPTIONLIST))
    {
        InitMetadata();
    }
    return GDALDriver::GetMetadataItem(pszName, pszDomain);
}

void ZarrDriver::InitMetadata()
{
    if (m_bMetadataInitialized)
        return;
    m_bMetadataInitialized = true;

    {
        // A bit of a hack. Normally GetMetadata() should also return it,
        // but as this is only used for tests, just make GetMetadataItem()
        // handle it
        std::string osCompressors;
        std::string osFilters;
        char **decompressors = CPLGetDecompressors();
        for (auto iter = decompressors; iter && *iter; ++iter)
        {
            const auto psCompressor = CPLGetCompressor(*iter);
            if (psCompressor)
            {
                if (psCompressor->eType == CCT_COMPRESSOR)
                {
                    if (!osCompressors.empty())
                        osCompressors += ',';
                    osCompressors += *iter;
                }
                else if (psCompressor->eType == CCT_FILTER)
                {
                    if (!osFilters.empty())
                        osFilters += ',';
                    osFilters += *iter;
                }
            }
        }
        CSLDestroy(decompressors);
        GDALDriver::SetMetadataItem("COMPRESSORS", osCompressors.c_str());
        GDALDriver::SetMetadataItem("FILTERS", osFilters.c_str());
    }
#ifdef HAVE_BLOSC
    {
        GDALDriver::SetMetadataItem("BLOSC_COMPRESSORS",
                                    blosc_list_compressors());
    }
#endif

    {
        CPLXMLTreeCloser oTree(
            CPLCreateXMLNode(nullptr, CXT_Element, "CreationOptionList"));
        char **compressors = CPLGetCompressors();

        auto psCompressNode =
            CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
        CPLAddXMLAttributeAndValue(psCompressNode, "name", "COMPRESS");
        CPLAddXMLAttributeAndValue(psCompressNode, "type", "string-select");
        CPLAddXMLAttributeAndValue(psCompressNode, "description",
                                   "Compression method");
        CPLAddXMLAttributeAndValue(psCompressNode, "default", "NONE");
        {
            auto poValueNode =
                CPLCreateXMLNode(psCompressNode, CXT_Element, "Value");
            CPLCreateXMLNode(poValueNode, CXT_Text, "NONE");
        }

        auto psFilterNode =
            CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
        CPLAddXMLAttributeAndValue(psFilterNode, "name", "FILTER");
        CPLAddXMLAttributeAndValue(psFilterNode, "type", "string-select");
        CPLAddXMLAttributeAndValue(psFilterNode, "description",
                                   "Filter method (only for ZARR_V2)");
        CPLAddXMLAttributeAndValue(psFilterNode, "default", "NONE");
        {
            auto poValueNode =
                CPLCreateXMLNode(psFilterNode, CXT_Element, "Value");
            CPLCreateXMLNode(poValueNode, CXT_Text, "NONE");
        }

        auto psBlockSizeNode =
            CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
        CPLAddXMLAttributeAndValue(psBlockSizeNode, "name", "BLOCKSIZE");
        CPLAddXMLAttributeAndValue(psBlockSizeNode, "type", "string");
        CPLAddXMLAttributeAndValue(
            psBlockSizeNode, "description",
            "Comma separated list of chunk size along each dimension");

        auto psChunkMemoryLayout =
            CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
        CPLAddXMLAttributeAndValue(psChunkMemoryLayout, "name",
                                   "CHUNK_MEMORY_LAYOUT");
        CPLAddXMLAttributeAndValue(psChunkMemoryLayout, "type",
                                   "string-select");
        CPLAddXMLAttributeAndValue(psChunkMemoryLayout, "description",
                                   "Whether to use C (row-major) order or F "
                                   "(column-major) order in chunks");
        CPLAddXMLAttributeAndValue(psChunkMemoryLayout, "default", "C");
        {
            auto poValueNode =
                CPLCreateXMLNode(psChunkMemoryLayout, CXT_Element, "Value");
            CPLCreateXMLNode(poValueNode, CXT_Text, "C");
        }
        {
            auto poValueNode =
                CPLCreateXMLNode(psChunkMemoryLayout, CXT_Element, "Value");
            CPLCreateXMLNode(poValueNode, CXT_Text, "F");
        }

        auto psStringFormat =
            CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
        CPLAddXMLAttributeAndValue(psStringFormat, "name", "STRING_FORMAT");
        CPLAddXMLAttributeAndValue(psStringFormat, "type", "string-select");
        CPLAddXMLAttributeAndValue(psStringFormat, "default", "STRING");
        {
            auto poValueNode =
                CPLCreateXMLNode(psStringFormat, CXT_Element, "Value");
            CPLCreateXMLNode(poValueNode, CXT_Text, "STRING");
        }
        {
            auto poValueNode =
                CPLCreateXMLNode(psStringFormat, CXT_Element, "Value");
            CPLCreateXMLNode(poValueNode, CXT_Text, "UNICODE");
        }

        auto psDimSeparatorNode =
            CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
        CPLAddXMLAttributeAndValue(psDimSeparatorNode, "name", "DIM_SEPARATOR");
        CPLAddXMLAttributeAndValue(psDimSeparatorNode, "type", "string");
        CPLAddXMLAttributeAndValue(
            psDimSeparatorNode, "description",
            "Dimension separator in chunk filenames. Default to decimal point "
            "for ZarrV2 and slash for ZarrV3");

        for (auto iter = compressors; iter && *iter; ++iter)
        {
            const auto psCompressor = CPLGetCompressor(*iter);
            if (psCompressor)
            {
                auto poValueNode = CPLCreateXMLNode(
                    (psCompressor->eType == CCT_COMPRESSOR) ? psCompressNode
                                                            : psFilterNode,
                    CXT_Element, "Value");
                CPLCreateXMLNode(poValueNode, CXT_Text,
                                 CPLString(*iter).toupper().c_str());

                const char *pszOptions =
                    CSLFetchNameValue(psCompressor->papszMetadata, "OPTIONS");
                if (pszOptions)
                {
                    CPLXMLTreeCloser oTreeCompressor(
                        CPLParseXMLString(pszOptions));
                    const auto psRoot =
                        oTreeCompressor.get()
                            ? CPLGetXMLNode(oTreeCompressor.get(), "=Options")
                            : nullptr;
                    if (psRoot)
                    {
                        for (CPLXMLNode *psNode = psRoot->psChild;
                             psNode != nullptr; psNode = psNode->psNext)
                        {
                            if (psNode->eType == CXT_Element)
                            {
                                const char *pszName =
                                    CPLGetXMLValue(psNode, "name", nullptr);
                                if (pszName &&
                                    !EQUAL(pszName, "TYPESIZE")   // Blosc
                                    && !EQUAL(pszName, "HEADER")  // LZ4
                                )
                                {
                                    CPLXMLNode *psNext = psNode->psNext;
                                    psNode->psNext = nullptr;
                                    CPLXMLNode *psOption =
                                        CPLCloneXMLTree(psNode);

                                    CPLXMLNode *psName =
                                        CPLGetXMLNode(psOption, "name");
                                    if (psName &&
                                        psName->eType == CXT_Attribute &&
                                        psName->psChild &&
                                        psName->psChild->pszValue)
                                    {
                                        CPLString osNewValue(*iter);
                                        osNewValue = osNewValue.toupper();
                                        osNewValue += '_';
                                        osNewValue += psName->psChild->pszValue;
                                        CPLFree(psName->psChild->pszValue);
                                        psName->psChild->pszValue =
                                            CPLStrdup(osNewValue.c_str());
                                    }

                                    CPLXMLNode *psDescription =
                                        CPLGetXMLNode(psOption, "description");
                                    if (psDescription &&
                                        psDescription->eType == CXT_Attribute &&
                                        psDescription->psChild &&
                                        psDescription->psChild->pszValue)
                                    {
                                        std::string osNewValue(
                                            psDescription->psChild->pszValue);
                                        if (psCompressor->eType ==
                                            CCT_COMPRESSOR)
                                        {
                                            osNewValue +=
                                                ". Only used when COMPRESS=";
                                        }
                                        else
                                        {
                                            osNewValue +=
                                                ". Only used when FILTER=";
                                        }
                                        osNewValue +=
                                            CPLString(*iter).toupper();
                                        CPLFree(
                                            psDescription->psChild->pszValue);
                                        psDescription->psChild->pszValue =
                                            CPLStrdup(osNewValue.c_str());
                                    }

                                    CPLAddXMLChild(oTree.get(), psOption);
                                    psNode->psNext = psNext;
                                }
                            }
                        }
                    }
                }
            }
        }
        CSLDestroy(compressors);

        auto psGeoreferencingConvention =
            CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
        CPLAddXMLAttributeAndValue(psGeoreferencingConvention, "name",
                                   "GEOREFERENCING_CONVENTION");
        CPLAddXMLAttributeAndValue(psGeoreferencingConvention, "type",
                                   "string-select");
        CPLAddXMLAttributeAndValue(psGeoreferencingConvention, "default",
                                   "GDAL");
        CPLAddXMLAttributeAndValue(psGeoreferencingConvention, "description",
                                   "Georeferencing convention to use");

        {
            auto poValueNode = CPLCreateXMLNode(psGeoreferencingConvention,
                                                CXT_Element, "Value");
            CPLCreateXMLNode(poValueNode, CXT_Text, "GDAL");
        }
        {
            auto poValueNode = CPLCreateXMLNode(psGeoreferencingConvention,
                                                CXT_Element, "Value");
            CPLCreateXMLNode(poValueNode, CXT_Text, "SPATIAL_PROJ");
        }

        {
            char *pszXML = CPLSerializeXMLTree(oTree.get());
            GDALDriver::SetMetadataItem(
                GDAL_DMD_MULTIDIM_ARRAY_CREATIONOPTIONLIST,
                CPLString(pszXML)
                    .replaceAll("CreationOptionList",
                                "MultiDimArrayCreationOptionList")
                    .c_str());
            CPLFree(pszXML);
        }

        {
            auto psArrayNameOption =
                CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
            CPLAddXMLAttributeAndValue(psArrayNameOption, "name", "ARRAY_NAME");
            CPLAddXMLAttributeAndValue(psArrayNameOption, "type", "string");
            CPLAddXMLAttributeAndValue(
                psArrayNameOption, "description",
                "Array name. If not specified, deduced from the filename");

            auto psAppendSubDSOption =
                CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
            CPLAddXMLAttributeAndValue(psAppendSubDSOption, "name",
                                       "APPEND_SUBDATASET");
            CPLAddXMLAttributeAndValue(psAppendSubDSOption, "type", "boolean");
            CPLAddXMLAttributeAndValue(psAppendSubDSOption, "description",
                                       "Whether to append the new dataset to "
                                       "an existing Zarr hierarchy");
            CPLAddXMLAttributeAndValue(psAppendSubDSOption, "default", "NO");

            auto psFormat =
                CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
            CPLAddXMLAttributeAndValue(psFormat, "name", "FORMAT");
            CPLAddXMLAttributeAndValue(psFormat, "type", "string-select");
            CPLAddXMLAttributeAndValue(psFormat, "default", "ZARR_V3");
            {
                auto poValueNode =
                    CPLCreateXMLNode(psFormat, CXT_Element, "Value");
                CPLCreateXMLNode(poValueNode, CXT_Text, "ZARR_V2");
            }
            {
                auto poValueNode =
                    CPLCreateXMLNode(psFormat, CXT_Element, "Value");
                CPLCreateXMLNode(poValueNode, CXT_Text, "ZARR_V3");
            }

            auto psCreateZMetadata =
                CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
            CPLAddXMLAttributeAndValue(psCreateZMetadata, "name",
                                       "CREATE_CONSOLIDATED_METADATA");
            CPLAddXMLAttributeAndValue(psCreateZMetadata, "alias",
                                       "CREATE_ZMETADATA");
            CPLAddXMLAttributeAndValue(psCreateZMetadata, "type", "boolean");
            CPLAddXMLAttributeAndValue(
                psCreateZMetadata, "description",
                "Whether to create consolidated metadata");
            CPLAddXMLAttributeAndValue(psCreateZMetadata, "default", "YES");

            auto psSingleArrayNode =
                CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
            CPLAddXMLAttributeAndValue(psSingleArrayNode, "name",
                                       "SINGLE_ARRAY");
            CPLAddXMLAttributeAndValue(psSingleArrayNode, "type", "boolean");
            CPLAddXMLAttributeAndValue(
                psSingleArrayNode, "description",
                "Whether to write a multi-band dataset as a single array, or "
                "one array per band");
            CPLAddXMLAttributeAndValue(psSingleArrayNode, "default", "YES");

            auto psInterleaveNode =
                CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
            CPLAddXMLAttributeAndValue(psInterleaveNode, "name",
                                       GDALMD_INTERLEAVE);
            CPLAddXMLAttributeAndValue(psInterleaveNode, "type",
                                       "string-select");
            CPLAddXMLAttributeAndValue(psInterleaveNode, "default", "BAND");
            {
                auto poValueNode =
                    CPLCreateXMLNode(psInterleaveNode, CXT_Element, "Value");
                CPLCreateXMLNode(poValueNode, CXT_Text, "BAND");
            }
            {
                auto poValueNode =
                    CPLCreateXMLNode(psInterleaveNode, CXT_Element, "Value");
                CPLCreateXMLNode(poValueNode, CXT_Text, "PIXEL");
            }

            auto psConvertToParquet =
                CPLCreateXMLNode(oTree.get(), CXT_Element, "Option");
            CPLAddXMLAttributeAndValue(psConvertToParquet, "name",
                                       "CONVERT_TO_KERCHUNK_PARQUET_REFERENCE");
            CPLAddXMLAttributeAndValue(psConvertToParquet, "type", "boolean");
            CPLAddXMLAttributeAndValue(
                psConvertToParquet, "description",
                "Whether to convert a Kerchunk JSON reference store to a "
                "Kerchunk Parquet reference store. (CreateCopy() only)");

            char *pszXML = CPLSerializeXMLTree(oTree.get());
            GDALDriver::SetMetadataItem(GDAL_DMD_CREATIONOPTIONLIST, pszXML);
            CPLFree(pszXML);
        }
    }
}

/************************************************************************/
/*                       CreateMultiDimensional()                       */
/************************************************************************/

GDALDataset *
ZarrDataset::CreateMultiDimensional(const char *pszFilename,
                                    CSLConstList /*papszRootGroupOptions*/,
                                    CSLConstList papszOptions)
{
    const char *pszFormat =
        CSLFetchNameValueDef(papszOptions, "FORMAT", "ZARR_V3");
    std::shared_ptr<ZarrGroupBase> poRG;
    auto poSharedResource =
        ZarrSharedResource::Create(pszFilename, /*bUpdatable=*/true);
    const bool bCreateZMetadata = CPLTestBool(CSLFetchNameValueDef(
        papszOptions, "CREATE_CONSOLIDATED_METADATA",
        CSLFetchNameValueDef(papszOptions, "CREATE_ZMETADATA", "YES")));
    if (bCreateZMetadata)
    {
        poSharedResource->EnableConsolidatedMetadata(
            EQUAL(pszFormat, "ZARR_V3")
                ? ZarrSharedResource::ConsolidatedMetadataKind::INTERNAL
                : ZarrSharedResource::ConsolidatedMetadataKind::EXTERNAL);
    }
    if (EQUAL(pszFormat, "ZARR_V3"))
    {
        poRG = ZarrV3Group::CreateOnDisk(poSharedResource, std::string(), "/",
                                         pszFilename);
    }
    else
    {
        poRG = ZarrV2Group::CreateOnDisk(poSharedResource, std::string(), "/",
                                         pszFilename);
    }
    if (!poRG)
        return nullptr;

    auto poDS = std::make_unique<ZarrDataset>(poRG);
    poDS->SetDescription(pszFilename);
    return poDS.release();
}

/************************************************************************/
/*                               Create()                               */
/************************************************************************/

GDALDataset *ZarrDataset::Create(const char *pszName, int nXSize, int nYSize,
                                 int nBandsIn, GDALDataType eType,
                                 CSLConstList papszOptions)
{
    // To avoid any issue with short-lived string that would be passed to us
    const std::string osName = pszName;
    pszName = osName.c_str();

    if (nBandsIn <= 0 || nXSize <= 0 || nYSize <= 0)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "nBands, nXSize, nYSize should be > 0");
        return nullptr;
    }

    const bool bAppendSubDS = CPLTestBool(
        CSLFetchNameValueDef(papszOptions, "APPEND_SUBDATASET", "NO"));
    const char *pszArrayName = CSLFetchNameValue(papszOptions, "ARRAY_NAME");

    std::shared_ptr<ZarrGroupBase> poRG;
    if (bAppendSubDS)
    {
        if (pszArrayName == nullptr)
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "ARRAY_NAME should be provided when "
                     "APPEND_SUBDATASET is set to YES");
            return nullptr;
        }
        auto poDS =
            std::unique_ptr<GDALDataset>(OpenMultidim(pszName, true, nullptr));
        if (poDS == nullptr)
        {
            CPLError(CE_Failure, CPLE_AppDefined, "Cannot open %s", pszName);
            return nullptr;
        }
        poRG = std::dynamic_pointer_cast<ZarrGroupBase>(poDS->GetRootGroup());
    }
    else
    {
        VSIStatBufL sStat;
        const bool bExists = VSIStatL(pszName, &sStat) == 0;
        const char *pszObjType = nullptr;
        if (bExists && !VSI_ISDIR(sStat.st_mode))
            pszObjType = "File";
        else if ((bExists /* && VSI_ISDIR(sStat.st_mode)*/) ||
                 !CPLStringList(VSIReadDirEx(pszName, 1)).empty())
            pszObjType = "Directory";
        if (pszObjType)
        {
            CPLError(CE_Failure, CPLE_FileIO, "%s %s already exists.",
                     pszObjType, pszName);
            return nullptr;
        }

        const char *pszFormat =
            CSLFetchNameValueDef(papszOptions, "FORMAT", "ZARR_V3");
        auto poSharedResource =
            ZarrSharedResource::Create(pszName, /*bUpdatable=*/true);
        const bool bCreateZMetadata = CPLTestBool(CSLFetchNameValueDef(
            papszOptions, "CREATE_CONSOLIDATED_METADATA",
            CSLFetchNameValueDef(papszOptions, "CREATE_ZMETADATA", "YES")));
        if (bCreateZMetadata)
        {
            poSharedResource->EnableConsolidatedMetadata(
                EQUAL(pszFormat, "ZARR_V3")
                    ? ZarrSharedResource::ConsolidatedMetadataKind::INTERNAL
                    : ZarrSharedResource::ConsolidatedMetadataKind::EXTERNAL);
        }
        if (EQUAL(pszFormat, "ZARR_V3"))
        {
            poRG = ZarrV3Group::CreateOnDisk(poSharedResource, std::string(),
                                             "/", pszName);
        }
        else
        {
            poRG = ZarrV2Group::CreateOnDisk(poSharedResource, std::string(),
                                             "/", pszName);
        }
        poSharedResource->SetRootGroup(poRG);
    }
    if (!poRG)
        return nullptr;

    auto poDS = std::make_unique<ZarrDataset>(poRG);
    poDS->SetDescription(pszName);
    poDS->nRasterYSize = nYSize;
    poDS->nRasterXSize = nXSize;
    poDS->eAccess = GA_Update;

    const auto CleanupCreatedFiles =
        [bAppendSubDS, pszName, pszArrayName, &poRG, &poDS]()
    {
        // Make sure all objects are released so that ZarrSharedResource
        // is finalized and all files are serialized.
        poRG.reset();
        poDS.reset();

        if (bAppendSubDS)
        {
            const std::string osFilename =
                CPLFormFilenameSafe(pszName, pszArrayName, nullptr);
            CPL_IGNORE_RET_VAL(VSIRmdir(osFilename.c_str()));
        }
        else
        {
            // Be a bit careful before wiping too much stuff...
            // At most 5 files expected for ZARR_V2: .zgroup, .zmetadata,
            // one (empty) subdir, . and ..
            // and for ZARR_V3: zarr.json, one (empty) subdir, . and ..
            const CPLStringList aosFiles(VSIReadDirEx(pszName, 6));
            if (aosFiles.size() < 6)
            {
                for (const char *pszFile : aosFiles)
                {
                    const std::string osFilename =
                        CPLFormFilenameSafe(pszName, pszFile, nullptr);
                    if (pszArrayName && strcmp(pszFile, pszArrayName) == 0)
                    {
                        if (VSIRmdir(osFilename.c_str()) != 0)
                        {
                            CPLError(CE_Warning, CPLE_FileIO,
                                     "Cannot remove %s", osFilename.c_str());
                        }
                    }
                    else if (!pszArrayName &&
                             strcmp(pszFile,
                                    CPLGetBasenameSafe(pszName).c_str()) == 0)
                    {
                        if (VSIRmdir(osFilename.c_str()) != 0)
                        {
                            CPLError(CE_Warning, CPLE_FileIO,
                                     "Cannot remove %s", osFilename.c_str());
                        }
                    }
                    else if (strcmp(pszFile, ".zgroup") == 0 ||
                             strcmp(pszFile, ".zmetadata") == 0 ||
                             strcmp(pszFile, "zarr.json") == 0)
                    {
                        VSIUnlinkOrEmit(osFilename.c_str(), CE_Warning);
                    }
                }
                if (VSIRmdir(pszName) != 0)
                {
                    CPLError(CE_Warning, CPLE_FileIO, "Cannot remove %s",
                             pszName);
                }
            }
        }
    };

    std::string osDimXType, osDimYType;
    if (CPLTestBool(
            CSLFetchNameValueDef(papszOptions, "@HAS_GEOTRANSFORM", "NO")))
    {
        osDimXType = GDAL_DIM_TYPE_HORIZONTAL_X;
        osDimYType = GDAL_DIM_TYPE_HORIZONTAL_Y;
    }
    poDS->m_bSpatialProjConvention = EQUAL(
        CSLFetchNameValueDef(papszOptions, "GEOREFERENCING_CONVENTION", "GDAL"),
        "SPATIAL_PROJ");

    if (bAppendSubDS)
    {
        auto aoDims = poRG->GetDimensions();
        for (const auto &poDim : aoDims)
        {
            if (poDim->GetName() == "Y" &&
                poDim->GetSize() == static_cast<GUInt64>(nYSize))
            {
                poDS->m_poDimY = poDim;
            }
            else if (poDim->GetName() == "X" &&
                     poDim->GetSize() == static_cast<GUInt64>(nXSize))
            {
                poDS->m_poDimX = poDim;
            }
        }
        if (poDS->m_poDimY == nullptr)
        {
            poDS->m_poDimY =
                poRG->CreateDimension(std::string(pszArrayName) + "_Y",
                                      osDimYType, std::string(), nYSize);
        }
        if (poDS->m_poDimX == nullptr)
        {
            poDS->m_poDimX =
                poRG->CreateDimension(std::string(pszArrayName) + "_X",
                                      osDimXType, std::string(), nXSize);
        }
    }
    else
    {
        poDS->m_poDimY =
            poRG->CreateDimension("Y", osDimYType, std::string(), nYSize);
        poDS->m_poDimX =
            poRG->CreateDimension("X", osDimXType, std::string(), nXSize);
    }
    if (poDS->m_poDimY == nullptr || poDS->m_poDimX == nullptr)
    {
        CleanupCreatedFiles();
        return nullptr;
    }

    const bool bSingleArray =
        CPLTestBool(CSLFetchNameValueDef(papszOptions, "SINGLE_ARRAY", "YES"));
    const bool bBandInterleave = EQUAL(
        CSLFetchNameValueDef(papszOptions, GDALMD_INTERLEAVE, "BAND"), "BAND");
    std::shared_ptr<GDALDimension> poBandDim(
        (bSingleArray && nBandsIn > 1)
            ? poRG->CreateDimension("Band", std::string(), std::string(),
                                    nBandsIn)
            : nullptr);

    const std::string osNonNullArrayName =
        pszArrayName ? std::string(pszArrayName) : CPLGetBasenameSafe(pszName);
    if (poBandDim)
    {
        std::vector<std::shared_ptr<GDALDimension>> apoDims;
        if (bBandInterleave)
        {
            apoDims = std::vector<std::shared_ptr<GDALDimension>>{
                poBandDim, poDS->m_poDimY, poDS->m_poDimX};
        }
        else
        {
            apoDims = std::vector<std::shared_ptr<GDALDimension>>{
                poDS->m_poDimY, poDS->m_poDimX, poBandDim};
        }
        CPL_IGNORE_RET_VAL(poBandDim);
        poDS->m_poSingleArray =
            std::dynamic_pointer_cast<ZarrArray>(poRG->CreateMDArray(
                osNonNullArrayName, apoDims,
                GDALExtendedDataType::Create(eType), papszOptions));
        if (!poDS->m_poSingleArray)
        {
            CleanupCreatedFiles();
            return nullptr;
        }
        poDS->SetMetadataItem(GDALMD_INTERLEAVE,
                              bBandInterleave ? "BAND" : "PIXEL",
                              GDAL_MDD_IMAGE_STRUCTURE);
        if (bBandInterleave)
        {
            const char *pszBlockSize =
                CSLFetchNameValue(papszOptions, "BLOCKSIZE");
            if (pszBlockSize)
            {
                const CPLStringList aosTokens(
                    CSLTokenizeString2(pszBlockSize, ",", 0));
                if (aosTokens.size() == 3 && atoi(aosTokens[0]) == nBandsIn)
                {
                    // Actually expose as pixel interleaved
                    poDS->SetMetadataItem(GDALMD_INTERLEAVE, "PIXEL",
                                          GDAL_MDD_IMAGE_STRUCTURE);
                }
            }
        }
        for (int i = 0; i < nBandsIn; i++)
        {
            const std::string viewDef =
                CPLSPrintf(bBandInterleave ? "[%d,::,::]" : "[::,::,%d]", i);
            auto poSlicedArray = poDS->m_poSingleArray->GetView(viewDef);
            poDS->SetBand(i + 1, std::make_unique<ZarrRasterBand>(poSlicedArray,
                                                                  viewDef));
        }
    }
    else
    {
        const auto apoDims = std::vector<std::shared_ptr<GDALDimension>>{
            poDS->m_poDimY, poDS->m_poDimX};
        for (int i = 0; i < nBandsIn; i++)
        {
            auto poArray = poRG->CreateMDArray(
                nBandsIn == 1  ? osNonNullArrayName.c_str()
                : pszArrayName ? CPLSPrintf("%s_band%d", pszArrayName, i + 1)
                               : CPLSPrintf("Band%d", i + 1),
                apoDims, GDALExtendedDataType::Create(eType), papszOptions);
            if (poArray == nullptr)
            {
                CleanupCreatedFiles();
                return nullptr;
            }
            poDS->SetBand(i + 1, std::make_unique<ZarrRasterBand>(poArray));
        }
    }

    return poDS.release();
}

/************************************************************************/
/*                            ~ZarrDataset()                            */
/************************************************************************/

ZarrDataset::~ZarrDataset()
{
    ZarrDataset::FlushCache(true);
}

/************************************************************************/
/*                             FlushCache()                             */
/************************************************************************/

CPLErr ZarrDataset::FlushCache(bool bAtClosing)
{
    CPLErr eErr = GDALDataset::FlushCache(bAtClosing);

    if (m_poSingleArray && !m_poSingleArray->Flush())
    {
        eErr = CE_Failure;
    }

    if (bAtClosing && m_poSingleArray)
    {
        auto poFirstBand = cpl::down_cast<ZarrRasterBand *>(papoBands[0]);
        if (poFirstBand->m_dfNoData.has_value())
        {
            const double dfFirstBandNoData =
                poFirstBand->m_dfNoData.value_or(0);
            bool bSameValue = true;
            for (int i = 1; bSameValue && i < nBands; ++i)
            {
                auto poBand = cpl::down_cast<ZarrRasterBand *>(papoBands[i]);
                const double dfNoData = poBand->m_dfNoData.value_or(0);
                bSameValue =
                    poBand->m_dfNoData.has_value() &&
                    ((std::isnan(dfFirstBandNoData) && std::isnan(dfNoData)) ||
                     (dfFirstBandNoData == dfNoData));
            }
            if (!bSameValue)
            {
                CPLError(CE_Failure, CPLE_NotSupported,
                         "Not all bands have the same nodata value. It will be "
                         "ignored as the array can only have a single nodata "
                         "value for all bands.");
                eErr = CE_Failure;
            }
            else
            {
                m_poSingleArray->SetNoDataValue(dfFirstBandNoData);
            }
        }
        else if (poFirstBand->m_nNoDataInt64.has_value())
        {
            const auto nFirstBandNoData =
                poFirstBand->m_nNoDataInt64.value_or(0);
            bool bSameValue = true;
            for (int i = 1; bSameValue && i < nBands; ++i)
            {
                auto poBand = cpl::down_cast<ZarrRasterBand *>(papoBands[i]);
                bSameValue =
                    poBand->m_nNoDataInt64.has_value() &&
                    nFirstBandNoData == poBand->m_nNoDataInt64.value_or(0);
            }
            if (!bSameValue)
            {
                CPLError(CE_Failure, CPLE_NotSupported,
                         "Not all bands have the same nodata value. It will be "
                         "ignored as the array can only have a single nodata "
                         "value for all bands.");
                eErr = CE_Failure;
            }
            else
            {
                m_poSingleArray->SetNoDataValue(nFirstBandNoData);
            }
        }
        else if (poFirstBand->m_nNoDataUInt64.has_value())
        {
            const auto nFirstBandNoData =
                poFirstBand->m_nNoDataUInt64.value_or(0);
            bool bSameValue = true;
            for (int i = 1; bSameValue && i < nBands; ++i)
            {
                auto poBand = cpl::down_cast<ZarrRasterBand *>(papoBands[i]);
                bSameValue =
                    poBand->m_nNoDataUInt64.has_value() &&
                    nFirstBandNoData == poBand->m_nNoDataUInt64.value_or(0);
            }
            if (!bSameValue)
            {
                CPLError(CE_Failure, CPLE_NotSupported,
                         "Not all bands have the same nodata value. It will be "
                         "ignored as the array can only have a single nodata "
                         "value for all bands.");
                eErr = CE_Failure;
            }
            else
            {
                m_poSingleArray->SetNoDataValue(nFirstBandNoData);
            }
        }

        if (poFirstBand->m_dfOffset.has_value())
        {
            const double dfOffsetFirstBand =
                poFirstBand->m_dfOffset.value_or(0);
            bool bSameValue = true;
            for (int i = 1; bSameValue && i < nBands; ++i)
            {
                auto poBand = cpl::down_cast<ZarrRasterBand *>(papoBands[i]);
                bSameValue =
                    poBand->m_dfOffset.has_value() &&
                    dfOffsetFirstBand == poBand->m_dfOffset.value_or(0);
            }
            if (!bSameValue)
            {
                CPLError(CE_Failure, CPLE_NotSupported,
                         "Not all bands have the same offset value. It will be "
                         "ignored as the array can only have a single offset "
                         "value for all bands.");
                eErr = CE_Failure;
            }
            else
            {
                m_poSingleArray->SetOffset(dfOffsetFirstBand);
            }
        }

        if (poFirstBand->m_dfScale.has_value())
        {
            const double dfScaleFirstBand = poFirstBand->m_dfScale.value_or(0);
            bool bSameValue = true;
            for (int i = 1; bSameValue && i < nBands; ++i)
            {
                auto poBand = cpl::down_cast<ZarrRasterBand *>(papoBands[i]);
                bSameValue = poBand->m_dfScale.has_value() &&
                             dfScaleFirstBand == poBand->m_dfScale.value_or(0);
            }
            if (!bSameValue)
            {
                CPLError(CE_Failure, CPLE_NotSupported,
                         "Not all bands have the same scale value. It will be "
                         "ignored as the array can only have a single scale "
                         "value for all bands.");
                eErr = CE_Failure;
            }
            else
            {
                m_poSingleArray->SetScale(dfScaleFirstBand);
            }
        }

        bool bFoundColorInterp = false;
        for (int i = 0; i < nBands; ++i)
        {
            if (papoBands[i]->GetColorInterpretation() != GCI_Undefined)
                bFoundColorInterp = true;
        }
        if (bFoundColorInterp)
        {
            const auto oStringDT = GDALExtendedDataType::CreateString();
            auto poAttr = m_poSingleArray->GetAttribute("COLOR_INTERPRETATION");
            if (!poAttr)
                poAttr = m_poSingleArray->CreateAttribute(
                    "COLOR_INTERPRETATION", {static_cast<GUInt64>(nBands)},
                    oStringDT);
            if (poAttr)
            {
                const GUInt64 nStartIndex = 0;
                const size_t nCount = nBands;
                const GInt64 arrayStep = 1;
                const GPtrDiff_t bufferStride = 1;
                std::vector<const char *> apszValues;
                for (int i = 0; i < nBands; ++i)
                {
                    const auto eColorInterp =
                        papoBands[i]->GetColorInterpretation();
                    apszValues.push_back(
                        GDALGetColorInterpretationName(eColorInterp));
                }
                poAttr->Write(&nStartIndex, &nCount, &arrayStep, &bufferStride,
                              oStringDT, apszValues.data());
            }
        }
    }

    if (m_poRootGroup)
    {
        if (bAtClosing)
        {
            if (!m_poRootGroup->Close())
                eErr = CE_Failure;
        }
        else
        {
            if (!m_poRootGroup->Flush())
                eErr = CE_Failure;
        }
    }

    return eErr;
}

/************************************************************************/
/*                            GetRootGroup()                            */
/************************************************************************/

std::shared_ptr<GDALGroup> ZarrDataset::GetRootGroup() const
{
    return m_poRootGroup;
}

/************************************************************************/
/*                           GetSpatialRef()                            */
/************************************************************************/

const OGRSpatialReference *ZarrDataset::GetSpatialRef() const
{
    if (m_poSingleArray)
    {
        return m_poSingleArray->GetSpatialRef().get();
    }
    else if (nBands >= 1)
    {
        return cpl::down_cast<ZarrRasterBand *>(papoBands[0])
            ->m_poArray->GetSpatialRef()
            .get();
    }
    else
    {
        return nullptr;
    }
}

/************************************************************************/
/*                           SetSpatialRef()                            */
/************************************************************************/

CPLErr ZarrDataset::SetSpatialRef(const OGRSpatialReference *poSRS)
{
    if (m_poSingleArray)
    {
        m_poSingleArray->SetSpatialRef(poSRS);
    }
    else
    {
        for (int i = 0; i < nBands; ++i)
        {
            cpl::down_cast<ZarrRasterBand *>(papoBands[i])
                ->m_poArray->SetSpatialRef(poSRS);
        }
    }
    return CE_None;
}

/************************************************************************/
/*                          GetGeoTransform()                           */
/************************************************************************/

CPLErr ZarrDataset::GetGeoTransform(GDALGeoTransform &gt) const
{
    gt = m_gt;
    return m_bHasGT ? CE_None : CE_Failure;
}

/************************************************************************/
/*                          SetGeoTransform()                           */
/************************************************************************/

CPLErr ZarrDataset::SetGeoTransform(const GDALGeoTransform &gt)
{
    const bool bHasRotatedTerms = (gt.xrot != 0 || gt.yrot != 0);

    if (bHasRotatedTerms)
    {
        if (!m_bSpatialProjConvention)
        {
            CPLError(CE_Failure, CPLE_NotSupported,
                     "Geotransform with rotated terms not supported with "
                     "GEOREFERENCING_CONVENTION=GDAL, but would be with "
                     "SPATIAL_PROJ");
            return CE_Failure;
        }
    }
    else if (m_poDimX == nullptr || m_poDimY == nullptr)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "SetGeoTransform() failed because of missing X/Y dimension");
        return CE_Failure;
    }

    m_gt = gt;
    m_bHasGT = true;

    if (m_bSpatialProjConvention)
    {
        const auto bSingleArray = m_poSingleArray != nullptr;
        const int nIters = bSingleArray ? 1 : nBands;
        for (int i = 0; i < nIters; ++i)
        {
            auto *poArray = bSingleArray
                                ? m_poSingleArray.get()
                                : cpl::down_cast<ZarrRasterBand *>(papoBands[i])
                                      ->m_poArray.get();
            auto oAttrDT = GDALExtendedDataType::Create(GDT_Float64);
            auto poAttr =
                poArray->CreateAttribute("gdal:geotransform", {6}, oAttrDT);
            if (poAttr)
            {
                const GUInt64 nStartIndex = 0;
                const size_t nCount = 6;
                const GInt64 arrayStep = 1;
                const GPtrDiff_t bufferStride = 1;
                poAttr->Write(&nStartIndex, &nCount, &arrayStep, &bufferStride,
                              oAttrDT, m_gt.data());
            }
        }
    }

    if (!bHasRotatedTerms)
    {
        CPLAssert(m_poDimX);
        CPLAssert(m_poDimY);

        const auto oDTFloat64 = GDALExtendedDataType::Create(GDT_Float64);
        {
            auto poX = m_poRootGroup->OpenMDArray(m_poDimX->GetName());
            if (!poX)
                poX = m_poRootGroup->CreateMDArray(
                    m_poDimX->GetName(), {m_poDimX}, oDTFloat64, nullptr);
            if (!poX)
                return CE_Failure;
            m_poDimX->SetIndexingVariable(poX);
            std::vector<double> adfX;
            try
            {
                adfX.reserve(nRasterXSize);
                for (int i = 0; i < nRasterXSize; ++i)
                    adfX.emplace_back(m_gt.xorig + m_gt.xscale * (i + 0.5));
            }
            catch (const std::exception &)
            {
                CPLError(CE_Failure, CPLE_OutOfMemory,
                         "Out of memory when allocating X array");
                return CE_Failure;
            }
            const GUInt64 nStartIndex = 0;
            const size_t nCount = adfX.size();
            const GInt64 arrayStep = 1;
            const GPtrDiff_t bufferStride = 1;
            if (!poX->Write(&nStartIndex, &nCount, &arrayStep, &bufferStride,
                            poX->GetDataType(), adfX.data()))
            {
                return CE_Failure;
            }
        }

        auto poY = m_poRootGroup->OpenMDArray(m_poDimY->GetName());
        if (!poY)
            poY = m_poRootGroup->CreateMDArray(m_poDimY->GetName(), {m_poDimY},
                                               oDTFloat64, nullptr);
        if (!poY)
            return CE_Failure;
        m_poDimY->SetIndexingVariable(poY);
        std::vector<double> adfY;
        try
        {
            adfY.reserve(nRasterYSize);
            for (int i = 0; i < nRasterYSize; ++i)
                adfY.emplace_back(m_gt.yorig + m_gt.yscale * (i + 0.5));
        }
        catch (const std::exception &)
        {
            CPLError(CE_Failure, CPLE_OutOfMemory,
                     "Out of memory when allocating Y array");
            return CE_Failure;
        }
        const GUInt64 nStartIndex = 0;
        const size_t nCount = adfY.size();
        const GInt64 arrayStep = 1;
        const GPtrDiff_t bufferStride = 1;
        if (!poY->Write(&nStartIndex, &nCount, &arrayStep, &bufferStride,
                        poY->GetDataType(), adfY.data()))
        {
            return CE_Failure;
        }
    }

    return CE_None;
}

/************************************************************************/
/*                            SetMetadata()                             */
/************************************************************************/

CPLErr ZarrDataset::SetMetadata(CSLConstList papszMetadata,
                                const char *pszDomain)
{
    if (nBands >= 1 && (pszDomain == nullptr || pszDomain[0] == '\0'))
    {
        const auto oStringDT = GDALExtendedDataType::CreateString();
        const auto bSingleArray = m_poSingleArray != nullptr;
        const int nIters = bSingleArray ? 1 : nBands;
        for (int i = 0; i < nIters; ++i)
        {
            auto *poArray = bSingleArray
                                ? m_poSingleArray.get()
                                : cpl::down_cast<ZarrRasterBand *>(papoBands[i])
                                      ->m_poArray.get();
            for (auto iter = papszMetadata; iter && *iter; ++iter)
            {
                char *pszKey = nullptr;
                const char *pszValue = CPLParseNameValue(*iter, &pszKey);
                if (pszKey && pszValue)
                {
                    auto poAttr =
                        poArray->CreateAttribute(pszKey, {}, oStringDT);
                    if (poAttr)
                    {
                        const GUInt64 nStartIndex = 0;
                        const size_t nCount = 1;
                        const GInt64 arrayStep = 1;
                        const GPtrDiff_t bufferStride = 1;
                        poAttr->Write(&nStartIndex, &nCount, &arrayStep,
                                      &bufferStride, oStringDT, &pszValue);
                    }
                }
                CPLFree(pszKey);
            }
        }
    }
    return GDALDataset::SetMetadata(papszMetadata, pszDomain);
}

/************************************************************************/
/*                   ZarrRasterBand::ZarrRasterBand()                   */
/************************************************************************/

ZarrRasterBand::ZarrRasterBand(const std::shared_ptr<GDALMDArray> &poArray,
                               const std::string &viewDef)
    : m_poArray(poArray), m_osViewDef(viewDef)
{
    assert(poArray->GetDimensionCount() == 2);
    eDataType = poArray->GetDataType().GetNumericDataType();
    nRasterXSize = static_cast<int>(poArray->GetDimensions()[1]->GetSize());
    nRasterYSize = static_cast<int>(poArray->GetDimensions()[0]->GetSize());
    nBlockXSize = static_cast<int>(poArray->GetBlockSize()[1]);
    nBlockYSize = static_cast<int>(poArray->GetBlockSize()[0]);
}

/************************************************************************/
/*                           GetNoDataValue()                           */
/************************************************************************/

double ZarrRasterBand::GetNoDataValue(int *pbHasNoData)
{
    if (m_dfNoData.has_value())
    {
        if (pbHasNoData)
            *pbHasNoData = true;
        return m_dfNoData.value();
    }
    bool bHasNodata = false;
    const auto res = m_poArray->GetNoDataValueAsDouble(&bHasNodata);
    if (pbHasNoData)
        *pbHasNoData = bHasNodata;
    return res;
}

/************************************************************************/
/*                       GetNoDataValueAsInt64()                        */
/************************************************************************/

int64_t ZarrRasterBand::GetNoDataValueAsInt64(int *pbHasNoData)
{
    if (m_nNoDataInt64.has_value())
    {
        if (pbHasNoData)
            *pbHasNoData = true;
        return m_nNoDataInt64.value();
    }
    bool bHasNodata = false;
    const auto res = m_poArray->GetNoDataValueAsInt64(&bHasNodata);
    if (pbHasNoData)
        *pbHasNoData = bHasNodata;
    return res;
}

/************************************************************************/
/*                       GetNoDataValueAsUInt64()                       */
/************************************************************************/

uint64_t ZarrRasterBand::GetNoDataValueAsUInt64(int *pbHasNoData)
{
    if (m_nNoDataUInt64.has_value())
    {
        if (pbHasNoData)
            *pbHasNoData = true;
        return m_nNoDataUInt64.value();
    }
    bool bHasNodata = false;
    const auto res = m_poArray->GetNoDataValueAsUInt64(&bHasNodata);
    if (pbHasNoData)
        *pbHasNoData = bHasNodata;
    return res;
}

/************************************************************************/
/*                           SetNoDataValue()                           */
/************************************************************************/

CPLErr ZarrRasterBand::SetNoDataValue(double dfNoData)
{
    auto poGDS = cpl::down_cast<ZarrDataset *>(poDS);
    if (!poGDS->m_poSingleArray)
    {
        return m_poArray->SetNoDataValue(dfNoData) ? CE_None : CE_Failure;
    }
    m_dfNoData = dfNoData;
    return CE_None;
}

/************************************************************************/
/*                       SetNoDataValueAsInt64()                        */
/************************************************************************/

CPLErr ZarrRasterBand::SetNoDataValueAsInt64(int64_t nNoData)
{
    auto poGDS = cpl::down_cast<ZarrDataset *>(poDS);
    if (!poGDS->m_poSingleArray)
    {
        return m_poArray->SetNoDataValue(nNoData) ? CE_None : CE_Failure;
    }
    m_nNoDataInt64 = nNoData;
    return CE_None;
}

/************************************************************************/
/*                       SetNoDataValueAsUInt64()                       */
/************************************************************************/

CPLErr ZarrRasterBand::SetNoDataValueAsUInt64(uint64_t nNoData)
{
    auto poGDS = cpl::down_cast<ZarrDataset *>(poDS);
    if (!poGDS->m_poSingleArray)
    {
        return m_poArray->SetNoDataValue(nNoData) ? CE_None : CE_Failure;
    }
    m_nNoDataUInt64 = nNoData;
    return CE_None;
}

/************************************************************************/
/*                             GetOffset()                              */
/************************************************************************/

double ZarrRasterBand::GetOffset(int *pbSuccess)
{
    if (m_dfOffset.has_value())
    {
        if (pbSuccess)
            *pbSuccess = true;
        return m_dfOffset.value();
    }
    bool bHasValue = false;
    double dfRet = m_poArray->GetOffset(&bHasValue);
    if (pbSuccess)
        *pbSuccess = bHasValue ? TRUE : FALSE;
    return dfRet;
}

/************************************************************************/
/*                             SetOffset()                              */
/************************************************************************/

CPLErr ZarrRasterBand::SetOffset(double dfNewOffset)
{
    auto poGDS = cpl::down_cast<ZarrDataset *>(poDS);
    if (!poGDS->m_poSingleArray)
    {
        return m_poArray->SetOffset(dfNewOffset) ? CE_None : CE_Failure;
    }
    m_dfOffset = dfNewOffset;
    return CE_None;
}

/************************************************************************/
/*                              GetScale()                              */
/************************************************************************/

double ZarrRasterBand::GetScale(int *pbSuccess)
{
    if (m_dfScale.has_value())
    {
        if (pbSuccess)
            *pbSuccess = true;
        return m_dfScale.value();
    }
    bool bHasValue = false;
    double dfRet = m_poArray->GetScale(&bHasValue);
    if (pbSuccess)
        *pbSuccess = bHasValue ? TRUE : FALSE;
    return dfRet;
}

/************************************************************************/
/*                              SetScale()                              */
/************************************************************************/

CPLErr ZarrRasterBand::SetScale(double dfNewScale)
{
    auto poGDS = cpl::down_cast<ZarrDataset *>(poDS);
    if (!poGDS->m_poSingleArray)
    {
        return m_poArray->SetScale(dfNewScale) ? CE_None : CE_Failure;
    }
    m_dfScale = dfNewScale;
    return CE_None;
}

/************************************************************************/
/*                            GetUnitType()                             */
/************************************************************************/

const char *ZarrRasterBand::GetUnitType()
{
    return m_poArray->GetUnit().c_str();
}

/************************************************************************/
/*                            SetUnitType()                             */
/************************************************************************/

CPLErr ZarrRasterBand::SetUnitType(const char *pszNewValue)
{
    return m_poArray->SetUnit(pszNewValue ? pszNewValue : "") ? CE_None
                                                              : CE_Failure;
}

/************************************************************************/
/*                       GetColorInterpretation()                       */
/************************************************************************/

GDALColorInterp ZarrRasterBand::GetColorInterpretation()
{
    return m_eColorInterp;
}

/************************************************************************/
/*                       SetColorInterpretation()                       */
/************************************************************************/

CPLErr ZarrRasterBand::SetColorInterpretation(GDALColorInterp eColorInterp)
{
    auto poGDS = cpl::down_cast<ZarrDataset *>(poDS);
    m_eColorInterp = eColorInterp;
    if (!poGDS->m_poSingleArray)
    {
        const auto oStringDT = GDALExtendedDataType::CreateString();
        auto poAttr = m_poArray->GetAttribute("COLOR_INTERPRETATION");
        if (poAttr && (poAttr->GetDimensionCount() != 0 ||
                       poAttr->GetDataType().GetClass() != GEDTC_STRING))
            return CE_None;
        if (!poAttr)
            poAttr = m_poArray->CreateAttribute("COLOR_INTERPRETATION", {},
                                                oStringDT);
        if (poAttr)
        {
            const GUInt64 nStartIndex = 0;
            const size_t nCount = 1;
            const GInt64 arrayStep = 1;
            const GPtrDiff_t bufferStride = 1;
            const char *pszValue = GDALGetColorInterpretationName(eColorInterp);
            poAttr->Write(&nStartIndex, &nCount, &arrayStep, &bufferStride,
                          oStringDT, &pszValue);
        }
    }
    return CE_None;
}

/************************************************************************/
/*                          GetOverviewCount()                          */
/************************************************************************/

int ZarrRasterBand::GetOverviewCount()
{
    auto poGDS = cpl::down_cast<ZarrDataset *>(poDS);
    if (poGDS->m_poSingleArray)
        return poGDS->m_poSingleArray->GetOverviewCount();
    return m_poArray->GetOverviewCount();
}

/************************************************************************/
/*                            GetOverview()                             */
/************************************************************************/

GDALRasterBand *ZarrRasterBand::GetOverview(int idx)
{
    auto oIter = m_oMapOverview.find(idx);
    if (oIter != m_oMapOverview.end())
        return oIter->second.get();
    auto poGDS = cpl::down_cast<ZarrDataset *>(poDS);
    if (poGDS->m_poSingleArray)
    {
        auto ovrArray = poGDS->m_poSingleArray->GetOverview(idx);
        if (!ovrArray)
            return nullptr;
        auto ovrArrayView = ovrArray->GetView(m_osViewDef);
        if (!ovrArrayView)
            return nullptr;  // not supposed to happen
        return m_oMapOverview
            .insert({idx, std::make_unique<ZarrRasterBand>(ovrArrayView,
                                                           m_osViewDef)})
            .first->second.get();
    }
    else
    {
        auto ovrArray = m_poArray->GetOverview(idx);
        if (!ovrArray)
            return nullptr;  // not supposed to happen
        return m_oMapOverview
            .insert({idx, std::make_unique<ZarrRasterBand>(ovrArray)})
            .first->second.get();
    }
}

/************************************************************************/
/*                     ZarrRasterBand::IReadBlock()                     */
/************************************************************************/

CPLErr ZarrRasterBand::IReadBlock(int nBlockXOff, int nBlockYOff, void *pData)
{

    const int nXOff = nBlockXOff * nBlockXSize;
    const int nYOff = nBlockYOff * nBlockYSize;
    const int nReqXSize = std::min(nRasterXSize - nXOff, nBlockXSize);
    const int nReqYSize = std::min(nRasterYSize - nYOff, nBlockYSize);
    GUInt64 arrayStartIdx[] = {static_cast<GUInt64>(nYOff),
                               static_cast<GUInt64>(nXOff)};
    size_t count[] = {static_cast<size_t>(nReqYSize),
                      static_cast<size_t>(nReqXSize)};
    constexpr GInt64 arrayStep[] = {1, 1};
    GPtrDiff_t bufferStride[] = {nBlockXSize, 1};
    return m_poArray->Read(arrayStartIdx, count, arrayStep, bufferStride,
                           m_poArray->GetDataType(), pData)
               ? CE_None
               : CE_Failure;
}

/************************************************************************/
/*                    ZarrRasterBand::IWriteBlock()                     */
/************************************************************************/

CPLErr ZarrRasterBand::IWriteBlock(int nBlockXOff, int nBlockYOff, void *pData)
{
    const int nXOff = nBlockXOff * nBlockXSize;
    const int nYOff = nBlockYOff * nBlockYSize;
    const int nReqXSize = std::min(nRasterXSize - nXOff, nBlockXSize);
    const int nReqYSize = std::min(nRasterYSize - nYOff, nBlockYSize);
    GUInt64 arrayStartIdx[] = {static_cast<GUInt64>(nYOff),
                               static_cast<GUInt64>(nXOff)};
    size_t count[] = {static_cast<size_t>(nReqYSize),
                      static_cast<size_t>(nReqXSize)};
    constexpr GInt64 arrayStep[] = {1, 1};
    GPtrDiff_t bufferStride[] = {nBlockXSize, 1};
    return m_poArray->Write(arrayStartIdx, count, arrayStep, bufferStride,
                            m_poArray->GetDataType(), pData)
               ? CE_None
               : CE_Failure;
}

/************************************************************************/
/*                             IRasterIO()                              */
/************************************************************************/

CPLErr ZarrRasterBand::IRasterIO(GDALRWFlag eRWFlag, int nXOff, int nYOff,
                                 int nXSize, int nYSize, void *pData,
                                 int nBufXSize, int nBufYSize,
                                 GDALDataType eBufType, GSpacing nPixelSpaceBuf,
                                 GSpacing nLineSpaceBuf,
                                 GDALRasterIOExtraArg *psExtraArg)
{
    const int nBufferDTSize(GDALGetDataTypeSizeBytes(eBufType));
    // If reading/writing at full resolution and with proper stride, go
    // directly to the array, but, for performance reasons,
    // only if exactly on chunk boundaries, otherwise go through the block cache.
    if (nXSize == nBufXSize && nYSize == nBufYSize && nBufferDTSize > 0 &&
        (nPixelSpaceBuf % nBufferDTSize) == 0 &&
        (nLineSpaceBuf % nBufferDTSize) == 0 && (nXOff % nBlockXSize) == 0 &&
        (nYOff % nBlockYSize) == 0 &&
        ((nXSize % nBlockXSize) == 0 || nXOff + nXSize == nRasterXSize) &&
        ((nYSize % nBlockYSize) == 0 || nYOff + nYSize == nRasterYSize))
    {
        GUInt64 arrayStartIdx[] = {static_cast<GUInt64>(nYOff),
                                   static_cast<GUInt64>(nXOff)};
        size_t count[] = {static_cast<size_t>(nYSize),
                          static_cast<size_t>(nXSize)};
        constexpr GInt64 arrayStep[] = {1, 1};
        GPtrDiff_t bufferStride[] = {
            static_cast<GPtrDiff_t>(nLineSpaceBuf / nBufferDTSize),
            static_cast<GPtrDiff_t>(nPixelSpaceBuf / nBufferDTSize)};

        if (eRWFlag == GF_Read)
        {
            return m_poArray->Read(
                       arrayStartIdx, count, arrayStep, bufferStride,
                       GDALExtendedDataType::Create(eBufType), pData)
                       ? CE_None
                       : CE_Failure;
        }
        else
        {
            return m_poArray->Write(
                       arrayStartIdx, count, arrayStep, bufferStride,
                       GDALExtendedDataType::Create(eBufType), pData)
                       ? CE_None
                       : CE_Failure;
        }
    }

    return GDALRasterBand::IRasterIO(eRWFlag, nXOff, nYOff, nXSize, nYSize,
                                     pData, nBufXSize, nBufYSize, eBufType,
                                     nPixelSpaceBuf, nLineSpaceBuf, psExtraArg);
}

/************************************************************************/
/*                       ZarrDataset::IRasterIO()                       */
/************************************************************************/

CPLErr ZarrDataset::IRasterIO(GDALRWFlag eRWFlag, int nXOff, int nYOff,
                              int nXSize, int nYSize, void *pData,
                              int nBufXSize, int nBufYSize,
                              GDALDataType eBufType, int nBandCount,
                              BANDMAP_TYPE panBandMap, GSpacing nPixelSpace,
                              GSpacing nLineSpace, GSpacing nBandSpace,
                              GDALRasterIOExtraArg *psExtraArg)
{
    const int nBufferDTSize(GDALGetDataTypeSizeBytes(eBufType));
    // If reading/writing at full resolution and with proper stride, go
    // directly to the array, but, for performance reasons,
    // only if exactly on chunk boundaries, otherwise go through the block cache.
    int nBlockXSize = 0, nBlockYSize = 0;
    papoBands[0]->GetBlockSize(&nBlockXSize, &nBlockYSize);
    if (m_poSingleArray && nXSize == nBufXSize && nYSize == nBufYSize &&
        nBufferDTSize > 0 && (nPixelSpace % nBufferDTSize) == 0 &&
        (nLineSpace % nBufferDTSize) == 0 &&
        (nBandSpace % nBufferDTSize) == 0 && (nXOff % nBlockXSize) == 0 &&
        (nYOff % nBlockYSize) == 0 &&
        ((nXSize % nBlockXSize) == 0 || nXOff + nXSize == nRasterXSize) &&
        ((nYSize % nBlockYSize) == 0 || nYOff + nYSize == nRasterYSize) &&
        IsAllBands(nBandCount, panBandMap))
    {
        CPLAssert(m_poSingleArray->GetDimensionCount() == 3);
        if (m_poSingleArray->GetDimensions().back().get() == m_poDimX.get())
        {
            GUInt64 arrayStartIdx[] = {0, static_cast<GUInt64>(nYOff),
                                       static_cast<GUInt64>(nXOff)};
            size_t count[] = {static_cast<size_t>(nBands),
                              static_cast<size_t>(nYSize),
                              static_cast<size_t>(nXSize)};
            constexpr GInt64 arrayStep[] = {1, 1, 1};
            GPtrDiff_t bufferStride[] = {
                static_cast<GPtrDiff_t>(nBandSpace / nBufferDTSize),
                static_cast<GPtrDiff_t>(nLineSpace / nBufferDTSize),
                static_cast<GPtrDiff_t>(nPixelSpace / nBufferDTSize)};

            if (eRWFlag == GF_Read)
            {
                return m_poSingleArray->Read(
                           arrayStartIdx, count, arrayStep, bufferStride,
                           GDALExtendedDataType::Create(eBufType), pData)
                           ? CE_None
                           : CE_Failure;
            }
            else
            {
                return m_poSingleArray->Write(
                           arrayStartIdx, count, arrayStep, bufferStride,
                           GDALExtendedDataType::Create(eBufType), pData)
                           ? CE_None
                           : CE_Failure;
            }
        }
        else
        {
            GUInt64 arrayStartIdx[] = {static_cast<GUInt64>(nYOff),
                                       static_cast<GUInt64>(nXOff), 0};
            size_t count[] = {static_cast<size_t>(nYSize),
                              static_cast<size_t>(nXSize),
                              static_cast<size_t>(nBands)};
            constexpr GInt64 arrayStep[] = {1, 1, 1};
            GPtrDiff_t bufferStride[] = {
                static_cast<GPtrDiff_t>(nLineSpace / nBufferDTSize),
                static_cast<GPtrDiff_t>(nPixelSpace / nBufferDTSize),
                static_cast<GPtrDiff_t>(nBandSpace / nBufferDTSize),
            };

            if (eRWFlag == GF_Read)
            {
                return m_poSingleArray->Read(
                           arrayStartIdx, count, arrayStep, bufferStride,
                           GDALExtendedDataType::Create(eBufType), pData)
                           ? CE_None
                           : CE_Failure;
            }
            else
            {
                return m_poSingleArray->Write(
                           arrayStartIdx, count, arrayStep, bufferStride,
                           GDALExtendedDataType::Create(eBufType), pData)
                           ? CE_None
                           : CE_Failure;
            }
        }
    }

    return GDALDataset::IRasterIO(eRWFlag, nXOff, nYOff, nXSize, nYSize, pData,
                                  nBufXSize, nBufYSize, eBufType, nBandCount,
                                  panBandMap, nPixelSpace, nLineSpace,
                                  nBandSpace, psExtraArg);
}

/************************************************************************/
/*                      ZarrDataset::CreateCopy()                       */
/************************************************************************/

/* static */
GDALDataset *ZarrDataset::CreateCopy(const char *pszFilename,
                                     GDALDataset *poSrcDS, int bStrict,
                                     CSLConstList papszOptions,
                                     GDALProgressFunc pfnProgress,
                                     void *pProgressData)
{
    if (CPLFetchBool(papszOptions, "CONVERT_TO_KERCHUNK_PARQUET_REFERENCE",
                     false))
    {
        if (VSIKerchunkConvertJSONToParquet(poSrcDS->GetDescription(),
                                            pszFilename, pfnProgress,
                                            pProgressData))
        {
            GDALOpenInfo oOpenInfo(
                std::string("ZARR:\"").append(pszFilename).append("\"").c_str(),
                GA_ReadOnly);
            return Open(&oOpenInfo);
        }
    }
    else
    {
        auto poDriver = GetGDALDriverManager()->GetDriverByName(DRIVER_NAME);
        CPLStringList aosCreationOptions(
            const_cast<CSLConstList>(papszOptions));
        GDALGeoTransform gt;
        if (poSrcDS->GetGeoTransform(gt) == CE_None)
        {
            aosCreationOptions.SetNameValue("@HAS_GEOTRANSFORM", "YES");
        }
        auto poDS = std::unique_ptr<GDALDataset>(poDriver->DefaultCreateCopy(
            pszFilename, poSrcDS, bStrict, aosCreationOptions.List(),
            pfnProgress, pProgressData));
        if (poDS)
        {
            if (poDS->FlushCache() != CE_None)
                poDS.reset();
        }
        return poDS.release();
    }
    return nullptr;
}

/************************************************************************/
/*               ZARRAddGeoreferencingConventionAlgorithm               */
/************************************************************************/

#ifndef _
#define _(x) (x)
#endif

namespace
{
class ZARRAddGeoreferencingConventionAlgorithm final : public GDALAlgorithm
{
  public:
    ZARRAddGeoreferencingConventionAlgorithm()
        : GDALAlgorithm(
              "add-georeferencing-convention",
              std::string("Add a georeferencing convention to an existing ZARR "
                          "dataset"),
              "/programs/gdal_driver_zarr_add_georeferencing_convention.html")
    {
        AddProgressArg(/* hidden = */ true);
        AddInputDatasetArg(&m_dataset,
                           GDAL_OF_MULTIDIM_RASTER | GDAL_OF_UPDATE);
        AddArg("convention", 0, _("Georeferencing convention"),
               &m_georeferencingConvention)
            .SetRequired()
            .SetPositional()
            .SetChoices("GDAL", "spatial_proj");
    }

  protected:
    bool RunImpl(GDALProgressFunc, void *) override;

  private:
    GDALArgDatasetValue m_dataset{};
    std::string m_georeferencingConvention{};
};

bool ZARRAddGeoreferencingConventionAlgorithm::RunImpl(GDALProgressFunc, void *)
{
    auto poDS = dynamic_cast<ZarrDataset *>(m_dataset.GetDatasetRef());
    if (!poDS)
    {
        ReportError(CE_Failure, CPLE_AppDefined, "%s is not a ZARR dataset",
                    m_dataset.GetName().c_str());
        return false;
    }

    auto poRG = poDS->GetRootGroup();
    CPLAssert(poRG);

    poRG->RecursivelyVisitArrays(
        [this](const std::shared_ptr<GDALMDArray> &poArray)
        {
            ZarrArray *poZarrArray = dynamic_cast<ZarrArray *>(poArray.get());
            if (poZarrArray && poZarrArray->GetSpatialRef())
            {
                CPLStringList aosOptions;
                aosOptions.SetNameValue("GEOREFERENCING_CONVENTION",
                                        m_georeferencingConvention.c_str());
                poZarrArray->SetCreationOptions(aosOptions.List());
                poZarrArray->InvalidateGeoreferencing();
            }
        });

    return true;
}
}  // namespace

/************************************************************************/
/*                   ZarrDriverInstantiateAlgorithm()                   */
/************************************************************************/

static GDALAlgorithm *
ZarrDriverInstantiateAlgorithm(const std::vector<std::string> &aosPath)
{
    if (aosPath.size() == 1 && aosPath[0] == "add-georeferencing-convention")
    {
        return std::make_unique<ZARRAddGeoreferencingConventionAlgorithm>()
            .release();
    }
    else
    {
        return nullptr;
    }
}

/************************************************************************/
/*                         GDALRegister_Zarr()                          */
/************************************************************************/

void GDALRegister_Zarr()

{
    if (GDALGetDriverByName(DRIVER_NAME) != nullptr)
        return;

    VSIInstallKerchunkFileSystems();

    GDALDriver *poDriver = new ZarrDriver();
    ZARRDriverSetCommonMetadata(poDriver);

#ifdef HAVE_PCODEC
    poDriver->SetMetadataItem("HAVE_PCODEC", "YES");
#endif

    poDriver->pfnOpen = ZarrDataset::Open;
    poDriver->pfnCreateMultiDimensional = ZarrDataset::CreateMultiDimensional;
    poDriver->pfnCreate = ZarrDataset::Create;
    poDriver->pfnCreateCopy = ZarrDataset::CreateCopy;
    poDriver->pfnDelete = ZarrDatasetDelete;
    poDriver->pfnRename = ZarrDatasetRename;
    poDriver->pfnCopyFiles = ZarrDatasetCopyFiles;
    poDriver->pfnClearCaches = ZarrDriverClearCaches;
    poDriver->pfnInstantiateAlgorithm = ZarrDriverInstantiateAlgorithm;

    GetGDALDriverManager()->RegisterDriver(poDriver);
}
