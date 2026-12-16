/******************************************************************************
 *
 * Project:  NITF Read/Write Translator
 * Purpose:  NITFDataset and driver related implementations.
 * Author:   Frank Warmerdam, warmerdam@pobox.com
 *
 ******************************************************************************
 * Copyright (c) 2002, Frank Warmerdam
 * Copyright (c) 2007-2013, Even Rouault <even dot rouault at spatialys.com>
 *
 * Portions Copyright (c) Her majesty the Queen in right of Canada as
 * represented by the Minister of National Defence, 2006, 2020
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#include "cpl_port.h"
#include "nitfdataset.h"
#include "nitfdrivercore.h"

#include "gdal_mdreader.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "cpl_conv.h"
#include "cpl_csv.h"
#include "cpl_error.h"
#include "cpl_minixml.h"
#include "cpl_progress.h"
#include "cpl_string.h"
#include "cpl_vsi.h"
#include "gdal.h"
#include "gdal_frmts.h"
#include "gdal_priv.h"
#include "ogr_api.h"
#include "ogr_core.h"
#include "ogr_srs_api.h"

#include "embedded_resources.h"

#include "offsetpatcher.h"
#include "rpfframewriter.h"

static bool NITFPatchImageLength(const char *pszFilename, VSILFILE *fp,
                                 int nIMIndex, GUIntBig nImageOffset,
                                 GIntBig nPixelCount, const char *pszIC,
                                 vsi_l_offset nICOffset,
                                 CSLConstList papszCreationOptions);
static bool
NITFWriteExtraSegments(const char *pszFilename, VSILFILE *fpIn,
                       CSLConstList papszCgmMD, CSLConstList papszTextMD,
                       GDALOffsetPatcher::OffsetPatcher *offsetPatcher,
                       const CPLStringList &aosOptions, int nReciprocalScale);

#ifdef JPEG_SUPPORTED
static bool NITFWriteJPEGImage(GDALDataset *, VSILFILE *, vsi_l_offset,
                               CSLConstList, GDALProgressFunc pfnProgress,
                               void *pProgressData);
#endif

static void SetBandMetadata(NITFImage *psImage, GDALRasterBand *poBand,
                            int nBand, bool bReportISUBCAT);

static bool NITFWriteCGMSegments(const char *pszFilename, VSILFILE *&fpVSIL,
                                 CSLConstList papszList);
static bool NITFWriteTextSegments(const char *pszFilename, VSILFILE *&fpVSIL,
                                  CSLConstList papszList);
static bool UpdateFileLength(VSILFILE *fp);

/************************************************************************/
/* ==================================================================== */
/*                             NITFDataset                              */
/* ==================================================================== */
/************************************************************************/

/************************************************************************/
/*                            NITFDataset()                             */
/************************************************************************/

NITFDataset::NITFDataset()
{
    m_oSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    m_oGCPSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

    poDriver = GDALDriver::FromHandle(GDALGetDriverByName("NITF"));
}

/************************************************************************/
/*                            ~NITFDataset()                            */
/************************************************************************/

NITFDataset::~NITFDataset()

{
    NITFDataset::Close();

    /* -------------------------------------------------------------------- */
    /*      Free datastructures.                                            */
    /* -------------------------------------------------------------------- */

    GDALDeinitGCPs(nGCPCount, pasGCPList);
    CPLFree(pasGCPList);

    CPLFree(panJPEGBlockOffset);
    CPLFree(pabyJPEGBlock);
}

/************************************************************************/
/*                               Close()                                */
/************************************************************************/

CPLErr NITFDataset::Close(GDALProgressFunc, void *)
{
    int bHasDroppedRef = FALSE;
    return NITFDataset::Close(bHasDroppedRef);
}

CPLErr NITFDataset::Close(int &bHasDroppedRef)
{
    CPLErr eErr = CE_None;
    bHasDroppedRef = FALSE;
    if (nOpenFlags != OPEN_FLAGS_CLOSED)
    {
        eErr = NITFDataset::FlushCache(true);

        bHasDroppedRef = GDALPamDataset::CloseDependentDatasets();

        /* -------------------------------------------------------------------- */
        /*      If we have been writing to a JPEG2000 file, check if the        */
        /*      color interpretations were set.  If so, apply the settings      */
        /*      to the NITF file.                                               */
        /* -------------------------------------------------------------------- */
        if (poJ2KDataset != nullptr && bJP2Writing)
        {
            for (int i = 0; i < nBands && papoBands != nullptr; i++)
            {
                if (papoBands[i]->GetColorInterpretation() != GCI_Undefined)
                    NITFSetColorInterpretation(
                        psImage, i + 1, papoBands[i]->GetColorInterpretation());
            }
        }

        /* -------------------------------------------------------------------- */
        /*      Close the underlying NITF file.                                 */
        /* -------------------------------------------------------------------- */
        if (psFile != nullptr)
        {
            eErr = GDAL::Combine(eErr, NITFClose(psFile));
            psFile = nullptr;
        }

        /* -------------------------------------------------------------------- */
        /*      If we have a jpeg2000 output file, make sure it gets closed     */
        /*      and flushed out.                                                */
        /* -------------------------------------------------------------------- */
        if (poJ2KDataset != nullptr)
        {
            eErr = GDAL::Combine(eErr, poJ2KDataset->Close());
            poJ2KDataset.reset();
            bHasDroppedRef = TRUE;
        }

        /* -------------------------------------------------------------------- */
        /*      Update file length, and COMRAT for JPEG2000 files we are        */
        /*      writing to.                                                     */
        /* -------------------------------------------------------------------- */
        if (bJP2Writing)
        {
            const GIntBig nPixelCount =
                static_cast<GIntBig>(nRasterXSize) * nRasterYSize * nBands;

            eErr = GDAL::Combine(
                eErr, NITFPatchImageLength(
                          GetDescription(), nullptr, m_nIMIndex, m_nImageOffset,
                          nPixelCount, "C8", m_nICOffset, nullptr));
        }

        bJP2Writing = FALSE;

        /* -------------------------------------------------------------------- */
        /*      If we have a jpeg output file, make sure it gets closed         */
        /*      and flushed out.                                                */
        /* -------------------------------------------------------------------- */
        if (poJPEGDataset != nullptr)
        {
            eErr = GDAL::Combine(eErr, poJPEGDataset->Close());
            poJPEGDataset.reset();
            bHasDroppedRef = TRUE;
        }

        /* -------------------------------------------------------------------- */
        /*      If the dataset was opened by Create(), we may need to write     */
        /*      the CGM and TEXT segments                                       */
        /* -------------------------------------------------------------------- */
        if (m_nIMIndex + 1 == m_nImageCount)
        {
            eErr = GDAL::Combine(
                eErr, NITFWriteExtraSegments(
                          GetDescription(), nullptr, papszCgmMDToWrite,
                          papszTextMDToWrite, nullptr, aosCreationOptions, 0));
        }

        CSLDestroy(papszTextMDToWrite);
        papszTextMDToWrite = nullptr;
        CSLDestroy(papszCgmMDToWrite);
        papszCgmMDToWrite = nullptr;

        eErr = GDAL::Combine(eErr, GDALPamDataset::Close());

        /* -------------------------------------------------------------------- */
        /*      Destroy the raster bands if they exist.                         */
        /* We must do it now since the rasterbands can be NITFWrapperRasterBand */
        /* that derive from the GDALProxyRasterBand object, which keeps         */
        /* a reference on the JPEG/JP2K dataset, so any later call to           */
        /* FlushCache() would result in FlushCache() being called on a          */
        /* already destroyed object                                             */
        /* -------------------------------------------------------------------- */
        for (int iBand = 0; iBand < nBands; iBand++)
        {
            delete papoBands[iBand];
        }
        nBands = 0;
    }
    return eErr;
}

/************************************************************************/
/*                       CloseDependentDatasets()                       */
/************************************************************************/

int NITFDataset::CloseDependentDatasets()
{
    int bHasDroppedRef = FALSE;
    Close(bHasDroppedRef);
    return bHasDroppedRef;
}

/************************************************************************/
/*                             FlushCache()                             */
/************************************************************************/

CPLErr NITFDataset::FlushCache(bool bAtClosing)

{
    // If the JPEG/JP2K dataset has dirty pam info, then we should consider
    // ourselves to as well.
    if (poJPEGDataset != nullptr &&
        (poJPEGDataset->GetMOFlags() & GMO_PAM_CLASS) &&
        (cpl::down_cast<GDALPamDataset *>(poJPEGDataset.get())->GetPamFlags() &
         GPF_DIRTY))
        MarkPamDirty();

    if (poJ2KDataset != nullptr &&
        (poJ2KDataset->GetMOFlags() & GMO_PAM_CLASS) &&
        (cpl::down_cast<GDALPamDataset *>(poJ2KDataset.get())->GetPamFlags() &
         GPF_DIRTY))
        MarkPamDirty();

    CPLErr eErr = CE_None;
    if (poJ2KDataset != nullptr && bJP2Writing)
        eErr = poJ2KDataset->FlushCache(bAtClosing);

    if (GDALPamDataset::FlushCache(bAtClosing) != CE_None)
        eErr = CE_Failure;
    return eErr;
}

#ifdef ESRI_BUILD

/************************************************************************/
/*                           ExtractEsriMD()                            */
/*                                                                      */
/*      Extracts ESRI-specific required meta data from metadata         */
/*      string list papszStrList.                                       */
/************************************************************************/

static char **ExtractEsriMD(char **papszMD)
{
    char **papszEsriMD = NULL;

    if (papszMD)
    {
        // These are the current generic ESRI metadata.
        const char *const pEsriMDAcquisitionDate = "ESRI_MD_ACQUISITION_DATE";
        const char *const pEsriMDAngleToNorth = "ESRI_MD_ANGLE_TO_NORTH";
        const char *const pEsriMDCircularError = "ESRI_MD_CE";
        const char *const pEsriMDDataType = "ESRI_MD_DATA_TYPE";
        const char *const pEsriMDIsCloudCover = "ESRI_MD_ISCLOUDCOVER";
        const char *const pEsriMDLinearError = "ESRI_MD_LE";
        const char *const pEsriMDOffNaDir = "ESRI_MD_OFF_NADIR";
        const char *const pEsriMDPercentCloudCover =
            "ESRI_MD_PERCENT_CLOUD_COVER";
        const char *const pEsriMDProductName = "ESRI_MD_PRODUCT_NAME";
        const char *const pEsriMDSensorAzimuth = "ESRI_MD_SENSOR_AZIMUTH";
        const char *const pEsriMDSensorElevation = "ESRI_MD_SENSOR_ELEVATION";
        const char *const pEsriMDSensorName = "ESRI_MD_SENSOR_NAME";
        const char *const pEsriMDSunAzimuth = "ESRI_MD_SUN_AZIMUTH";
        const char *const pEsriMDSunElevation = "ESRI_MD_SUN_ELEVATION";

        const char *pCCImageSegment = CSLFetchNameValue(papszMD, "NITF_IID1");
        std::string ccSegment("false");

        if ((pCCImageSegment != NULL) && (strlen(pCCImageSegment) <= 10))
        {
            char szField[11] = {0};
            strncpy(szField, pCCImageSegment, strlen(pCCImageSegment));
            szField[strlen(pCCImageSegment)] = '\0';

            // Trim white off tag.
            while ((strlen(szField) > 0) &&
                   (szField[strlen(szField) - 1] == ' '))
                szField[strlen(szField) - 1] = '\0';

            if ((strlen(szField) == 2) && (STARTS_WITH_CI(szField, "CC")))
                ccSegment.assign("true");
        }

        const char *pAcquisitionDate = CSLFetchNameValue(papszMD, "NITF_FDT");
        const char *pAngleToNorth =
            CSLFetchNameValue(papszMD, "NITF_CSEXRA_ANGLE_TO_NORTH");
        const char *pCircularError = CSLFetchNameValue(
            papszMD, "NITF_CSEXRA_CIRCL_ERR");  // Unit in feet.
        const char *pLinearError = CSLFetchNameValue(
            papszMD, "NITF_CSEXRA_LINEAR_ERR");  // Unit in feet.
        const char *pPercentCloudCover =
            CSLFetchNameValue(papszMD, "NITF_PIAIMC_CLOUDCVR");
        const char *pProductName =
            CSLFetchNameValue(papszMD, "NITF_CSDIDA_PRODUCT_ID");
        const char *pSensorName =
            CSLFetchNameValue(papszMD, "NITF_PIAIMC_SENSNAME");
        const char *pSunAzimuth =
            CSLFetchNameValue(papszMD, "NITF_CSEXRA_SUN_AZIMUTH");
        const char *pSunElevation =
            CSLFetchNameValue(papszMD, "NITF_CSEXRA_SUN_ELEVATION");

        // Get ESRI_MD_DATA_TYPE.
        const char *pImgSegFieldICAT = CSLFetchNameValue(papszMD, "NITF_ICAT");

        const char *pDataType = NULL;
        if ((pImgSegFieldICAT != NULL) &&
            (STARTS_WITH_CI(pImgSegFieldICAT, "DTEM")))
            pDataType = "Elevation";
        else
            pDataType = "Generic";

        if (pAngleToNorth == NULL)
            pAngleToNorth =
                CSLFetchNameValue(papszMD, "NITF_USE00A_ANGLE_TO_NORTH");

        // Percent cloud cover == 999 means that the information is not
        // available.
        if ((pPercentCloudCover != NULL) &&
            (STARTS_WITH_CI(pPercentCloudCover, "999")))
            pPercentCloudCover = NULL;

        pAngleToNorth =
            CSLFetchNameValue(papszMD, "NITF_USE00A_ANGLE_TO_NORTH");

        if (pSunAzimuth == NULL)
            pSunAzimuth = CSLFetchNameValue(papszMD, "NITF_USE00A_SUN_AZ");

        if (pSunElevation == NULL)
            pSunElevation = CSLFetchNameValue(papszMD, "NITF_USE00A_SUN_EL");

        // CSLAddNameValue will not add the key/value pair if the value is NULL.
        papszEsriMD = CSLAddNameValue(papszEsriMD, pEsriMDAcquisitionDate,
                                      pAcquisitionDate);
        papszEsriMD =
            CSLAddNameValue(papszEsriMD, pEsriMDAngleToNorth, pAngleToNorth);
        papszEsriMD =
            CSLAddNameValue(papszEsriMD, pEsriMDCircularError, pCircularError);
        papszEsriMD = CSLAddNameValue(papszEsriMD, pEsriMDDataType, pDataType);
        papszEsriMD = CSLAddNameValue(papszEsriMD, pEsriMDIsCloudCover,
                                      ccSegment.c_str());
        papszEsriMD =
            CSLAddNameValue(papszEsriMD, pEsriMDLinearError, pLinearError);
        papszEsriMD =
            CSLAddNameValue(papszEsriMD, pEsriMDProductName, pProductName);
        papszEsriMD = CSLAddNameValue(papszEsriMD, pEsriMDPercentCloudCover,
                                      pPercentCloudCover);
        papszEsriMD =
            CSLAddNameValue(papszEsriMD, pEsriMDSensorName, pSensorName);
        papszEsriMD =
            CSLAddNameValue(papszEsriMD, pEsriMDSunAzimuth, pSunAzimuth);
        papszEsriMD =
            CSLAddNameValue(papszEsriMD, pEsriMDSunElevation, pSunElevation);
    }

    return papszEsriMD;
}

#endif /* def ESRI_BUILD */

/************************************************************************/
/*                          SetBandMetadata()                           */
/************************************************************************/

static void SetBandMetadata(NITFImage *psImage, GDALRasterBand *poBand,
                            int nBand, bool bReportISUBCAT)
{
    const NITFBandInfo *psBandInfo = psImage->pasBandInfo + nBand - 1;

    /* The ISUBCAT is particularly valuable for interpreting SAR bands */
    if (bReportISUBCAT && strlen(psBandInfo->szISUBCAT) > 0)
    {
        poBand->SetMetadataItem("NITF_ISUBCAT", psBandInfo->szISUBCAT);
    }
}

/************************************************************************/
/*                                Open()                                */
/************************************************************************/

GDALDataset *NITFDataset::Open(GDALOpenInfo *poOpenInfo)
{
    return OpenInternal(poOpenInfo, nullptr, false, -1);
}

NITFDataset *NITFDataset::OpenInternal(GDALOpenInfo *poOpenInfo,
                                       GDALDataset *poWritableJ2KDataset,
                                       bool bOpenForCreate, int nIMIndex)

{
    if (!NITFDriverIdentify(poOpenInfo))
        return nullptr;

    const char *pszFilename = poOpenInfo->pszFilename;

    /* -------------------------------------------------------------------- */
    /*      Select a specific subdataset.                                   */
    /* -------------------------------------------------------------------- */
    if (STARTS_WITH_CI(pszFilename, "NITF_IM:"))
    {
        pszFilename += 8;
        nIMIndex = atoi(pszFilename);

        while (*pszFilename != '\0' && *pszFilename != ':')
            pszFilename++;

        if (*pszFilename == ':')
            pszFilename++;
    }

    /* -------------------------------------------------------------------- */
    /*      Open the file with library.                                     */
    /* -------------------------------------------------------------------- */
    NITFFile *psFile = nullptr;

    if (poOpenInfo->fpL)
    {
        VSILFILE *fpL = poOpenInfo->fpL;
        poOpenInfo->fpL = nullptr;
        psFile = NITFOpenEx(fpL, pszFilename);
    }
    else
        psFile = NITFOpen(pszFilename, poOpenInfo->eAccess == GA_Update);
    if (psFile == nullptr)
    {
        return nullptr;
    }

    if (!bOpenForCreate)
    {
        NITFCollectAttachments(psFile);
        NITFReconcileAttachments(psFile);
    }

    /* -------------------------------------------------------------------- */
    /*      Is there an image to operate on?                                */
    /* -------------------------------------------------------------------- */
    int nThisIM = 0;
    NITFImage *psImage = nullptr;

    int iSegment = 0;  // Used after for loop.
    for (; iSegment < psFile->nSegmentCount; iSegment++)
    {
        if (EQUAL(psFile->pasSegmentInfo[iSegment].szSegmentType, "IM") &&
            (nThisIM++ == nIMIndex || nIMIndex == -1))
        {
            psImage = NITFImageAccess(psFile, iSegment);
            if (psImage == nullptr)
            {
                NITFClose(psFile);
                return nullptr;
            }
            break;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      If no image segments found report this to the user.             */
    /* -------------------------------------------------------------------- */
    if (psImage == nullptr)
    {
        CPLError(CE_Warning, CPLE_AppDefined,
                 "The file %s appears to be an NITF file, but no image "
                 "blocks were found on it.",
                 poOpenInfo->pszFilename);
    }
    else if (psImage->nBitsPerSample > 16 &&
             (EQUAL(psImage->szIC, "C3") || EQUAL(psImage->szIC, "M3")))
    {
        // Early rejection of JPEG compressed images with invalid bit depth
        // Otherwise this will cause potentially heap buffer overflows
        // as ReadJPEGBlock() assumes that the data type size is no larger
        // than 2 bytes.
        CPLError(CE_Failure, CPLE_NotSupported,
                 "IC=%s and ABPP=%d are not supported", psImage->szIC,
                 psImage->nBitsPerSample);
        NITFClose(psFile);
        return nullptr;
    }

    /* -------------------------------------------------------------------- */
    /*      Create a corresponding GDALDataset.                             */
    /* -------------------------------------------------------------------- */
    NITFDataset *poDS = new NITFDataset();

    poDS->psFile = psFile;
    poDS->psImage = psImage;
    poDS->eAccess = poOpenInfo->eAccess;
    poDS->osNITFFilename = pszFilename;
    poDS->nIMIndex = nIMIndex;

    if (psImage)
    {
        if (psImage->nCols <= 0 || psImage->nRows <= 0 ||
            psImage->nBlockWidth <= 0 || psImage->nBlockHeight <= 0)
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Bad values in NITF image : nCols=%d, nRows=%d, "
                     "nBlockWidth=%d, nBlockHeight=%d",
                     psImage->nCols, psImage->nRows, psImage->nBlockWidth,
                     psImage->nBlockHeight);
            delete poDS;
            return nullptr;
        }

        poDS->nRasterXSize = psImage->nCols;
        poDS->nRasterYSize = psImage->nRows;
    }
    else
    {
        poDS->nRasterXSize = 1;
        poDS->nRasterYSize = 1;
    }

    /* Can be set to NO to avoid opening the underlying JPEG2000/JPEG */
    /* stream. Might speed up operations when just metadata is needed */
    bool bOpenUnderlyingDS =
        CPLTestBool(CPLGetConfigOption("NITF_OPEN_UNDERLYING_DS", "YES"));

    /* -------------------------------------------------------------------- */
    /*      If the image is JPEG2000 (C8) compressed, we will need to       */
    /*      open the image data as a JPEG2000 dataset.                      */
    /* -------------------------------------------------------------------- */
    int nUsableBands = 0;
    bool bSetColorInterpretation = true;
    bool bSetColorTable = false;

    if (psImage)
        nUsableBands = psImage->nBands;

    if (bOpenUnderlyingDS && psImage != nullptr && EQUAL(psImage->szIC, "C8"))
    {
        CPLString osDSName;

        osDSName.Printf("/vsisubfile/" CPL_FRMT_GUIB "_" CPL_FRMT_GUIB ",%s",
                        psFile->pasSegmentInfo[iSegment].nSegmentStart,
                        psFile->pasSegmentInfo[iSegment].nSegmentSize,
                        pszFilename);

        if (poWritableJ2KDataset != nullptr)
        {
            poDS->poJ2KDataset.reset(poWritableJ2KDataset);
            poDS->bJP2Writing = TRUE;
            poWritableJ2KDataset = nullptr;
        }
        else
        {
            // We explicitly list the allowed drivers to avoid hostile content
            // to be opened by a random driver.
            static const char *const apszDrivers[] = {
                "JP2KAK", "JP2ECW", "JP2MRSID", "JP2OPENJPEG", nullptr};
            poDS->poJ2KDataset.reset(GDALDataset::Open(
                osDSName, GDAL_OF_RASTER | GDAL_OF_VERBOSE_ERROR, apszDrivers,
                nullptr, nullptr));

            if (poDS->poJ2KDataset == nullptr)
            {
                bool bFoundJPEG2000Driver = false;
                for (int iDriver = 0; apszDrivers[iDriver] != nullptr;
                     iDriver++)
                {
                    if (GDALGetDriverByName(apszDrivers[iDriver]) != nullptr)
                        bFoundJPEG2000Driver = true;
                }

                CPLError(
                    CE_Failure, CPLE_AppDefined,
                    "Unable to open JPEG2000 image within NITF file.\n%s\n%s",
                    !bFoundJPEG2000Driver
                        ? "No JPEG2000 capable driver (JP2KAK, JP2ECW, "
                          "JP2MRSID, "
                          "JP2OPENJPEG, etc...) is available."
                        : "One or several JPEG2000 capable drivers are "
                          "available but "
                          "the datastream could not be opened successfully.",
                    "You can define the NITF_OPEN_UNDERLYING_DS configuration "
                    "option to NO, in order to just get the metadata.");
                delete poDS;
                return nullptr;
            }

            if (poDS->poJ2KDataset->GetMOFlags() & GMO_PAM_CLASS)
            {
                cpl::down_cast<GDALPamDataset *>(poDS->poJ2KDataset.get())
                    ->SetPamFlags(reinterpret_cast<GDALPamDataset *>(
                                      poDS->poJ2KDataset.get())
                                      ->GetPamFlags() |
                                  GPF_NOSAVE);
            }
        }

        if (poDS->GetRasterXSize() != poDS->poJ2KDataset->GetRasterXSize() ||
            poDS->GetRasterYSize() != poDS->poJ2KDataset->GetRasterYSize())
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "JPEG2000 data stream has not the same dimensions as "
                     "the NITF file.");
            delete poDS;
            return nullptr;
        }

        if (nUsableBands == 1)
        {
            const char *pszIREP =
                CSLFetchNameValue(psImage->papszMetadata, "NITF_IREP");
            if (pszIREP != nullptr && EQUAL(pszIREP, "RGB/LUT"))
            {
                if (poDS->poJ2KDataset->GetRasterCount() == 3)
                {
                    // Test case:
                    // http://www.gwg.nga.mil/ntb/baseline/software/testfile/Jpeg2000/jp2_09/file9_jp2_2places.ntf
                    /* 256-entry palette/LUT in both JP2 Header and image
                     * Subheader */
                    /* In this case, the JPEG2000 driver will probably do the
                     * RGB expansion. */
                    nUsableBands = 3;
                    bSetColorInterpretation = false;
                }
                else if (poDS->poJ2KDataset->GetRasterCount() == 1 &&
                         psImage->pasBandInfo[0].nSignificantLUTEntries > 0)
                {
                    // Test case:
                    // http://www.gwg.nga.mil/ntb/baseline/software/testfile/Jpeg2000/jp2_09/file9_j2c.ntf

                    // 256-entry/LUT in Image Subheader, JP2 header completely
                    // removed. The JPEG2000 driver will decode it as a grey
                    // band So we must set the color table on the wrapper band
                    // or for file9_jp2_2places.ntf as well if the J2K driver
                    // does do RGB expansion
                    bSetColorTable = true;
                }
            }
        }

        if (poDS->poJ2KDataset->GetRasterCount() < nUsableBands)
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "JPEG2000 data stream has less useful bands than "
                     "expected, likely because some channels have "
                     "differing resolutions.");

            nUsableBands = poDS->poJ2KDataset->GetRasterCount();
        }
    }

    /* -------------------------------------------------------------------- */
    /*      If the image is JPEG (C3) compressed, we will need to open      */
    /*      the image data as a JPEG dataset.                               */
    /* -------------------------------------------------------------------- */
    else if (bOpenUnderlyingDS && psImage != nullptr &&
             EQUAL(psImage->szIC, "C3") && psImage->nBlocksPerRow == 1 &&
             psImage->nBlocksPerColumn == 1)
    {
        GUIntBig nJPEGStart = psFile->pasSegmentInfo[iSegment].nSegmentStart;

        bool bError = false;
        poDS->nQLevel = poDS->ScanJPEGQLevel(&nJPEGStart, &bError);

        CPLString osDSName;

        if (psFile->pasSegmentInfo[iSegment].nSegmentSize <
            nJPEGStart - psFile->pasSegmentInfo[iSegment].nSegmentStart)
        {
            CPLError(CE_Failure, CPLE_AppDefined, "Corrupted segment size");
            delete poDS;
            return nullptr;
        }

        osDSName.Printf(
            "JPEG_SUBFILE:Q%d," CPL_FRMT_GUIB "," CPL_FRMT_GUIB ",%s",
            poDS->nQLevel, nJPEGStart,
            psFile->pasSegmentInfo[iSegment].nSegmentSize -
                (nJPEGStart - psFile->pasSegmentInfo[iSegment].nSegmentStart),
            pszFilename);

        CPLDebug("GDAL", "NITFDataset::Open() as IC=C3 (JPEG compressed)\n");

        poDS->poJPEGDataset.reset(GDALDataset::Open(
            osDSName, GDAL_OF_RASTER | GDAL_OF_VERBOSE_ERROR));
        if (poDS->poJPEGDataset == nullptr)
        {
            const bool bFoundJPEGDriver =
                GDALGetDriverByName("JPEG") != nullptr;
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Unable to open JPEG image within NITF file.\n%s\n%s",
                     (!bFoundJPEGDriver)
                         ? "The JPEG driver is not available."
                         : "The JPEG driver is available but the datastream "
                           "could not be opened successfully.",
                     "You can define the NITF_OPEN_UNDERLYING_DS configuration "
                     "option to NO, in order to just get the metadata.");
            delete poDS;
            return nullptr;
        }

        /* In some circumstances, the JPEG image can be larger than the NITF */
        /* (NCOLS, NROWS) dimensions (#5001), so accept it as a valid case */
        /* But reject when it is smaller than the NITF dimensions. */
        if (poDS->GetRasterXSize() > poDS->poJPEGDataset->GetRasterXSize() ||
            poDS->GetRasterYSize() > poDS->poJPEGDataset->GetRasterYSize())
        {
            CPLError(
                CE_Failure, CPLE_AppDefined,
                "JPEG data stream has smaller dimensions than the NITF file.");
            delete poDS;
            return nullptr;
        }

        if (poDS->poJPEGDataset->GetMOFlags() & GMO_PAM_CLASS)
        {
            (cpl::down_cast<GDALPamDataset *>(poDS->poJPEGDataset.get()))
                ->SetPamFlags((reinterpret_cast<GDALPamDataset *>(
                                   poDS->poJPEGDataset.get()))
                                  ->GetPamFlags() |
                              GPF_NOSAVE);
        }

        if (poDS->poJPEGDataset->GetRasterCount() < nUsableBands)
        {
            CPLError(
                CE_Warning, CPLE_AppDefined,
                "JPEG data stream has less useful bands than expected, likely\n"
                "because some channels have differing resolutions.");

            nUsableBands = poDS->poJPEGDataset->GetRasterCount();
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Create band information objects.                                */
    /* -------------------------------------------------------------------- */

    /* Keep temporary non-based dataset bands */
    bool bIsTempBandUsed = false;
    GDALDataType dtFirstBand = GDT_Unknown;
    GDALDataType dtSecondBand = GDT_Unknown;
    std::vector<GDALRasterBand *> apoNewBands(nUsableBands);

    GDALDataset *poBaseDS = nullptr;
    if (poDS->poJ2KDataset != nullptr)
        poBaseDS = poDS->poJ2KDataset.get();
    else if (poDS->poJPEGDataset != nullptr)
        poBaseDS = poDS->poJPEGDataset.get();

    for (int iBand = 0; iBand < nUsableBands; iBand++)
    {
        if (poBaseDS != nullptr)
        {
            GDALRasterBand *poBaseBand = poBaseDS->GetRasterBand(iBand + 1);

            SetBandMetadata(psImage, poBaseBand, iBand + 1, true);

            NITFWrapperRasterBand *poBand =
                new NITFWrapperRasterBand(poDS, poBaseBand, iBand + 1);

            NITFBandInfo *psBandInfo = psImage->pasBandInfo + iBand;
            if (bSetColorInterpretation)
            {
                /* FIXME? Does it make sense if the JPEG/JPEG2000 driver decodes
                 */
                /* YCbCr data as RGB. We probably don't want to set */
                /* the color interpretation as Y, Cb, Cr */
                if (EQUAL(psBandInfo->szIREPBAND, "R"))
                    poBand->SetColorInterpretation(GCI_RedBand);
                if (EQUAL(psBandInfo->szIREPBAND, "G"))
                    poBand->SetColorInterpretation(GCI_GreenBand);
                if (EQUAL(psBandInfo->szIREPBAND, "B"))
                    poBand->SetColorInterpretation(GCI_BlueBand);
                if (EQUAL(psBandInfo->szIREPBAND, "M"))
                    poBand->SetColorInterpretation(GCI_GrayIndex);
                if (EQUAL(psBandInfo->szIREPBAND, "Y"))
                    poBand->SetColorInterpretation(GCI_YCbCr_YBand);
                if (EQUAL(psBandInfo->szIREPBAND, "Cb"))
                    poBand->SetColorInterpretation(GCI_YCbCr_CbBand);
                if (EQUAL(psBandInfo->szIREPBAND, "Cr"))
                    poBand->SetColorInterpretation(GCI_YCbCr_CrBand);
            }
            if (bSetColorTable)
            {
                poBand->SetColorTableFromNITFBandInfo();
                poBand->SetColorInterpretation(GCI_PaletteIndex);
            }

            poDS->SetBand(iBand + 1, poBand);

            if (iBand == 0)
                dtFirstBand = poBand->GetRasterDataType();
            else if (iBand == 1)
                dtSecondBand = poBand->GetRasterDataType();
        }
        else
        {
            bIsTempBandUsed = true;

            NITFRasterBand *poBand = new NITFRasterBand(poDS, iBand + 1);
            if (poBand->GetRasterDataType() == GDT_Unknown)
            {
                for (auto *poOtherBand : apoNewBands)
                    delete poOtherBand;
                delete poBand;
                delete poDS;
                return nullptr;
            }

            apoNewBands[iBand] = poBand;

            if (iBand == 0)
                dtFirstBand = poBand->GetRasterDataType();
            if (iBand == 1)
                dtSecondBand = poBand->GetRasterDataType();
        }
    }

    /* -------------------------------------------------------------------- */
    /*      SAR images may store complex data in 2 bands (I and Q)          */
    /*      Map onto a GDAL complex raster band                             */
    /* -------------------------------------------------------------------- */
    bool bIsTempBandSet = false;
    if (!bOpenForCreate && psImage &&
        EQUAL(psImage->szICAT, "SAR")  //SAR image...
        && bIsTempBandUsed &&
        nUsableBands == psImage->nBands
        //...with 2 bands ... (modified to allow an even number - spec seems to indicate only 2 bands allowed?)
        && (nUsableBands % 2) == 0 &&
        dtFirstBand == dtSecondBand  //...that have the same datatype...
        && !GDALDataTypeIsComplex(dtFirstBand)  //...and are not complex...
        //..and can be mapped directly to a complex type
        && (dtFirstBand == GDT_Int16 || dtFirstBand == GDT_Int32 ||
            dtFirstBand == GDT_Float32 || dtFirstBand == GDT_Float64) &&
        CPLTestBool(CPLGetConfigOption("NITF_SAR_AS_COMPLEX_TYPE", "YES")))
    {
        bool allBandsIQ = true;
        for (int i = 0; i < nUsableBands; i += 2)
        {
            const NITFBandInfo *psBandInfo1 = psImage->pasBandInfo + i;
            const NITFBandInfo *psBandInfo2 = psImage->pasBandInfo + i + 1;

            //check that the ISUBCAT is labelled "I" and "Q" on the 2 bands
            if (!EQUAL(psBandInfo1->szISUBCAT, "I") ||
                !EQUAL(psBandInfo2->szISUBCAT, "Q"))
            {
                allBandsIQ = false;
                break;
            }
        }

        if (allBandsIQ)
        {
            poDS->m_bHasComplexRasterBand = true;
            for (int i = 0; i < (nUsableBands / 2); i++)
            {
                //wrap the I and Q bands into a single complex band
                const int iBandIndex = 2 * i;
                const int qBandIndex = 2 * i + 1;
                NITFComplexRasterBand *poBand = new NITFComplexRasterBand(
                    poDS, apoNewBands[iBandIndex], apoNewBands[qBandIndex],
                    iBandIndex + 1, qBandIndex + 1);
                SetBandMetadata(psImage, poBand, i + 1, false);
                poDS->SetBand(i + 1, poBand);
                bIsTempBandSet = true;
            }
        }
    }

    if (bIsTempBandUsed && !bIsTempBandSet)
    {
        // Reset properly bands that are not complex
        for (int iBand = 0; iBand < nUsableBands; iBand++)
        {
            GDALRasterBand *poBand = apoNewBands[iBand];
            SetBandMetadata(psImage, poBand, iBand + 1, true);
            poDS->SetBand(iBand + 1, poBand);
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Report problems with odd bit sizes.                             */
    /* -------------------------------------------------------------------- */
    if (poOpenInfo->eAccess == GA_Update && psImage != nullptr &&
        (psImage->nBitsPerSample % 8 != 0) && poDS->poJPEGDataset == nullptr &&
        poDS->poJ2KDataset == nullptr)
    {
        CPLError(
            CE_Warning, CPLE_AppDefined,
            "Image with %d bits per sample cannot be opened in update mode.",
            psImage->nBitsPerSample);
        delete poDS;
        return nullptr;
    }

    /* -------------------------------------------------------------------- */
    /*      Process the projection from the ICORDS.                         */
    /* -------------------------------------------------------------------- */
    if (psImage == nullptr)
    {
        /* nothing */
    }
    else if (psImage->chICORDS == 'G' || psImage->chICORDS == 'D')
    {
        poDS->m_oSRS.SetWellKnownGeogCS("WGS84");
    }
    else if (psImage->chICORDS == 'C')
    {
        poDS->m_oSRS.SetWellKnownGeogCS("WGS84");

        /* convert latitudes from geocentric to geodetic form. */

        psImage->dfULY =
            NITF_WGS84_Geocentric_Latitude_To_Geodetic_Latitude(psImage->dfULY);
        psImage->dfLLY =
            NITF_WGS84_Geocentric_Latitude_To_Geodetic_Latitude(psImage->dfLLY);
        psImage->dfURY =
            NITF_WGS84_Geocentric_Latitude_To_Geodetic_Latitude(psImage->dfURY);
        psImage->dfLRY =
            NITF_WGS84_Geocentric_Latitude_To_Geodetic_Latitude(psImage->dfLRY);
    }
    else if (psImage->chICORDS == 'S' || psImage->chICORDS == 'N')
    {
        // in open-for-create mode, we don't have a valid UTM zone, which
        // would make PROJ unhappy
        if (!bOpenForCreate)
        {
            poDS->m_oSRS.SetUTM(psImage->nZone, psImage->chICORDS == 'N');
            poDS->m_oSRS.SetWellKnownGeogCS("WGS84");
        }
    }
    else if (psImage->chICORDS == 'U' && psImage->nZone != 0)
    {
        poDS->m_oSRS.SetUTM(std::abs(psImage->nZone), psImage->nZone > 0);
        poDS->m_oSRS.SetWellKnownGeogCS("WGS84");
    }

    /* -------------------------------------------------------------------- */
    /*      Try looking for a .nfw file.                                    */
    /* -------------------------------------------------------------------- */
    if (psImage && GDALReadWorldFile2(pszFilename, "nfw", poDS->m_gt.data(),
                                      poOpenInfo->GetSiblingFiles(), nullptr))
    {
        int isNorth;
        int zone;

        poDS->bGotGeoTransform = TRUE;

        /* If nfw found, try looking for a header with projection info */
        /* in space imaging style format                               */
        std::string osHDR = CPLResetExtensionSafe(pszFilename, "hdr");

        VSILFILE *fpHDR = VSIFOpenL(osHDR.c_str(), "rt");

        if (fpHDR == nullptr && VSIIsCaseSensitiveFS(osHDR.c_str()))
        {
            osHDR = CPLResetExtensionSafe(pszFilename, "HDR");
            fpHDR = VSIFOpenL(osHDR.c_str(), "rt");
        }

        if (fpHDR != nullptr)
        {
            CPL_IGNORE_RET_VAL(VSIFCloseL(fpHDR));
            char **papszLines = CSLLoad2(osHDR.c_str(), 16, 200, nullptr);
            if (CSLCount(papszLines) == 16)
            {

                if (psImage->chICORDS == 'N')
                    isNorth = 1;
                else if (psImage->chICORDS == 'S')
                    isNorth = 0;
                else if (psImage->chICORDS == 'G' || psImage->chICORDS == 'D' ||
                         psImage->chICORDS == 'C')
                {
                    if (psImage->dfLLY + psImage->dfLRY + psImage->dfULY +
                            psImage->dfURY <
                        0)
                        isNorth = 0;
                    else
                        isNorth = 1;
                }
                else if (psImage->chICORDS == 'U')
                {
                    isNorth = psImage->nZone >= 0;
                }
                else
                {
                    // Arbitrarily suppose we are in northern hemisphere.
                    isNorth = 1;

                    /* unless we have other information to determine the
                     * hemisphere */
                    char **papszUSE00A_MD = NITFReadSTDIDC(psImage);
                    if (papszUSE00A_MD != nullptr)
                    {
                        const char *pszLocation = CSLFetchNameValue(
                            papszUSE00A_MD, "NITF_STDIDC_LOCATION");
                        if (pszLocation && strlen(pszLocation) == 11)
                        {
                            isNorth = (pszLocation[4] == 'N');
                        }
                        CSLDestroy(papszUSE00A_MD);
                    }
                    else
                    {
                        NITFRPC00BInfo sRPCInfo;
                        if (NITFReadRPC00B(psImage, &sRPCInfo) &&
                            sRPCInfo.SUCCESS)
                        {
                            isNorth = (sRPCInfo.LAT_OFF >= 0);
                        }
                    }
                }

                if ((STARTS_WITH_CI(papszLines[7],
                                    "Selected Projection: Universal Transverse "
                                    "Mercator")) &&
                    (STARTS_WITH_CI(papszLines[8], "Zone: ")) &&
                    (strlen(papszLines[8]) >= 7))
                {
                    zone = atoi(&(papszLines[8][6]));
                    poDS->m_oSRS.Clear();
                    poDS->m_oSRS.SetUTM(zone, isNorth);
                    poDS->m_oSRS.SetWellKnownGeogCS("WGS84");
                }
                else
                {
                    /* Couldn't find associated projection info.
                       Go back to original file for geotransform.
                    */
                    poDS->bGotGeoTransform = FALSE;
                }
            }
            else
                poDS->bGotGeoTransform = FALSE;
            CSLDestroy(papszLines);
        }
        else
            poDS->bGotGeoTransform = FALSE;
    }

    /* -------------------------------------------------------------------- */
    /*      Does this look like a CADRG polar tile ? (#2940)                */
    /* -------------------------------------------------------------------- */
    const char *pszIID1 =
        (psImage) ? CSLFetchNameValue(psImage->papszMetadata, "NITF_IID1")
                  : nullptr;
    const char *pszITITLE =
        (psImage) ? CSLFetchNameValue(psImage->papszMetadata, "NITF_ITITLE")
                  : nullptr;
    if (psImage != nullptr && !poDS->bGotGeoTransform &&
        (psImage->chICORDS == 'G' || psImage->chICORDS == 'D') &&
        pszIID1 != nullptr && EQUAL(pszIID1, "CADRG") && pszITITLE != nullptr &&
        strlen(pszITITLE) >= 12 &&
        (pszITITLE[strlen(pszITITLE) - 1] == '9' ||
         pszITITLE[strlen(pszITITLE) - 1] == 'J'))
    {
        OGRSpatialReference oSRS_AEQD, oSRS_WGS84;

        const char *pszPolarProjection = (psImage->dfULY > 0)
                                             ? pszNorthPolarProjection
                                             : pszSouthPolarProjection;

        oSRS_AEQD.importFromWkt(pszPolarProjection);

        oSRS_WGS84.SetWellKnownGeogCS("WGS84");
        oSRS_WGS84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

        CPLPushErrorHandler(CPLQuietErrorHandler);
        auto poCT = std::unique_ptr<OGRCoordinateTransformation>(
            OGRCreateCoordinateTransformation(&oSRS_WGS84, &oSRS_AEQD));
        CPLPopErrorHandler();
        if (poCT)
        {
            double dfULX_AEQD = psImage->dfULX;
            double dfULY_AEQD = psImage->dfULY;
            double dfURX_AEQD = psImage->dfURX;
            double dfURY_AEQD = psImage->dfURY;
            double dfLLX_AEQD = psImage->dfLLX;
            double dfLLY_AEQD = psImage->dfLLY;
            double dfLRX_AEQD = psImage->dfLRX;
            double dfLRY_AEQD = psImage->dfLRY;
            double z = 0;
            int bSuccess = TRUE;
            bSuccess &= poCT->Transform(1, &dfULX_AEQD, &dfULY_AEQD, &z);
            bSuccess &= poCT->Transform(1, &dfURX_AEQD, &dfURY_AEQD, &z);
            bSuccess &= poCT->Transform(1, &dfLLX_AEQD, &dfLLY_AEQD, &z);
            bSuccess &= poCT->Transform(1, &dfLRX_AEQD, &dfLRY_AEQD, &z);
            if (bSuccess)
            {
                /* Check that the coordinates of the 4 corners in Azimuthal
                 * Equidistant projection */
                /* are a rectangle */
                if (fabs(dfULX_AEQD - dfLLX_AEQD) < 1e-6 * fabs(dfLLX_AEQD) &&
                    fabs(dfURX_AEQD - dfLRX_AEQD) < 1e-6 * fabs(dfLRX_AEQD) &&
                    fabs(dfULY_AEQD - dfURY_AEQD) < 1e-6 * fabs(dfURY_AEQD) &&
                    fabs(dfLLY_AEQD - dfLRY_AEQD) < 1e-6 * fabs(dfLRY_AEQD))
                {
                    poDS->m_oSRS = std::move(oSRS_AEQD);

                    poDS->bGotGeoTransform = TRUE;
                    poDS->m_gt.xorig = dfULX_AEQD;
                    poDS->m_gt.xscale =
                        (dfURX_AEQD - dfULX_AEQD) / poDS->nRasterXSize;
                    poDS->m_gt.xrot = 0;
                    poDS->m_gt.yorig = dfULY_AEQD;
                    poDS->m_gt.yrot = 0;
                    poDS->m_gt.yscale =
                        (dfLLY_AEQD - dfULY_AEQD) / poDS->nRasterYSize;
                }
            }
        }
        else
        {
            // if we cannot instantiate the transformer, then we
            // will at least attempt to record what we believe the
            // natural coordinate system of the image is.  This is
            // primarily used by ArcGIS (#3337)

            CPLErrorReset();

            CPLError(CE_Warning, CPLE_AppDefined,
                     "Failed to instantiate coordinate system transformer, "
                     "likely PROJ.DLL/libproj.so is not available.  Returning "
                     "image corners as lat/long GCPs as a fallback.");

            char *pszAEQD = nullptr;
            oSRS_AEQD.exportToWkt(&(pszAEQD));
            poDS->SetMetadataItem("GCPPROJECTIONX", pszAEQD,
                                  GDAL_MDD_IMAGE_STRUCTURE);
            CPLFree(pszAEQD);
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Do we have RPCs?                                                */
    /* -------------------------------------------------------------------- */
    bool bHasRPC00 = false;
    NITFRPC00BInfo sRPCInfo;
    memset(&sRPCInfo, 0,
           sizeof(sRPCInfo)); /* To avoid warnings from not clever compilers */

    if (psImage && NITFReadRPC00B(psImage, &sRPCInfo) && sRPCInfo.SUCCESS)
        bHasRPC00 = true;

    /* -------------------------------------------------------------------- */
    /*      Do we have IGEOLO data that can be treated as a                 */
    /*      geotransform?  Our approach should support images in an         */
    /*      affine rotated frame of reference.                              */
    /* -------------------------------------------------------------------- */
    int nGCPCount = 0;
    GDAL_GCP *psGCPs = nullptr;

    if (psImage && !poDS->bGotGeoTransform && psImage->chICORDS != ' ')
    {
        nGCPCount = 4;

        psGCPs = reinterpret_cast<GDAL_GCP *>(
            CPLMalloc(sizeof(GDAL_GCP) * nGCPCount));
        GDALInitGCPs(nGCPCount, psGCPs);

        if (psImage->bIsBoxCenterOfPixel)
        {
            psGCPs[0].dfGCPPixel = 0.5;
            psGCPs[0].dfGCPLine = 0.5;
            psGCPs[1].dfGCPPixel = poDS->nRasterXSize - 0.5;
            psGCPs[1].dfGCPLine = 0.5;
            psGCPs[2].dfGCPPixel = poDS->nRasterXSize - 0.5;
            psGCPs[2].dfGCPLine = poDS->nRasterYSize - 0.5;
            psGCPs[3].dfGCPPixel = 0.5;
            psGCPs[3].dfGCPLine = poDS->nRasterYSize - 0.5;
        }
        else
        {
            psGCPs[0].dfGCPPixel = 0.0;
            psGCPs[0].dfGCPLine = 0.0;
            psGCPs[1].dfGCPPixel = poDS->nRasterXSize;
            psGCPs[1].dfGCPLine = 0.0;
            psGCPs[2].dfGCPPixel = poDS->nRasterXSize;
            psGCPs[2].dfGCPLine = poDS->nRasterYSize;
            psGCPs[3].dfGCPPixel = 0.0;
            psGCPs[3].dfGCPLine = poDS->nRasterYSize;
        }

        psGCPs[0].dfGCPX = psImage->dfULX;
        psGCPs[0].dfGCPY = psImage->dfULY;

        psGCPs[1].dfGCPX = psImage->dfURX;
        psGCPs[1].dfGCPY = psImage->dfURY;

        psGCPs[2].dfGCPX = psImage->dfLRX;
        psGCPs[2].dfGCPY = psImage->dfLRY;

        psGCPs[3].dfGCPX = psImage->dfLLX;
        psGCPs[3].dfGCPY = psImage->dfLLY;

/* -------------------------------------------------------------------- */
/*      ESRI desires to use the RPCs to produce a denser and more       */
/*      accurate set of GCPs in this case.  Details are unclear at      */
/*      this time.                                                      */
/* -------------------------------------------------------------------- */
#ifdef ESRI_BUILD
        if (bHasRPC00 &&
            ((psImage->chICORDS == 'G') || (psImage->chICORDS == 'C')))
        {
            if (nGCPCount == 4)
                NITFDensifyGCPs(&psGCPs, &nGCPCount);

            NITFUpdateGCPsWithRPC(&sRPCInfo, psGCPs, &nGCPCount);
        }
#endif /* def ESRI_BUILD */
    }

    /* -------------------------------------------------------------------- */
    /*      Convert the GCPs into a geotransform definition, if possible.   */
    /* -------------------------------------------------------------------- */
    if (!psImage)
    {
        /* nothing */
    }
    else if (poDS->bGotGeoTransform == FALSE && nGCPCount > 0 &&
             GDALGCPsToGeoTransform(nGCPCount, psGCPs, poDS->m_gt.data(),
                                    FALSE))
    {
        poDS->bGotGeoTransform = TRUE;
    }

    /* -------------------------------------------------------------------- */
    /*      If we have IGEOLO that isn't north up, return it as GCPs.       */
    /* -------------------------------------------------------------------- */
    else if ((psImage->dfULX != 0 || psImage->dfURX != 0 ||
              psImage->dfLRX != 0 || psImage->dfLLX != 0) &&
             psImage->chICORDS != ' ' && (poDS->bGotGeoTransform == FALSE) &&
             nGCPCount >= 4)
    {
        CPLDebug("GDAL",
                 "NITFDataset::Open() was not able to derive a first order\n"
                 "geotransform.  It will be returned as GCPs.");

        poDS->nGCPCount = nGCPCount;
        poDS->pasGCPList = psGCPs;

        psGCPs = nullptr;
        nGCPCount = 0;

        CPLFree(poDS->pasGCPList[0].pszId);
        poDS->pasGCPList[0].pszId = CPLStrdup("UpperLeft");

        CPLFree(poDS->pasGCPList[1].pszId);
        poDS->pasGCPList[1].pszId = CPLStrdup("UpperRight");

        CPLFree(poDS->pasGCPList[2].pszId);
        poDS->pasGCPList[2].pszId = CPLStrdup("LowerRight");

        CPLFree(poDS->pasGCPList[3].pszId);
        poDS->pasGCPList[3].pszId = CPLStrdup("LowerLeft");

        poDS->m_oGCPSRS = poDS->m_oSRS;
    }

    // This cleans up the original copy of the GCPs used to test if
    // this IGEOLO could be used for a geotransform if we did not
    // steal the to use as primary gcps.
    if (nGCPCount > 0)
    {
        GDALDeinitGCPs(nGCPCount, psGCPs);
        CPLFree(psGCPs);
    }

    /* -------------------------------------------------------------------- */
    /*      Do we have PRJPSB and MAPLOB TREs to get better                 */
    /*      georeferencing from?                                            */
    /* -------------------------------------------------------------------- */
    if (psImage)
        poDS->CheckGeoSDEInfo();

    /* -------------------------------------------------------------------- */
    /*      Do we have metadata.                                            */
    /* -------------------------------------------------------------------- */

    // File and Image level metadata.
    char **papszMergedMD = CSLDuplicate(poDS->psFile->papszMetadata);

    if (psImage)
    {
        papszMergedMD = CSLInsertStrings(papszMergedMD, CSLCount(papszMergedMD),
                                         psImage->papszMetadata);

        // Comments.
        if (psImage->pszComments != nullptr &&
            strlen(psImage->pszComments) != 0)
            papszMergedMD = CSLSetNameValue(
                papszMergedMD, "NITF_IMAGE_COMMENTS", psImage->pszComments);

        // Compression code.
        papszMergedMD =
            CSLSetNameValue(papszMergedMD, "NITF_IC", psImage->szIC);

        // IMODE
        char szIMODE[2];
        szIMODE[0] = psImage->chIMODE;
        szIMODE[1] = '\0';
        papszMergedMD = CSLSetNameValue(papszMergedMD, "NITF_IMODE", szIMODE);

        // ILOC/Attachment info
        if (psImage->nIDLVL != 0)
        {
            NITFSegmentInfo *psSegInfo =
                psFile->pasSegmentInfo + psImage->iSegment;

            papszMergedMD =
                CSLSetNameValue(papszMergedMD, "NITF_IDLVL",
                                CPLString().Printf("%d", psImage->nIDLVL));
            papszMergedMD =
                CSLSetNameValue(papszMergedMD, "NITF_IALVL",
                                CPLString().Printf("%d", psImage->nIALVL));
            papszMergedMD =
                CSLSetNameValue(papszMergedMD, "NITF_ILOC_ROW",
                                CPLString().Printf("%d", psImage->nILOCRow));
            papszMergedMD =
                CSLSetNameValue(papszMergedMD, "NITF_ILOC_COLUMN",
                                CPLString().Printf("%d", psImage->nILOCColumn));
            papszMergedMD =
                CSLSetNameValue(papszMergedMD, "NITF_CCS_ROW",
                                CPLString().Printf("%d", psSegInfo->nCCS_R));
            papszMergedMD =
                CSLSetNameValue(papszMergedMD, "NITF_CCS_COLUMN",
                                CPLString().Printf("%d", psSegInfo->nCCS_C));
            papszMergedMD =
                CSLSetNameValue(papszMergedMD, "NITF_IMAG", psImage->szIMAG);
        }

        papszMergedMD =
            NITFGenericMetadataRead(papszMergedMD, psFile, psImage, nullptr);

        // BLOCKA
        char **papszTRE_MD = NITFReadBLOCKA(psImage);
        if (papszTRE_MD != nullptr)
        {
            papszMergedMD = CSLInsertStrings(
                papszMergedMD, CSLCount(papszTRE_MD), papszTRE_MD);
            CSLDestroy(papszTRE_MD);
        }
    }

#ifdef ESRI_BUILD
    // Extract ESRI generic metadata.
    char **papszESRI_MD = ExtractEsriMD(papszMergedMD);
    if (papszESRI_MD != NULL)
    {
        papszMergedMD = CSLInsertStrings(papszMergedMD, CSLCount(papszESRI_MD),
                                         papszESRI_MD);
        CSLDestroy(papszESRI_MD);
    }
#endif

    poDS->SetMetadata(papszMergedMD);
    CSLDestroy(papszMergedMD);

    /* -------------------------------------------------------------------- */
    /*      Image structure metadata.                                       */
    /* -------------------------------------------------------------------- */
    if (psImage == nullptr)
        /* do nothing */;
    else if (psImage->szIC[1] == '1')
        poDS->SetMetadataItem(GDALMD_COMPRESSION, "BILEVEL",
                              GDAL_MDD_IMAGE_STRUCTURE);
    else if (psImage->szIC[1] == '2')
        poDS->SetMetadataItem(GDALMD_COMPRESSION, "ARIDPCM",
                              GDAL_MDD_IMAGE_STRUCTURE);
    else if (psImage->szIC[1] == '3')
        poDS->SetMetadataItem(GDALMD_COMPRESSION, "JPEG",
                              GDAL_MDD_IMAGE_STRUCTURE);
    else if (psImage->szIC[1] == '4')
        poDS->SetMetadataItem(GDALMD_COMPRESSION, "VECTOR QUANTIZATION",
                              GDAL_MDD_IMAGE_STRUCTURE);
    else if (psImage->szIC[1] == '5')
        poDS->SetMetadataItem(GDALMD_COMPRESSION, "LOSSLESS JPEG",
                              GDAL_MDD_IMAGE_STRUCTURE);
    else if (psImage->szIC[1] == '8')
        poDS->SetMetadataItem(GDALMD_COMPRESSION, "JPEG2000",
                              GDAL_MDD_IMAGE_STRUCTURE);

    /* -------------------------------------------------------------------- */
    /*      Do we have RPC info.                                            */
    /* -------------------------------------------------------------------- */

    // get _rpc.txt file
    const std::string osDirName = CPLGetDirnameSafe(pszFilename);
    const std::string osBaseName = CPLGetBasenameSafe(pszFilename);
    std::string osRPCTXTFilename = CPLFormFilenameSafe(
        osDirName.c_str(), std::string(osBaseName).append("_rpc").c_str(),
        "txt");
    if (CPLCheckForFile(osRPCTXTFilename.data(), poOpenInfo->GetSiblingFiles()))
    {
        poDS->m_osRPCTXTFilename = osRPCTXTFilename;
    }
    else
    {
        osRPCTXTFilename = CPLFormFilenameSafe(
            osDirName.c_str(), std::string(osBaseName).append("_RPC").c_str(),
            "TXT");
        CPL_IGNORE_RET_VAL(osBaseName);
        if (CPLCheckForFile(osRPCTXTFilename.data(),
                            poOpenInfo->GetSiblingFiles()))
        {
            poDS->m_osRPCTXTFilename = osRPCTXTFilename;
        }
    }
    bool bHasLoadedRPCTXT = false;
    if (!poDS->m_osRPCTXTFilename.empty())
    {
        char **papszMD = GDALLoadRPCFile(poDS->m_osRPCTXTFilename);
        if (papszMD != nullptr)
        {
            bHasLoadedRPCTXT = true;
            poDS->SetMetadata(papszMD, GDAL_MDD_RPC);
            CSLDestroy(papszMD);
        }
        else
        {
            poDS->m_osRPCTXTFilename.clear();
        }
    }

    if (psImage && bHasRPC00 && !bHasLoadedRPCTXT)
    {
        char szValue[1280];

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.ERR_BIAS);
        poDS->SetMetadataItem("ERR_BIAS", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.ERR_RAND);
        poDS->SetMetadataItem("ERR_RAND", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.LINE_OFF);
        poDS->SetMetadataItem("LINE_OFF", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.LINE_SCALE);
        poDS->SetMetadataItem("LINE_SCALE", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.SAMP_OFF);
        poDS->SetMetadataItem("SAMP_OFF", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.SAMP_SCALE);
        poDS->SetMetadataItem("SAMP_SCALE", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.LONG_OFF);
        poDS->SetMetadataItem("LONG_OFF", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.LONG_SCALE);
        poDS->SetMetadataItem("LONG_SCALE", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.LAT_OFF);
        poDS->SetMetadataItem("LAT_OFF", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.LAT_SCALE);
        poDS->SetMetadataItem("LAT_SCALE", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.HEIGHT_OFF);
        poDS->SetMetadataItem("HEIGHT_OFF", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sRPCInfo.HEIGHT_SCALE);
        poDS->SetMetadataItem("HEIGHT_SCALE", szValue, GDAL_MDD_RPC);

        szValue[0] = '\0';
        for (int i = 0; i < 20; i++)
            CPLsnprintf(szValue + strlen(szValue),
                        sizeof(szValue) - strlen(szValue), "%.16g ",
                        sRPCInfo.LINE_NUM_COEFF[i]);
        poDS->SetMetadataItem("LINE_NUM_COEFF", szValue, GDAL_MDD_RPC);

        szValue[0] = '\0';
        for (int i = 0; i < 20; i++)
            CPLsnprintf(szValue + strlen(szValue),
                        sizeof(szValue) - strlen(szValue), "%.16g ",
                        sRPCInfo.LINE_DEN_COEFF[i]);
        poDS->SetMetadataItem("LINE_DEN_COEFF", szValue, GDAL_MDD_RPC);

        szValue[0] = '\0';
        for (int i = 0; i < 20; i++)
            CPLsnprintf(szValue + strlen(szValue),
                        sizeof(szValue) - strlen(szValue), "%.16g ",
                        sRPCInfo.SAMP_NUM_COEFF[i]);
        poDS->SetMetadataItem("SAMP_NUM_COEFF", szValue, GDAL_MDD_RPC);

        szValue[0] = '\0';
        for (int i = 0; i < 20; i++)
            CPLsnprintf(szValue + strlen(szValue),
                        sizeof(szValue) - strlen(szValue), "%.16g ",
                        sRPCInfo.SAMP_DEN_COEFF[i]);
        poDS->SetMetadataItem("SAMP_DEN_COEFF", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g",
                    sRPCInfo.LONG_OFF - sRPCInfo.LONG_SCALE);
        poDS->SetMetadataItem("MIN_LONG", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g",
                    sRPCInfo.LONG_OFF + sRPCInfo.LONG_SCALE);
        poDS->SetMetadataItem("MAX_LONG", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g",
                    sRPCInfo.LAT_OFF - sRPCInfo.LAT_SCALE);
        poDS->SetMetadataItem("MIN_LAT", szValue, GDAL_MDD_RPC);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g",
                    sRPCInfo.LAT_OFF + sRPCInfo.LAT_SCALE);
        poDS->SetMetadataItem("MAX_LAT", szValue, GDAL_MDD_RPC);
    }

    /* -------------------------------------------------------------------- */
    /*      Do we have Chip info?                                            */
    /* -------------------------------------------------------------------- */
    NITFICHIPBInfo sChipInfo;

    if (psImage && NITFReadICHIPB(psImage, &sChipInfo) &&
        sChipInfo.XFRM_FLAG == 0)
    {
        char szValue[1280];

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.SCALE_FACTOR);
        poDS->SetMetadataItem("ICHIP_SCALE_FACTOR", szValue);

        // TODO: Why do these two not use CPLsnprintf?
        snprintf(szValue, sizeof(szValue), "%d", sChipInfo.ANAMORPH_CORR);
        poDS->SetMetadataItem("ICHIP_ANAMORPH_CORR", szValue);

        snprintf(szValue, sizeof(szValue), "%d", sChipInfo.SCANBLK_NUM);
        poDS->SetMetadataItem("ICHIP_SCANBLK_NUM", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.OP_ROW_11);
        poDS->SetMetadataItem("ICHIP_OP_ROW_11", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.OP_COL_11);
        poDS->SetMetadataItem("ICHIP_OP_COL_11", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.OP_ROW_12);
        poDS->SetMetadataItem("ICHIP_OP_ROW_12", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.OP_COL_12);
        poDS->SetMetadataItem("ICHIP_OP_COL_12", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.OP_ROW_21);
        poDS->SetMetadataItem("ICHIP_OP_ROW_21", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.OP_COL_21);
        poDS->SetMetadataItem("ICHIP_OP_COL_21", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.OP_ROW_22);
        poDS->SetMetadataItem("ICHIP_OP_ROW_22", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.OP_COL_22);
        poDS->SetMetadataItem("ICHIP_OP_COL_22", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.FI_ROW_11);
        poDS->SetMetadataItem("ICHIP_FI_ROW_11", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.FI_COL_11);
        poDS->SetMetadataItem("ICHIP_FI_COL_11", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.FI_ROW_12);
        poDS->SetMetadataItem("ICHIP_FI_ROW_12", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.FI_COL_12);
        poDS->SetMetadataItem("ICHIP_FI_COL_12", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.FI_ROW_21);
        poDS->SetMetadataItem("ICHIP_FI_ROW_21", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.FI_COL_21);
        poDS->SetMetadataItem("ICHIP_FI_COL_21", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.FI_ROW_22);
        poDS->SetMetadataItem("ICHIP_FI_ROW_22", szValue);

        CPLsnprintf(szValue, sizeof(szValue), "%.16g", sChipInfo.FI_COL_22);
        poDS->SetMetadataItem("ICHIP_FI_COL_22", szValue);

        // Why not CPLsnprintf?
        snprintf(szValue, sizeof(szValue), "%d", sChipInfo.FI_ROW);
        poDS->SetMetadataItem("ICHIP_FI_ROW", szValue);

        snprintf(szValue, sizeof(szValue), "%d", sChipInfo.FI_COL);
        poDS->SetMetadataItem("ICHIP_FI_COL", szValue);
    }

    const NITFSeries *series = NITFGetSeriesInfo(pszFilename);
    if (series)
    {
        poDS->SetMetadataItem("NITF_SERIES_ABBREVIATION",
                              (series->abbreviation) ? series->abbreviation
                                                     : "Unknown");
        poDS->SetMetadataItem("NITF_SERIES_NAME",
                              (series->name) ? series->name : "Unknown");
    }

    /* -------------------------------------------------------------------- */
    /*      If there are multiple image segments, and no specific one is    */
    /*      asker for, then setup the subdataset metadata.                  */
    /* -------------------------------------------------------------------- */
    int nSubDSCount = 0;

    {
        char **papszSubdatasets = nullptr;

        for (iSegment = 0; iSegment < psFile->nSegmentCount; iSegment++)
        {
            if (EQUAL(psFile->pasSegmentInfo[iSegment].szSegmentType, "IM"))
            {
                CPLString oName;
                CPLString oValue;

                if (nIMIndex == -1)
                {
                    oName.Printf("SUBDATASET_%d_NAME", nSubDSCount + 1);
                    oValue.Printf("NITF_IM:%d:%s", nSubDSCount, pszFilename);
                    papszSubdatasets =
                        CSLSetNameValue(papszSubdatasets, oName, oValue);

                    oName.Printf("SUBDATASET_%d_DESC", nSubDSCount + 1);
                    oValue.Printf("Image %d of %s", nSubDSCount + 1,
                                  pszFilename);
                    papszSubdatasets =
                        CSLSetNameValue(papszSubdatasets, oName, oValue);
                }

                nSubDSCount++;
            }
        }

        if (nIMIndex == -1 && nSubDSCount > 1)
        {
            poDS->GDALMajorObject::SetMetadata(papszSubdatasets,
                                               GDAL_MDD_SUBDATASETS);
        }

        CSLDestroy(papszSubdatasets);
    }

    /* -------------------------------------------------------------------- */
    /*      Initialize any PAM information.                                 */
    /* -------------------------------------------------------------------- */
    poDS->SetDescription(poOpenInfo->pszFilename);
    poDS->SetPhysicalFilename(pszFilename);

    if (nSubDSCount > 1 || nIMIndex != -1)
    {
        if (nIMIndex == -1)
        {
            nIMIndex = 0;
        }
        else if (nIMIndex == 0 && nSubDSCount == 1)
        {
            // If subdataset 0 is explicitly specified, and there's a single
            // subdataset, and that PAM .aux.xml doesn't have a Subdataset node,
            // then don't set the subdataset name to get metadata from the
            // top PAM node.
            const char *pszPAMFilename = poDS->BuildPamFilename();
            VSIStatBufL sStatBuf;
            if (pszPAMFilename != nullptr &&
                VSIStatExL(pszPAMFilename, &sStatBuf,
                           VSI_STAT_EXISTS_FLAG | VSI_STAT_NATURE_FLAG) == 0 &&
                VSI_ISREG(sStatBuf.st_mode))
            {
                CPLErrorStateBackuper oErrorStateBackuper(CPLQuietErrorHandler);
                CPLXMLNode *psTree = CPLParseXMLFile(pszPAMFilename);
                if (psTree)
                {
                    if (CPLGetXMLNode(psTree, "=PAMDataset.Subdataset") ==
                        nullptr)
                    {
                        nIMIndex = -1;
                    }
                }
                CPLDestroyXMLNode(psTree);
            }
        }

        if (nIMIndex >= 0)
        {
            poDS->SetSubdatasetName(CPLString().Printf("%d", nIMIndex));
        }
    }
    else if (/* nIMIndex == -1 && */ nSubDSCount == 1)
    {
        // GDAL 3.4.0 to 3.5.0 used to save the PAM metadata if a Subdataset
        // node, even if there was one single subdataset.
        // Detect that situation to automatically read it even if not explicitly
        // specifying that single subdataset.
        const char *pszPAMFilename = poDS->BuildPamFilename();
        VSIStatBufL sStatBuf;
        if (pszPAMFilename != nullptr &&
            VSIStatExL(pszPAMFilename, &sStatBuf,
                       VSI_STAT_EXISTS_FLAG | VSI_STAT_NATURE_FLAG) == 0 &&
            VSI_ISREG(sStatBuf.st_mode))
        {
            CPLErrorStateBackuper oErrorStateBackuper(CPLQuietErrorHandler);
            CPLXMLNode *psTree = CPLParseXMLFile(pszPAMFilename);
            if (psTree)
            {
                const auto psSubdatasetNode =
                    CPLGetXMLNode(psTree, "=PAMDataset.Subdataset");
                if (psSubdatasetNode != nullptr &&
                    strcmp(CPLGetXMLValue(psSubdatasetNode, "name", ""), "0") ==
                        0)
                {
                    poDS->SetSubdatasetName("0");
                    poDS->SetPhysicalFilename(pszFilename);
                }
                CPLDestroyXMLNode(psTree);
            }
        }
    }

    poDS->bInLoadXML = TRUE;
    poDS->TryLoadXML(poOpenInfo->GetSiblingFiles());
    poDS->bInLoadXML = FALSE;

    /* -------------------------------------------------------------------- */
    /*      Do we have a special overview file?  If not, do we have         */
    /*      RSets that should be treated as an overview file?               */
    /* -------------------------------------------------------------------- */
    const char *pszOverviewFile =
        poDS->GetMetadataItem("OVERVIEW_FILE", "OVERVIEWS");

    if (pszOverviewFile == nullptr)
    {
        if (poDS->CheckForRSets(pszFilename, poOpenInfo->GetSiblingFiles()))
            pszOverviewFile = poDS->osRSetVRT;
    }

    /* -------------------------------------------------------------------- */
    /*      If we have jpeg or jpeg2000 bands we may need to set the        */
    /*      overview file on their dataset. (#3276)                         */
    /* -------------------------------------------------------------------- */
    GDALDataset *poSubDS = poDS->poJ2KDataset.get();
    if (poDS->poJPEGDataset)
        poSubDS = poDS->poJPEGDataset.get();

    if (poSubDS && pszOverviewFile != nullptr)
    {
        poSubDS->SetMetadataItem("OVERVIEW_FILE", pszOverviewFile, "OVERVIEWS");
    }

    /* -------------------------------------------------------------------- */
    /*      If we have jpeg, or jpeg2000 bands we may need to clear         */
    /*      their PAM dirty flag too.                                       */
    /* -------------------------------------------------------------------- */
    if (poDS->poJ2KDataset != nullptr &&
        (poDS->poJ2KDataset->GetMOFlags() & GMO_PAM_CLASS))
        (cpl::down_cast<GDALPamDataset *>(poDS->poJ2KDataset.get()))
            ->SetPamFlags(
                (cpl::down_cast<GDALPamDataset *>(poDS->poJ2KDataset.get()))
                    ->GetPamFlags() &
                ~GPF_DIRTY);
    if (poDS->poJPEGDataset != nullptr &&
        (poDS->poJPEGDataset->GetMOFlags() & GMO_PAM_CLASS))
        (cpl::down_cast<GDALPamDataset *>(poDS->poJPEGDataset.get()))
            ->SetPamFlags(
                (cpl::down_cast<GDALPamDataset *>(poDS->poJPEGDataset.get()))
                    ->GetPamFlags() &
                ~GPF_DIRTY);

    /* -------------------------------------------------------------------- */
    /*      Check for overviews.                                            */
    /* -------------------------------------------------------------------- */
    if (!EQUAL(poOpenInfo->pszFilename, pszFilename))
        poDS->oOvManager.Initialize(poDS, ":::VIRTUAL:::");
    else
        poDS->oOvManager.Initialize(poDS, pszFilename,
                                    poOpenInfo->GetSiblingFiles());

    /* If there are PAM overviews, don't expose the underlying JPEG dataset */
    /* overviews (in case of monoblock C3) */
    if (poDS->GetRasterCount() > 0 && poDS->GetRasterBand(1) != nullptr)
        poDS->bExposeUnderlyingJPEGDatasetOverviews =
            (reinterpret_cast<GDALPamRasterBand *>(poDS->GetRasterBand(1)))
                ->GDALPamRasterBand::GetOverviewCount() == 0;

    if (CPLFetchBool(poOpenInfo->papszOpenOptions, "VALIDATE", false))
    {
        if (!poDS->Validate() &&
            CPLFetchBool(poOpenInfo->papszOpenOptions,
                         "FAIL_IF_VALIDATION_ERROR", false))
        {
            delete poDS;
            poDS = nullptr;
        }
    }

    return poDS;
}

/************************************************************************/
/*                              Validate()                              */
/************************************************************************/

bool NITFDataset::Validate()
{
    bool bSuccess = InitializeTREMetadata(true);
    if (!InitializeNITFDESs(true))
        bSuccess = false;
    return bSuccess;
}

/************************************************************************/
/*                            LoadDODDatum()                            */
/*                                                                      */
/*      Try to turn a US military datum name into a datum definition.   */
/************************************************************************/

static OGRErr LoadDODDatum(OGRSpatialReference *poSRS, const char *pszDatumName)

{
    /* -------------------------------------------------------------------- */
    /*      The most common case...                                         */
    /* -------------------------------------------------------------------- */
    if (STARTS_WITH_CI(pszDatumName, "WGE "))
    {
        poSRS->SetWellKnownGeogCS("WGS84");
        return OGRERR_NONE;
    }

#if defined(USE_ONLY_EMBEDDED_RESOURCE_FILES) && !defined(EMBED_RESOURCE_FILES)
    return OGRERR_FAILURE;
#else

    /* -------------------------------------------------------------------- */
    /*      All the rest we will try and load from gt_datum.csv             */
    /*      (Geotrans datum file).                                          */
    /* -------------------------------------------------------------------- */
    char szExpanded[6];
    [[maybe_unused]] const char *pszGTDatum = nullptr;
#ifndef USE_ONLY_EMBEDDED_RESOURCE_FILES
    pszGTDatum = CSVFilename("gt_datum.csv");
#endif
    [[maybe_unused]] std::string osTmpFilename;
#ifdef EMBED_RESOURCE_FILES
    constexpr bool USE_EMBEDDED_RESOURCE_FILES = true;
#else
    constexpr bool USE_EMBEDDED_RESOURCE_FILES = false;
#endif
    if constexpr (USE_EMBEDDED_RESOURCE_FILES)
    {
        // CSVFilename() returns the same content as pszFilename if it does not
        // find the file.
        if (!pszGTDatum || strcmp(pszGTDatum, "gt_datum.csv") == 0)
        {
            osTmpFilename = VSIMemGenerateHiddenFilename("gt_datum.csv");
            const char *pszFileContent = NITFGetGTDatum();
            VSIFCloseL(VSIFileFromMemBuffer(
                osTmpFilename.c_str(),
                const_cast<GByte *>(
                    reinterpret_cast<const GByte *>(pszFileContent)),
                static_cast<int>(strlen(pszFileContent)),
                /* bTakeOwnership = */ false));
            pszGTDatum = osTmpFilename.c_str();
        }
    }

    strncpy(szExpanded, pszDatumName, 3);
    szExpanded[3] = '\0';
    if (pszDatumName[3] != ' ')
    {
        size_t nLen;
        strcat(szExpanded, "-");
        nLen = strlen(szExpanded);
        szExpanded[nLen] = pszDatumName[3];
        szExpanded[nLen + 1] = '\0';
    }

    CPLString osDName =
        CSVGetField(pszGTDatum, "CODE", szExpanded, CC_ApproxString, "NAME");
    if (osDName.empty())
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Failed to find datum %s/%s in gt_datum.csv.", pszDatumName,
                 szExpanded);

        if constexpr (USE_EMBEDDED_RESOURCE_FILES)
        {
            if (!osTmpFilename.empty())
            {
                CSVDeaccess(osTmpFilename.c_str());
                CPL_IGNORE_RET_VAL(VSIUnlink(osTmpFilename.c_str()));
            }
        }
        return OGRERR_FAILURE;
    }

    CPLString osEllipseCode = CSVGetField(pszGTDatum, "CODE", szExpanded,
                                          CC_ApproxString, "ELLIPSOID");
    double dfDeltaX = CPLAtof(
        CSVGetField(pszGTDatum, "CODE", szExpanded, CC_ApproxString, "DELTAX"));
    double dfDeltaY = CPLAtof(
        CSVGetField(pszGTDatum, "CODE", szExpanded, CC_ApproxString, "DELTAY"));
    double dfDeltaZ = CPLAtof(
        CSVGetField(pszGTDatum, "CODE", szExpanded, CC_ApproxString, "DELTAZ"));

    if constexpr (USE_EMBEDDED_RESOURCE_FILES)
    {
        if (!osTmpFilename.empty())
        {
            CSVDeaccess(osTmpFilename.c_str());
            CPL_IGNORE_RET_VAL(VSIUnlink(osTmpFilename.c_str()));
            osTmpFilename.clear();
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Lookup the ellipse code.                                        */
    /* -------------------------------------------------------------------- */
    [[maybe_unused]] const char *pszGTEllipse = nullptr;
#ifndef USE_ONLY_EMBEDDED_RESOURCE_FILES
    pszGTEllipse = CSVFilename("gt_ellips.csv");
#endif

    if constexpr (USE_EMBEDDED_RESOURCE_FILES)
    {
        // CSVFilename() returns the same content as pszFilename if it does not
        // find the file.
        if (!pszGTEllipse || strcmp(pszGTEllipse, "gt_ellips.csv") == 0)
        {
            osTmpFilename = VSIMemGenerateHiddenFilename("gt_ellips");
            const char *pszFileContent = NITFGetGTEllips();
            VSIFCloseL(VSIFileFromMemBuffer(
                osTmpFilename.c_str(),
                const_cast<GByte *>(
                    reinterpret_cast<const GByte *>(pszFileContent)),
                static_cast<int>(strlen(pszFileContent)),
                /* bTakeOwnership = */ false));
            pszGTEllipse = osTmpFilename.c_str();
        }
    }

    CPLString osEName = CSVGetField(pszGTEllipse, "CODE", osEllipseCode,
                                    CC_ApproxString, "NAME");
    osEName = osEName.Trim();
    if (osEName.empty())
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Failed to find datum %s in gt_ellips.csv.",
                 osEllipseCode.c_str());

        if constexpr (USE_EMBEDDED_RESOURCE_FILES)
        {
            if (!osTmpFilename.empty())
            {
                CSVDeaccess(osTmpFilename.c_str());
                CPL_IGNORE_RET_VAL(VSIUnlink(osTmpFilename.c_str()));
            }
        }

        return OGRERR_FAILURE;
    }

    double dfA = CPLAtof(
        CSVGetField(pszGTEllipse, "CODE", osEllipseCode, CC_ApproxString, "A"));
    double dfInvF = CPLAtof(CSVGetField(pszGTEllipse, "CODE", osEllipseCode,
                                        CC_ApproxString, "RF"));

    /* -------------------------------------------------------------------- */
    /*      Create geographic coordinate system.                            */
    /* -------------------------------------------------------------------- */
    poSRS->SetGeogCS(osDName, osDName, osEName, dfA, dfInvF);

    poSRS->SetTOWGS84(dfDeltaX, dfDeltaY, dfDeltaZ);

    if constexpr (USE_EMBEDDED_RESOURCE_FILES)
    {
        if (!osTmpFilename.empty())
        {
            CSVDeaccess(osTmpFilename.c_str());
            CPL_IGNORE_RET_VAL(VSIUnlink(osTmpFilename.c_str()));
            osTmpFilename.clear();
        }
    }

    return OGRERR_NONE;
#endif
}

/************************************************************************/
/*                          CheckGeoSDEInfo()                           */
/*                                                                      */
/*      Check for GeoSDE TREs (GEOPSB/PRJPSB and MAPLOB).  If we        */
/*      have them, use them to override our coordinate system and       */
/*      geotransform info.                                              */
/************************************************************************/

void NITFDataset::CheckGeoSDEInfo()

{
    if (!psImage)
        return;

    /* -------------------------------------------------------------------- */
    /*      Do we have the required TREs?                                   */
    /* -------------------------------------------------------------------- */
    int nGEOPSBSize, nPRJPSBSize, nMAPLOBSize;

    const char *pszGEOPSB =
        NITFFindTRE(psFile->pachTRE, psFile->nTREBytes, "GEOPSB", &nGEOPSBSize);
    const char *pszPRJPSB =
        NITFFindTRE(psFile->pachTRE, psFile->nTREBytes, "PRJPSB", &nPRJPSBSize);
    const char *pszMAPLOB = NITFFindTRE(psImage->pachTRE, psImage->nTREBytes,
                                        "MAPLOB", &nMAPLOBSize);

    if (pszGEOPSB == nullptr || pszPRJPSB == nullptr || pszMAPLOB == nullptr)
        return;

    /* -------------------------------------------------------------------- */
    /*      Collect projection parameters.                                  */
    /* -------------------------------------------------------------------- */

    char szParam[16];
    if (nPRJPSBSize < 82 + 1)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Cannot read PRJPSB TRE. Not enough bytes");
        return;
    }
    const int nParamCount = atoi(NITFGetField(szParam, pszPRJPSB, 82, 1));
    if (nPRJPSBSize < 83 + 15 * nParamCount + 15 + 15)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Cannot read PRJPSB TRE. Not enough bytes");
        return;
    }

    double adfParam[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < nParamCount; i++)
        adfParam[i] =
            CPLAtof(NITFGetField(szParam, pszPRJPSB, 83 + 15 * i, 15));

    const double dfFE =
        CPLAtof(NITFGetField(szParam, pszPRJPSB, 83 + 15 * nParamCount, 15));
    const double dfFN = CPLAtof(
        NITFGetField(szParam, pszPRJPSB, 83 + 15 * nParamCount + 15, 15));

    /* -------------------------------------------------------------------- */
    /*      Try to handle the projection.                                   */
    /* -------------------------------------------------------------------- */
    OGRSpatialReference oSRS;
    oSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

    if (STARTS_WITH_CI(pszPRJPSB + 80, "AC"))
        oSRS.SetACEA(adfParam[1], adfParam[2], adfParam[3], adfParam[0], dfFE,
                     dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "AK"))
        oSRS.SetLAEA(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "AL"))
        oSRS.SetAE(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "BF"))
        oSRS.SetBonne(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "CP"))
        oSRS.SetEquirectangular(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "CS"))
        oSRS.SetCS(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "EF"))
        oSRS.SetEckertIV(adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "ED"))
        oSRS.SetEckertVI(adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "GN"))
        oSRS.SetGnomonic(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "HX"))
        oSRS.SetHOM2PNO(adfParam[1], adfParam[3], adfParam[2], adfParam[5],
                        adfParam[4], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "KA"))
        oSRS.SetEC(adfParam[1], adfParam[2], adfParam[3], adfParam[0], dfFE,
                   dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "LE"))
        oSRS.SetLCC(adfParam[1], adfParam[2], adfParam[3], adfParam[0], dfFE,
                    dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "LI"))
        oSRS.SetCEA(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "MC"))
        oSRS.SetMercator(adfParam[2], adfParam[1], 1.0, dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "MH"))
        oSRS.SetMC(0.0, adfParam[1], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "MP"))
        oSRS.SetMollweide(adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "NT"))
        oSRS.SetNZMG(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "OD"))
        oSRS.SetOrthographic(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "PC"))
        oSRS.SetPolyconic(adfParam[1], adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "PG"))
        oSRS.SetPS(adfParam[1], adfParam[0], 1.0, dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "RX"))
        oSRS.SetRobinson(adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "SA"))
        oSRS.SetSinusoidal(adfParam[0], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "TC"))
        oSRS.SetTM(adfParam[2], adfParam[0], adfParam[1], dfFE, dfFN);

    else if (STARTS_WITH_CI(pszPRJPSB + 80, "VA"))
        oSRS.SetVDG(adfParam[0], dfFE, dfFN);

    else
    {
        char szName[81];
        oSRS.SetLocalCS(NITFGetField(szName, pszPRJPSB, 0, 80));
    }

    /* -------------------------------------------------------------------- */
    /*      Try to apply the datum.                                         */
    /* -------------------------------------------------------------------- */
    if (nGEOPSBSize < 86 + 4)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Cannot read GEOPSB TRE. Not enough bytes");
        return;
    }
    LoadDODDatum(&oSRS, NITFGetField(szParam, pszGEOPSB, 86, 4));

    /* -------------------------------------------------------------------- */
    /*      Get the geotransform                                            */
    /* -------------------------------------------------------------------- */
    if (nMAPLOBSize < 28 + 15)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Cannot read MAPLOB TRE. Not enough bytes");
        return;
    }

    double dfMeterPerUnit = 1.0;
    if (STARTS_WITH_CI(pszMAPLOB + 0, "DM "))
        dfMeterPerUnit = 0.1;
    else if (STARTS_WITH_CI(pszMAPLOB + 0, "CM "))
        dfMeterPerUnit = 0.01;
    else if (STARTS_WITH_CI(pszMAPLOB + 0, "MM "))
        dfMeterPerUnit = 0.001;
    else if (STARTS_WITH_CI(pszMAPLOB + 0, "UM "))
        dfMeterPerUnit = 0.000001;
    else if (STARTS_WITH_CI(pszMAPLOB + 0, "KM "))
        dfMeterPerUnit = 1000.0;
    else if (STARTS_WITH_CI(pszMAPLOB + 0, "M  "))
        dfMeterPerUnit = 1.0;
    else
    {
        CPLError(CE_Warning, CPLE_AppDefined,
                 "MAPLOB Unit=%3.3s not recognized, geolocation may be wrong.",
                 pszMAPLOB + 0);
    }

    m_gt.xorig = CPLAtof(NITFGetField(szParam, pszMAPLOB, 13, 15));
    m_gt.xscale =
        CPLAtof(NITFGetField(szParam, pszMAPLOB, 3, 5)) * dfMeterPerUnit;
    m_gt.xrot = 0.0;
    m_gt.yorig = CPLAtof(NITFGetField(szParam, pszMAPLOB, 28, 15));
    m_gt.yrot = 0.0;
    m_gt.yscale =
        -CPLAtof(NITFGetField(szParam, pszMAPLOB, 8, 5)) * dfMeterPerUnit;

    m_oSRS = std::move(oSRS);

    bGotGeoTransform = TRUE;
}

/************************************************************************/
/*                             AdviseRead()                             */
/************************************************************************/

CPLErr NITFDataset::AdviseRead(int nXOff, int nYOff, int nXSize, int nYSize,
                               int nBufXSize, int nBufYSize, GDALDataType eDT,
                               int nBandCount, int *panBandList,
                               CSLConstList papszOptions)

{
    //go through GDALDataset::AdviseRead for the complex SAR
    if (poJ2KDataset == nullptr || m_bHasComplexRasterBand)
        return GDALDataset::AdviseRead(nXOff, nYOff, nXSize, nYSize, nBufXSize,
                                       nBufYSize, eDT, nBandCount, panBandList,
                                       papszOptions);
    else if (poJPEGDataset != nullptr)
        return poJPEGDataset->AdviseRead(nXOff, nYOff, nXSize, nYSize,
                                         nBufXSize, nBufYSize, eDT, nBandCount,
                                         panBandList, papszOptions);
    else
        return poJ2KDataset->AdviseRead(nXOff, nYOff, nXSize, nYSize, nBufXSize,
                                        nBufYSize, eDT, nBandCount, panBandList,
                                        papszOptions);
}

/************************************************************************/
/*                             IRasterIO()                              */
/************************************************************************/

CPLErr NITFDataset::IRasterIO(GDALRWFlag eRWFlag, int nXOff, int nYOff,
                              int nXSize, int nYSize, void *pData,
                              int nBufXSize, int nBufYSize,
                              GDALDataType eBufType, int nBandCount,
                              BANDMAP_TYPE panBandMap, GSpacing nPixelSpace,
                              GSpacing nLineSpace, GSpacing nBandSpace,
                              GDALRasterIOExtraArg *psExtraArg)

{
    //go through GDALDataset::IRasterIO for the complex SAR
    if (poJ2KDataset != nullptr && !m_bHasComplexRasterBand)
        return poJ2KDataset->RasterIO(eRWFlag, nXOff, nYOff, nXSize, nYSize,
                                      pData, nBufXSize, nBufYSize, eBufType,
                                      nBandCount, panBandMap, nPixelSpace,
                                      nLineSpace, nBandSpace, psExtraArg);
    else if (poJPEGDataset != nullptr && !m_bHasComplexRasterBand)
        return poJPEGDataset->RasterIO(eRWFlag, nXOff, nYOff, nXSize, nYSize,
                                       pData, nBufXSize, nBufYSize, eBufType,
                                       nBandCount, panBandMap, nPixelSpace,
                                       nLineSpace, nBandSpace, psExtraArg);
    else
        return GDALDataset::IRasterIO(eRWFlag, nXOff, nYOff, nXSize, nYSize,
                                      pData, nBufXSize, nBufYSize, eBufType,
                                      nBandCount, panBandMap, nPixelSpace,
                                      nLineSpace, nBandSpace, psExtraArg);
}

/************************************************************************/
/*                          GetGeoTransform()                           */
/************************************************************************/

CPLErr NITFDataset::GetGeoTransform(GDALGeoTransform &gt) const

{
    gt = m_gt;

    if (bGotGeoTransform)
        return CE_None;

    return GDALPamDataset::GetGeoTransform(gt);
}

/************************************************************************/
/*                          SetGeoTransform()                           */
/************************************************************************/

CPLErr NITFDataset::SetGeoTransform(const GDALGeoTransform &gt)

{
    bGotGeoTransform = TRUE;
    m_gt = gt;

    double dfIGEOLOULX = m_gt.xorig + 0.5 * m_gt.xscale + 0.5 * m_gt.xrot;
    double dfIGEOLOULY = m_gt.yorig + 0.5 * m_gt.yrot + 0.5 * m_gt.yscale;
    double dfIGEOLOURX = dfIGEOLOULX + m_gt.xscale * (nRasterXSize - 1);
    double dfIGEOLOURY = dfIGEOLOULY + m_gt.yrot * (nRasterXSize - 1);
    double dfIGEOLOLRX = dfIGEOLOULX + m_gt.xscale * (nRasterXSize - 1) +
                         m_gt.xrot * (nRasterYSize - 1);
    double dfIGEOLOLRY = dfIGEOLOULY + m_gt.yrot * (nRasterXSize - 1) +
                         m_gt.yscale * (nRasterYSize - 1);
    double dfIGEOLOLLX = dfIGEOLOULX + m_gt.xrot * (nRasterYSize - 1);
    double dfIGEOLOLLY = dfIGEOLOULY + m_gt.yscale * (nRasterYSize - 1);

    if (psImage != nullptr &&
        NITFWriteIGEOLO(psImage, psImage->chICORDS, psImage->nZone, dfIGEOLOULX,
                        dfIGEOLOULY, dfIGEOLOURX, dfIGEOLOURY, dfIGEOLOLRX,
                        dfIGEOLOLRY, dfIGEOLOLLX, dfIGEOLOLLY))
        return CE_None;

    return GDALPamDataset::SetGeoTransform(gt);
}

/************************************************************************/
/*                              SetGCPs()                               */
/************************************************************************/

CPLErr NITFDataset::SetGCPs(int nGCPCountIn, const GDAL_GCP *pasGCPListIn,
                            const OGRSpatialReference *poGCPSRSIn)
{
    if (nGCPCountIn != 4)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "NITF only supports writing 4 GCPs.");
        return CE_Failure;
    }

    /* Free previous GCPs */
    GDALDeinitGCPs(nGCPCount, pasGCPList);
    CPLFree(pasGCPList);

    /* Duplicate in GCPs */
    nGCPCount = nGCPCountIn;
    pasGCPList = GDALDuplicateGCPs(nGCPCount, pasGCPListIn);

    m_oGCPSRS.Clear();
    if (poGCPSRSIn)
        m_oGCPSRS = *poGCPSRSIn;

    int iUL = -1;
    int iUR = -1;
    int iLR = -1;
    int iLL = -1;

#define EPS_GCP 1e-5
    for (int i = 0; i < 4; i++)
    {
        if (fabs(pasGCPList[i].dfGCPPixel - 0.5) < EPS_GCP &&
            fabs(pasGCPList[i].dfGCPLine - 0.5) < EPS_GCP)
            iUL = i;

        else if (fabs(pasGCPList[i].dfGCPPixel - (nRasterXSize - 0.5)) <
                     EPS_GCP &&
                 fabs(pasGCPList[i].dfGCPLine - 0.5) < EPS_GCP)
            iUR = i;

        else if (fabs(pasGCPList[i].dfGCPPixel - (nRasterXSize - 0.5)) <
                     EPS_GCP &&
                 fabs(pasGCPList[i].dfGCPLine - (nRasterYSize - 0.5)) < EPS_GCP)
            iLR = i;

        else if (fabs(pasGCPList[i].dfGCPPixel - 0.5) < EPS_GCP &&
                 fabs(pasGCPList[i].dfGCPLine - (nRasterYSize - 0.5)) < EPS_GCP)
            iLL = i;
    }

    if (iUL < 0 || iUR < 0 || iLR < 0 || iLL < 0)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "The 4 GCPs image coordinates must be exactly "
                 "at the *center* of the 4 corners of the image "
                 "( (%.1f, %.1f), (%.1f %.1f), (%.1f %.1f), (%.1f %.1f) ).",
                 0.5, 0.5, nRasterYSize - 0.5, 0.5, nRasterXSize - 0.5,
                 nRasterYSize - 0.5, nRasterXSize - 0.5, 0.5);
        return CE_Failure;
    }

    double dfIGEOLOULX = pasGCPList[iUL].dfGCPX;
    double dfIGEOLOULY = pasGCPList[iUL].dfGCPY;
    double dfIGEOLOURX = pasGCPList[iUR].dfGCPX;
    double dfIGEOLOURY = pasGCPList[iUR].dfGCPY;
    double dfIGEOLOLRX = pasGCPList[iLR].dfGCPX;
    double dfIGEOLOLRY = pasGCPList[iLR].dfGCPY;
    double dfIGEOLOLLX = pasGCPList[iLL].dfGCPX;
    double dfIGEOLOLLY = pasGCPList[iLL].dfGCPY;

    /* To recompute the zone */
    OGRSpatialReference oSRSBackup = m_oSRS;
    CPLErr eErr = SetSpatialRef(&m_oGCPSRS);
    m_oSRS = std::move(oSRSBackup);

    if (eErr != CE_None)
        return eErr;

    if (NITFWriteIGEOLO(psImage, psImage->chICORDS, psImage->nZone, dfIGEOLOULX,
                        dfIGEOLOULY, dfIGEOLOURX, dfIGEOLOURY, dfIGEOLOLRX,
                        dfIGEOLOLRY, dfIGEOLOLLX, dfIGEOLOLLY))
        return CE_None;

    return CE_Failure;
}

/************************************************************************/
/*                           GetSpatialRef()                            */
/************************************************************************/

const OGRSpatialReference *NITFDataset::GetSpatialRef() const

{
    if (bGotGeoTransform)
        return &m_oSRS;

    return GDALPamDataset::GetSpatialRef();
}

/************************************************************************/
/*                           SetSpatialRef()                            */
/************************************************************************/

CPLErr NITFDataset::SetSpatialRef(const OGRSpatialReference *poSRS)

{
    int bNorth;
    OGRSpatialReference oSRS, oSRS_WGS84;

    if (poSRS == nullptr)
        return CE_Failure;

    oSRS_WGS84.SetWellKnownGeogCS("WGS84");
    if (poSRS->IsSameGeogCS(&oSRS_WGS84) == FALSE)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "NITF only supports WGS84 geographic and UTM projections.");
        return CE_Failure;
    }

    if (poSRS->IsGeographic() && poSRS->GetPrimeMeridian() == 0.0)
    {
        if (psImage->chICORDS != 'G' && psImage->chICORDS != 'D')
        {
            CPLError(CE_Failure, CPLE_NotSupported,
                     "NITF file should have been created with creation option "
                     "'ICORDS=G' (or 'ICORDS=D').");
            return CE_Failure;
        }
    }
    else if (poSRS->GetUTMZone(&bNorth) > 0)
    {
        if (bNorth && psImage->chICORDS != 'N')
        {
            CPLError(CE_Failure, CPLE_NotSupported,
                     "NITF file should have been created with creation option "
                     "'ICORDS=N'.");
            return CE_Failure;
        }
        else if (!bNorth && psImage->chICORDS != 'S')
        {
            CPLError(CE_Failure, CPLE_NotSupported,
                     "NITF file should have been created with creation option "
                     "'ICORDS=S'.");
            return CE_Failure;
        }

        psImage->nZone = poSRS->GetUTMZone(nullptr);
    }
    else
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "NITF only supports WGS84 geographic and UTM projections.");
        return CE_Failure;
    }

    m_oSRS = *poSRS;

    if (bGotGeoTransform)
        SetGeoTransform(m_gt);

    return CE_None;
}

#ifdef ESRI_BUILD
/************************************************************************/
/*                     InitializeNITFDESMetadata()                      */
/************************************************************************/

void NITFDataset::InitializeNITFDESMetadata()
{
    static const char *const pszDESMetadataDomain = "NITF_DES_METADATA";
    static const char *const pszDESsDomain = "xml:DES";
    static const char *const pszMDXmlDataContentDESDATA =
        "NITF_DES_XML_DATA_CONTENT_DESDATA";
    static const char *const pszXmlDataContent = "XML_DATA_CONTENT";
    constexpr int idxXmlDataContentDESDATA = 973;
    static const int sizeXmlDataContent =
        static_cast<int>(strlen(pszXmlDataContent));

    char **ppszDESMetadataList = oSpecialMD.GetMetadata(pszDESMetadataDomain);

    if (ppszDESMetadataList != NULL)
        return;

    char **ppszDESsList = this->GetMetadata(pszDESsDomain);

    if (ppszDESsList == NULL)
        return;

    bool foundXmlDataContent = false;
    char *pachNITFDES = NULL;

    // Set metadata "NITF_DES_XML_DATA_CONTENT_DESDATA".
    // NOTE: There should only be one instance of XML_DATA_CONTENT DES.

    while (((pachNITFDES = *ppszDESsList) != NULL) && (!foundXmlDataContent))
    {
        // The data stream has been Base64 encoded, need to decode it.
        // NOTE: The actual length of the DES data stream is appended at the
        // beginning of the encoded
        //       data and is separated by a space.

        const char *pszSpace = strchr(pachNITFDES, ' ');

        char *pszData = NULL;
        int nDataLen = 0;
        if (pszSpace)
        {
            pszData = CPLStrdup(pszSpace + 1);
            nDataLen =
                CPLBase64DecodeInPlace(reinterpret_cast<GByte *>(pszData));
            pszData[nDataLen] = 0;
        }

        if (nDataLen > 2 + sizeXmlDataContent && STARTS_WITH_CI(pszData, "DE"))
        {
            // Check to see if this is a XML_DATA_CONTENT DES.
            if (EQUALN(pszData + 2, pszXmlDataContent, sizeXmlDataContent) &&
                nDataLen > idxXmlDataContentDESDATA)
            {
                foundXmlDataContent = true;

                // Get the value of the DESDATA field and set metadata
                // "NITF_DES_XML_DATA_CONTENT_DESDATA".
                const char *pszXML = pszData + idxXmlDataContentDESDATA;

                // Set the metadata.
                oSpecialMD.SetMetadataItem(pszMDXmlDataContentDESDATA, pszXML,
                                           pszDESMetadataDomain);
            }
        }

        CPLFree(pszData);

        pachNITFDES = NULL;
        ppszDESsList += 1;
    }
}

/************************************************************************/
/*                         InitializeNITFTREs()                         */
/************************************************************************/

void NITFDataset::InitializeNITFTREs()
{
    static const char *const pszFileHeaderTREsDomain = "NITF_FILE_HEADER_TRES";
    static const char *const pszImageSegmentTREsDomain =
        "NITF_IMAGE_SEGMENT_TRES";

    char **ppszFileHeaderTREsList =
        oSpecialMD.GetMetadata(pszFileHeaderTREsDomain);
    char **ppszImageSegmentTREsList =
        oSpecialMD.GetMetadata(pszImageSegmentTREsDomain);

    if ((ppszFileHeaderTREsList != NULL) && (ppszImageSegmentTREsList != NULL))
        return;

    /* -------------------------------------------------------------------- */
    /*      Loop over TRE sources (file and image).                         */
    /* -------------------------------------------------------------------- */

    for (int nTRESrc = 0; nTRESrc < 2; nTRESrc++)
    {
        int nTREBytes = 0;
        char *pszTREData = NULL;
        const char *pszTREsDomain = NULL;
        CPLStringList aosList;

        /* --------------------------------------------------------------------
         */
        /*      Extract file header or image segment TREs. */
        /* --------------------------------------------------------------------
         */

        if (nTRESrc == 0)
        {
            if (ppszFileHeaderTREsList != NULL)
                continue;

            nTREBytes = psFile->nTREBytes;
            pszTREData = psFile->pachTRE;
            pszTREsDomain = pszFileHeaderTREsDomain;
        }
        else
        {
            if (ppszImageSegmentTREsList != NULL)
                continue;

            if (psImage)
            {
                nTREBytes = psImage->nTREBytes;
                pszTREData = psImage->pachTRE;
                pszTREsDomain = pszImageSegmentTREsDomain;
            }
            else
            {
                nTREBytes = 0;
                pszTREData = NULL;
            }
        }

        /* --------------------------------------------------------------------
         */
        /*      Loop over TREs. */
        /* --------------------------------------------------------------------
         */

        while (nTREBytes >= 11)
        {
            char szTemp[100];
            char szTag[7];
            char *pszEscapedData = NULL;
            int nThisTRESize = atoi(NITFGetField(szTemp, pszTREData, 6, 5));

            if (nThisTRESize < 0)
            {
                NITFGetField(szTemp, pszTREData, 0, 6);
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Invalid size (%d) for TRE %s", nThisTRESize, szTemp);
                return;
            }

            if (nThisTRESize > nTREBytes - 11)
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Not enough bytes in TRE");
                return;
            }

            strncpy(szTag, pszTREData, 6);
            szTag[6] = '\0';

            // trim white off tag.
            while (strlen(szTag) > 0 && szTag[strlen(szTag) - 1] == ' ')
                szTag[strlen(szTag) - 1] = '\0';

            // escape data.
            pszEscapedData = CPLEscapeString(pszTREData + 6, nThisTRESize + 5,
                                             CPLES_BackslashQuotable);

            const size_t nLineLen = strlen(szTag) + strlen(pszEscapedData) + 2;
            char *pszLine = static_cast<char *>(CPLMalloc(nLineLen));
            snprintf(pszLine, nLineLen, "%s=%s", szTag, pszEscapedData);
            aosList.AddString(pszLine);
            CPLFree(pszLine);
            pszLine = NULL;

            CPLFree(pszEscapedData);
            pszEscapedData = NULL;

            nTREBytes -= (nThisTRESize + 11);
            pszTREData += (nThisTRESize + 11);
        }

        if (!aosList.empty())
            oSpecialMD.SetMetadata(aosList.List(), pszTREsDomain);
    }
}
#endif

/************************************************************************/
/*                         InitializeNITFDESs()                         */
/************************************************************************/

bool NITFDataset::InitializeNITFDESs(bool bValidate)
{
    char **papszDESsList = oSpecialMD.GetMetadata("xml:DES");

    if (papszDESsList != nullptr)
    {
        return true;
    }

    bool bSuccess = true;
    CPLXMLNode *psDesListNode =
        CPLCreateXMLNode(nullptr, CXT_Element, "des_list");

    for (int iSegment = 0; iSegment < psFile->nSegmentCount; iSegment++)
    {
        NITFSegmentInfo *psSegInfo = psFile->pasSegmentInfo + iSegment;

        if (EQUAL(psSegInfo->szSegmentType, "DE"))
        {
            bool bGotError = false;
            CPLXMLNode *psDesNode =
                NITFDESGetXml(psFile, iSegment, bValidate, &bGotError);
            if (bGotError)
                bSuccess = false;

            if (psDesNode != nullptr)
            {
                CPLAddXMLChild(psDesListNode, psDesNode);
            }
        }
    }

    if (psDesListNode->psChild != nullptr)
    {
        char *pszXML = CPLSerializeXMLTree(psDesListNode);
        char *apszMD[2] = {pszXML, nullptr};
        oSpecialMD.SetMetadata(apszMD, "xml:DES");
        CPLFree(pszXML);
    }
    CPLDestroyXMLNode(psDesListNode);
    return bSuccess;
}

/************************************************************************/
/*                       InitializeNITFMetadata()                       */
/************************************************************************/

void NITFDataset::InitializeNITFMetadata()

{
    static const char *const pszDomainName = "NITF_METADATA";
    static const char *const pszTagNITFFileHeader = "NITFFileHeader";
    static const char *const pszTagNITFImageSubheader = "NITFImageSubheader";

    if (oSpecialMD.GetMetadata(pszDomainName) != nullptr)
        return;

    // nHeaderLenOffset is the number of bytes to skip from the beginning of the
    // NITF file header in order to get to the field HL (NITF file header
    // length).

    int nHeaderLen = 0;
    int nHeaderLenOffset = 0;

    // Get the NITF file header length.

    if (psFile->pachHeader != nullptr)
    {
        if ((STARTS_WITH(psFile->pachHeader, "NITF02.10")) ||
            (STARTS_WITH(psFile->pachHeader, "NSIF01.00")))
            nHeaderLenOffset = 354;
        else if ((STARTS_WITH(psFile->pachHeader, "NITF01.10")) ||
                 (STARTS_WITH(psFile->pachHeader, "NITF02.00")))
            nHeaderLenOffset =
                (STARTS_WITH((psFile->pachHeader + 280), "999998")) ? 394 : 354;
    }

    char fieldHL[7];

    if (nHeaderLenOffset > 0)
    {
        char *pszFieldHL = psFile->pachHeader + nHeaderLenOffset;

        memcpy(fieldHL, pszFieldHL, 6);
        fieldHL[6] = '\0';
        nHeaderLen = atoi(fieldHL);
    }

    if (nHeaderLen <= 0)
    {
        CPLError(CE_Failure, CPLE_AppDefined, "Zero length NITF file header!");
        return;
    }

    char *encodedHeader = CPLBase64Encode(
        nHeaderLen, reinterpret_cast<GByte *>(psFile->pachHeader));

    if (encodedHeader == nullptr || strlen(encodedHeader) == 0)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Failed to encode NITF file header!");
        CPLFree(encodedHeader);
        return;
    }

    // The length of the NITF file header plus a space is append to the
    // beginning of the encoded string so that we can recover the length of the
    // NITF file header when we decode it without having to pull it out the HL
    // field again.

    std::string nitfFileheaderStr(fieldHL);
    nitfFileheaderStr.append(" ");
    nitfFileheaderStr.append(encodedHeader);

    CPLFree(encodedHeader);

    oSpecialMD.SetMetadataItem(pszTagNITFFileHeader, nitfFileheaderStr.c_str(),
                               pszDomainName);

    // Get the image subheader length.

    int nImageSubheaderLen = 0;

    if (psImage != nullptr &&
        STARTS_WITH(psFile->pasSegmentInfo[psImage->iSegment].szSegmentType,
                    "IM"))
    {
        nImageSubheaderLen =
            psFile->pasSegmentInfo[psImage->iSegment].nSegmentHeaderSize;
    }

    if (nImageSubheaderLen < 0)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Invalid length NITF image subheader!");
        return;
    }

    if (nImageSubheaderLen > 0)
    {
        char *encodedImageSubheader = CPLBase64Encode(
            nImageSubheaderLen, reinterpret_cast<GByte *>(psImage->pachHeader));

        if (encodedImageSubheader == nullptr ||
            strlen(encodedImageSubheader) == 0)
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Failed to encode image subheader!");
            CPLFree(encodedImageSubheader);
            return;
        }

        // The length of the image subheader plus a space is append to the
        // beginning of the encoded string so that we can recover the actual
        // length of the image subheader when we decode it.

        char buffer[20];

        snprintf(buffer, sizeof(buffer), "%d", nImageSubheaderLen);

        std::string imageSubheaderStr(buffer);
        imageSubheaderStr.append(" ");
        imageSubheaderStr.append(encodedImageSubheader);

        CPLFree(encodedImageSubheader);

        oSpecialMD.SetMetadataItem(pszTagNITFImageSubheader,
                                   imageSubheaderStr.c_str(), pszDomainName);
    }
}

/************************************************************************/
/*                       InitializeCGMMetadata()                        */
/************************************************************************/

void NITFDataset::InitializeCGMMetadata()

{
    if (oSpecialMD.GetMetadataItem("SEGMENT_COUNT", "CGM") != nullptr)
        return;

    int iCGM = 0;
    char **papszCGMMetadata = CSLSetNameValue(nullptr, "SEGMENT_COUNT", "0");

    /* ==================================================================== */
    /*      Process all graphics segments.                                  */
    /* ==================================================================== */
    for (int iSegment = 0; iSegment < psFile->nSegmentCount; iSegment++)
    {
        NITFSegmentInfo *psSegment = psFile->pasSegmentInfo + iSegment;

        if (!EQUAL(psSegment->szSegmentType, "GR") &&
            !EQUAL(psSegment->szSegmentType, "SY"))
            continue;

        papszCGMMetadata = CSLSetNameValue(
            papszCGMMetadata, CPLString().Printf("SEGMENT_%d_SLOC_ROW", iCGM),
            CPLString().Printf("%d", psSegment->nLOC_R));
        papszCGMMetadata = CSLSetNameValue(
            papszCGMMetadata, CPLString().Printf("SEGMENT_%d_SLOC_COL", iCGM),
            CPLString().Printf("%d", psSegment->nLOC_C));

        papszCGMMetadata = CSLSetNameValue(
            papszCGMMetadata, CPLString().Printf("SEGMENT_%d_CCS_ROW", iCGM),
            CPLString().Printf("%d", psSegment->nCCS_R));
        papszCGMMetadata = CSLSetNameValue(
            papszCGMMetadata, CPLString().Printf("SEGMENT_%d_CCS_COL", iCGM),
            CPLString().Printf("%d", psSegment->nCCS_C));

        papszCGMMetadata = CSLSetNameValue(
            papszCGMMetadata, CPLString().Printf("SEGMENT_%d_SDLVL", iCGM),
            CPLString().Printf("%d", psSegment->nDLVL));
        papszCGMMetadata = CSLSetNameValue(
            papszCGMMetadata, CPLString().Printf("SEGMENT_%d_SALVL", iCGM),
            CPLString().Printf("%d", psSegment->nALVL));

        /* --------------------------------------------------------------------
         */
        /*      Load the raw CGM data itself. */
        /* --------------------------------------------------------------------
         */

        char *pabyCGMData = static_cast<char *>(VSI_CALLOC_VERBOSE(
            1, static_cast<size_t>(psSegment->nSegmentSize)));
        if (pabyCGMData == nullptr)
        {
            CSLDestroy(papszCGMMetadata);
            return;
        }
        if (VSIFSeekL(psFile->fp, psSegment->nSegmentStart, SEEK_SET) != 0 ||
            VSIFReadL(pabyCGMData, 1,
                      static_cast<size_t>(psSegment->nSegmentSize),
                      psFile->fp) != psSegment->nSegmentSize)
        {
            CPLError(CE_Warning, CPLE_FileIO,
                     "Failed to read " CPL_FRMT_GUIB
                     " bytes of graphic data at " CPL_FRMT_GUIB ".",
                     psSegment->nSegmentSize, psSegment->nSegmentStart);
            CPLFree(pabyCGMData);
            CSLDestroy(papszCGMMetadata);
            return;
        }

        char *pszEscapedCGMData = CPLEscapeString(
            pabyCGMData, static_cast<int>(psSegment->nSegmentSize),
            CPLES_BackslashQuotable);

        if (pszEscapedCGMData == nullptr)
        {
            CPLFree(pabyCGMData);
            CSLDestroy(papszCGMMetadata);
            return;
        }

        papszCGMMetadata = CSLSetNameValue(
            papszCGMMetadata, CPLString().Printf("SEGMENT_%d_DATA", iCGM),
            pszEscapedCGMData);
        CPLFree(pszEscapedCGMData);
        CPLFree(pabyCGMData);

        iCGM++;
    }

    /* -------------------------------------------------------------------- */
    /*      Record the CGM segment count.                                   */
    /* -------------------------------------------------------------------- */
    papszCGMMetadata = CSLSetNameValue(papszCGMMetadata, "SEGMENT_COUNT",
                                       CPLString().Printf("%d", iCGM));

    oSpecialMD.SetMetadata(papszCGMMetadata, "CGM");

    CSLDestroy(papszCGMMetadata);
}

/************************************************************************/
/*                       InitializeTextMetadata()                       */
/************************************************************************/

void NITFDataset::InitializeTextMetadata()

{
    if (oSpecialMD.GetMetadata("TEXT") != nullptr)
        return;

    int iText = 0;

    /* ==================================================================== */
    /*      Process all text segments.                                  */
    /* ==================================================================== */
    for (int iSegment = 0; iSegment < psFile->nSegmentCount; iSegment++)
    {
        NITFSegmentInfo *psSegment = psFile->pasSegmentInfo + iSegment;

        if (!EQUAL(psSegment->szSegmentType, "TX"))
            continue;

        /* --------------------------------------------------------------------
         */
        /*      Load the text header */
        /* --------------------------------------------------------------------
         */

        /* Allocate one extra byte for the NULL terminating character */
        char *pabyHeaderData = static_cast<char *>(CPLCalloc(
            1, static_cast<size_t>(psSegment->nSegmentHeaderSize + 1)));
        if (VSIFSeekL(psFile->fp, psSegment->nSegmentHeaderStart, SEEK_SET) !=
                0 ||
            VSIFReadL(pabyHeaderData, 1,
                      static_cast<size_t>(psSegment->nSegmentHeaderSize),
                      psFile->fp) != psSegment->nSegmentHeaderSize)
        {
            CPLError(
                CE_Warning, CPLE_FileIO,
                "Failed to read %d bytes of text header data at " CPL_FRMT_GUIB
                ".",
                psSegment->nSegmentHeaderSize, psSegment->nSegmentHeaderStart);
            CPLFree(pabyHeaderData);
            return;
        }

        oSpecialMD.SetMetadataItem(CPLString().Printf("HEADER_%d", iText),
                                   pabyHeaderData, "TEXT");
        CPLFree(pabyHeaderData);

        /* --------------------------------------------------------------------
         */
        /*      Load the raw TEXT data itself. */
        /* --------------------------------------------------------------------
         */
        /* Allocate one extra byte for the NULL terminating character */
        char *pabyTextData = static_cast<char *>(VSI_CALLOC_VERBOSE(
            1, static_cast<size_t>(psSegment->nSegmentSize) + 1));
        if (pabyTextData == nullptr)
        {
            return;
        }
        if (VSIFSeekL(psFile->fp, psSegment->nSegmentStart, SEEK_SET) != 0 ||
            VSIFReadL(pabyTextData, 1,
                      static_cast<size_t>(psSegment->nSegmentSize),
                      psFile->fp) != psSegment->nSegmentSize)
        {
            CPLError(CE_Warning, CPLE_FileIO,
                     "Failed to read " CPL_FRMT_GUIB
                     " bytes of text data at " CPL_FRMT_GUIB ".",
                     psSegment->nSegmentSize, psSegment->nSegmentStart);
            CPLFree(pabyTextData);
            return;
        }

        oSpecialMD.SetMetadataItem(CPLString().Printf("DATA_%d", iText),
                                   pabyTextData, "TEXT");
        CPLFree(pabyTextData);

        iText++;
    }
}

/************************************************************************/
/*                       InitializeTREMetadata()                        */
/************************************************************************/

bool NITFDataset::InitializeTREMetadata(bool bValidate)

{
    if (oSpecialMD.GetMetadata("TRE") != nullptr ||
        oSpecialMD.GetMetadata("xml:TRE") != nullptr)
        return true;

    bool bGotError = false;
    CPLXMLNode *psTresNode = CPLCreateXMLNode(nullptr, CXT_Element, "tres");
    bool bFoundRPFIMG = false;

    /* -------------------------------------------------------------------- */
    /*      Loop over TRE sources (file and image).                         */
    /* -------------------------------------------------------------------- */
    for (int nTRESrc = 0; nTRESrc < 2; nTRESrc++)
    {
        int nTREBytes = 0;
        char *pszTREData = nullptr;

        if (nTRESrc == 0)
        {
            nTREBytes = psFile->nTREBytes;
            pszTREData = psFile->pachTRE;
        }
        else
        {
            if (psImage)
            {
                nTREBytes = psImage->nTREBytes;
                pszTREData = psImage->pachTRE;
            }
            else
            {
                nTREBytes = 0;
                pszTREData = nullptr;
            }
        }

        /* --------------------------------------------------------------------
         */
        /*      Loop over TREs. */
        /* --------------------------------------------------------------------
         */

        while (nTREBytes >= 11)
        {
            char szTemp[100];
            char szTag[7];
            const int nThisTRESize =
                atoi(NITFGetField(szTemp, pszTREData, 6, 5));

            if (nThisTRESize < 0)
            {
                NITFGetField(szTemp, pszTREData, 0, 6);
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Invalid size (%d) for TRE %s", nThisTRESize, szTemp);
                CPLDestroyXMLNode(psTresNode);
                bGotError = true;
                return bGotError;
            }
            if (nThisTRESize > nTREBytes - 11)
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Not enough bytes in TRE");
                CPLDestroyXMLNode(psTresNode);
                bGotError = true;
                return bGotError;
            }

            strncpy(szTag, pszTREData, 6);
            szTag[6] = '\0';

            // trim white off tag.
            while (strlen(szTag) > 0 && szTag[strlen(szTag) - 1] == ' ')
                szTag[strlen(szTag) - 1] = '\0';

            if (strcmp(szTag, "RPFIMG") == 0)
                bFoundRPFIMG = true;

            CPLXMLNode *psTreNode =
                NITFCreateXMLTre(psFile, szTag, pszTREData + 11, nThisTRESize,
                                 bValidate, &bGotError);
            if (psTreNode)
            {
                CPLCreateXMLNode(
                    CPLCreateXMLNode(psTreNode, CXT_Attribute, "location"),
                    CXT_Text, nTRESrc == 0 ? "file" : "image");
                CPLAddXMLChild(psTresNode, psTreNode);
            }

            // escape data.
            char *pszEscapedData = CPLEscapeString(
                pszTREData + 11, nThisTRESize, CPLES_BackslashQuotable);
            if (pszEscapedData == nullptr)
            {
                bGotError = true;
            }
            else
            {
                char szUniqueTag[32];
                strcpy(szUniqueTag, szTag);
                int nCountUnique = 2;
                while (oSpecialMD.GetMetadataItem(szUniqueTag, "TRE") !=
                       nullptr)
                {
                    snprintf(szUniqueTag, sizeof(szUniqueTag), "%s_%d", szTag,
                             nCountUnique);
                    nCountUnique++;
                }
                oSpecialMD.SetMetadataItem(szUniqueTag, pszEscapedData, "TRE");
                CPLFree(pszEscapedData);
            }

            nTREBytes -= (nThisTRESize + 11);
            pszTREData += (nThisTRESize + 11);
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Loop over TRE in DES                                            */
    /* -------------------------------------------------------------------- */
    for (int iSegment = 0; iSegment < psFile->nSegmentCount; iSegment++)
    {
        NITFSegmentInfo *psSegInfo = psFile->pasSegmentInfo + iSegment;
        if (!EQUAL(psSegInfo->szSegmentType, "DE"))
            continue;

        NITFDES *psDES = NITFDESAccess(psFile, iSegment);
        if (psDES == nullptr)
            continue;

        char *pabyTREData = nullptr;
        int nOffset = 0;
        char szTREName[7];
        int nThisTRESize;

        while (NITFDESGetTRE(psDES, nOffset, szTREName, &pabyTREData,
                             &nThisTRESize))
        {
            if (nThisTRESize == 0)
            {
                CPLError(CE_Warning, CPLE_AppDefined,
                         "Invalid size=0 for TRE %s", szTREName);
                break;
            }

            if (!(bFoundRPFIMG && strcmp(szTREName, "RPFDES") == 0))
            {
                char *pszEscapedData = CPLEscapeString(
                    pabyTREData, nThisTRESize, CPLES_BackslashQuotable);
                if (pszEscapedData == nullptr)
                {
                    NITFDESFreeTREData(pabyTREData);
                    bGotError = true;
                    break;
                }

                // trim white off tag.
                while (strlen(szTREName) > 0 &&
                       szTREName[strlen(szTREName) - 1] == ' ')
                    szTREName[strlen(szTREName) - 1] = '\0';

                CPLXMLNode *psTreNode =
                    NITFCreateXMLTre(psFile, szTREName, pabyTREData,
                                     nThisTRESize, bValidate, &bGotError);
                if (psTreNode)
                {
                    const char *pszDESID =
                        CSLFetchNameValue(psDES->papszMetadata, "DESID");
                    CPLCreateXMLNode(
                        CPLCreateXMLNode(psTreNode, CXT_Attribute, "location"),
                        CXT_Text,
                        pszDESID ? CPLSPrintf("des %s", pszDESID) : "des");
                    CPLAddXMLChild(psTresNode, psTreNode);
                }

                char szUniqueTag[32];
                strcpy(szUniqueTag, szTREName);
                int nCountUnique = 2;
                while (oSpecialMD.GetMetadataItem(szUniqueTag, "TRE") !=
                       nullptr)
                {
                    snprintf(szUniqueTag, sizeof(szUniqueTag), "%s_%d",
                             szTREName, nCountUnique);
                    nCountUnique++;
                }
                oSpecialMD.SetMetadataItem(szUniqueTag, pszEscapedData, "TRE");

                CPLFree(pszEscapedData);
            }

            nOffset += 11 + nThisTRESize;

            NITFDESFreeTREData(pabyTREData);
        }

        NITFDESDeaccess(psDES);
    }

    if (psTresNode->psChild != nullptr)
    {
        char *pszXML = CPLSerializeXMLTree(psTresNode);
        char *apszMD[2] = {pszXML, nullptr};
        oSpecialMD.SetMetadata(apszMD, "xml:TRE");
        CPLFree(pszXML);
    }
    CPLDestroyXMLNode(psTresNode);

    return !bGotError;
}

/************************************************************************/
/*                       GetMetadataDomainList()                        */
/************************************************************************/

char **NITFDataset::GetMetadataDomainList()
{
    return BuildMetadataDomainList(GDALPamDataset::GetMetadataDomainList(),
                                   TRUE, "NITF_METADATA", "xml:DES",
                                   "NITF_DES_METADATA", "NITF_FILE_HEADER_TRES",
                                   "NITF_IMAGE_SEGMENT_TRES", "CGM", "TEXT",
                                   "TRE", "xml:TRE", "OVERVIEWS", nullptr);
}

/************************************************************************/
/*                  InitializeImageStructureMetadata()                  */
/************************************************************************/

void NITFDataset::InitializeImageStructureMetadata()
{
    if (oSpecialMD.GetMetadata(GDAL_MDD_IMAGE_STRUCTURE) != nullptr)
        return;

    oSpecialMD.SetMetadata(
        GDALPamDataset::GetMetadata(GDAL_MDD_IMAGE_STRUCTURE),
        GDAL_MDD_IMAGE_STRUCTURE);
    if (poJ2KDataset)
    {
        const char *pszReversibility = poJ2KDataset->GetMetadataItem(
            "COMPRESSION_REVERSIBILITY", GDAL_MDD_IMAGE_STRUCTURE);
        if (pszReversibility)
        {
            oSpecialMD.SetMetadataItem("COMPRESSION_REVERSIBILITY",
                                       pszReversibility,
                                       GDAL_MDD_IMAGE_STRUCTURE);
        }
    }
}

/************************************************************************/
/*                            GetMetadata()                             */
/************************************************************************/

CSLConstList NITFDataset::GetMetadata(const char *pszDomain)

{
    if (pszDomain != nullptr && EQUAL(pszDomain, "NITF_METADATA"))
    {
        // InitializeNITFMetadata retrieves the NITF file header and all image
        // segment file headers. (NOTE: The returned strings are
        // base64-encoded).

        InitializeNITFMetadata();
        return oSpecialMD.GetMetadata(pszDomain);
    }

    if (pszDomain != nullptr && EQUAL(pszDomain, "xml:DES"))
    {
        // InitializeNITFDESs retrieves all the DES file headers (NOTE: The
        // returned strings are base64-encoded).

        InitializeNITFDESs(false);
        return oSpecialMD.GetMetadata(pszDomain);
    }

#ifdef ESRI_BUILD
    if (pszDomain != NULL && EQUAL(pszDomain, "NITF_DES_METADATA"))
    {
        // InitializeNITFDESs retrieves all the DES file headers (NOTE: The
        // returned strings are base64-encoded).

        InitializeNITFDESMetadata(false);
        return oSpecialMD.GetMetadata(pszDomain);
    }

    if (pszDomain != NULL && EQUAL(pszDomain, "NITF_FILE_HEADER_TRES"))
    {
        // InitializeNITFTREs retrieves all the TREs that are resides in the
        // NITF file header and all the TREs that are resides in the current
        // image segment. NOTE: the returned strings are backslash-escaped

        InitializeNITFTREs();
        return oSpecialMD.GetMetadata(pszDomain);
    }

    if (pszDomain != NULL && EQUAL(pszDomain, "NITF_IMAGE_SEGMENT_TRES"))
    {
        // InitializeNITFTREs retrieves all the TREs that are resides in the
        // NITF file header and all the TREs that are resides in the current
        // image segment. NOTE: the returned strings are backslash-escaped

        InitializeNITFTREs();
        return oSpecialMD.GetMetadata(pszDomain);
    }
#endif

    if (pszDomain != nullptr && EQUAL(pszDomain, "CGM"))
    {
        InitializeCGMMetadata();
        return oSpecialMD.GetMetadata(pszDomain);
    }

    if (pszDomain != nullptr && EQUAL(pszDomain, "TEXT"))
    {
        InitializeTextMetadata();
        return oSpecialMD.GetMetadata(pszDomain);
    }

    if (pszDomain != nullptr && EQUAL(pszDomain, "TRE"))
    {
        InitializeTREMetadata(false);
        return oSpecialMD.GetMetadata(pszDomain);
    }

    if (pszDomain != nullptr && EQUAL(pszDomain, "xml:TRE"))
    {
        InitializeTREMetadata(false);
        return oSpecialMD.GetMetadata(pszDomain);
    }

    if (pszDomain != nullptr && EQUAL(pszDomain, GDAL_MDD_IMAGE_STRUCTURE) &&
        poJ2KDataset)
    {
        InitializeImageStructureMetadata();
        return oSpecialMD.GetMetadata(pszDomain);
    }

    return GDALPamDataset::GetMetadata(pszDomain);
}

/************************************************************************/
/*                          GetMetadataItem()                           */
/************************************************************************/

const char *NITFDataset::GetMetadataItem(const char *pszName,
                                         const char *pszDomain)

{
    if (pszDomain != nullptr && EQUAL(pszDomain, "NITF_METADATA"))
    {
        // InitializeNITFMetadata retrieves the NITF file header and all image
        // segment file headers. (NOTE: The returned strings are
        // base64-encoded).

        InitializeNITFMetadata();
        return oSpecialMD.GetMetadataItem(pszName, pszDomain);
    }

#ifdef ESRI_BUILD
    if (pszDomain != NULL && EQUAL(pszDomain, "NITF_DES_METADATA"))
    {
        // InitializeNITFDESs retrieves all the DES file headers (NOTE: The
        // returned strings are base64-encoded).

        InitializeNITFDESMetadata(false);
        return oSpecialMD.GetMetadataItem(pszName, pszDomain);
    }

    if (pszDomain != NULL && EQUAL(pszDomain, "NITF_FILE_HEADER_TRES"))
    {
        // InitializeNITFTREs retrieves all the TREs that are resides in the
        // NITF file header and all the TREs that are resides in the current
        // image segment. NOTE: the returned strings are backslash-escaped

        InitializeNITFTREs();
        return oSpecialMD.GetMetadataItem(pszName, pszDomain);
    }

    if (pszDomain != NULL && EQUAL(pszDomain, "NITF_IMAGE_SEGMENT_TRES"))
    {
        // InitializeNITFTREs retrieves all the TREs that are resides in the
        // NITF file header and all the TREs that are resides in the current
        // image segment. NOTE: the returned strings are backslash-escaped

        InitializeNITFTREs();
        return oSpecialMD.GetMetadataItem(pszName, pszDomain);
    }
#endif

    if (pszDomain != nullptr && EQUAL(pszDomain, "CGM"))
    {
        InitializeCGMMetadata();
        return oSpecialMD.GetMetadataItem(pszName, pszDomain);
    }

    if (pszDomain != nullptr && EQUAL(pszDomain, "TEXT"))
    {
        InitializeTextMetadata();
        return oSpecialMD.GetMetadataItem(pszName, pszDomain);
    }

    if (pszDomain != nullptr && EQUAL(pszDomain, "TRE"))
    {
        InitializeTREMetadata(false);
        return oSpecialMD.GetMetadataItem(pszName, pszDomain);
    }

    if (pszDomain != nullptr && EQUAL(pszDomain, "OVERVIEWS") &&
        !osRSetVRT.empty())
        return osRSetVRT;

    if (pszDomain != nullptr && EQUAL(pszDomain, GDAL_MDD_IMAGE_STRUCTURE) &&
        poJ2KDataset && EQUAL(pszName, "COMPRESSION_REVERSIBILITY"))
    {
        InitializeImageStructureMetadata();
        return oSpecialMD.GetMetadataItem(pszName, pszDomain);
    }

    // For unit test purposes
    if (pszDomain != nullptr && EQUAL(pszDomain, "DEBUG") &&
        EQUAL(pszName, "JPEG2000_DATASET_NAME") && poJ2KDataset)
        return poJ2KDataset->GetDescription();

    // For unit test purposes
    if (pszDomain != nullptr && EQUAL(pszDomain, "DEBUG") &&
        EQUAL(pszName, "COMRAT") && psImage)
        return psImage->szCOMRAT;

    return GDALPamDataset::GetMetadataItem(pszName, pszDomain);
}

/************************************************************************/
/*                            GetGCPCount()                             */
/************************************************************************/

int NITFDataset::GetGCPCount()

{
    return nGCPCount;
}

/************************************************************************/
/*                          GetGCPSpatialRef()                          */
/************************************************************************/

const OGRSpatialReference *NITFDataset::GetGCPSpatialRef() const

{
    if (nGCPCount > 0 && !m_oGCPSRS.IsEmpty())
        return &m_oGCPSRS;

    return nullptr;
}

/************************************************************************/
/*                               GetGCP()                               */
/************************************************************************/

const GDAL_GCP *NITFDataset::GetGCPs()

{
    return pasGCPList;
}

/************************************************************************/
/*                           CheckForRSets()                            */
/*                                                                      */
/*      Check for reduced resolution images in .r<n> files and if       */
/*      found return filename for a virtual file wrapping them as an    */
/*      overview file. (#3457)                                          */
/************************************************************************/

int NITFDataset::CheckForRSets(const char *pszNITFFilename,
                               char **papszSiblingFiles)

{
    bool isR0File = cpl::equals_ci(CPLGetExtensionSafe(pszNITFFilename), "r0");

    /* -------------------------------------------------------------------- */
    /*      Check to see if we have RSets.                                  */
    /* -------------------------------------------------------------------- */
    std::vector<CPLString> aosRSetFilenames;

    for (int i = 1; i <= 5; i++)
    {
        CPLString osTarget;
        VSIStatBufL sStat;

        if (isR0File)
        {
            osTarget = pszNITFFilename;
            osTarget.back() = static_cast<char>('0' + i);
        }
        else
            osTarget.Printf("%s.r%d", pszNITFFilename, i);

        if (papszSiblingFiles == nullptr)
        {
            if (VSIStatL(osTarget, &sStat) != 0)
                break;
        }
        else
        {
            if (CSLFindStringCaseSensitive(papszSiblingFiles,
                                           CPLGetFilename(osTarget)) < 0)
                break;
        }

        aosRSetFilenames.push_back(std::move(osTarget));
    }

    if (aosRSetFilenames.empty())
    {
        //try for remoteview RRDS (with .rv%d extension)
        for (int i = 1; i <= 7; i++)
        {
            CPLString osTarget;
            VSIStatBufL sStat;

            osTarget.Printf("%s.rv%d", pszNITFFilename, i);

            if (VSIStatL(osTarget, &sStat) != 0)
                break;

            aosRSetFilenames.push_back(std::move(osTarget));
        }

        if (aosRSetFilenames.empty())
            return FALSE;
    }

    /* -------------------------------------------------------------------- */
    /*      We do, so try to create a wrapping VRT file.                    */
    /* -------------------------------------------------------------------- */
    CPLString osFragment;

    osRSetVRT.Printf("<VRTDataset rasterXSize=\"%d\" rasterYSize=\"%d\">\n",
                     GetRasterXSize() / 2, GetRasterYSize() / 2);

    for (int iBand = 0; iBand < GetRasterCount(); iBand++)
    {
        GDALRasterBand *poBand = GetRasterBand(iBand + 1);

        osRSetVRT += osFragment.Printf(
            "  <VRTRasterBand dataType=\"%s\" band=\"%d\">\n",
            GDALGetDataTypeName(poBand->GetRasterDataType()), iBand + 1);

        for (int i = 0; i < static_cast<int>(aosRSetFilenames.size()); i++)
        {
            char *pszEscaped =
                CPLEscapeString(aosRSetFilenames[i].c_str(), -1, CPLES_XML);
            if (i == 0)
                osRSetVRT +=
                    osFragment.Printf("    "
                                      "<SimpleSource><SourceFilename>%s</"
                                      "SourceFilename><SourceBand>%d</"
                                      "SourceBand></SimpleSource>\n",
                                      pszEscaped, iBand + 1);
            else
                osRSetVRT += osFragment.Printf(
                    "    "
                    "<Overview><SourceFilename>%s</"
                    "SourceFilename><SourceBand>%d</SourceBand></Overview>\n",
                    pszEscaped, iBand + 1);
            CPLFree(pszEscaped);
        }
        osRSetVRT += osFragment.Printf("  </VRTRasterBand>\n");
    }

    osRSetVRT += "</VRTDataset>\n";

    return TRUE;
}

/************************************************************************/
/*                          IBuildOverviews()                           */
/************************************************************************/

CPLErr NITFDataset::IBuildOverviews(const char *pszResampling, int nOverviews,
                                    const int *panOverviewList, int nListBands,
                                    const int *panBandList,
                                    GDALProgressFunc pfnProgress,
                                    void *pProgressData,
                                    CSLConstList papszOptions)

{
    /* -------------------------------------------------------------------- */
    /*      If we have been using RSets we will need to clear them first.   */
    /* -------------------------------------------------------------------- */
    if (!osRSetVRT.empty())
    {
        oOvManager.CleanOverviews();
        osRSetVRT = "";
    }

    bExposeUnderlyingJPEGDatasetOverviews = FALSE;

    /* -------------------------------------------------------------------- */
    /*      If we have an underlying JPEG2000 dataset (hopefully via        */
    /*      JP2KAK) we will try and build zero overviews as a way of        */
    /*      tricking it into clearing existing overviews-from-jpeg2000.     */
    /* -------------------------------------------------------------------- */
    if (poJ2KDataset != nullptr &&
        !poJ2KDataset->GetMetadataItem("OVERVIEW_FILE", "OVERVIEWS"))
        poJ2KDataset->BuildOverviews(pszResampling, 0, nullptr, nListBands,
                                     panBandList, GDALDummyProgress, nullptr,
                                     /* papszOptions = */ nullptr);

    /* -------------------------------------------------------------------- */
    /*      Use the overview manager to build requested overviews.          */
    /* -------------------------------------------------------------------- */
    CPLErr eErr = GDALPamDataset::IBuildOverviews(
        pszResampling, nOverviews, panOverviewList, nListBands, panBandList,
        pfnProgress, pProgressData, papszOptions);

    /* -------------------------------------------------------------------- */
    /*      If we are working with jpeg or jpeg2000, let the underlying     */
    /*      dataset know about the overview file.                           */
    /* -------------------------------------------------------------------- */
    GDALDataset *poSubDS = poJ2KDataset.get();
    if (poJPEGDataset)
        poSubDS = poJPEGDataset.get();

    const char *pszOverviewFile = GetMetadataItem("OVERVIEW_FILE", "OVERVIEWS");

    if (poSubDS && pszOverviewFile != nullptr && eErr == CE_None &&
        poSubDS->GetMetadataItem("OVERVIEW_FILE", "OVERVIEWS") == nullptr)
    {
        poSubDS->SetMetadataItem("OVERVIEW_FILE", pszOverviewFile, "OVERVIEWS");
    }

    return eErr;
}

/************************************************************************/
/*                           ScanJPEGQLevel()                           */
/*                                                                      */
/*      Search the NITF APP header in the jpeg data stream to find      */
/*      out what predefined Q level tables should be used (or -1 if     */
/*      they are inline).                                               */
/************************************************************************/

int NITFDataset::ScanJPEGQLevel(GUIntBig *pnDataStart, bool *pbError)

{
    if (VSIFSeekL(psFile->fp, *pnDataStart, SEEK_SET) != 0)
    {
        CPLError(CE_Failure, CPLE_FileIO, "Seek error to jpeg data stream.");
        *pbError = true;
        return 0;
    }

    GByte abyHeader[100];
    if (VSIFReadL(abyHeader, 1, sizeof(abyHeader), psFile->fp) <
        sizeof(abyHeader))
    {
        CPLError(CE_Failure, CPLE_FileIO, "Read error to jpeg data stream.");
        *pbError = true;
        return 0;
    }

    /* -------------------------------------------------------------------- */
    /*      Scan ahead for jpeg magic code.  In some files (eg. NSIF)       */
    /*      there seems to be some extra junk before the image data stream. */
    /* -------------------------------------------------------------------- */
    GUInt32 nOffset = 0;
    while (nOffset < sizeof(abyHeader) - 23 &&
           (abyHeader[nOffset + 0] != 0xff || abyHeader[nOffset + 1] != 0xd8 ||
            abyHeader[nOffset + 2] != 0xff))
        nOffset++;

    if (nOffset >= sizeof(abyHeader) - 23)
    {
        *pbError = true;
        return 0;
    }

    *pbError = false;
    *pnDataStart += nOffset;

    if (nOffset > 0)
        CPLDebug("NITF",
                 "JPEG data stream at offset %d from start of data segment, "
                 "NSIF?",
                 nOffset);

    /* -------------------------------------------------------------------- */
    /*      Do we have an NITF app tag?  If so, pull out the Q level.       */
    /* -------------------------------------------------------------------- */
    if (memcmp(abyHeader + nOffset + 6, "NITF\0", 5) != 0)
        return 0;

    return abyHeader[22 + nOffset];
}

/************************************************************************/
/*                           ScanJPEGBlocks()                           */
/************************************************************************/

CPLErr NITFDataset::ScanJPEGBlocks()

{
    GUIntBig nJPEGStart =
        psFile->pasSegmentInfo[psImage->iSegment].nSegmentStart;
    bool bError = false;
    nQLevel = ScanJPEGQLevel(&nJPEGStart, &bError);
    if (bError)
    {
        return CE_Failure;
    }

    /* -------------------------------------------------------------------- */
    /*      Allocate offset array                                           */
    /* -------------------------------------------------------------------- */
    panJPEGBlockOffset = static_cast<vsi_l_offset *>(VSI_CALLOC_VERBOSE(
        sizeof(vsi_l_offset), static_cast<size_t>(psImage->nBlocksPerRow) *
                                  psImage->nBlocksPerColumn));
    if (panJPEGBlockOffset == nullptr)
    {
        return CE_Failure;
    }
    panJPEGBlockOffset[0] = nJPEGStart;

    if (psImage->nBlocksPerRow * psImage->nBlocksPerColumn == 1)
        return CE_None;

    for (int iBlock = psImage->nBlocksPerRow * psImage->nBlocksPerColumn - 1;
         iBlock > 0; iBlock--)
        panJPEGBlockOffset[iBlock] = -1;

    /* -------------------------------------------------------------------- */
    /*      Scan through the whole image data stream identifying all        */
    /*      block boundaries.  Each block starts with 0xFFD8 (SOI).         */
    /*      They also end with 0xFFD9, but we don't currently look for      */
    /*      that.                                                           */
    /* -------------------------------------------------------------------- */
    int iNextBlock = 1;
    GIntBig iSegOffset = 2;
    if (psFile->pasSegmentInfo[psImage->iSegment].nSegmentSize <
        nJPEGStart - psFile->pasSegmentInfo[psImage->iSegment].nSegmentStart)
        return CE_Failure;
    GIntBig iSegSize =
        psFile->pasSegmentInfo[psImage->iSegment].nSegmentSize -
        (nJPEGStart - psFile->pasSegmentInfo[psImage->iSegment].nSegmentStart);
    GByte abyBlock[512];
    int ignoreBytes = 0;

    while (iSegOffset < iSegSize - 1)
    {
        const size_t nReadSize = std::min(
            sizeof(abyBlock), static_cast<size_t>(iSegSize - iSegOffset));

        if (VSIFSeekL(psFile->fp, panJPEGBlockOffset[0] + iSegOffset,
                      SEEK_SET) != 0)
        {
            CPLError(CE_Failure, CPLE_FileIO,
                     "Seek error to jpeg data stream.");
            return CE_Failure;
        }

        if (VSIFReadL(abyBlock, 1, nReadSize, psFile->fp) < nReadSize)
        {
            CPLError(CE_Failure, CPLE_FileIO,
                     "Read error to jpeg data stream.");
            return CE_Failure;
        }

        for (size_t i = 0; i < nReadSize - 1; i++)
        {
            if (ignoreBytes == 0)
            {
                if (abyBlock[i] == 0xff)
                {
                    /* start-of-image marker */
                    if (abyBlock[i + 1] == 0xd8)
                    {
                        panJPEGBlockOffset[iNextBlock++] =
                            panJPEGBlockOffset[0] + iSegOffset + i;

                        if (iNextBlock ==
                            psImage->nBlocksPerRow * psImage->nBlocksPerColumn)
                        {
                            return CE_None;
                        }
                    }
                    /* Skip application-specific data to avoid false positive
                     * while detecting */
                    /* start-of-image markers (#2927). The size of the
                     * application data is */
                    /* found in the two following bytes */
                    /* We need this complex mechanism of ignoreBytes for dealing
                     * with */
                    /* application data crossing several abyBlock ... */
                    else if (abyBlock[i + 1] >= 0xe0 && abyBlock[i + 1] < 0xf0)
                    {
                        ignoreBytes = -2;
                    }
                }
            }
            else if (ignoreBytes < 0)
            {
                if (ignoreBytes == -1)
                {
                    /* Size of the application data */
                    ignoreBytes = abyBlock[i] * 256 + abyBlock[i + 1];
                }
                else
                    ignoreBytes++;
            }
            else
            {
                ignoreBytes--;
            }
        }

        iSegOffset += nReadSize - 1;
    }

    return CE_None;
}

/************************************************************************/
/*                           ReadJPEGBlock()                            */
/************************************************************************/

CPLErr NITFDataset::ReadJPEGBlock(int iBlockX, int iBlockY)

{
    CPLErr eErr;

    /* -------------------------------------------------------------------- */
    /*      If this is our first request, do a scan for block boundaries.   */
    /* -------------------------------------------------------------------- */
    if (panJPEGBlockOffset == nullptr)
    {
        if (EQUAL(psImage->szIC, "M3"))
        {
            /* --------------------------------------------------------------------
             */
            /*      When a data mask subheader is present, we don't need to scan
             */
            /*      the whole file. We just use the psImage->panBlockStart table
             */
            /* --------------------------------------------------------------------
             */
            panJPEGBlockOffset = static_cast<vsi_l_offset *>(
                VSI_CALLOC_VERBOSE(sizeof(vsi_l_offset),
                                   static_cast<size_t>(psImage->nBlocksPerRow) *
                                       psImage->nBlocksPerColumn));
            if (panJPEGBlockOffset == nullptr)
            {
                return CE_Failure;
            }
            for (int i = 0;
                 i < psImage->nBlocksPerRow * psImage->nBlocksPerColumn; i++)
            {
                panJPEGBlockOffset[i] = psImage->panBlockStart[i];
                if (panJPEGBlockOffset[i] != static_cast<vsi_l_offset>(-1) &&
                    panJPEGBlockOffset[i] != UINT_MAX)
                {
                    vsi_l_offset nOffset = panJPEGBlockOffset[i];
                    bool bError = false;
                    nQLevel = ScanJPEGQLevel(&nOffset, &bError);
                    /* The beginning of the JPEG stream should be the offset */
                    /* from the panBlockStart table */
                    if (bError || nOffset != panJPEGBlockOffset[i])
                    {
                        CPLError(CE_Failure, CPLE_AppDefined,
                                 "JPEG block doesn't start at expected offset");
                        return CE_Failure;
                    }
                }
            }
        }
        else /* 'C3' case */
        {
            /* --------------------------------------------------------------------
             */
            /*      Scan through the whole image data stream identifying all */
            /*      block boundaries. */
            /* --------------------------------------------------------------------
             */
            eErr = ScanJPEGBlocks();
            if (eErr != CE_None)
                return eErr;
        }
    }

    /* -------------------------------------------------------------------- */
    /*    Allocate image data block (where the uncompressed image will go)  */
    /* -------------------------------------------------------------------- */
    if (pabyJPEGBlock == nullptr)
    {
        /* Allocate enough memory to hold 12bit JPEG data */
        pabyJPEGBlock = static_cast<GByte *>(VSI_CALLOC_VERBOSE(
            psImage->nBands, static_cast<size_t>(psImage->nBlockWidth) *
                                 psImage->nBlockHeight * 2));
        if (pabyJPEGBlock == nullptr)
        {
            return CE_Failure;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Read JPEG Chunk.                                                */
    /* -------------------------------------------------------------------- */
    const int iBlock = iBlockX + iBlockY * psImage->nBlocksPerRow;

    if (panJPEGBlockOffset[iBlock] == static_cast<vsi_l_offset>(-1) ||
        panJPEGBlockOffset[iBlock] == UINT_MAX)
    {
        memset(pabyJPEGBlock, 0,
               static_cast<size_t>(psImage->nBands) * psImage->nBlockWidth *
                   psImage->nBlockHeight * 2);
        return CE_None;
    }

    CPLString osFilename;
    osFilename.Printf("JPEG_SUBFILE:Q%d," CPL_FRMT_GUIB ",%d,%s", nQLevel,
                      panJPEGBlockOffset[iBlock], 0, osNITFFilename.c_str());

    GDALDataset *poDS =
        GDALDataset::Open(osFilename, GDAL_OF_RASTER | GDAL_OF_VERBOSE_ERROR);
    if (poDS == nullptr)
        return CE_Failure;

    if (poDS->GetRasterXSize() != psImage->nBlockWidth ||
        poDS->GetRasterYSize() != psImage->nBlockHeight)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "JPEG block %d not same size as NITF blocksize.", iBlock);
        delete poDS;
        return CE_Failure;
    }

    if (poDS->GetRasterCount() < psImage->nBands)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "JPEG block %d has not enough bands.", iBlock);
        delete poDS;
        return CE_Failure;
    }

    if (poDS->GetRasterBand(1)->GetRasterDataType() !=
        GetRasterBand(1)->GetRasterDataType())
    {
        CPLError(
            CE_Failure, CPLE_AppDefined,
            "JPEG block %d data type (%s) not consistent with band data type "
            "(%s).",
            iBlock,
            GDALGetDataTypeName(poDS->GetRasterBand(1)->GetRasterDataType()),
            GDALGetDataTypeName(GetRasterBand(1)->GetRasterDataType()));
        delete poDS;
        return CE_Failure;
    }

    int anBands[3] = {1, 2, 3};
    eErr = poDS->RasterIO(GF_Read, 0, 0, psImage->nBlockWidth,
                          psImage->nBlockHeight, pabyJPEGBlock,
                          psImage->nBlockWidth, psImage->nBlockHeight,
                          GetRasterBand(1)->GetRasterDataType(),
                          psImage->nBands, anBands, 0, 0, 0, nullptr);

    delete poDS;

    return eErr;
}

/************************************************************************/
/*                            GetFileList()                             */
/************************************************************************/

char **NITFDataset::GetFileList()

{
    char **papszFileList = GDALPamDataset::GetFileList();

    // Small optimization to avoid useless file probing.
    if (CSLCount(papszFileList) == 0)
        return papszFileList;

    /* -------------------------------------------------------------------- */
    /*      Check for .imd file.                                            */
    /* -------------------------------------------------------------------- */
    papszFileList = AddFile(papszFileList, "IMD", "imd");

    /* -------------------------------------------------------------------- */
    /*      Check for .rpb file.                                            */
    /* -------------------------------------------------------------------- */
    papszFileList = AddFile(papszFileList, "RPB", "rpb");

    if (!m_osRPCTXTFilename.empty())
        papszFileList = CSLAddString(papszFileList, m_osRPCTXTFilename);

    /* -------------------------------------------------------------------- */
    /*      Check for other files.                                          */
    /* -------------------------------------------------------------------- */
    papszFileList = AddFile(papszFileList, "ATT", "att");
    papszFileList = AddFile(papszFileList, "EPH", "eph");
    papszFileList = AddFile(papszFileList, "GEO", "geo");
    papszFileList = AddFile(papszFileList, "XML", "xml");

    return papszFileList;
}

/************************************************************************/
/*                              AddFile()                               */
/*                                                                      */
/*      Helper method for GetFileList()                                 */
/************************************************************************/
char **NITFDataset::AddFile(char **papszFileList, const char *EXTENSION,
                            const char *extension)
{
    VSIStatBufL sStatBuf;
    CPLString osTarget = CPLResetExtensionSafe(osNITFFilename, EXTENSION);
    if (oOvManager.GetSiblingFiles() != nullptr)
    {
        if (CSLFindStringCaseSensitive(oOvManager.GetSiblingFiles(),
                                       CPLGetFilename(osTarget)) >= 0)
            papszFileList = CSLAddString(papszFileList, osTarget);
        else
        {
            osTarget = CPLResetExtensionSafe(osNITFFilename, extension);
            if (CSLFindStringCaseSensitive(oOvManager.GetSiblingFiles(),
                                           CPLGetFilename(osTarget)) >= 0)
                papszFileList = CSLAddString(papszFileList, osTarget);
        }
    }
    else
    {
        if (VSIStatL(osTarget, &sStatBuf) == 0)
            papszFileList = CSLAddString(papszFileList, osTarget);
        else
        {
            osTarget = CPLResetExtensionSafe(osNITFFilename, extension);
            if (VSIStatL(osTarget, &sStatBuf) == 0)
                papszFileList = CSLAddString(papszFileList, osTarget);
        }
    }

    return papszFileList;
}

/************************************************************************/
/*                         GDALToNITFDataType()                         */
/************************************************************************/

static const char *GDALToNITFDataType(GDALDataType eType)

{
    const char *pszPVType = nullptr;

    switch (eType)
    {
        case GDT_UInt8:
        case GDT_UInt16:
        case GDT_UInt32:
            pszPVType = "INT";
            break;

        case GDT_Int16:
        case GDT_Int32:
            pszPVType = "SI";
            break;

        case GDT_Float32:
        case GDT_Float64:
            pszPVType = "R";
            break;

        case GDT_CInt16:
        case GDT_CInt32:
            CPLError(CE_Failure, CPLE_AppDefined,
                     "NITF format does not support complex integer data.");
            return nullptr;

        case GDT_CFloat32:
            pszPVType = "C";
            break;

        default:
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Unsupported raster pixel type (%s).",
                     GDALGetDataTypeName(eType));
            return nullptr;
    }

    return pszPVType;
}

/************************************************************************/
/*                          NITFJP2ECWOptions()                         */
/*                                                                      */
/*      Prepare JP2-in-NITF creation options based in part of the       */
/*      NITF creation options.                                          */
/************************************************************************/

static CPLStringList NITFJP2ECWOptions(const CPLStringList &aosOptionsIn)

{
    CPLStringList aoJP2ECWOptions;
    aoJP2ECWOptions.AddString("PROFILE=NPJE");
    aoJP2ECWOptions.AddString("CODESTREAM_ONLY=TRUE");

    for (int i = 0; i < aosOptionsIn.size(); ++i)
    {
        if (STARTS_WITH_CI(aosOptionsIn[i], "PROFILE="))
        {
            aoJP2ECWOptions.SetNameValue("PROFILE",
                                         aosOptionsIn[i] + strlen("PROFILE="));
        }
        else if (STARTS_WITH_CI(aosOptionsIn[i], "TARGET="))
            aoJP2ECWOptions.AddString(aosOptionsIn[i]);
    }

    return aoJP2ECWOptions;
}

/************************************************************************/
/*                           NITFJP2KAKOptions()                        */
/*                                                                      */
/*      Prepare JP2-in-NITF creation options based in part of the       */
/*      NITF creation options.                                          */
/************************************************************************/

static CPLStringList NITFJP2KAKOptions(const CPLStringList &aosOptionsIn,
                                       int nABPP)

{
    CPLStringList aoJP2KAKOptions;
    aoJP2KAKOptions.AddString("CODEC=J2K");

    for (int i = 0; i < aosOptionsIn.size(); ++i)
    {
        if (STARTS_WITH_CI(aosOptionsIn[i], "QUALITY=") ||
            STARTS_WITH_CI(aosOptionsIn[i], "BLOCKXSIZE=") ||
            STARTS_WITH_CI(aosOptionsIn[i], "BLOCKYSIZE=") ||
            STARTS_WITH_CI(aosOptionsIn[i], "LAYERS=") ||
            STARTS_WITH_CI(aosOptionsIn[i], "ROI="))
        {
            aoJP2KAKOptions.AddString(aosOptionsIn[i]);
        }
    }

    aoJP2KAKOptions.SetNameValue(GDALMD_NBITS, CPLSPrintf("%d", nABPP));

    return aoJP2KAKOptions;
}

/************************************************************************/
/*                      NITFJP2OPENJPEGOptions()                        */
/*                                                                      */
/*      Prepare JP2-in-NITF creation options based in part of the       */
/*      NITF creation options.                                          */
/************************************************************************/

static CPLStringList NITFJP2OPENJPEGOptions(GDALDriver *poJ2KDriver,
                                            const CPLStringList &aosOptionsIn,
                                            int nABPP)

{
    CPLStringList aoJP2OJPOptions;
    aoJP2OJPOptions.AddString("CODEC=J2K");

    const char *pszQuality = aosOptionsIn.FetchNameValue("QUALITY");
    double dfQuality = 0;
    if (pszQuality)
    {
        for (const char *pszVal :
             CPLStringList(CSLTokenizeString2(pszQuality, ",", 0)))
            dfQuality = std::max(dfQuality, CPLAtof(pszVal));
    }

    double dfTarget = CPLAtof(aosOptionsIn.FetchNameValueDef("TARGET", "0"));

    if (dfTarget > 0 && dfTarget < 100)
        dfQuality = 100. - dfTarget;

    for (int i = 0; i < aosOptionsIn.size(); ++i)
    {
        if (STARTS_WITH_CI(aosOptionsIn[i], "BLOCKXSIZE=") ||
            STARTS_WITH_CI(aosOptionsIn[i], "BLOCKYSIZE="))
        {
            aoJP2OJPOptions.AddString(aosOptionsIn[i]);
        }
    }

    // Set it now before the NPJE profiles have a chance to override it
    if (pszQuality)
    {
        aoJP2OJPOptions.SetNameValue("QUALITY", pszQuality);
    }

    const char *pszProfile = aosOptionsIn.FetchNameValueDef("PROFILE", "");
    if (STARTS_WITH_CI(pszProfile, "NPJE"))
    {
        // Follow STDI-0006 NCDRD "2.3 Data Compression - JPEG 2000" and
        // ISO/IEC BIIF Profile BPJ2K01.10
        // (https://nsgreg.nga.mil/doc/view?i=2031&month=3&day=22&year=2021),
        // for NPJE (Appendix D ) profile

        if (pszQuality && strchr(pszQuality, ','))
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "Only largest value of QUALITY used when PROFILE=%s "
                     "is specified",
                     pszProfile);
        }

        aoJP2OJPOptions.AddString("@BLOCKSIZE_STRICT=YES");

        // Empty PRECINCTS option to ask for no custom precincts
        aoJP2OJPOptions.AddString("PRECINCTS=");

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#endif
        // See Table 2.3-3 - Target Bit Rates for Each Tile in Panchromatic
        // Image Segments of STDI-0006
        std::vector<double> adfBPP = {
            0.03125, 0.0625, 0.125, 0.25, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0,
            1.1,     1.2,    1.3,   1.5,  1.7, 2.0, 2.3, 3.5, 3.9};
        if (STARTS_WITH_CI(pszProfile, "NPJE_NUMERICALLY_LOSSLESS"))
        {
            // given that we consider a compression ratio afterwards, we
            // arbitrarily consider a Byte datatype, and thus lossless quality
            // is achieved at worse with 8 bpp
            adfBPP.push_back(8.0);

            // Lossless 5x3 wavelet
            aoJP2OJPOptions.AddString("REVERSIBLE=YES");
        }
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

        std::string osQuality;
        for (double dfBPP : adfBPP)
        {
            if (!osQuality.empty())
                osQuality += ',';
            // the JP2OPENJPEG QUALITY setting is 100. / compression_ratio
            // and compression_ratio = 8 / bpp
            double dfLayerQuality = 100.0 / (8.0 / dfBPP);
            if (dfLayerQuality > dfQuality && dfQuality != 0.0)
            {
                osQuality += CPLSPrintf("%f", dfQuality);
                break;
            }
            osQuality += CPLSPrintf("%f", dfLayerQuality);
        }
        aoJP2OJPOptions.SetNameValue("QUALITY", osQuality.c_str());

        aoJP2OJPOptions.AddString("PROGRESSION=LRCP");

        // Disable MCT
        aoJP2OJPOptions.AddString("YCC=NO");

        // TLM option added in OpenJPEG 2.5
        if (strstr(poJ2KDriver->GetMetadataItem(GDAL_DMD_CREATIONOPTIONLIST),
                   "TLM") != nullptr)
        {
            aoJP2OJPOptions.AddString("PLT=YES");
            aoJP2OJPOptions.AddString("TLM=YES");
        }
        else
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "TLM option not available in JP2OPENJPEG driver. "
                     "Use OpenJPEG 2.5 or later");
        }

        aoJP2OJPOptions.AddString("RESOLUTIONS=6");
    }
    else if (EQUAL(pszProfile, "PROFILE_1"))
    {
        aoJP2OJPOptions.AddString("PROFILE=PROFILE_1");
    }
    else if (EQUAL(pszProfile, "PROFILE_2"))
    {
        aoJP2OJPOptions.AddString("PROFILE=UNRESTRICTED");
    }

    aoJP2OJPOptions.SetNameValue(GDALMD_NBITS, CPLSPrintf("%d", nABPP));

    return aoJP2OJPOptions;
}

/************************************************************************/
/*                NITFExtractTEXTAndCGMCreationOption()                 */
/************************************************************************/

static CPLStringList NITFExtractTEXTAndCGMCreationOption(
    GDALDataset *poSrcDS, CSLConstList papszOptions, CPLStringList &aosTextMD,
    CPLStringList &aosCgmMD)
{
    CPLStringList aosOptions(CSLDuplicate(papszOptions));

    /* -------------------------------------------------------------------- */
    /*      Prepare for text segments.                                      */
    /* -------------------------------------------------------------------- */
    aosTextMD = CSLFetchNameValueMultiple(papszOptions, "TEXT");
    // Notice: CSLFetchNameValueMultiple remove the leading "TEXT=" when
    // returning the list, which is what we want.

    // Use TEXT information from original image if no creation option is passed
    // in.
    if (poSrcDS != nullptr && aosTextMD.empty())
    {
        // Read CGM adata from original image, duplicate the list because
        // we frees papszCgmMD at end of the function.
        aosTextMD = CSLDuplicate(poSrcDS->GetMetadata("TEXT"));
    }

    int nNUMT = 0;
    for (int iOpt = 0; iOpt < aosTextMD.size(); iOpt++)
    {
        if (!STARTS_WITH_CI(aosTextMD[iOpt], "DATA_"))
            continue;

        nNUMT++;
    }

    if (nNUMT > 0)
    {
        aosOptions.SetNameValue("NUMT", std::to_string(nNUMT).c_str());
    }

    /* -------------------------------------------------------------------- */
    /*      Prepare for CGM segments.                                       */
    /* -------------------------------------------------------------------- */
    aosCgmMD = CSLFetchNameValueMultiple(papszOptions, "CGM");
    // Notice: CSLFetchNameValueMultiple remove the leading "CGM=" when
    // returning the list, which is what we want.

    // Use CGM information from original image if no creation option is passed
    // in.
    if (poSrcDS != nullptr && aosCgmMD.empty())
    {
        // Read CGM adata from original image, duplicate the list because
        // we frees papszCgmMD at end of the function.
        aosCgmMD = CSLDuplicate(poSrcDS->GetMetadata("CGM"));
    }

    // Set NUMS based on the number of segments
    const char *pszNUMS;  // graphic segment option string
    int nNUMS = 0;
    if (!aosCgmMD.empty())
    {
        pszNUMS = aosCgmMD.FetchNameValue("SEGMENT_COUNT");

        if (pszNUMS != nullptr)
        {
            nNUMS = atoi(pszNUMS);
        }
        aosOptions.SetNameValue("NUMS", std::to_string(nNUMS).c_str());
    }

    return aosOptions;
}

/************************************************************************/
/*                         NITFDatasetCreate()                          */
/************************************************************************/

GDALDataset *NITFDataset::NITFDatasetCreate(const char *pszFilename, int nXSize,
                                            int nYSize, int nBandsIn,
                                            GDALDataType eType,
                                            CSLConstList papszOptions)

{
    const char *pszPVType = GDALToNITFDataType(eType);
    if (pszPVType == nullptr)
        return nullptr;

    const char *pszProduct = CSLFetchNameValue(papszOptions, "PRODUCT_TYPE");
    if (pszProduct && EQUAL(pszProduct, "CADRG"))
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "CADRG creation only supported in CreateCopy()");
        return nullptr;
    }

    const char *pszIC = CSLFetchNameValue(papszOptions, "IC");

    /* -------------------------------------------------------------------- */
    /*      We disallow any IC value except NC when creating this way.      */
    /* -------------------------------------------------------------------- */
    GDALDriver *poJ2KDriver = nullptr;

    if (pszIC != nullptr && EQUAL(pszIC, "C8"))
    {
        bool bHasCreate = false;

        poJ2KDriver = GetGDALDriverManager()->GetDriverByName("JP2ECW");
        if (poJ2KDriver != nullptr)
            bHasCreate = poJ2KDriver->GetMetadataItem(GDAL_DCAP_CREATE,
                                                      nullptr) != nullptr;
        if (!bHasCreate)
        {
            CPLError(
                CE_Failure, CPLE_AppDefined,
                "Unable to create JPEG2000 encoded NITF files.  The\n"
                "JP2ECW driver is unavailable, or missing Create support.");
            return nullptr;
        }

        if (CPLTestBool(CSLFetchNameValueDef(papszOptions, "J2KLRA", "NO")))
        {
            CPLError(CE_Warning, CPLE_NotSupported,
                     "J2KLRA TRE can only be written in CreateCopy() mode, and "
                     "when using the JP2OPENJPEG driver in NPJE profiles");
        }
    }

    else if (pszIC != nullptr && !EQUAL(pszIC, "NC"))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Unsupported compression (IC=%s) used in direct\n"
                 "NITF File creation",
                 pszIC);
        return nullptr;
    }

    const char *const apszIgnoredOptions[] = {"SDE_TRE", "RPC00B", "RPCTXT",
                                              nullptr};
    for (int i = 0; apszIgnoredOptions[i] != nullptr; ++i)
    {
        if (CSLFetchNameValue(papszOptions, apszIgnoredOptions[i]))
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "%s creation option ignored by Create() method "
                     "(only valid in CreateCopy())",
                     apszIgnoredOptions[i]);
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Prepare for text and CGM segments.                              */
    /* -------------------------------------------------------------------- */
    CPLStringList aosTextMD, aosCgmMD;
    CPLStringList aosOptions(NITFExtractTEXTAndCGMCreationOption(
        nullptr, papszOptions, aosTextMD, aosCgmMD));

    const char *pszBlockSize = aosOptions.FetchNameValue("BLOCKSIZE");
    if (pszBlockSize != nullptr &&
        aosOptions.FetchNameValue("BLOCKXSIZE") == nullptr)
    {
        aosOptions.SetNameValue("BLOCKXSIZE", pszBlockSize);
    }
    if (pszBlockSize != nullptr &&
        aosOptions.FetchNameValue("BLOCKYSIZE") == nullptr)
    {
        aosOptions.SetNameValue("BLOCKYSIZE", pszBlockSize);
    }

    if (const char *pszNBITS = aosOptions.FetchNameValue(GDALMD_NBITS))
    {
        aosOptions.SetNameValue("ABPP", pszNBITS);
    }

    /* -------------------------------------------------------------------- */
    /*      Create the file.                                                */
    /* -------------------------------------------------------------------- */

    int nIMIndex = 0;
    int nImageCount = 0;
    vsi_l_offset nImageOffset = 0;
    vsi_l_offset nICOffset = 0;
    if (!NITFCreateEx(pszFilename, nXSize, nYSize, nBandsIn,
                      GDALGetDataTypeSizeBits(eType), pszPVType,
                      aosOptions.List(), &nIMIndex, &nImageCount, &nImageOffset,
                      &nICOffset, nullptr))
    {
        return nullptr;
    }

    /* -------------------------------------------------------------------- */
    /*      Various special hacks related to JPEG2000 encoded files.        */
    /* -------------------------------------------------------------------- */
    GDALDataset *poWritableJ2KDataset = nullptr;
    if (poJ2KDriver)
    {
        CPLString osDSName;

        osDSName.Printf("/vsisubfile/" CPL_FRMT_GUIB "_%d,%s",
                        static_cast<GUIntBig>(nImageOffset), -1, pszFilename);

        poWritableJ2KDataset =
            poJ2KDriver->Create(osDSName, nXSize, nYSize, nBandsIn, eType,
                                NITFJP2ECWOptions(aosOptions).List());

        if (poWritableJ2KDataset == nullptr)
        {
            return nullptr;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Open the dataset in update mode.                                */
    /* -------------------------------------------------------------------- */
    GDALOpenInfo oOpenInfo(pszFilename, GA_Update);
    NITFDataset *poDS = NITFDataset::OpenInternal(
        &oOpenInfo, poWritableJ2KDataset, true, nIMIndex);
    if (poDS)
    {
        poDS->m_nImageOffset = nImageOffset;
        poDS->m_nIMIndex = nIMIndex;
        poDS->m_nImageCount = nImageCount;
        poDS->m_nICOffset = nICOffset;
        poDS->papszTextMDToWrite = aosTextMD.StealList();
        poDS->papszCgmMDToWrite = aosCgmMD.StealList();
        poDS->aosCreationOptions.Assign(CSLDuplicate(papszOptions), true);
    }
    return poDS;
}

/************************************************************************/
/*                           NITFCreateCopy()                           */
/************************************************************************/

GDALDataset *NITFDataset::NITFCreateCopy(const char *pszFilename,
                                         GDALDataset *poSrcDS, int bStrict,
                                         CSLConstList papszOptions,
                                         GDALProgressFunc pfnProgress,
                                         void *pProgressData)
{
    CADRGCreateCopyContext copyContext;
    return CreateCopy(pszFilename, poSrcDS, bStrict, papszOptions, pfnProgress,
                      pProgressData, /* nRecLevel = */ 0, &copyContext)
        .release();
}

/************************************************************************/
/*                      NITFDataset::CreateCopy()                       */
/************************************************************************/

std::unique_ptr<GDALDataset>
NITFDataset::CreateCopy(const char *pszFilename, GDALDataset *poSrcDS,
                        int bStrict, CSLConstList papszOptions,
                        GDALProgressFunc pfnProgress, void *pProgressData,
                        int nRecLevel, CADRGCreateCopyContext *copyContext)

{
    if (nRecLevel == 3)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "NITFDataset::CreateCopy(): programming error: too deep "
                 "recursion");
        return nullptr;
    }

    int nBands = poSrcDS->GetRasterCount();
    if (nBands == 0)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "Unable to export files with zero bands.");
        return nullptr;
    }

    GDALRasterBand *poBand1 = poSrcDS->GetRasterBand(1);
    if (poBand1 == nullptr)
    {
        return nullptr;
    }

    const char *pszProductType =
        CSLFetchNameValue(papszOptions, "PRODUCT_TYPE");
    const bool bIsCADRG = (pszProductType && EQUAL(pszProductType, "CADRG"));

    /* -------------------------------------------------------------------- */
    /*      Only allow supported compression values.                        */
    /* -------------------------------------------------------------------- */
    bool bJPEG2000 = false;
    bool bJPEG = false;
    GDALDriver *poJ2KDriver = nullptr;
    const char *pszJPEG2000_DRIVER =
        CSLFetchNameValue(papszOptions, "JPEG2000_DRIVER");
    if (pszJPEG2000_DRIVER != nullptr)
        poJ2KDriver =
            GetGDALDriverManager()->GetDriverByName(pszJPEG2000_DRIVER);

    const char *pszIC = CSLFetchNameValue(papszOptions, "IC");
    if (pszIC != nullptr)
    {
        if (bIsCADRG)
        {
            if (!EQUAL(pszIC, "C4"))
            {
                CPLError(CE_Failure, CPLE_NotSupported,
                         "CADRG only supports IC=C4");
                return nullptr;
            }
        }
        else if (EQUAL(pszIC, "C4"))
        {
            CPLError(CE_Failure, CPLE_NotSupported,
                     "IC=C4 only supported for PRODUCT_TYPE=CADRG");
            return nullptr;
        }

        else if (EQUAL(pszIC, "NC"))
            /* ok */;
        else if (EQUAL(pszIC, "C8"))
        {
            if (pszJPEG2000_DRIVER == nullptr)
            {
                poJ2KDriver = GetGDALDriverManager()->GetDriverByName("JP2ECW");
                if (poJ2KDriver == nullptr ||
                    poJ2KDriver->GetMetadataItem(GDAL_DCAP_CREATECOPY,
                                                 nullptr) == nullptr)
                {
                    /* Try with  JP2KAK as an alternate driver */
                    poJ2KDriver =
                        GetGDALDriverManager()->GetDriverByName("JP2KAK");
                }
                if (poJ2KDriver == nullptr)
                {
                    /* Try with JP2OPENJPEG as an alternate driver */
                    poJ2KDriver =
                        GetGDALDriverManager()->GetDriverByName("JP2OPENJPEG");
                }
            }
            if (poJ2KDriver == nullptr)
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Unable to write JPEG2000 compressed NITF file.\n"
                         "No 'subfile' JPEG2000 write supporting drivers are\n"
                         "configured.");
                return nullptr;
            }

            if (CPLTestBool(CSLFetchNameValueDef(papszOptions, "J2KLRA", "NO")))
            {
                if (!EQUAL(poJ2KDriver->GetDescription(), "JP2OPENJPEG"))
                {
                    CPLError(
                        CE_Warning, CPLE_NotSupported,
                        "J2KLRA TRE can only be written "
                        "when using the JP2OPENJPEG driver in NPJE profiles");
                }
                else if (!STARTS_WITH_CI(
                             CSLFetchNameValueDef(papszOptions, "PROFILE", ""),
                             "NPJE"))
                {
                    CPLError(CE_Warning, CPLE_NotSupported,
                             "J2KLRA TRE can only be written in NPJE profiles");
                }
            }
            bJPEG2000 = TRUE;
        }
        else if (EQUAL(pszIC, "C3") || EQUAL(pszIC, "M3"))
        {
            bJPEG = TRUE;
#ifndef JPEG_SUPPORTED
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Unable to write JPEG compressed NITF file.\n"
                     "Libjpeg is not configured into build.");
            return nullptr;
#endif
        }
        else
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Only IC=NC (uncompressed), IC=C3/M3 (JPEG) and IC=C8 "
                     "(JPEG2000)\n"
                     "allowed with NITF CreateCopy method.");
            return nullptr;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Get the data type.  Complex integers isn't supported by         */
    /*      NITF, so map that to complex float if we aren't in strict       */
    /*      mode.                                                           */
    /* -------------------------------------------------------------------- */
    GDALDataType eType = poBand1->GetRasterDataType();
    if (!bStrict && (eType == GDT_CInt16 || eType == GDT_CInt32))
        eType = GDT_CFloat32;

    /* -------------------------------------------------------------------- */
    /*      CADRG related checks and pre-processing                         */
    /* -------------------------------------------------------------------- */
    if (bIsCADRG)
    {
        auto ret =
            CADRGCreateCopy(pszFilename, poSrcDS, bStrict, papszOptions,
                            pfnProgress, pProgressData, nRecLevel, copyContext);
        if (std::holds_alternative<std::unique_ptr<GDALDataset>>(ret))
        {
            return std::move(std::get<std::unique_ptr<GDALDataset>>(ret));
        }
        CPLAssert(std::holds_alternative<bool>(ret));
        const bool bGoOn = std::get<bool>(ret);
        if (!bGoOn)
        {
            return nullptr;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Prepare for text and CGM segments.                              */
    /* -------------------------------------------------------------------- */
    CPLStringList aosTextMD, aosCgmMD;
    CPLStringList aosOptions(NITFExtractTEXTAndCGMCreationOption(
        poSrcDS, papszOptions, aosTextMD, aosCgmMD));

    const char *pszBlockSize = aosOptions.FetchNameValue("BLOCKSIZE");
    if (bIsCADRG)
    {
        if (pszBlockSize && atoi(pszBlockSize) != 256)
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "CADRG only supports BLOCKSIZE=256");
            return nullptr;
        }
        else
        {
            pszBlockSize = "256";
        }
    }
    if (pszBlockSize != nullptr &&
        aosOptions.FetchNameValue("BLOCKXSIZE") == nullptr)
    {
        aosOptions.SetNameValue("BLOCKXSIZE", pszBlockSize);
    }
    if (pszBlockSize != nullptr &&
        aosOptions.FetchNameValue("BLOCKYSIZE") == nullptr)
    {
        aosOptions.SetNameValue("BLOCKYSIZE", pszBlockSize);
    }

    /* -------------------------------------------------------------------- */
    /*      Copy over other source metadata items as creation options       */
    /*      that seem useful, unless they are already set as creation       */
    /*      options.                                                        */
    /* -------------------------------------------------------------------- */
    const bool bUseSrcNITFMetadata =
        CPLFetchBool(papszOptions, "USE_SRC_NITF_METADATA", true);
    CSLConstList papszSrcMD = poSrcDS->GetMetadata();

    for (int iMD = 0; bUseSrcNITFMetadata && papszSrcMD && papszSrcMD[iMD];
         iMD++)
    {
        bool bPreserveSrcMDAsCreationOption = false;
        if (STARTS_WITH_CI(papszSrcMD[iMD], "NITF_BLOCKA"))
        {
            bPreserveSrcMDAsCreationOption =
                CSLPartialFindString(papszOptions, "BLOCKA_") < 0 &&
                CSLPartialFindString(papszOptions, "TRE=BLOCKA=") < 0;
        }
        else if (STARTS_WITH_CI(papszSrcMD[iMD], "NITF_FHDR"))
        {
            bPreserveSrcMDAsCreationOption =
                CSLFetchNameValue(papszOptions, "FHDR") == nullptr;
        }
        if (bPreserveSrcMDAsCreationOption)
        {
            char *pszName = nullptr;
            const char *pszValue = CPLParseNameValue(papszSrcMD[iMD], &pszName);
            if (pszName && aosOptions.FetchNameValue(pszName + 5) == nullptr)
            {
                aosOptions.SetNameValue(pszName + 5, pszValue);
            }
            CPLFree(pszName);
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Copy TRE definitions as creation options, unless they are       */
    /*      already set as creation options.                                */
    /* -------------------------------------------------------------------- */
    papszSrcMD = poSrcDS->GetMetadata("TRE");

    for (int iMD = 0; bUseSrcNITFMetadata && papszSrcMD && papszSrcMD[iMD];
         iMD++)
    {
        CPLString osTRE;

        if (STARTS_WITH_CI(papszSrcMD[iMD], "RPFHDR") ||
            STARTS_WITH_CI(papszSrcMD[iMD], "RPFIMG") ||
            STARTS_WITH_CI(papszSrcMD[iMD], "RPFDES"))
        {
            /* Do not copy RPF TRE. They contain absolute offsets */
            /* No chance that they make sense in the new NITF file */
            continue;
        }
        if (STARTS_WITH_CI(papszSrcMD[iMD], "BLOCKA") &&
            CSLPartialFindString(papszOptions, "BLOCKA_") >= 0)
        {
            /* Do not copy BLOCKA TRE if there are BLOCKA_ creation options */
            continue;
        }

        osTRE = "TRE=";
        osTRE += papszSrcMD[iMD];

        char *pszName = nullptr;
        CPLParseNameValue(papszSrcMD[iMD], &pszName);
        if (pszName != nullptr &&
            CSLPartialFindString(papszOptions, CPLSPrintf("TRE=%s", pszName)) <
                0)
        {
            aosOptions.AddString(osTRE);
        }
        CPLFree(pszName);
    }

    /* -------------------------------------------------------------------- */
    /*      Set if we can set IREP.                                         */
    /* -------------------------------------------------------------------- */
    if (aosOptions.FetchNameValue("IREP") == nullptr)
    {
        if (((poSrcDS->GetRasterCount() == 3 && bJPEG) ||
             (poSrcDS->GetRasterCount() >= 3 && !bJPEG)) &&
            poSrcDS->GetRasterBand(1)->GetColorInterpretation() ==
                GCI_RedBand &&
            poSrcDS->GetRasterBand(2)->GetColorInterpretation() ==
                GCI_GreenBand &&
            poSrcDS->GetRasterBand(3)->GetColorInterpretation() == GCI_BlueBand)
        {
            if (bJPEG)
                aosOptions.SetNameValue("IREP", "YCbCr601");
            else
                aosOptions.SetNameValue("IREP", "RGB");
        }
        else if (poSrcDS->GetRasterCount() >= 3 && !bJPEG &&
                 poSrcDS->GetRasterBand(1)->GetColorInterpretation() ==
                     GCI_BlueBand &&
                 poSrcDS->GetRasterBand(2)->GetColorInterpretation() ==
                     GCI_GreenBand &&
                 poSrcDS->GetRasterBand(3)->GetColorInterpretation() ==
                     GCI_RedBand &&
                 aosOptions.FetchNameValue("IREPBAND") == nullptr)
        {
            aosOptions.SetNameValue("IREP", "MULTI");
            std::string osIREPBAND = "B,G,R";
            for (int i = 4; i <= poSrcDS->GetRasterCount(); ++i)
                osIREPBAND += ",M";
            aosOptions.SetNameValue("IREPBAND", osIREPBAND.c_str());
        }
        else if (poSrcDS->GetRasterCount() == 1 && eType == GDT_UInt8 &&
                 poBand1->GetColorTable() != nullptr)
        {
            aosOptions.SetNameValue("IREP", "RGB/LUT");
            aosOptions.SetNameValue(
                "LUT_SIZE",
                CPLString().Printf(
                    "%d", poBand1->GetColorTable()->GetColorEntryCount()));
        }
        else if (GDALDataTypeIsComplex(eType))
            aosOptions.SetNameValue("IREP", "NODISPLY");

        else
            aosOptions.SetNameValue("IREP", "MONO");
    }

    /* -------------------------------------------------------------------- */
    /*      Do we have lat/long georeferencing information?                 */
    /* -------------------------------------------------------------------- */
    GDALGeoTransform gt;
    bool bWriteGeoTransform = false;
    bool bWriteGCPs = false;
    int nZone = 0;

    int nGCIFFlags = GCIF_PAM_DEFAULT;
    double dfIGEOLOULX = 0;
    double dfIGEOLOULY = 0;
    double dfIGEOLOURX = 0;
    double dfIGEOLOURY = 0;
    double dfIGEOLOLRX = 0;
    double dfIGEOLOLRY = 0;
    double dfIGEOLOLLX = 0;
    double dfIGEOLOLLY = 0;
    bool bManualWriteOfIGEOLO = false;

    const OGRSpatialReference *poSrcSRS = poSrcDS->GetSpatialRef();
    if (!poSrcSRS)
        poSrcSRS = poSrcDS->GetGCPSpatialRef();
    if (poSrcSRS)
    {
        OGRSpatialReference oSRS_WGS84;
        oSRS_WGS84.SetWellKnownGeogCS("WGS84");
        oSRS_WGS84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

        const bool bIsCADRGPolarAzimuthalEquidistant =
            bIsCADRG && poSrcSRS->IsProjected() &&
            EQUAL(poSrcSRS->GetAttrValue("PROJECTION"),
                  SRS_PT_AZIMUTHAL_EQUIDISTANT) &&
            poSrcSRS->GetSemiMajor() == SRS_WGS84_SEMIMAJOR &&
            poSrcSRS->GetInvFlattening() == 0.0 &&
            poSrcSRS->GetPrimeMeridian() == 0.0 &&
            poSrcSRS->GetProjParm(SRS_PP_LONGITUDE_OF_CENTER) == 0.0 &&
            std::fabs(poSrcSRS->GetProjParm(SRS_PP_LATITUDE_OF_CENTER)) == 90.0;
        if (bIsCADRG && !poSrcSRS->IsGeographic() &&
            !bIsCADRGPolarAzimuthalEquidistant)
        {
            CPLError(CE_Failure, CPLE_NotSupported,
                     "CADRG only support geographic CRS or polar azimuthal "
                     "equidistant");
            return nullptr;
        }

        if (!bIsCADRGPolarAzimuthalEquidistant)
        {
            /* NITF is only WGS84 */
            if (!poSrcSRS->IsSameGeogCS(&oSRS_WGS84))
            {
                CPLError((bStrict) ? CE_Failure : CE_Warning, CPLE_NotSupported,
                         "NITF only supports WGS84 geographic and UTM "
                         "projections.");
                if (bStrict)
                {
                    return nullptr;
                }
            }
        }

        const char *pszICORDS = aosOptions.FetchNameValue("ICORDS");

        /* --------------------------------------------------------------------
         */
        /*      Should we write DIGEST Spatial Data Extension TRE ? */
        /* --------------------------------------------------------------------
         */
        const char *pszSDE_TRE = aosOptions.FetchNameValue("SDE_TRE");
        const bool bSDE_TRE = pszSDE_TRE && CPLTestBool(pszSDE_TRE);
        if (bSDE_TRE)
        {
            if (poSrcSRS->IsGeographic() &&
                poSrcSRS->GetPrimeMeridian() == 0.0 &&
                poSrcDS->GetGeoTransform(gt) == CE_None && gt.xrot == 0.0 &&
                gt.yrot == 0.0 && gt.yscale < 0.0)
            {
                /* Override ICORDS to G if necessary */
                if (pszICORDS != nullptr && EQUAL(pszICORDS, "D"))
                {
                    aosOptions.SetNameValue("ICORDS", "G");
                    CPLError(CE_Warning, CPLE_AppDefined,
                             "Forcing ICORDS=G when writing GEOLOB");
                }
                else
                {
                    /* Code a bit below will complain with other ICORDS value */
                }

                if (CSLPartialFindString(aosOptions.List(), "TRE=GEOLOB=") !=
                    -1)
                {
                    CPLDebug("NITF", "GEOLOB TRE was explicitly defined "
                                     "before.  Overriding it with current "
                                     "georeferencing info.");
                }

                /* Structure of SDE TRE documented here */
                // http://www.gwg.nga.mil/ntb/baseline/docs/digest/part2_annex_d.pdf

                /* --------------------------------------------------------------------
                 */
                /*      Write GEOLOB TRE */
                /* --------------------------------------------------------------------
                 */
                // Extra (useless) bytes to avoid CLang 18 erroneous -Wformat-truncation
                constexpr int MARGIN_FOR_CLANG_18 = 2;
                char szGEOLOB[48 + 1 + MARGIN_FOR_CLANG_18];
                const double dfARV = 360.0 / gt.xscale;
                const double dfBRV = 360.0 / -gt.yscale;
                const double dfLSO = gt.xorig;
                const double dfPSO = gt.yorig;
                CPLsnprintf(szGEOLOB, sizeof(szGEOLOB),
                            "%09d%09d%#+015.10f%#+015.10f",
                            static_cast<int>(dfARV + 0.5),
                            static_cast<int>(dfBRV + 0.5), dfLSO, dfPSO);

                CPLString osGEOLOB("TRE=GEOLOB=");
                osGEOLOB += szGEOLOB;
                aosOptions.AddString(osGEOLOB);

                /* --------------------------------------------------------------------
                 */
                /*      Write GEOPSB TRE if not already explicitly provided */
                /* --------------------------------------------------------------------
                 */
                if (CSLPartialFindString(aosOptions.List(),
                                         "FILE_TRE=GEOPSB=") == -1 &&
                    CSLPartialFindString(aosOptions.List(), "TRE=GEOPSB=") ==
                        -1)
                {
                    char szGEOPSB[443 + 1];
                    memset(szGEOPSB, ' ', 443);
                    szGEOPSB[443] = 0;
#define WRITE_STR_NOSZ(dst, src) memcpy(dst, src, strlen(src))
                    char *pszGEOPSB = szGEOPSB;
                    WRITE_STR_NOSZ(pszGEOPSB, "GEO");
                    pszGEOPSB += 3;
                    WRITE_STR_NOSZ(pszGEOPSB, "DEG");
                    pszGEOPSB += 3;
                    WRITE_STR_NOSZ(pszGEOPSB, "World Geodetic System 1984");
                    pszGEOPSB += 80;
                    WRITE_STR_NOSZ(pszGEOPSB, "WGE");
                    pszGEOPSB += 4;
                    WRITE_STR_NOSZ(pszGEOPSB, "World Geodetic System 1984");
                    pszGEOPSB += 80;
                    WRITE_STR_NOSZ(pszGEOPSB, "WE");
                    pszGEOPSB += 3;
                    WRITE_STR_NOSZ(pszGEOPSB, "Geodetic");
                    pszGEOPSB += 80; /* DVR */
                    WRITE_STR_NOSZ(pszGEOPSB, "GEOD");
                    pszGEOPSB += 4; /* VDCDVR */
                    WRITE_STR_NOSZ(pszGEOPSB, "Mean Sea");
                    pszGEOPSB += 80; /* SDA */
                    WRITE_STR_NOSZ(pszGEOPSB, "MSL");
                    pszGEOPSB += 4; /* VDCSDA */
                    WRITE_STR_NOSZ(pszGEOPSB, "000000000000000");
                    pszGEOPSB += 15; /* ZOR */
                    pszGEOPSB += 3;  /* GRD */
                    pszGEOPSB += 80; /* GRN */
                    WRITE_STR_NOSZ(pszGEOPSB, "0000");
                    pszGEOPSB += 4; /* ZNA */
                    CPL_IGNORE_RET_VAL(pszGEOPSB);
                    CPLAssert(pszGEOPSB == szGEOPSB + 443);

                    CPLString osGEOPSB("FILE_TRE=GEOPSB=");
                    osGEOPSB += szGEOPSB;
                    aosOptions.AddString(osGEOPSB);
                }
                else
                {
                    CPLDebug("NITF", "GEOPSB TRE was explicitly defined "
                                     "before. Keeping it.");
                }
            }
            else
            {
                CPLError((bStrict) ? CE_Failure : CE_Warning, CPLE_NotSupported,
                         "Georeferencing info isn't compatible with writing a "
                         "GEOLOB TRE (only geographic SRS handled for now)");
                if (bStrict)
                {
                    return nullptr;
                }
            }
        }

        bWriteGeoTransform = (poSrcDS->GetGeoTransform(gt) == CE_None);
        bWriteGCPs = (!bWriteGeoTransform && poSrcDS->GetGCPCount() == 4);

        int bNorth;
        const bool bHasIGEOLO = aosOptions.FetchNameValue("IGEOLO") != nullptr;
        if (bHasIGEOLO && pszICORDS == nullptr)
        {
            CPLError((bStrict) ? CE_Failure : CE_Warning, CPLE_AppDefined,
                     "IGEOLO specified, but ICORDS not.%s",
                     bStrict ? "" : " Ignoring IGEOLO");
            if (bStrict)
            {
                return nullptr;
            }
        }

        if (aosOptions.FetchNameValue("IGEOLO") != nullptr &&
            pszICORDS != nullptr)
        {
            // if both IGEOLO and ICORDS are specified, do not try to write
            // computed values

            bWriteGeoTransform = false;
            bWriteGCPs = false;
            nGCIFFlags &= ~GCIF_PROJECTION;
            nGCIFFlags &= ~GCIF_GEOTRANSFORM;
        }
        else if (poSrcSRS->IsGeographic() &&
                 poSrcSRS->GetPrimeMeridian() == 0.0)
        {
            if (pszICORDS == nullptr)
            {
                aosOptions.SetNameValue("ICORDS", "G");
            }
            else if (EQUAL(pszICORDS, "G") || EQUAL(pszICORDS, "D"))
            {
                /* Do nothing */
            }
            else
            {
                CPLError((bStrict) ? CE_Failure : CE_Warning, CPLE_NotSupported,
                         "Inconsistent ICORDS value with SRS : %s%s.\n",
                         pszICORDS,
                         (!bStrict) ? ". Setting it to G instead" : "");
                if (bStrict)
                {
                    return nullptr;
                }
                aosOptions.SetNameValue("ICORDS", "G");
            }
        }

        else if (poSrcSRS->GetUTMZone(&bNorth) > 0)
        {
            const char *pszComputedICORDS = bNorth ? "N" : "S";
            nZone = poSrcSRS->GetUTMZone(nullptr);
            if (pszICORDS == nullptr)
            {
                aosOptions.SetNameValue("ICORDS", pszComputedICORDS);
            }
            else if (EQUAL(pszICORDS, pszComputedICORDS))
            {
                // ok
            }
            else if ((EQUAL(pszICORDS, "G") || EQUAL(pszICORDS, "D")) &&
                     bWriteGeoTransform)
            {
                // Reproject UTM corner coordinates to geographic.
                // This can be used when there is no way to write an
                // equatorial image whose one of the northing value is below
                // -1e6

                const int nXSize = poSrcDS->GetRasterXSize();
                const int nYSize = poSrcDS->GetRasterYSize();

                dfIGEOLOULX = gt.xorig + 0.5 * gt.xscale + 0.5 * gt.xrot;
                dfIGEOLOULY = gt.yorig + 0.5 * gt.yrot + 0.5 * gt.yscale;
                dfIGEOLOURX = dfIGEOLOULX + gt.xscale * (nXSize - 1);
                dfIGEOLOURY = dfIGEOLOULY + gt.yrot * (nXSize - 1);
                dfIGEOLOLRX = dfIGEOLOULX + gt.xscale * (nXSize - 1) +
                              gt.xrot * (nYSize - 1);
                dfIGEOLOLRY = dfIGEOLOULY + gt.yrot * (nXSize - 1) +
                              gt.yscale * (nYSize - 1);
                dfIGEOLOLLX = dfIGEOLOULX + gt.xrot * (nYSize - 1);
                dfIGEOLOLLY = dfIGEOLOULY + gt.yscale * (nYSize - 1);

                auto poCT = std::unique_ptr<OGRCoordinateTransformation>(
                    OGRCreateCoordinateTransformation(poSrcSRS, &oSRS_WGS84));
                if (poCT && poCT->Transform(1, &dfIGEOLOULX, &dfIGEOLOULY) &&
                    poCT->Transform(1, &dfIGEOLOURX, &dfIGEOLOURY) &&
                    poCT->Transform(1, &dfIGEOLOLRX, &dfIGEOLOLRY) &&
                    poCT->Transform(1, &dfIGEOLOLLX, &dfIGEOLOLLY))
                {
                    nZone = 0;
                    bWriteGeoTransform = false;
                    bManualWriteOfIGEOLO = true;
                    nGCIFFlags &= ~GCIF_PROJECTION;
                    nGCIFFlags &= ~GCIF_GEOTRANSFORM;
                }
                else
                {
                    CPLError(
                        CE_Failure, CPLE_AppDefined,
                        "Cannot reproject UTM coordinates to geographic ones");
                    return nullptr;
                }
            }
            else
            {
                CPLError((bStrict) ? CE_Failure : CE_Warning, CPLE_NotSupported,
                         "Inconsistent ICORDS value with SRS : %s.", pszICORDS);
                if (bStrict)
                {
                    return nullptr;
                }
            }
        }
        else if (bIsCADRGPolarAzimuthalEquidistant)
        {
            OGREnvelope sExtent;
            poSrcDS->GetExtent(&sExtent);

            aosOptions.SetNameValue("ICORDS", "G");
            dfIGEOLOULX = sExtent.MinX;
            dfIGEOLOULY = sExtent.MaxY;
            dfIGEOLOURX = sExtent.MaxX;
            dfIGEOLOURY = sExtent.MaxY;
            dfIGEOLOLLX = sExtent.MinX;
            dfIGEOLOLLY = sExtent.MinY;
            dfIGEOLOLRX = sExtent.MaxX;
            dfIGEOLOLRY = sExtent.MinY;
            auto poCT = std::unique_ptr<OGRCoordinateTransformation>(
                OGRCreateCoordinateTransformation(poSrcSRS, &oSRS_WGS84));
            if (poCT && poCT->Transform(1, &dfIGEOLOULX, &dfIGEOLOULY) &&
                poCT->Transform(1, &dfIGEOLOURX, &dfIGEOLOURY) &&
                poCT->Transform(1, &dfIGEOLOLRX, &dfIGEOLOLRY) &&
                poCT->Transform(1, &dfIGEOLOLLX, &dfIGEOLOLLY))
            {
                nZone = 0;
                bWriteGeoTransform = false;
                bManualWriteOfIGEOLO = true;
                nGCIFFlags &= ~GCIF_PROJECTION;
                nGCIFFlags &= ~GCIF_GEOTRANSFORM;
            }
            else
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Cannot reproject azimuthal equidistant coordinates "
                         "to geographic ones");
                return nullptr;
            }
        }
        else
        {
            CPLError(
                (bStrict) ? CE_Failure : CE_Warning, CPLE_NotSupported,
                "NITF only supports WGS84 geographic and UTM projections.");
            if (bStrict)
            {
                return nullptr;
            }
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Do we have RPC information?                                     */
    /* -------------------------------------------------------------------- */
    if (!bUseSrcNITFMetadata)
        nGCIFFlags &= ~GCIF_METADATA;

    CSLConstList papszRPC = poSrcDS->GetMetadata(GDAL_MDD_RPC);
    if (papszRPC != nullptr && bUseSrcNITFMetadata &&
        CPLFetchBool(aosOptions.List(), "RPC00B", true))
    {
        if (CSLPartialFindString(aosOptions.List(), "TRE=RPC00B=") >= 0)
        {
            CPLDebug("NITF",
                     "Both TRE=RPC00B and RPC metadata are available. "
                     "Ignoring RPC metadata and re-using source TRE=RPC00B");
        }
        else
        {
            int bPrecisionLoss = FALSE;
            char *pszRPC =
                NITFFormatRPC00BFromMetadata(papszRPC, &bPrecisionLoss);
            if (pszRPC == nullptr)
            {
                CPLError(
                    (bStrict) ? CE_Failure : CE_Warning, CPLE_NotSupported,
                    "Cannot format a valid RPC00B TRE from the RPC metadata");
                if (bStrict)
                {
                    return nullptr;
                }
            }
            else
            {
                CPLString osRPC00B("TRE=RPC00B=");
                osRPC00B += pszRPC;
                aosOptions.AddString(osRPC00B);

                // If no precision loss occurred during RPC conversion, then
                // we can suppress it from PAM
                if (!bPrecisionLoss)
                    nGCIFFlags &= ~GCIF_METADATA;
            }
            CPLFree(pszRPC);
        }
    }
    else if (!CPLFetchBool(aosOptions.List(), "RPC00B", true))
    {
        int nIdx = CSLPartialFindString(aosOptions.List(), "TRE=RPC00B=");
        if (nIdx >= 0)
        {
            aosOptions =
                CSLRemoveStrings(aosOptions.StealList(), nIdx, 1, nullptr);
        }
    }

    if (papszRPC != nullptr && CPLFetchBool(aosOptions.List(), "RPCTXT", false))
    {
        GDALWriteRPCTXTFile(pszFilename, papszRPC);
    }

    /* -------------------------------------------------------------------- */
    /*      Create the output file.                                         */
    /* -------------------------------------------------------------------- */
    const int nXSize = poSrcDS->GetRasterXSize();
    const int nYSize = poSrcDS->GetRasterYSize();
    const char *pszPVType = GDALToNITFDataType(eType);

    if (pszPVType == nullptr)
    {
        return nullptr;
    }

    int nABPP = GDALGetDataTypeSizeBits(eType);
    if (const char *pszABPP = aosOptions.FetchNameValue("ABPP"))
    {
        nABPP = atoi(pszABPP);
    }
    else if (const char *pszNBITS = aosOptions.FetchNameValueDef(
                 GDALMD_NBITS, poBand1->GetMetadataItem(
                                   GDALMD_NBITS, GDAL_MDD_IMAGE_STRUCTURE)))
    {
        aosOptions.SetNameValue("ABPP", pszNBITS);
        nABPP = atoi(pszNBITS);
    }

    if (poJ2KDriver != nullptr &&
        EQUAL(poJ2KDriver->GetDescription(), "JP2ECW"))
    {
        if (STARTS_WITH_CI(aosOptions.FetchNameValueDef("PROFILE", "NPJE"),
                           "NPJE") &&
            (nXSize >= 1024 || nYSize >= 1024))
        {
            int nBlockXSize =
                atoi(aosOptions.FetchNameValueDef("BLOCKXSIZE", "0"));
            int nBlockYSize =
                atoi(aosOptions.FetchNameValueDef("BLOCKYSIZE", "0"));
            if (nBlockXSize > 0 && nBlockXSize != 1024)
            {
                CPLError(CE_Warning, CPLE_AppDefined,
                         "BLOCKXSIZE != 1024 inconsistent with PROFILE=NPJE");
            }
            if (nBlockYSize > 0 && nBlockYSize != 1024)
            {
                CPLError(CE_Warning, CPLE_AppDefined,
                         "BLOCKYSIZE != 1024 inconsistent with PROFILE=NPJE");
            }
            if (nBlockXSize == 0)
            {
                aosOptions.SetNameValue("BLOCKXSIZE", "1024");
            }
            if (nBlockYSize == 0)
            {
                aosOptions.SetNameValue("BLOCKYSIZE", "1024");
            }
        }
    }
    else if (poJ2KDriver != nullptr &&
             EQUAL(poJ2KDriver->GetDescription(), "JP2OPENJPEG"))
    {
        const char *pszProfile = aosOptions.FetchNameValue("PROFILE");
        if (pszProfile && EQUAL(pszProfile, "EPJE"))
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "PROFILE=EPJE not handled by JP2OPENJPEG driver");
        }

        int nBlockXSize = atoi(aosOptions.FetchNameValueDef("BLOCKXSIZE", "0"));
        int nBlockYSize = atoi(aosOptions.FetchNameValueDef("BLOCKYSIZE", "0"));
        if (pszProfile && STARTS_WITH_CI(pszProfile, "NPJE") &&
            ((nBlockXSize != 0 && nBlockXSize != 1024) ||
             (nBlockYSize != 0 && nBlockYSize != 1024)))
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "PROFILE=NPJE implies 1024x1024 tiles");
        }

        if (nXSize >= 1024 || nYSize >= 1024 ||
            (pszProfile && STARTS_WITH_CI(pszProfile, "NPJE")))
        {
            // The JP2OPENJPEG driver uses 1024 block size by default. Set it
            // explicitly for NITFCreate() purposes.
            if (nBlockXSize == 0)
            {
                aosOptions.SetNameValue("BLOCKXSIZE", "1024");
            }
            if (nBlockYSize == 0)
            {
                aosOptions.SetNameValue("BLOCKYSIZE", "1024");
            }
        }

        // Compose J2KLRA TRE for NPJE profiles
        if (pszProfile && STARTS_WITH_CI(pszProfile, "NPJE") &&
            CPLTestBool(aosOptions.FetchNameValueDef("J2KLRA", "YES")))
        {
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#endif
            // See Table 2.3-3 - Target Bit Rates for Each Tile in Panchromatic
            // Image Segments of STDI-0006
            std::vector<double> adfBPP = {
                0.03125, 0.0625, 0.125, 0.25, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0,
                1.1,     1.2,    1.3,   1.5,  1.7, 2.0, 2.3, 3.5, 3.9};

            if (EQUAL(pszProfile, "NPJE") ||
                EQUAL(pszProfile, "NPJE_NUMERICALLY_LOSSLESS"))
            {
                adfBPP.push_back(nABPP);
            }
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

            double dfQuality =
                CPLAtof(aosOptions.FetchNameValueDef("QUALITY", "0"));
            double dfTarget =
                CPLAtof(aosOptions.FetchNameValueDef("TARGET", "0"));
            if (dfTarget > 0 && dfTarget < 100)
                dfQuality = 100. - dfTarget;

            if (dfQuality != 0.0)
            {
                for (size_t i = 0; i < adfBPP.size(); ++i)
                {
                    // the JP2OPENJPEG QUALITY setting is 100. /
                    // compression_ratio and compression_ratio = 8 / bpp
                    double dfLayerQuality = 100.0 / (8.0 / adfBPP[i]);
                    if (dfLayerQuality > dfQuality)
                    {
                        adfBPP[i] = dfQuality / 100.0 * nABPP;
                        adfBPP.resize(i + 1);
                        break;
                    }
                }
            }

            CPLString osJ2KLRA("TRE=J2KLRA=");
            osJ2KLRA += '0';   // ORIG: 0=Original NPJE
            osJ2KLRA += "05";  // Number of wavelets decompositions.
                               // This corresponds to the value of the
                               // RESOLUTIONS JP2OPENJPEG creation option - 1
            osJ2KLRA += CPLSPrintf("%05d", poSrcDS->GetRasterCount());
            osJ2KLRA += CPLSPrintf("%03d", static_cast<int>(adfBPP.size()));
            for (size_t i = 0; i < adfBPP.size(); ++i)
            {
                osJ2KLRA += CPLSPrintf("%03d", static_cast<int>(i));
                osJ2KLRA += CPLSPrintf("%09.6f", adfBPP[i]);
            }
            aosOptions.AddString(osJ2KLRA);
        }
    }

    GDALOffsetPatcher::OffsetPatcher offsetPatcher;
    std::unique_ptr<CADRGInformation> CADRGInfo;

    if (bIsCADRG)
    {
        aosOptions.SetNameValue("FHDR", "NITF02.00");
        pszIC = "C4";
        aosOptions.SetNameValue("IC", pszIC);
        if (aosOptions.FetchNameValue("IID1") == nullptr)
        {
            aosOptions.SetNameValue("IID1", "CADRG");
        }
        if (aosOptions.FetchNameValue("FTITLE") == nullptr)
        {
            aosOptions.SetNameValue("FTITLE", CPLGetFilename(pszFilename));
        }
        if (aosOptions.FetchNameValue("ITITLE") == nullptr)
        {
            aosOptions.SetNameValue("ITITLE", CPLGetFilename(pszFilename));
        }
        if (aosOptions.FetchNameValue("ICAT") == nullptr)
        {
            aosOptions.SetNameValue("ICAT", "MAP");
        }
        if (aosOptions.FetchNameValue("IMAG") == nullptr)
        {
            // 0.67 = 100 (microns ADRG) / 150 (microns CADRG)
            aosOptions.SetNameValue("IMAG", "0.67");
        }

        const int nRPFDESIdx = aosOptions.PartialFindString("DES=RPFDES=");
        if (nRPFDESIdx >= 0)
            aosOptions.RemoveStrings(nRPFDESIdx);
        // +1 for the created RPFDES
        const int nDES =
            1 +
            CPLStringList(CSLFetchNameValueMultiple(aosOptions.List(), "DES"))
                .size();
        aosOptions.SetNameValue("NUMDES", CPLSPrintf("%d", nDES));

        if (copyContext->nReciprocalScale == 0)
        {
            bool bGotDPI = false;
            {
                CPLErrorStateBackuper oBackuper(CPLQuietErrorHandler);
                copyContext->nReciprocalScale =
                    RPFGetCADRGClosestReciprocalScale(poSrcDS, 0, bGotDPI);
            }
            if (!bGotDPI)
            {
                // the one from ADRG typically
                constexpr double DEFAULT_DPI = 254;
                copyContext->nReciprocalScale =
                    RPFGetCADRGClosestReciprocalScale(poSrcDS, DEFAULT_DPI,
                                                      bGotDPI);
                if (!copyContext->nReciprocalScale)
                    return nullptr;
            }
        }

        CADRGInfo = RPFFrameCreateCADRG_TREs(&offsetPatcher, pszFilename,
                                             poSrcDS, aosOptions, *copyContext);
        if (!CADRGInfo)
        {
            return nullptr;
        }

        aosOptions.SetNameValue(
            "LUT_SIZE",
            CPLSPrintf("%d", CADRG_MAX_COLOR_ENTRY_COUNT +
                                 (CADRGInfo->HasTransparentPixels() ? 1 : 0)));
    }

    int nIMIndex = 0;
    int nImageCount = 0;
    vsi_l_offset nImageOffset = 0;
    vsi_l_offset nICOffset = 0;
    if (!NITFCreateEx(pszFilename, nXSize, nYSize, poSrcDS->GetRasterCount(),
                      GDALGetDataTypeSizeBits(eType), pszPVType,
                      aosOptions.List(), &nIMIndex, &nImageCount, &nImageOffset,
                      &nICOffset, &offsetPatcher))
    {
        return nullptr;
    }

    /* ==================================================================== */
    /*      JPEG2000 case.  We need to write the data through a J2K         */
    /*      driver in pixel interleaved form.                               */
    /* ==================================================================== */
    std::unique_ptr<NITFDataset> poDstDS;

    if (bJPEG2000)
    {
        CPLString osDSName;
        osDSName.Printf("/vsisubfile/" CPL_FRMT_GUIB "_%d,%s",
                        static_cast<GUIntBig>(nImageOffset), -1, pszFilename);

        std::unique_ptr<GDALDataset> poJ2KDataset;
        if (EQUAL(poJ2KDriver->GetDescription(), "JP2ECW"))
        {
            poJ2KDataset.reset(poJ2KDriver->CreateCopy(
                osDSName, poSrcDS, FALSE, NITFJP2ECWOptions(aosOptions).List(),
                pfnProgress, pProgressData));
        }
        else if (EQUAL(poJ2KDriver->GetDescription(), "JP2KAK"))
        {
            poJ2KDataset.reset(poJ2KDriver->CreateCopy(
                osDSName, poSrcDS, FALSE,
                NITFJP2KAKOptions(aosOptions, nABPP).List(), pfnProgress,
                pProgressData));
        }
        else if (EQUAL(poJ2KDriver->GetDescription(), "JP2OPENJPEG"))
        {
            poJ2KDataset.reset(poJ2KDriver->CreateCopy(
                osDSName, poSrcDS, FALSE,
                NITFJP2OPENJPEGOptions(poJ2KDriver, aosOptions, nABPP).List(),
                pfnProgress, pProgressData));
        }
        if (poJ2KDataset == nullptr)
        {
            return nullptr;
        }

        poJ2KDataset.reset();

        // Now we need to figure out the actual length of the file
        // and correct the image segment size information.
        const GIntBig nPixelCount =
            static_cast<GIntBig>(nXSize) * nYSize * poSrcDS->GetRasterCount();

        bool bOK = NITFPatchImageLength(pszFilename, nullptr, nIMIndex,
                                        nImageOffset, nPixelCount, "C8",
                                        nICOffset, aosOptions.List());
        if (nIMIndex + 1 == nImageCount)
        {
            bOK &= NITFWriteExtraSegments(pszFilename, nullptr, aosCgmMD.List(),
                                          aosTextMD.List(), nullptr, aosOptions,
                                          0);
        }
        if (!bOK)
        {
            return nullptr;
        }

        GDALOpenInfo oOpenInfo(pszFilename, GA_Update);
        poDstDS.reset(OpenInternal(&oOpenInfo, nullptr, true,
                                   nImageCount == 1 ? -1 : nIMIndex));

        if (poDstDS == nullptr)
        {
            return nullptr;
        }
    }

    /* ==================================================================== */
    /*      Loop copying bands to an uncompressed file.                     */
    /* ==================================================================== */
    else if (bJPEG)
    {
#ifdef JPEG_SUPPORTED
        std::unique_ptr<NITFFile, decltype(&NITFClose)> psFile(
            NITFOpen(pszFilename, TRUE), NITFClose);
        if (psFile == nullptr)
        {
            return nullptr;
        }

        const bool bSuccess =
            NITFWriteJPEGImage(poSrcDS, psFile->fp, nImageOffset,
                               aosOptions.List(), pfnProgress, pProgressData);

        if (!bSuccess)
        {
            return nullptr;
        }

        // Now we need to figure out the actual length of the file
        // and correct the image segment size information.
        const GIntBig nPixelCount =
            static_cast<GIntBig>(nXSize) * nYSize * poSrcDS->GetRasterCount();

        psFile.reset();

        bool bOK = NITFPatchImageLength(pszFilename, nullptr, nIMIndex,
                                        nImageOffset, nPixelCount, pszIC,
                                        nICOffset, aosOptions.List());
        if (nIMIndex + 1 == nImageCount)
        {
            bOK &= NITFWriteExtraSegments(pszFilename, nullptr, aosCgmMD.List(),
                                          aosTextMD.List(), nullptr, aosOptions,
                                          0);
        }
        if (!bOK)
        {
            return nullptr;
        }

        GDALOpenInfo oOpenInfo(pszFilename, GA_Update);
        poDstDS.reset(OpenInternal(&oOpenInfo, nullptr, true,
                                   nImageCount == 1 ? -1 : nIMIndex));

        if (poDstDS == nullptr)
        {
            return nullptr;
        }
#endif /* def JPEG_SUPPORTED */
    }

    else if (bIsCADRG)
    {
        auto fp = VSIFilesystemHandler::OpenStatic(pszFilename, "rb+");
        if (!fp)
        {
            CPLError(CE_Failure, CPLE_FileIO,
                     "Cannot re-open %s in read/write mode", pszFilename);
            return nullptr;
        }

        if (!RPFFrameWriteCADRG_ImageContent(&offsetPatcher, fp.get(), poSrcDS,
                                             CADRGInfo.get()))
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "RPFFrameWriteCADRG_ImageContent() failed");
            return nullptr;
        }

        // Now we need to figure out the actual length of the file
        // and correct the image segment size information.
        const GIntBig nPixelCount =
            static_cast<GIntBig>(nXSize) * nYSize * poSrcDS->GetRasterCount();

        bool bOK = NITFPatchImageLength(pszFilename, fp.get(), nIMIndex,
                                        nImageOffset, nPixelCount, pszIC,
                                        nICOffset, aosOptions.List());

        // This will call RPFFrameWriteCADRG_RPFDES()
        bOK &= NITFWriteExtraSegments(
            pszFilename, fp.get(), aosCgmMD.List(), aosTextMD.List(),
            &offsetPatcher, aosOptions, copyContext->nReciprocalScale);

        if (!bOK || !offsetPatcher.Finalize(fp.get()))
            return nullptr;

        fp.reset();

        GDALOpenInfo oOpenInfo(pszFilename, GA_Update);
        poDstDS.reset(OpenInternal(&oOpenInfo, nullptr, true, -1));
        if (poDstDS == nullptr)
        {
            return nullptr;
        }

        const GDALColorTable *poCT = poSrcDS->GetRasterBand(1)->GetColorTable();
        GDALColorTable oDstCT;
        const int nMaxCTEntries = CADRG_MAX_COLOR_ENTRY_COUNT +
                                  (CADRGInfo->HasTransparentPixels() ? 1 : 0);
        for (int i = 0; i < nMaxCTEntries; ++i)
        {
            if (i < poCT->GetColorEntryCount())
                oDstCT.SetColorEntry(i, poCT->GetColorEntry(i));
            else
            {
                GDALColorEntry entry = {0, 0, 0, 0};
                oDstCT.SetColorEntry(i, &entry);
            }
        }
        poDstDS->GetRasterBand(1)->SetColorTable(&oDstCT);
    }

    /* ==================================================================== */
    /*      Loop copying bands to an uncompressed file.                     */
    /* ==================================================================== */
    else
    {
        if (nIMIndex + 1 == nImageCount)
        {
            bool bOK = NITFWriteExtraSegments(pszFilename, nullptr,
                                              aosCgmMD.List(), aosTextMD.List(),
                                              nullptr, aosOptions, 0);
            if (!bOK)
            {
                return nullptr;
            }
        }

        // Save error state to restore it afterwards since some operations
        // in Open() might reset it.
        CPLErr eLastErr = CPLGetLastErrorType();
        int nLastErrNo = CPLGetLastErrorNo();
        CPLString osLastErrorMsg = CPLGetLastErrorMsg();

        GDALOpenInfo oOpenInfo(pszFilename, GA_Update);
        poDstDS.reset(OpenInternal(&oOpenInfo, nullptr, true,
                                   nImageCount == 1 ? -1 : nIMIndex));

        if (CPLGetLastErrorType() == CE_None && eLastErr != CE_None)
            CPLErrorSetState(eLastErr, nLastErrNo, osLastErrorMsg.c_str());

        if (poDstDS == nullptr)
        {
            return nullptr;
        }

        std::unique_ptr<void, VSIFreeReleaser> pData(
            VSIMalloc2(nXSize, GDALGetDataTypeSizeBytes(eType)));
        if (pData == nullptr)
        {
            return nullptr;
        }

        CPLErr eErr = CE_None;

        for (int iBand = 0; nIMIndex >= 0 && eErr == CE_None &&
                            iBand < poSrcDS->GetRasterCount();
             iBand++)
        {
            GDALRasterBand *poSrcBand = poSrcDS->GetRasterBand(iBand + 1);
            GDALRasterBand *poDstBand = poDstDS->GetRasterBand(iBand + 1);

            /* --------------------------------------------------------------------
             */
            /*      Do we need to copy a colortable or other metadata? */
            /* --------------------------------------------------------------------
             */
            GDALColorTable *poCT = poSrcBand->GetColorTable();
            if (poCT != nullptr)
                poDstBand->SetColorTable(poCT);

            /* --------------------------------------------------------------------
             */
            /*      Copy image data. */
            /* --------------------------------------------------------------------
             */
            for (int iLine = 0; iLine < nYSize; iLine++)
            {
                eErr = poSrcBand->RasterIO(GF_Read, 0, iLine, nXSize, 1,
                                           pData.get(), nXSize, 1, eType, 0, 0,
                                           nullptr);
                if (eErr != CE_None)
                    break;

                eErr = poDstBand->RasterIO(GF_Write, 0, iLine, nXSize, 1,
                                           pData.get(), nXSize, 1, eType, 0, 0,
                                           nullptr);

                if (eErr != CE_None)
                    break;

                if (!pfnProgress(
                        (iBand + (iLine + 1) / static_cast<double>(nYSize)) /
                            static_cast<double>(poSrcDS->GetRasterCount()),
                        nullptr, pProgressData))
                {
                    CPLError(CE_Failure, CPLE_UserInterrupt, "User terminated");
                    eErr = CE_Failure;
                    break;
                }
            }
        }

        if (eErr != CE_None)
        {
            return nullptr;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Set the georeferencing.                                         */
    /* -------------------------------------------------------------------- */
    if (poDstDS->psImage == nullptr)
    {
        // do nothing
    }
    else if (bManualWriteOfIGEOLO)
    {
        if (!NITFWriteIGEOLO(poDstDS->psImage, poDstDS->psImage->chICORDS,
                             poDstDS->psImage->nZone, dfIGEOLOULX, dfIGEOLOULY,
                             dfIGEOLOURX, dfIGEOLOURY, dfIGEOLOLRX, dfIGEOLOLRY,
                             dfIGEOLOLLX, dfIGEOLOLLY))
        {
            return nullptr;
        }
    }
    else if (bWriteGeoTransform)
    {
        poDstDS->psImage->nZone = nZone;
        poDstDS->SetGeoTransform(gt);
    }
    else if (bWriteGCPs)
    {
        poDstDS->psImage->nZone = nZone;
        poDstDS->SetGCPs(poSrcDS->GetGCPCount(), poSrcDS->GetGCPs(),
                         poSrcDS->GetGCPSpatialRef());
    }

    poDstDS->CloneInfo(poSrcDS, nGCIFFlags);

    if ((nGCIFFlags & GCIF_METADATA) == 0)
    {
        const int nSavedMOFlags = poDstDS->GetMOFlags();
        papszSrcMD = poSrcDS->GetMetadata();
        if (papszSrcMD != nullptr)
        {
            if (!bUseSrcNITFMetadata)
            {
                CPLStringList aosNewMD(CSLDuplicate(poDstDS->GetMetadata()));
                bool bAdded = false;
                for (const char *pszKeyValue : cpl::Iterate(papszSrcMD))
                {
                    if (!STARTS_WITH(pszKeyValue, "NITF_"))
                    {
                        bAdded = true;
                        aosNewMD.AddString(pszKeyValue);
                    }
                }
                if (bAdded)
                {
                    poDstDS->SetMetadata(aosNewMD.List());
                }
            }
            else if (CSLCount(poDstDS->GetMetadata()) != CSLCount(papszSrcMD))
            {
                poDstDS->SetMetadata(papszSrcMD);
            }
        }
        poDstDS->SetMOFlags(nSavedMOFlags);
    }

    if (bIsCADRG)
    {
        GDALOpenInfo oOpenInfo(pszFilename, GA_ReadOnly);
        poDstDS.reset();
        poDstDS.reset(OpenInternal(&oOpenInfo, nullptr, true, -1));
    }

    if (poDstDS && pfnProgress && !pfnProgress(1.0, "", pProgressData))
    {
        CPLError(CE_Failure, CPLE_UserInterrupt, "User terminated");
        poDstDS.reset();
    }

    return poDstDS;
}

/************************************************************************/
/*                         NITFHasFSDWNGField()                         */
/************************************************************************/

static bool NITFHasFSDWNGField(VSILFILE *fpVSIL)
{
    char szFHDR[9 + 1] = {0};
    bool bOK = VSIFSeekL(fpVSIL, 0, SEEK_SET) == 0;
    bOK &= VSIFReadL(szFHDR, 9, 1, fpVSIL) == 1;
    if (EQUAL(szFHDR, "NITF02.00"))
    {
        // Read FSDWNG field
        char szFSDWNG[6 + 1] = {0};
        bOK &= VSIFSeekL(fpVSIL, 280, SEEK_SET) == 0;
        bOK &= VSIFReadL(szFSDWNG, 1, 6, fpVSIL) == 6;
        if (bOK && EQUAL(szFSDWNG, "999998"))
        {
            return true;
        }
    }
    return false;
}

/************************************************************************/
/*                        NITFPatchImageLength()                        */
/*                                                                      */
/*      Fixup various stuff we don't know till we have written the      */
/*      imagery.  In particular the file length, image data length      */
/*      and the compression ratio achieved.                             */
/************************************************************************/

static bool NITFPatchImageLength(const char *pszFilename, VSILFILE *fp,
                                 int nIMIndex, GUIntBig nImageOffset,
                                 GIntBig nPixelCount, const char *pszIC,
                                 vsi_l_offset nICOffset,
                                 CSLConstList papszCreationOptions)

{
    VSILFILE *fpVSIL = fp ? fp : VSIFOpenL(pszFilename, "r+b");
    if (fpVSIL == nullptr)
        return false;

    CPL_IGNORE_RET_VAL(VSIFSeekL(fpVSIL, 0, SEEK_END));
    GUIntBig nFileLen = VSIFTellL(fpVSIL);

    /* -------------------------------------------------------------------- */
    /*      Update total file length.                                       */
    /* -------------------------------------------------------------------- */
    if (nFileLen >= NITF_MAX_FILE_SIZE)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Too big file : " CPL_FRMT_GUIB
                 ". Truncating to " CPL_FRMT_GUIB,
                 nFileLen, NITF_MAX_FILE_SIZE - 1);
        nFileLen = NITF_MAX_FILE_SIZE - 1;
    }
    CPLString osLen =
        CPLString().Printf("%012" CPL_FRMT_GB_WITHOUT_PREFIX "u", nFileLen);
    const int nExtraOffset = NITFHasFSDWNGField(fpVSIL) ? 40 : 0;
    if (VSIFSeekL(fpVSIL, 342 + nExtraOffset, SEEK_SET) != 0 ||
        VSIFWriteL(reinterpret_cast<const void *>(osLen.c_str()), 12, 1,
                   fpVSIL) != 1)
    {
        CPLError(CE_Failure, CPLE_FileIO, "Write error");
        if (!fp)
            CPL_IGNORE_RET_VAL(VSIFCloseL(fpVSIL));
        return false;
    }

    /* -------------------------------------------------------------------- */
    /*      Update the image data length.                                   */
    /* -------------------------------------------------------------------- */
    GUIntBig nImageSize = nFileLen - nImageOffset;
    if (nImageSize >= 9999999999ULL)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Too big image size : " CPL_FRMT_GUIB
                 ". Truncating to 9999999998",
                 nImageSize);
        nImageSize = 9999999998ULL;
    }
    osLen =
        CPLString().Printf("%010" CPL_FRMT_GB_WITHOUT_PREFIX "u", nImageSize);
    if (VSIFSeekL(fpVSIL, 369 + nExtraOffset + 16 * nIMIndex, SEEK_SET) != 0 ||
        VSIFWriteL(reinterpret_cast<const void *>(osLen.c_str()), 10, 1,
                   fpVSIL) != 1)
    {
        CPLError(CE_Failure, CPLE_FileIO, "Write error");
        if (!fp)
            CPL_IGNORE_RET_VAL(VSIFCloseL(fpVSIL));
        return false;
    }

    /* -------------------------------------------------------------------- */
    /*      Update COMRAT, the compression rate variable, and CLEVEL        */
    /* -------------------------------------------------------------------- */

    /* Set to IC position */
    bool bOK = VSIFSeekL(fpVSIL, nICOffset, SEEK_SET) == 0;

    /* Read IC */
    char szICBuf[2];
    bOK &= VSIFReadL(szICBuf, 2, 1, fpVSIL) == 1;

    /* The following line works around a "feature" of *BSD libc (at least
     * PC-BSD 7.1) */
    /* that makes the position of the file offset unreliable when executing a */
    /* "seek, read and write" sequence. After the read(), the file offset seen
     * by */
    /* the write() is approximately the size of a block further... */
    bOK &= VSIFSeekL(fpVSIL, VSIFTellL(fpVSIL), SEEK_SET) == 0;

    if (!EQUALN(szICBuf, pszIC, 2))
    {
        CPLError(CE_Warning, CPLE_AppDefined,
                 "Unable to locate COMRAT to update in NITF header.");
    }
    else
    {
        char szCOMRAT[5] = "00.0";

        if (EQUAL(pszIC, "C8")) /* jpeg2000 */
        {
            double dfRate = static_cast<GIntBig>(nFileLen - nImageOffset) * 8 /
                            static_cast<double>(nPixelCount);

            const char *pszProfile =
                CSLFetchNameValueDef(papszCreationOptions, "PROFILE", "");
            if (STARTS_WITH_CI(pszProfile, "NPJE"))
            {
                dfRate = std::max(0.1, std::min(99.9, dfRate));

                // We emit in Vxyz or Nxyz format with an implicit decimal place
                // between yz and z as per spec.
                snprintf(szCOMRAT, sizeof(szCOMRAT), "%c%03u",
                         EQUAL(pszProfile, "NPJE_VISUALLY_LOSSLESS") ? 'V'
                                                                     : 'N',
                         // % 1000 to please -Wformat-truncation
                         static_cast<unsigned>(dfRate * 10) % 1000);
            }
            else
            {
                dfRate = std::max(0.01, std::min(99.99, dfRate));

                // We emit in wxyz format with an implicit decimal place
                // between wx and yz as per spec for lossy compression.
                // We really should have a special case for lossless
                // compression.
                snprintf(szCOMRAT, sizeof(szCOMRAT), "%04u",
                         // % 10000 to please -Wformat-truncation
                         static_cast<unsigned>(dfRate * 100) % 10000);
            }
        }
        else if (EQUAL(pszIC, "C4") || EQUAL(pszIC, "M4"))  // VQ
        {
            snprintf(szCOMRAT, sizeof(szCOMRAT), "0.75");
        }

        bOK &= VSIFWriteL(szCOMRAT, 4, 1, fpVSIL) == 1;

        /* ---------------------------------------------------------------- */
        /*      Update CLEVEL.                                              */
        /* ---------------------------------------------------------------- */
        // Get existing CLEVEL
        constexpr vsi_l_offset OFFSET_CLEVEL = 9;
        constexpr int SIZE_CLEVEL = 2;
        bOK &= VSIFSeekL(fpVSIL, OFFSET_CLEVEL, SEEK_SET) == 0;
        char szCLEVEL[SIZE_CLEVEL + 1] = {0};
        bOK &= VSIFReadL(szCLEVEL, 1, SIZE_CLEVEL, fpVSIL) != 0;
        unsigned int nCLevel = static_cast<unsigned>(atoi(szCLEVEL));
        if (nCLevel >= 3 && nCLevel <= 7)
        {
            const unsigned int nCLevelOri = nCLevel;
            if (nFileLen > 2147483647)
            {
                nCLevel = std::max(nCLevel, 7U);
            }
            else if (nFileLen > 1073741833)
            {
                nCLevel = std::max(nCLevel, 6U);
            }
            else if (nFileLen > 52428799)
            {
                nCLevel = std::max(nCLevel, 5U);
            }
            if (nCLevel != nCLevelOri)
            {
                CPLDebug("NITF", "Updating CLEVEL from %02u to %02u",
                         nCLevelOri, nCLevel);
                // %100 to please -Wformat-truncation
                snprintf(szCLEVEL, sizeof(szCLEVEL), "%02u", nCLevel % 100);
                bOK &= VSIFSeekL(fpVSIL, OFFSET_CLEVEL, SEEK_SET) == 0;
                bOK &= VSIFWriteL(szCLEVEL, 1, SIZE_CLEVEL, fpVSIL) != 0;
            }
        }
        else
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "Invalid CLEVEL=%s value found when updating NITF header.",
                     szCLEVEL);
        }
    }

    if (!fp && VSIFCloseL(fpVSIL) != 0)
        bOK = false;

    if (!bOK)
    {
        CPLError(CE_Failure, CPLE_FileIO, "I/O error");
    }

    return bOK;
}

/************************************************************************/
/*                        NITFWriteCGMSegments()                        */
/************************************************************************/
static bool NITFWriteCGMSegments(const char *pszFilename, VSILFILE *&fpVSIL,
                                 CSLConstList papszList)
{
    char errorMessage[255] = "";

    // size of each Cgm header entry (LS (4) + LSSH (6))
    const int nCgmHdrEntrySz = 10;

    if (papszList == nullptr)
        return true;

    int nNUMS = 0;
    const char *pszNUMS = CSLFetchNameValue(papszList, "SEGMENT_COUNT");
    if (pszNUMS != nullptr)
    {
        nNUMS = atoi(pszNUMS);
    }

    /* -------------------------------------------------------------------- */
    /*      Open the target file if not already done.                       */
    /* -------------------------------------------------------------------- */
    if (fpVSIL == nullptr)
        fpVSIL = VSIFOpenL(pszFilename, "r+b");
    if (fpVSIL == nullptr)
        return false;

    // Calculates the offset for NUMS so we can update header data
    char achNUMI[4];  // 3 digits plus null character
    achNUMI[3] = '\0';

    // NUMI offset is at a fixed offset 360
    const vsi_l_offset nNumIOffset =
        360 + (NITFHasFSDWNGField(fpVSIL) ? 40 : 0);
    bool bOK = VSIFSeekL(fpVSIL, nNumIOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMI, 3, 1, fpVSIL) == 1;
    const int nIM = atoi(achNUMI);

    // 6 for size of LISH and 10 for size of LI
    // NUMS offset is NumI offset plus the size of NumI + size taken up each
    // the header data multiply by the number of data

    const vsi_l_offset nNumSOffset = nNumIOffset + 3 + nIM * (6 + 10);

    /* -------------------------------------------------------------------- */
    /*      Confirm that the NUMS in the file header already matches the    */
    /*      number of graphic segments we want to write                     */
    /* -------------------------------------------------------------------- */
    char achNUMS[4];

    bOK &= VSIFSeekL(fpVSIL, nNumSOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMS, 3, 1, fpVSIL) == 1;
    achNUMS[3] = '\0';

    if (!bOK || atoi(achNUMS) != nNUMS)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "It appears an attempt was made to add or update graphic\n"
                 "segments on an NITF file with existing segments.  This\n"
                 "is not currently supported by the GDAL NITF driver.");

        return false;
    }

    // allocate space for graphic header.
    // Size of LS = 4, size of LSSH = 6, and 1 for null character
    char *pachLS =
        static_cast<char *>(CPLCalloc(nNUMS * nCgmHdrEntrySz + 1, 1));

    /* -------------------------------------------------------------------- */
    /*  Assume no extended data such as SXSHDL, SXSHD                       */
    /* -------------------------------------------------------------------- */

    /* ==================================================================== */
    /*      Write the Graphics segments at the end of the file.             */
    /* ==================================================================== */

#define PLACE(location, name, text) memcpy(location, text, strlen(text))

    for (int i = 0; bOK && i < nNUMS; i++)
    {

        // Get all the fields for current CGM segment
        const char *pszSlocRow = CSLFetchNameValue(
            papszList, CPLString().Printf("SEGMENT_%d_SLOC_ROW", i));
        const char *pszSlocCol = CSLFetchNameValue(
            papszList, CPLString().Printf("SEGMENT_%d_SLOC_COL", i));
        const char *pszSdlvl = CSLFetchNameValue(
            papszList, CPLString().Printf("SEGMENT_%d_SDLVL", i));
        const char *pszSalvl = CSLFetchNameValue(
            papszList, CPLString().Printf("SEGMENT_%d_SALVL", i));
        const char *pszData = CSLFetchNameValue(
            papszList, CPLString().Printf("SEGMENT_%d_DATA", i));

        // Error checking
        if (pszSlocRow == nullptr)
        {
            snprintf(errorMessage, sizeof(errorMessage),
                     "NITF graphic segment writing error: SLOC_ROW for segment "
                     "%d is not defined",
                     i);
            break;
        }
        if (pszSlocCol == nullptr)
        {
            snprintf(errorMessage, sizeof(errorMessage),
                     "NITF graphic segment writing error: SLOC_COL for segment "
                     "%d is not defined",
                     i);
            break;
        }
        if (pszSdlvl == nullptr)
        {
            snprintf(errorMessage, sizeof(errorMessage),
                     "NITF graphic segment writing error: SDLVL for segment %d "
                     "is not defined",
                     i);
            break;
        }
        if (pszSalvl == nullptr)
        {
            snprintf(errorMessage, sizeof(errorMessage),
                     "NITF graphic segment writing error: SALVLfor segment %d "
                     "is not defined",
                     i);
            break;
        }
        if (pszData == nullptr)
        {
            snprintf(errorMessage, sizeof(errorMessage),
                     "NITF graphic segment writing error: DATA for segment %d "
                     "is not defined",
                     i);
            break;
        }

        const int nSlocCol = atoi(pszSlocRow);
        const int nSlocRow = atoi(pszSlocCol);
        const int nSdlvl = atoi(pszSdlvl);
        const int nSalvl = atoi(pszSalvl);

        // Create a buffer for graphics segment header, 258 is the size of
        // the header that we will be writing.
        char achGSH[258];

        memset(achGSH, ' ', sizeof(achGSH));

        PLACE(achGSH + 0, SY, "SY");
        PLACE(achGSH + 2, SID, CPLSPrintf("%010d", i));
        PLACE(achGSH + 12, SNAME, "DEFAULT NAME        ");
        PLACE(achGSH + 32, SSCLAS, "U");
        PLACE(achGSH + 33, SSCLASY, "0");
        PLACE(achGSH + 199, ENCRYP, "0");
        PLACE(achGSH + 200, SFMT, "C");
        PLACE(achGSH + 201, SSTRUCT, "0000000000000");
        PLACE(achGSH + 214, SDLVL, CPLSPrintf("%03d", nSdlvl));  // size3
        PLACE(achGSH + 217, SALVL, CPLSPrintf("%03d", nSalvl));  // size3
        PLACE(achGSH + 220, SLOC,
              CPLSPrintf("%05d%05d", nSlocRow, nSlocCol));  // size 10
        PLACE(achGSH + 230, SBAND1, "0000000000");
        PLACE(achGSH + 240, SCOLOR, "C");
        PLACE(achGSH + 241, SBAND2, "0000000000");
        PLACE(achGSH + 251, SRES2, "00");
        PLACE(achGSH + 253, SXSHDL, "00000");

        // Move to the end of the file
        bOK &= VSIFSeekL(fpVSIL, 0, SEEK_END) == 0;
        bOK &= VSIFWriteL(achGSH, sizeof(achGSH), 1, fpVSIL) == 1;

        /* ------------------------------------------------------------------ */
        /*      Prepare and write CGM segment data.                           */
        /* ------------------------------------------------------------------ */
        int nCGMSize = 0;
        char *pszCgmToWrite =
            CPLUnescapeString(pszData, &nCGMSize, CPLES_BackslashQuotable);

        if (nCGMSize > 999998)
        {
            CPLError(CE_Warning, CPLE_NotSupported,
                     "Length of SEGMENT_%d_DATA is %d, which is greater than "
                     "999998. Truncating...",
                     i + 1, nCGMSize);
            nCGMSize = 999998;
        }

        bOK &= static_cast<int>(
                   VSIFWriteL(pszCgmToWrite, 1, nCGMSize, fpVSIL)) == nCGMSize;

        /* --------------------------------------------------------------------
         */
        /*      Update the subheader and data size info in the file header. */
        /* --------------------------------------------------------------------
         */
        snprintf(pachLS + nCgmHdrEntrySz * i, nCgmHdrEntrySz + 1, "%04d%06d",
                 static_cast<int>(sizeof(achGSH)), nCGMSize);

        CPLFree(pszCgmToWrite);
    }  // End For

    /* -------------------------------------------------------------------- */
    /*      Write out the graphic segment info.                             */
    /* -------------------------------------------------------------------- */

    bOK &= VSIFSeekL(fpVSIL, nNumSOffset + 3, SEEK_SET) == 0;
    bOK &= static_cast<int>(VSIFWriteL(pachLS, 1, nNUMS * nCgmHdrEntrySz,
                                       fpVSIL)) == nNUMS * nCgmHdrEntrySz;

    CPLFree(pachLS);

    if (strlen(errorMessage) != 0)
    {
        CPLError(CE_Failure, CPLE_AppDefined, "%s", errorMessage);
        bOK = false;
    }

    return bOK;

#undef PLACE
}

/************************************************************************/
/*                       NITFWriteTextSegments()                        */
/************************************************************************/

static bool NITFWriteTextSegments(const char *pszFilename, VSILFILE *&fpVSIL,
                                  CSLConstList papszList)

{
    /* -------------------------------------------------------------------- */
    /*      Count the number of apparent text segments to write.  There     */
    /*      is nothing at all to do if there are none to write.             */
    /* -------------------------------------------------------------------- */
    int nNUMT = 0;

    for (int iOpt = 0; papszList != nullptr && papszList[iOpt] != nullptr;
         iOpt++)
    {
        if (STARTS_WITH_CI(papszList[iOpt], "DATA_"))
            nNUMT++;
    }

    if (nNUMT == 0)
        return true;

    /* -------------------------------------------------------------------- */
    /*      Open the target file if not already done.                       */
    /* -------------------------------------------------------------------- */
    if (fpVSIL == nullptr)
        fpVSIL = VSIFOpenL(pszFilename, "r+b");
    if (fpVSIL == nullptr)
        return false;

    // Get number of text field.  Since there there could be multiple images
    // or graphic segment, the  offset need to be calculated dynamically.

    char achNUMI[4];  // 3 digits plus null character
    achNUMI[3] = '\0';
    // NUMI offset is at a fixed offset 360
    const vsi_l_offset nNumIOffset =
        360 + (NITFHasFSDWNGField(fpVSIL) ? 40 : 0);
    bool bOK = VSIFSeekL(fpVSIL, nNumIOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMI, 3, 1, fpVSIL) == 1;
    int nIM = atoi(achNUMI);

    char achNUMG[4];  // 3 digits plus null character
    achNUMG[3] = '\0';

    // 3 for size of NUMI.  6 and 10 are the field size for LISH and LI
    const vsi_l_offset nNumGOffset = nNumIOffset + 3 + nIM * (6 + 10);
    bOK &= VSIFSeekL(fpVSIL, nNumGOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMG, 3, 1, fpVSIL) == 1;
    const int nGS = atoi(achNUMG);

    // NUMT offset
    // 3 for size of NUMG.  4 and 6 are filed size of LSSH and LS.
    // the last + 3 is for NUMX field, which is not used
    const vsi_l_offset nNumTOffset = nNumGOffset + 3 + nGS * (4 + 6) + 3;

    /* -------------------------------------------------------------------- */
    /*      Confirm that the NUMT in the file header already matches the    */
    /*      number of text segments we want to write, and that the          */
    /*      segment header/data size info is blank.                         */
    /* -------------------------------------------------------------------- */
    char achNUMT[4];
    char *pachLT = static_cast<char *>(CPLCalloc(nNUMT * 9 + 1, 1));

    bOK &= VSIFSeekL(fpVSIL, nNumTOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMT, 3, 1, fpVSIL) == 1;
    achNUMT[3] = '\0';

    bOK &= VSIFReadL(pachLT, nNUMT * 9, 1, fpVSIL) == 1;

    if (!bOK || atoi(achNUMT) != nNUMT)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "It appears an attempt was made to add or update text\n"
                 "segments on an NITF file with existing segments.  This\n"
                 "is not currently supported by the GDAL NITF driver.");

        CPLFree(pachLT);
        return false;
    }

    if (!STARTS_WITH_CI(pachLT, "         "))
    {
        CPLFree(pachLT);
        // presumably the text segments are already written, do nothing.
        return true;
    }

/* -------------------------------------------------------------------- */
/*      At this point we likely ought to confirm NUMDES, NUMRES,        */
/*      UDHDL and XHDL are zero.  Consider adding later...              */
/* -------------------------------------------------------------------- */

/* ==================================================================== */
/*      Write the text segments at the end of the file.                 */
/* ==================================================================== */
#define PLACE(location, name, text) memcpy(location, text, strlen(text))
    int iTextSeg = 0;

    for (int iOpt = 0;
         bOK && papszList != nullptr && papszList[iOpt] != nullptr; iOpt++)
    {
        if (!STARTS_WITH_CI(papszList[iOpt], "DATA_"))
            continue;

        const char *pszTextToWrite =
            CPLParseNameValue(papszList[iOpt], nullptr);
        if (pszTextToWrite == nullptr)
            continue;

        /* --------------------------------------------------------------------
         */
        /*      Locate corresponding header data in the buffer */
        /* --------------------------------------------------------------------
         */

        const char *pszHeaderBuffer = nullptr;
        for (int iOpt2 = 0; papszList[iOpt2] != nullptr; iOpt2++)
        {
            if (!STARTS_WITH_CI(papszList[iOpt2], "HEADER_"))
                continue;

            char *pszHeaderKey = nullptr;
            CPLParseNameValue(papszList[iOpt2], &pszHeaderKey);
            char *pszDataKey = nullptr;
            CPLParseNameValue(papszList[iOpt], &pszDataKey);
            if (pszHeaderKey == nullptr || pszDataKey == nullptr)
            {
                CPLFree(pszHeaderKey);
                CPLFree(pszDataKey);
                continue;
            }

            // Point to header and data number.
            char *pszHeaderId = pszHeaderKey + 7;
            char *pszDataId = pszDataKey + 5;

            const bool bIsSameId = strcmp(pszHeaderId, pszDataId) == 0;
            CPLFree(pszHeaderKey);
            CPLFree(pszDataKey);

            // if ID matches, read the header information and exit the loop
            if (bIsSameId)
            {
                pszHeaderBuffer = CPLParseNameValue(papszList[iOpt2], nullptr);
                break;
            }
        }

        /* --------------------------------------------------------------------
         */
        /*      Prepare and write text header. */
        /* --------------------------------------------------------------------
         */
        char achTSH[282];
        memset(achTSH, ' ', sizeof(achTSH));
        bOK &= VSIFSeekL(fpVSIL, 0, SEEK_END) == 0;

        if (pszHeaderBuffer != nullptr)
        {
            memcpy(achTSH, pszHeaderBuffer,
                   std::min(strlen(pszHeaderBuffer), sizeof(achTSH)));

            // Take care NITF2.0 date format changes
            const char chTimeZone = achTSH[20];

            // Check for Zulu time zone character.  IpachLTf that exist, then
            // it is NITF2.0 format.
            if (chTimeZone == 'Z')
            {
                char *achOrigDate = achTSH + 12;  // original date string

                // The date value taken from default NITF file date
                char achYear[3];

                // Offset to the year
                strncpy(achYear, achOrigDate + 12, 2);
                achYear[2] = '\0';
                const int nYear = atoi(achYear);

                // Set century.
                // Since NITF2.0 does not track the century, we are going to
                // assume any year number greater then 94 (the year NITF2.0
                // spec published), will be 1900s, otherwise, it is 2000s.
                char achNewDate[] = "20021216151629";
                if (nYear > 94)
                    memcpy(achNewDate, "19", 2);
                else
                    memcpy(achNewDate, "20", 2);

                memcpy(achNewDate + 6, achOrigDate, 8);  // copy cover DDhhmmss
                memcpy(achNewDate + 2, achOrigDate + 12, 2);  // copy over years

                // Perform month conversion
                char *pszOrigMonth = achOrigDate + 9;
                char *pszNewMonth = achNewDate + 4;

                if (STARTS_WITH(pszOrigMonth, "JAN"))
                    memcpy(pszNewMonth, "01", 2);
                else if (STARTS_WITH(pszOrigMonth, "FEB"))
                    memcpy(pszNewMonth, "02", 2);
                else if (STARTS_WITH(pszOrigMonth, "MAR"))
                    memcpy(pszNewMonth, "03", 2);
                else if (STARTS_WITH(pszOrigMonth, "APR"))
                    memcpy(pszNewMonth, "04", 2);
                else if (STARTS_WITH(pszOrigMonth, "MAY"))
                    memcpy(pszNewMonth, "05", 2);
                else if (STARTS_WITH(pszOrigMonth, "JUN"))
                    memcpy(pszNewMonth, "07", 2);
                else if (STARTS_WITH(pszOrigMonth, "AUG"))
                    memcpy(pszNewMonth, "08", 2);
                else if (STARTS_WITH(pszOrigMonth, "SEP"))
                    memcpy(pszNewMonth, "09", 2);
                else if (STARTS_WITH(pszOrigMonth, "OCT"))
                    memcpy(pszNewMonth, "10", 2);
                else if (STARTS_WITH(pszOrigMonth, "NOV"))
                    memcpy(pszNewMonth, "11", 2);
                else if (STARTS_WITH(pszOrigMonth, "DEC"))
                    memcpy(pszNewMonth, "12", 2);

                PLACE(achTSH + 12, TXTDT, achNewDate);
            }
        }
        else
        {  // Use default value if header information is not found
            PLACE(achTSH + 0, TE, "TE");
            PLACE(achTSH + 9, TXTALVL, "000");
            PLACE(achTSH + 12, TXTDT, "20021216151629");
            PLACE(achTSH + 106, TSCLAS, "U");
            PLACE(achTSH + 273, ENCRYP, "0");
            PLACE(achTSH + 274, TXTFMT, "STA");
            PLACE(achTSH + 277, TXSHDL, "00000");
        }

        bOK &= VSIFWriteL(achTSH, sizeof(achTSH), 1, fpVSIL) == 1;

        /* --------------------------------------------------------------------
         */
        /*      Prepare and write text segment data. */
        /* --------------------------------------------------------------------
         */

        int nTextLength = static_cast<int>(strlen(pszTextToWrite));
        if (nTextLength > 99998)
        {
            CPLError(CE_Warning, CPLE_NotSupported,
                     "Length of DATA_%d is %d, which is greater than 99998. "
                     "Truncating...",
                     iTextSeg + 1, nTextLength);
            nTextLength = 99998;
        }

        bOK &= static_cast<int>(VSIFWriteL(pszTextToWrite, 1, nTextLength,
                                           fpVSIL)) == nTextLength;

        /* --------------------------------------------------------------------
         */
        /*      Update the subheader and data size info in the file header. */
        /* --------------------------------------------------------------------
         */
        CPLsnprintf(pachLT + 9 * iTextSeg + 0, 9 + 1, "%04d%05d",
                    static_cast<int>(sizeof(achTSH)), nTextLength);

        iTextSeg++;
    }

    /* -------------------------------------------------------------------- */
    /*      Write out the text segment info.                                */
    /* -------------------------------------------------------------------- */

    bOK &= VSIFSeekL(fpVSIL, nNumTOffset + 3, SEEK_SET) == 0;
    bOK &=
        static_cast<int>(VSIFWriteL(pachLT, 1, nNUMT * 9, fpVSIL)) == nNUMT * 9;

    CPLFree(pachLT);

    return bOK;
#undef PLACE
}

/************************************************************************/
/*                            NITFWriteDES()                            */
/************************************************************************/

static bool NITFWriteDES(VSILFILE *&fp, const char *pszFilename,
                         vsi_l_offset nOffsetLDSH, int iDES,
                         const char *pszDESName, const GByte *pabyDESData,
                         int nArrayLen)
{
    constexpr int LEN_DE = 2;
    constexpr int LEN_DESID = 25;
    constexpr int LEN_DESOFLW = 6;
    constexpr int LEN_DESITEM = 3;
    const int nTotalLen = LEN_DE + LEN_DESID + nArrayLen;

    const bool bIsTRE_OVERFLOW = (strcmp(pszDESName, "TRE_OVERFLOW") == 0);
    const int MIN_LEN_DES_SUBHEADER =
        200 + (bIsTRE_OVERFLOW ? LEN_DESOFLW + LEN_DESITEM : 0);

    if (nTotalLen < MIN_LEN_DES_SUBHEADER)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DES does not contain enough data");
        return false;
    }

    int nDESITEM = 0;
    GUIntBig nIXSOFLOffset = 0;
    if (bIsTRE_OVERFLOW)
    {
        char szDESITEM[LEN_DESITEM + 1];
        memcpy(szDESITEM, pabyDESData + 169 + LEN_DESOFLW, LEN_DESITEM);
        szDESITEM[LEN_DESITEM] = '\0';
        if (!isdigit(static_cast<unsigned char>(szDESITEM[0])) ||
            !isdigit(static_cast<unsigned char>(szDESITEM[1])) ||
            !isdigit(static_cast<unsigned char>(szDESITEM[2])))
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Invalid value for DESITEM: '%s'", szDESITEM);
            return false;
        }
        nDESITEM = atoi(szDESITEM);

        char szDESOFLW[LEN_DESOFLW + 1];
        memcpy(szDESOFLW, pabyDESData + 169, LEN_DESOFLW);
        szDESOFLW[LEN_DESOFLW] = '\0';
        if (strcmp(szDESOFLW, "IXSHD ") == 0)
        {
            auto psFile = NITFOpenEx(fp, pszFilename);
            if (psFile == nullptr)
            {
                fp = nullptr;
                return false;
            }

            int nImageIdx = 1;
            for (int iSegment = 0; iSegment < psFile->nSegmentCount; ++iSegment)
            {
                const auto psSegInfo = psFile->pasSegmentInfo + iSegment;
                if (!EQUAL(psSegInfo->szSegmentType, "IM"))
                    continue;
                if (nImageIdx == nDESITEM)
                {
                    auto psImage = NITFImageAccess(psFile, iSegment);
                    if (psImage == nullptr)
                    {
                        nImageIdx = -1;
                        break;
                    }

                    if (psImage->nIXSOFL == -1)
                    {
                        CPLError(CE_Failure, CPLE_AppDefined,
                                 "Missing IXSOFL field in image %d. "
                                 "RESERVE_SPACE_FOR_TRE_OVERFLOW=YES creation "
                                 "option likely missing.",
                                 nImageIdx);
                    }
                    else if (psImage->nIXSOFL != 0)
                    {
                        CPLError(CE_Failure, CPLE_AppDefined,
                                 "Expected IXSOFL of image %d to be 0. Got %d",
                                 nImageIdx, psImage->nIXSOFL);
                    }
                    else
                    {
                        nIXSOFLOffset = psSegInfo->nSegmentHeaderStart +
                                        psImage->nIXSOFLOffsetInSubfileHeader;
                    }

                    NITFImageDeaccess(psImage);
                    break;
                }
                ++nImageIdx;
            }

            psFile->fp = nullptr;
            NITFClose(psFile);

            if (nImageIdx != nDESITEM)
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Cannot find image matching DESITEM = %d value",
                         nDESITEM);
                return false;
            }
            if (nIXSOFLOffset == 0)
            {
                return false;
            }
        }
        else if (strcmp(szDESOFLW, "UDHD  ") == 0 ||
                 strcmp(szDESOFLW, "UDID  ") == 0 ||
                 strcmp(szDESOFLW, "XHD   ") == 0 ||
                 strcmp(szDESOFLW, "SXSHD ") == 0 ||
                 strcmp(szDESOFLW, "TXSHD ") == 0)
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "Unhandled value for DESOFLW: '%s'. "
                     "Segment subheader fields will not be updated.",
                     szDESOFLW);
        }
        else
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Invalid value for DESOFLW: '%s'", szDESOFLW);
            return false;
        }
    }

    // Extract DESSHL value
    constexpr int LEN_DESSHL = 4;
    char szDESSHL[LEN_DESSHL + 1];
    const int OFFSET_DESSHL =
        169 + (bIsTRE_OVERFLOW ? LEN_DESOFLW + LEN_DESITEM : 0);
    memcpy(szDESSHL, pabyDESData + OFFSET_DESSHL, LEN_DESSHL);
    szDESSHL[LEN_DESSHL] = '\0';
    if (!isdigit(static_cast<unsigned char>(szDESSHL[0])) ||
        !isdigit(static_cast<unsigned char>(szDESSHL[1])) ||
        !isdigit(static_cast<unsigned char>(szDESSHL[2])) ||
        !isdigit(static_cast<unsigned char>(szDESSHL[3])))
    {
        CPLError(CE_Failure, CPLE_AppDefined, "Invalid value for DESSHL: '%s'",
                 szDESSHL);
        return false;
    }
    const int nDESSHL = atoi(szDESSHL);
    const int nSubHeadLen = nDESSHL + MIN_LEN_DES_SUBHEADER;
    const int nDataLen =
        nTotalLen - nSubHeadLen;  // Length of DESDATA field only
    if (nDataLen < 0)
    {
        CPLError(
            CE_Failure, CPLE_AppDefined,
            "Value of DESSHL = '%s' is not consistent with provided DESData",
            szDESSHL);
        return false;
    }

    if (nSubHeadLen > 9998 || nDataLen > 999999998)
    {
        CPLError(CE_Failure, CPLE_AppDefined, "DES is too big to be written");
        return false;
    }

    bool bOK = VSIFSeekL(fp, 0, SEEK_END) == 0;
    bOK &= VSIFWriteL("DE", 1, 2, fp) == 2;
    bOK &= VSIFWriteL(CPLSPrintf("%-25s", pszDESName), 1, 25, fp) == 25;
    bOK &= VSIFWriteL(pabyDESData, 1, nArrayLen, fp) ==
           static_cast<size_t>(nArrayLen);

    // Update LDSH and LD in the NITF Header
    bOK &= VSIFSeekL(fp, nOffsetLDSH + iDES * 13, SEEK_SET) == 0;
    bOK &= VSIFWriteL(CPLSPrintf("%04d", nSubHeadLen), 1, 4, fp) == 4;
    bOK &= VSIFWriteL(CPLSPrintf("%09d", nDataLen), 1, 9, fp) == 9;

    if (nIXSOFLOffset > 0)
    {
        CPLDebug("NITF", "Patching IXSOFL of image %d to %d", iDES + 1,
                 nDESITEM);
        bOK &= VSIFSeekL(fp, nIXSOFLOffset, SEEK_SET) == 0;
        bOK &= VSIFWriteL(CPLSPrintf("%03d", nDESITEM), 1, 3, fp) == 3;
    }

    return bOK;
}

/************************************************************************/
/*                            NITFWriteDES()                            */
/************************************************************************/

static bool NITFWriteDES(const char *pszFilename, VSILFILE *&fpVSIL,
                         GDALOffsetPatcher::OffsetPatcher *offsetPatcher,
                         const CPLStringList &aosOptions, int nReciprocalScale)
{
    int nDESFound = offsetPatcher ? 1 : 0;
    for (const char *pszOpt : aosOptions)
    {
        if (cpl::starts_with(std::string_view(pszOpt),
                             std::string_view("DES=")))
        {
            nDESFound++;
        }
    }
    if (nDESFound == 0)
    {
        return true;
    }

    /* -------------------------------------------------------------------- */
    /*      Open the target file if not already done.                       */
    /* -------------------------------------------------------------------- */
    if (fpVSIL == nullptr)
        fpVSIL = VSIFOpenL(pszFilename, "r+b");
    if (fpVSIL == nullptr)
        return false;

    // NUMI offset is at a fixed offset 360, unless there is a FSDWNG field
    const vsi_l_offset nNumIOffset =
        360 + (NITFHasFSDWNGField(fpVSIL) ? 40 : 0);

    char achNUMI[4];  // 3 digits plus null character
    achNUMI[3] = '\0';
    bool bOK = VSIFSeekL(fpVSIL, nNumIOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMI, 3, 1, fpVSIL) == 1;
    int nIM = atoi(achNUMI);

    char achNUMG[4];  // 3 digits plus null character
    achNUMG[3] = '\0';

    // 3 for size of NUMI.  6 and 10 are the field size for LISH and LI
    const vsi_l_offset nNumGOffset = nNumIOffset + 3 + nIM * (6 + 10);
    bOK &= VSIFSeekL(fpVSIL, nNumGOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMG, 3, 1, fpVSIL) == 1;
    const int nGS = atoi(achNUMG);

    // NUMT offset
    // 3 for size of NUMG.  4 and 6 are the field size of LSSH and LS.
    // the last + 3 is for NUMX field, which is not used
    const vsi_l_offset nNumTOffset = nNumGOffset + 3 + nGS * (4 + 6) + 3;
    char achNUMT[4];
    bOK &= VSIFSeekL(fpVSIL, nNumTOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMT, 3, 1, fpVSIL) == 1;
    achNUMT[3] = '\0';
    const int nNUMT = atoi(achNUMT);

    // NUMDES offset
    // 3 for size of NUMT. 4 and 5 are the field size of LTSH and LT.
    const vsi_l_offset nNumDESOffset = nNumTOffset + 3 + (4 + 5) * nNUMT;
    char achNUMDES[4];
    bOK &= VSIFSeekL(fpVSIL, nNumDESOffset, SEEK_SET) == 0;
    bOK &= VSIFReadL(achNUMDES, 3, 1, fpVSIL) == 1;
    achNUMDES[3] = '\0';

    if (!bOK || atoi(achNUMDES) != nDESFound)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "It appears an attempt was made to add or update DE\n"
                 "segments on an NITF file with existing segments.  This\n"
                 "is not currently supported by the GDAL NITF driver.");
        return false;
    }

    const auto nOffsetLDSH = nNumDESOffset + 3;

    int iDES = 0;
    if (offsetPatcher)
    {
        bOK = RPFFrameWriteCADRG_RPFDES(offsetPatcher, fpVSIL, nOffsetLDSH,
                                        aosOptions, nReciprocalScale);
        iDES = 1;
    }

    for (int iOption = 0; bOK && iOption < aosOptions.size(); iOption++)
    {
        if (!cpl::starts_with(std::string_view(aosOptions[iOption]),
                              std::string_view("DES=")))
        {
            continue;
        }

        /* We don't use CPLParseNameValue() as it removes leading spaces */
        /* from the value (see #3088) */
        const char *pszDESOpt = aosOptions[iOption] + 4;
        const char *pszDelim = strchr(pszDESOpt, '=');
        if (pszDelim == nullptr)
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Could not parse creation options %s", pszDESOpt);
            return false;
        }

        const size_t nNameLength = strlen(pszDESOpt) - strlen(pszDelim);
        if (nNameLength > 25)
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Specified DESID is too long %s", pszDESOpt);
            return false;
        }

        char *pszDESName = static_cast<char *>(CPLMalloc(nNameLength + 1));
        memcpy(pszDESName, pszDESOpt, nNameLength);
        pszDESName[nNameLength] = '\0';

        const char *pszEscapedContents = pszDelim + 1;

        int nContentLength = 0;
        GByte *pabyUnescapedContents =
            reinterpret_cast<GByte *>(CPLUnescapeString(
                pszEscapedContents, &nContentLength, CPLES_BackslashQuotable));

        if (!NITFWriteDES(fpVSIL, pszFilename, nOffsetLDSH, iDES, pszDESName,
                          pabyUnescapedContents, nContentLength))
        {
            CPLFree(pszDESName);
            CPLFree(pabyUnescapedContents);
            CPLError(CE_Failure, CPLE_AppDefined, "Could not write DES %d",
                     iDES);
            return false;
        }

        CPLFree(pszDESName);
        CPLFree(pabyUnescapedContents);

        iDES++;
    }

    return bOK;
}

/************************************************************************/
/*                          UpdateFileLength()                          */
/************************************************************************/

static bool UpdateFileLength(VSILFILE *fp)
{

    /* -------------------------------------------------------------------- */
    /*      Update total file length.                                       */
    /* -------------------------------------------------------------------- */
    bool bOK = VSIFSeekL(fp, 0, SEEK_END) == 0;
    GUIntBig nFileLen = VSIFTellL(fp);

    // Offset to file length entry
    const vsi_l_offset nFLOffset = 342 + (NITFHasFSDWNGField(fp) ? 40 : 0);
    bOK &= VSIFSeekL(fp, nFLOffset, SEEK_SET) == 0;
    if (nFileLen >= NITF_MAX_FILE_SIZE)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Too big file : " CPL_FRMT_GUIB
                 ". Truncating to " CPL_FRMT_GUIB,
                 nFileLen, NITF_MAX_FILE_SIZE - 1);
        nFileLen = NITF_MAX_FILE_SIZE - 1;
    }
    CPLString osLen =
        CPLString().Printf("%012" CPL_FRMT_GB_WITHOUT_PREFIX "u", nFileLen);
    bOK &= VSIFWriteL(reinterpret_cast<const void *>(osLen.c_str()), 12, 1,
                      fp) == 1;
    return bOK;
}

/************************************************************************/
/*                       NITFWriteExtraSegments()                       */
/************************************************************************/

static bool
NITFWriteExtraSegments(const char *pszFilename, VSILFILE *fpIn,
                       CSLConstList papszCgmMD, CSLConstList papszTextMD,
                       GDALOffsetPatcher::OffsetPatcher *offsetPatcher,
                       const CPLStringList &aosOptions, int nReciprocalScale)
{
    VSILFILE *fp = fpIn;
    bool bOK = NITFWriteCGMSegments(pszFilename, fp, papszCgmMD);
    bOK &= NITFWriteTextSegments(pszFilename, fp, papszTextMD);
    bOK &= NITFWriteDES(pszFilename, fp, offsetPatcher, aosOptions,
                        nReciprocalScale);
    if (fp)
    {
        bOK &= UpdateFileLength(fp);

        if (fp != fpIn && VSIFCloseL(fp) != 0)
            bOK = false;

        if (!bOK)
        {
            CPLError(CE_Failure, CPLE_FileIO, "I/O error");
        }
    }
    return bOK;
}

/************************************************************************/
/*                         NITFWriteJPEGImage()                         */
/************************************************************************/

#ifdef JPEG_SUPPORTED

int NITFWriteJPEGBlock(GDALDataset *poSrcDS, VSILFILE *fp, int nBlockXOff,
                       int nBlockYOff, int nBlockXSize, int nBlockYSize,
                       int bProgressive, int nQuality, const GByte *pabyAPP6,
                       int nRestartInterval, GDALProgressFunc pfnProgress,
                       void *pProgressData);

static bool NITFWriteJPEGImage(GDALDataset *poSrcDS, VSILFILE *fp,
                               vsi_l_offset nStartOffset,
                               CSLConstList papszOptions,
                               GDALProgressFunc pfnProgress,
                               void *pProgressData)
{
    if (!pfnProgress(0.0, nullptr, pProgressData))
        return false;

    /* -------------------------------------------------------------------- */
    /*      Some some rudimentary checks                                    */
    /* -------------------------------------------------------------------- */
    const int nBands = poSrcDS->GetRasterCount();
    if (nBands != 1 && nBands != 3)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "JPEG driver doesn't support %d bands.  Must be 1 (grey) "
                 "or 3 (RGB) bands.\n",
                 nBands);

        return false;
    }

    GDALDataType eDT = poSrcDS->GetRasterBand(1)->GetRasterDataType();

#if defined(JPEG_LIB_MK1) || defined(JPEG_DUAL_MODE_8_12)
    if (eDT != GDT_UInt8 && eDT != GDT_UInt16)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "JPEG driver doesn't support data type %s. "
                 "Only eight and twelve bit bands supported (Mk1 libjpeg).\n",
                 GDALGetDataTypeName(
                     poSrcDS->GetRasterBand(1)->GetRasterDataType()));

        return false;
    }

    if (eDT == GDT_UInt16 || eDT == GDT_Int16)
        eDT = GDT_UInt16;
    else
        eDT = GDT_UInt8;

#else
    if (eDT != GDT_UInt8)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "JPEG driver doesn't support data type %s. "
                 "Only eight bit byte bands supported.\n",
                 GDALGetDataTypeName(
                     poSrcDS->GetRasterBand(1)->GetRasterDataType()));

        return false;
    }

    eDT = GDT_UInt8;  // force to 8bit.
#endif

    /* -------------------------------------------------------------------- */
    /*      What options has the user selected?                             */
    /* -------------------------------------------------------------------- */
    int nQuality = 75;
    if (CSLFetchNameValue(papszOptions, "QUALITY") != nullptr)
    {
        nQuality = atoi(CSLFetchNameValue(papszOptions, "QUALITY"));
        if (nQuality < 10 || nQuality > 100)
        {
            CPLError(CE_Failure, CPLE_IllegalArg,
                     "QUALITY=%s is not a legal value in the range 10-100.",
                     CSLFetchNameValue(papszOptions, "QUALITY"));
            return false;
        }
    }

    int nRestartInterval = -1;
    if (CSLFetchNameValue(papszOptions, "RESTART_INTERVAL") != nullptr)
    {
        nRestartInterval =
            atoi(CSLFetchNameValue(papszOptions, "RESTART_INTERVAL"));
    }

    const bool bProgressive = CPLFetchBool(papszOptions, "PROGRESSIVE", false);

    /* -------------------------------------------------------------------- */
    /*      Compute blocking factors                                        */
    /* -------------------------------------------------------------------- */
    const int nXSize = poSrcDS->GetRasterXSize();
    const int nYSize = poSrcDS->GetRasterYSize();
    int nNPPBH = nXSize;
    int nNPPBV = nYSize;

    if (CSLFetchNameValue(papszOptions, "BLOCKXSIZE") != nullptr)
        nNPPBH = atoi(CSLFetchNameValue(papszOptions, "BLOCKXSIZE"));

    if (CSLFetchNameValue(papszOptions, "BLOCKYSIZE") != nullptr)
        nNPPBV = atoi(CSLFetchNameValue(papszOptions, "BLOCKYSIZE"));

    if (CSLFetchNameValue(papszOptions, "NPPBH") != nullptr)
        nNPPBH = atoi(CSLFetchNameValue(papszOptions, "NPPBH"));

    if (CSLFetchNameValue(papszOptions, "NPPBV") != nullptr)
        nNPPBV = atoi(CSLFetchNameValue(papszOptions, "NPPBV"));

    if (nNPPBH <= 0 || nNPPBV <= 0 || nNPPBH > 9999 || nNPPBV > 9999)
    {
        nNPPBH = 256;
        nNPPBV = 256;
    }

    const int nNBPR = DIV_ROUND_UP(nXSize, nNPPBH);
    const int nNBPC = DIV_ROUND_UP(nYSize, nNPPBV);

    /* -------------------------------------------------------------------- */
    /*  Creates APP6 NITF application segment (required by MIL-STD-188-198) */
    /*  see #3345                                                           */
    /* -------------------------------------------------------------------- */
    GByte abyAPP6[23];
    memcpy(abyAPP6, "NITF", 4);
    abyAPP6[4] = 0;
    int nOffset = 5;

    /* Version : 2.0 */
    GUInt16 nUInt16 = 0x0200;
    CPL_MSBPTR16(&nUInt16);
    memcpy(abyAPP6 + nOffset, &nUInt16, sizeof(nUInt16));
    nOffset += sizeof(nUInt16);

    /* IMODE */
    abyAPP6[nOffset] = (nBands == 1) ? 'B' : 'P';
    nOffset++;

    /* Number of image blocks per row */
    nUInt16 = static_cast<GUInt16>(nNBPR);
    CPL_MSBPTR16(&nUInt16);
    memcpy(abyAPP6 + nOffset, &nUInt16, sizeof(nUInt16));
    nOffset += sizeof(nUInt16);

    /* Number of image blocks per column */
    nUInt16 = static_cast<GUInt16>(nNBPC);
    CPL_MSBPTR16(&nUInt16);
    memcpy(abyAPP6 + nOffset, &nUInt16, sizeof(nUInt16));
    nOffset += sizeof(nUInt16);

    /* Image color */
    abyAPP6[nOffset] = (nBands == 1) ? 0 : 1;
    nOffset++;

    /* Original sample precision */
    /* coverity[dead_error_line] */
    abyAPP6[nOffset] = (eDT == GDT_UInt16) ? 12 : 8;
    nOffset++;

    /* Image class */
    abyAPP6[nOffset] = 0;
    nOffset++;

    /* JPEG coding process */
    /* coverity[dead_error_line] */
    abyAPP6[nOffset] = (eDT == GDT_UInt16) ? 4 : 1;
    nOffset++;

    /* Quality */
    abyAPP6[nOffset] = 0;
    nOffset++;

    /* Stream color */
    abyAPP6[nOffset] = (nBands == 1) ? 0 /* Monochrome */ : 2 /* YCbCr*/;
    nOffset++;

    /* Stream bits */
    /* coverity[dead_error_line] */
    abyAPP6[nOffset] = (eDT == GDT_UInt16) ? 12 : 8;
    nOffset++;

    /* Horizontal filtering */
    abyAPP6[nOffset] = 1;
    nOffset++;

    /* Vertical filtering */
    abyAPP6[nOffset] = 1;
    nOffset++;

    /* Reserved */
    abyAPP6[nOffset] = 0;
    nOffset++;
    abyAPP6[nOffset] = 0;
    nOffset++;
    (void)nOffset;

    CPLAssert(nOffset == sizeof(abyAPP6));

    /* -------------------------------------------------------------------- */
    /*      Prepare block map if necessary                                  */
    /* -------------------------------------------------------------------- */

    bool bOK = VSIFSeekL(fp, nStartOffset, SEEK_SET) == 0;

    const char *pszIC = CSLFetchNameValue(papszOptions, "IC");
    GUInt32 nIMDATOFF = 0;
    constexpr GUInt32 BLOCKMAP_HEADER_SIZE = 4 + 2 + 2 + 2;
    if (EQUAL(pszIC, "M3"))
    {
        /* Prepare the block map */
        GUInt32 nIMDATOFF_MSB = BLOCKMAP_HEADER_SIZE + nNBPC * nNBPR * 4;
        nIMDATOFF = nIMDATOFF_MSB;
        GUInt16 nBMRLNTH = 4;
        GUInt16 nTMRLNTH = 0;
        GUInt16 nTPXCDLNTH = 0;

        CPL_MSBPTR32(&nIMDATOFF_MSB);
        CPL_MSBPTR16(&nBMRLNTH);
        CPL_MSBPTR16(&nTMRLNTH);
        CPL_MSBPTR16(&nTPXCDLNTH);

        bOK &= VSIFWriteL(&nIMDATOFF_MSB, 4, 1, fp) == 1;
        bOK &= VSIFWriteL(&nBMRLNTH, 2, 1, fp) == 1;
        bOK &= VSIFWriteL(&nTMRLNTH, 2, 1, fp) == 1;
        bOK &= VSIFWriteL(&nTPXCDLNTH, 2, 1, fp) == 1;

        /* Reserve space for the table itself */
        bOK &= VSIFSeekL(fp, static_cast<vsi_l_offset>(nNBPC) * nNBPR * 4,
                         SEEK_CUR) == 0;
    }

    /* -------------------------------------------------------------------- */
    /*      Copy each block                                                 */
    /* -------------------------------------------------------------------- */
    for (int nBlockYOff = 0; bOK && nBlockYOff < nNBPC; nBlockYOff++)
    {
        for (int nBlockXOff = 0; bOK && nBlockXOff < nNBPR; nBlockXOff++)
        {
#ifdef DEBUG_VERBOSE
            CPLDebug("NITF", "nBlockXOff=%d/%d, nBlockYOff=%d/%d", nBlockXOff,
                     nNBPR, nBlockYOff, nNBPC);
#endif
            if (EQUAL(pszIC, "M3"))
            {
                /* Write block offset for current block */

                const GUIntBig nCurPos = VSIFTellL(fp);
                bOK &= VSIFSeekL(fp,
                                 nStartOffset + BLOCKMAP_HEADER_SIZE +
                                     4 * (nBlockYOff * nNBPR + nBlockXOff),
                                 SEEK_SET) == 0;
                const GUIntBig nBlockOffset =
                    nCurPos - nStartOffset - nIMDATOFF;
                if (nBlockOffset <= UINT_MAX)
                {
                    GUInt32 nBlockOffset32 = static_cast<GUInt32>(nBlockOffset);
                    CPL_MSBPTR32(&nBlockOffset32);
                    bOK &= VSIFWriteL(&nBlockOffset32, 4, 1, fp) == 1;
                }
                else
                {
                    CPLError(CE_Failure, CPLE_AppDefined,
                             "Offset for block (%d, %d) = " CPL_FRMT_GUIB
                             ". Cannot fit into 32 bits...",
                             nBlockXOff, nBlockYOff, nBlockOffset);

                    GUInt32 nBlockOffset32 = UINT_MAX;
                    for (int i = nBlockYOff * nNBPR + nBlockXOff;
                         bOK && i < nNBPC * nNBPR; i++)
                    {
                        bOK &= VSIFWriteL(&nBlockOffset32, 4, 1, fp) == 1;
                    }
                    if (!bOK)
                    {
                        CPLError(CE_Failure, CPLE_FileIO, "I/O error");
                    }
                    return bOK;
                }
                bOK &= VSIFSeekL(fp, nCurPos, SEEK_SET) == 0;
            }

            if (bOK &&
                !NITFWriteJPEGBlock(
                    poSrcDS, fp, nBlockXOff, nBlockYOff, nNPPBH, nNPPBV,
                    bProgressive, nQuality,
                    (nBlockXOff == 0 && nBlockYOff == 0) ? abyAPP6 : nullptr,
                    nRestartInterval, pfnProgress, pProgressData))
            {
                return false;
            }
        }
    }
    if (!bOK)
    {
        CPLError(CE_Failure, CPLE_FileIO, "I/O error");
    }
    return true;
}

#endif /* def JPEG_SUPPORTED */

/************************************************************************/
/*                         GDALRegister_NITF()                          */
/************************************************************************/

typedef struct
{
    int nMaxLen;
    const char *pszName;
    const char *pszDescription;
} NITFFieldDescription;

/* Keep in sync with NITFCreate */
static const NITFFieldDescription asFieldDescription[] = {
    {2, "CLEVEL", "Complexity level"},
    {10, "OSTAID", "Originating Station ID"},
    {14, "FDT", "File Date and Time"},
    {80, "FTITLE", "File Title"},
    {1, "FSCLAS", "File Security Classification"},
    {2, "FSCLSY", "File Classification Security System (NITF02.10/NSIF only)"},
    {11, "FSCODE", "File Codewords"},
    {2, "FSCTLH", "File Control and Handling"},
    {20, "FSREL", "File Releasing Instructions"},
    {2, "FSDCTP", "File Declassification Type (NITF02.10/NSIF only)"},
    {8, "FSDCDT", "File Declassification Date (NITF02.10/NSIF only)"},
    {4, "FSDCXM", "File Declassification Exemption (NITF02.10/NSIF only)"},
    {1, "FSDG", "File Downgrade (NITF02.10/NSIF only)"},
    {8, "FSDGDT", "File Downgrade Date (NITF02.10/NSIF only)"},
    {6, "FSDWNG", "File Security Downgrade (NITF02.00 only)"},
    {40, "FSDEVT", "File Downgrading event (NITF02.00 only)"},
    {43, "FSCLTX", "File Classification Text (NITF02.10/NSIF only)"},
    {1, "FSCATP", "File Classification Authority Type (NITF02.10/NSIF only)"},
    {40, "FSCAUT", "File Classification Authority"},
    {1, "FSCRSN", "File Classification Reason (NITF02.10/NSIF only)"},
    {8, "FSSRDT", "File Security Source Date (NITF02.10/NSIF only)"},
    {15, "FSCTLN", "File Security Control Number"},
    {5, "FSCOP", "File Copy Number"},
    {5, "FSCPYS", "File Number of Copies"},
    {24, "ONAME", "Originator Name"},
    {18, "OPHONE", "Originator Phone Number"},
    {10, "IID1", "Image Identifier 1"},
    {14, "IDATIM", "Image Date and Time"},
    {17, "TGTID", "Target Identifier"},
    {80, "IID2", "Image Identifier 2 (NITF02.10/NSIF only)"},
    {80, "ITITLE", "Image Title (NITF02.00 only)"},
    {1, "ISCLAS", "Image Security Classification"},
    {2, "ISCLSY", "Image Classification Security System (NITF02.10/NSIF only)"},
    {11, "ISCODE", "Image Codewords"},
    {2, "ISCTLH", "Image Control and Handling"},
    {20, "ISREL", "Image Releasing Instructions (NITF02.10/NSIF only)"},
    {2, "ISDCTP", "Image Declassification Type (NITF02.10/NSIF only)"},
    {8, "ISDCDT", "Image Declassification Date (NITF02.10/NSIF only)"},
    {4, "ISDCXM", "Image Declassification Exemption (NITF02.10/NSIF only)"},
    {1, "ISDG", "Image Downgrade (NITF02.10/NSIF only)"},
    {8, "ISDGDT", "Image Downgrade Date (NITF02.10/NSIF only)"},
    {6, "ISDWNG", "Image Security Downgrade (NITF02.00 only)"},
    {40, "ISDEVT", "Image Downgrading event (NITF02.00 only)"},
    {43, "ISCLTX", "Image Classification Text (NITF02.10/NSIF only)"},
    {1, "ISCATP", "Image Classification Authority Type (NITF02.10/NSIF only)"},
    {40, "ISCAUT", "Image Classification Authority"},
    {1, "ISCRSN", "Image Classification Reason (NITF02.10/NSIF only)"},
    {8, "ISSRDT", "Image Security Source Date (NITF02.10/NSIF only)"},
    {15, "ISCTLN", "Image Security Control Number (NITF02.10/NSIF only)"},
    {42, "ISORCE", "Image Source"},
    {8, "ICAT", "Image Category"},
    {2, "ABPP", "Actual Bits-Per-Pixel Per Band"},
    {1, "PJUST", "Pixel Justification"},
    {720, "ICOM", "Image Comments (up to 9x80 characters)"},
    {3, "IDLVL", "Image Display Level"},
    {3, "IALVL", "Image Attachment Level"},
    {5, "ILOCROW", "Image Location Row"},
    {5, "ILOCCOL", "Image Location Column"},
};

/* Keep in sync with NITFWriteBLOCKA */
static const char *const apszFieldsBLOCKA[] = {
    "BLOCK_INSTANCE", "0",     "2",    "N_GRAY",        "2",  "5",
    "L_LINES",        "7",     "5",    "LAYOVER_ANGLE", "12", "3",
    "SHADOW_ANGLE",   "15",    "3",    "BLANKS",        "18", "16",
    "FRLC_LOC",       "34",    "21",   "LRLC_LOC",      "55", "21",
    "LRFC_LOC",       "76",    "21",   "FRFC_LOC",      "97", "21",
    nullptr,          nullptr, nullptr};

/************************************************************************/
/*                              NITFDriver                              */
/************************************************************************/

class NITFDriver final : public GDALDriver
{
    std::recursive_mutex m_oMutex{};
    bool m_bCreationOptionListInitialized = false;
    void InitCreationOptionList();

  public:
    const char *GetMetadataItem(const char *pszName,
                                const char *pszDomain) override;

    CSLConstList GetMetadata(const char *pszDomain) override
    {
        std::lock_guard oLock(m_oMutex);
        InitCreationOptionList();
        return GDALDriver::GetMetadata(pszDomain);
    }
};

/************************************************************************/
/*                    NITFDriver::GetMetadataItem()                     */
/************************************************************************/

const char *NITFDriver::GetMetadataItem(const char *pszName,
                                        const char *pszDomain)
{
    std::lock_guard oLock(m_oMutex);
    if (EQUAL(pszName, GDAL_DMD_CREATIONOPTIONLIST))
    {
        InitCreationOptionList();
    }
    return GDALDriver::GetMetadataItem(pszName, pszDomain);
}

/************************************************************************/
/*                       InitCreationOptionList()                       */
/************************************************************************/

void NITFDriver::InitCreationOptionList()
{
    if (m_bCreationOptionListInitialized)
        return;
    m_bCreationOptionListInitialized = true;

    const bool bHasJP2ECW = GDALGetDriverByName("JP2ECW") != nullptr;
    const bool bHasJP2KAK = GDALGetDriverByName("JP2KAK") != nullptr;
    const bool bHasJP2OPENJPEG = GDALGetDriverByName("JP2OPENJPEG") != nullptr;
    const bool bHasJPEG2000Drivers =
        bHasJP2ECW || bHasJP2KAK || bHasJP2OPENJPEG;

    CPLString osCreationOptions =
        "<CreationOptionList>"
        "   <Option name='IC' type='string-select' default='NC' "
        "description='Compression mode. NC=no compression. "
#ifdef JPEG_SUPPORTED
        "C3/M3=JPEG compression. "
#endif
        "C4=VQ compression (only for PRODUCT_TYPE=CADRG). ";

    if (bHasJPEG2000Drivers)
        osCreationOptions +=
            "C8=JP2 compression through the JPEG2000 write capable drivers";

    osCreationOptions += "'>"
                         "       <Value>NC</Value>"
#ifdef JPEG_SUPPORTED
                         "       <Value>C3</Value>"
                         "       <Value>M3</Value>"
#endif
                         "       <Value>C4</Value>";

    if (bHasJPEG2000Drivers)
        osCreationOptions += "       <Value>C8</Value>";

    osCreationOptions += "   </Option>";

#if !defined(JPEG_SUPPORTED)
    if (bHasJPEG2000Drivers)
#endif
    {
        osCreationOptions +=
            "   <Option name='QUALITY' type='string' "
            "description='JPEG (10-100) or JPEG2000 quality, possibly as a"
            "separated list of values for JPEG2000_DRIVER=JP2OPENJPEG' "
            "default='75'/>";
    }

#ifdef JPEG_SUPPORTED
    osCreationOptions +=
        "   <Option name='PROGRESSIVE' type='boolean' description='JPEG "
        "progressive mode'/>"
        "   <Option name='RESTART_INTERVAL' type='int' description='Restart "
        "interval (in MCUs). -1 for auto, 0 for none, > 0 for user specified' "
        "default='-1'/>";
#endif
    osCreationOptions +=
        "   <Option name='NUMI' type='int' default='1' description='Number of "
        "images to create (1-999). Only works with IC=NC if "
        "WRITE_ONLY_FIRST_IMAGE=NO'/>"
        "   <Option name='WRITE_ONLY_FIRST_IMAGE' type='boolean' default='NO' "
        "description='To be used with NUMI. If YES, only write first image. "
        "Subsequent one must be written with APPEND_SUBDATASET=YES'/>";

    if (bHasJPEG2000Drivers)
    {
        osCreationOptions +=
            "   <Option name='TARGET' type='float' description='For JP2 only. "
            "Compression Percentage'/>"
            "   <Option name='PROFILE' type='string-select' description='For "
            "JP2 only.'>";

        if (bHasJP2ECW)
        {
            osCreationOptions += "       <Value>BASELINE_0</Value>";
        }
        if (bHasJP2ECW || bHasJP2OPENJPEG)
        {
            osCreationOptions +=
                "       <Value>BASELINE_1</Value>"
                "       <Value>BASELINE_2</Value>"
                "       <Value>NPJE</Value>"
                "       <Value>NPJE_VISUALLY_LOSSLESS</Value>"
                "       <Value>NPJE_NUMERICALLY_LOSSLESS</Value>";
        }
        if (bHasJP2ECW)
        {
            osCreationOptions += "       <Value>EPJE</Value>";
        }
        osCreationOptions +=
            "   </Option>"
            "   <Option name='JPEG2000_DRIVER' type='string-select' "
            "description='Short name of the JPEG2000 driver'>";
        if (bHasJP2OPENJPEG)
            osCreationOptions += "       <Value>JP2OPENJPEG</Value>";
        if (bHasJP2ECW)
            osCreationOptions += "       <Value>JP2ECW</Value>";
        if (bHasJP2KAK)
            osCreationOptions += "       <Value>JP2KAK</Value>";
        osCreationOptions += "   </Option>"
                             "   <Option name='J2KLRA' type='boolean' "
                             "description='Write J2KLRA TRE'/>";
    }

    osCreationOptions +=
        "   <Option name='ICORDS' type='string-select' description='To ensure "
        "that space will be reserved for geographic corner coordinates in DMS "
        "(G), in decimal degrees (D), UTM North (N) or UTM South (S)'>"
        "       <Value>G</Value>"
        "       <Value>D</Value>"
        "       <Value>N</Value>"
        "       <Value>S</Value>"
        "   </Option>"
        "   <Option name='IGEOLO' type='string' description='Image corner "
        "coordinates. "
        "Normally automatically set. If specified, ICORDS must also be "
        "specified'/>"
        "   <Option name='FHDR' type='string-select' description='File "
        "version' default='NITF02.10'>"
        "       <Value>NITF02.10</Value>"
        "       <Value>NSIF01.00</Value>"
        "       <Value>NITF02.00</Value>"
        "   </Option>"
        "   <Option name='IREP' type='string' description='Set to RGB/LUT to "
        "reserve space for a color table for each output band. (Only needed "
        "for Create() method, not CreateCopy())'/>"
        "   <Option name='IREPBAND' type='string' description='Comma separated "
        "list of band IREPBANDs in band order'/>"
        "   <Option name='ISUBCAT' type='string' description='Comma separated "
        "list of band ISUBCATs in band order'/>"
        "   <Option name='LUT_SIZE' type='integer' description='Set to control "
        "the size of pseudocolor tables for RGB/LUT bands' default='256'/>"
        "   <Option name='BLOCKXSIZE' type='int' description='Set the block "
        "width'/>"
        "   <Option name='BLOCKYSIZE' type='int' description='Set the block "
        "height'/>"
        "   <Option name='BLOCKSIZE' type='int' description='Set the block "
        "with and height. Overridden by BLOCKXSIZE and BLOCKYSIZE'/>"
        "   <Option name='TEXT' type='string' description='TEXT options as "
        "text-option-name=text-option-content'/>"
        "   <Option name='CGM' type='string' description='CGM options in "
        "cgm-option-name=cgm-option-content'/>";

    for (unsigned int i = 0;
         i < sizeof(asFieldDescription) / sizeof(asFieldDescription[0]); i++)
    {
        if (EQUAL(asFieldDescription[i].pszName, "ABPP"))
        {
            osCreationOptions +=
                CPLString().Printf("   <Option name='%s' alias='NBITS' "
                                   "type='string' description='%s' "
                                   "maxsize='%d'/>",
                                   asFieldDescription[i].pszName,
                                   asFieldDescription[i].pszDescription,
                                   asFieldDescription[i].nMaxLen);
        }
        else
        {
            osCreationOptions += CPLString().Printf(
                "   <Option name='%s' type='string' description='%s' "
                "maxsize='%d'/>",
                asFieldDescription[i].pszName,
                asFieldDescription[i].pszDescription,
                asFieldDescription[i].nMaxLen);
        }
    }

    osCreationOptions +=
        "   <Option name='TRE' type='string' description='Under the format "
        "TRE=tre-name,tre-contents'/>"
        "   <Option name='FILE_TRE' type='string' description='Under the "
        "format FILE_TRE=tre-name,tre-contents'/>"
        "   <Option name='RESERVE_SPACE_FOR_TRE_OVERFLOW' type='boolean' "
        "description='Set to true to reserve space for IXSOFL when writing a "
        "TRE_OVERFLOW DES'/>"
        "   <Option name='BLOCKA_BLOCK_COUNT' type='int'/>"
        "   <Option name='DES' type='string' description='Under the format "
        "DES=des-name=des-contents'/>"
        "   <Option name='NUMDES' type='int' default='0' description='Number "
        "of DES segments. Only to be used on first image segment'/>";
    for (unsigned int i = 0; apszFieldsBLOCKA[i] != nullptr; i += 3)
    {
        char szFieldDescription[128];
        snprintf(szFieldDescription, sizeof(szFieldDescription),
                 "   <Option name='BLOCKA_%s_*' type='string' maxsize='%d'/>",
                 apszFieldsBLOCKA[i], atoi(apszFieldsBLOCKA[i + 2]));
        osCreationOptions += szFieldDescription;
    }
    osCreationOptions +=
        "   <Option name='SDE_TRE' type='boolean' description='Write GEOLOB "
        "and GEOPSB TREs (only geographic SRS for now)' default='NO'/>"
        "   <Option name='RPC00B' type='boolean' description='Write RPC00B TRE "
        "(either from source TRE, or from RPC metadata)' default='YES'/>"
        "   <Option name='RPCTXT' type='boolean' description='Write out "
        "_RPC.TXT file' default='NO'/>"
        "   <Option name='USE_SRC_NITF_METADATA' type='boolean' "
        "description='Whether to use NITF source metadata in NITF-to-NITF "
        "conversions' default='YES'/>"
        "   <Option name='PRODUCT_TYPE' type='string-select' description='"
        "Sub-specification the output dataset should respect' "
        "default='REGULAR'>"
        "       <Value>REGULAR</Value>"
        "       <Value>CADRG</Value>"
        "   </Option>"
        "   <Option name='SCALE' type='string' min='1000' max='20000000' "
        "description='Reciprocal scale to use when generating output frames. "
        "Special value GUESS can be used. Only used when PRODUCT_TYPE=CADRG'/>"
        "   <Option name='COLOR_QUANTIZATION_BITS' type='int' min='5' max='8' "
        "default='5' description='"
        "Number of bits per R,G,B color component used during color palette "
        "computation. The higher the better quality and slower computation "
        "time. Only used when PRODUCT_TYPE=CADRG'/>"
        "   <Option name='COLOR_TABLE_PER_FRAME' type='boolean' default='NO' "
        "description='Whether the color table should be optimized on the whole "
        "input dataset, or per output frame. "
        "Only used when PRODUCT_TYPE=CADRG'/>"
        "   <Option name='DPI' type='float' description='"
        "Dot-Per-Inch value that may need to be specified together with SCALE. "
        "Only used when PRODUCT_TYPE=CADRG' min='1' max='7200'/>"
        "   <Option name='ZONE' type='string' description='"
        "ARC Zone to which restrict generation of CADRG frames (1 to 9, A to "
        "H, J)."
        "Only used when PRODUCT_TYPE=CADRG'/>"
        "   <Option name='SERIES_CODE' type='string-select' description='"
        "Two-letter code specifying the map/chart type. Only used when "
        "PRODUCT_TYPE=CADRG' default='MM'>"
        "       <Value>GN</Value>"
        "       <Value>JN</Value>"
        "       <Value>ON</Value>"
        "       <Value>TP</Value>"
        "       <Value>LF</Value>"
        "       <Value>JG</Value>"
        "       <Value>JA</Value>"
        "       <Value>JR</Value>"
        "       <Value>TF</Value>"
        "       <Value>AT</Value>"
        "       <Value>TC</Value>"
        "       <Value>TL</Value>"
        "       <Value>HA</Value>"
        "       <Value>CO</Value>"
        "       <Value>OA</Value>"
        "       <Value>CG</Value>"
        "       <Value>CM</Value>"
        "       <Value>MM</Value>"
        "       <OtherValues/>"
        "   </Option>"
        "   <Option name='RESAMPLING' type='string-select' description='"
        "Resampling method used during CADRG frame creation' "
        "default='CUBIC'>"
        "       <Value>CUBIC</Value>"
        "       <Value>BILINEAR</Value>"
        "       <Value>LANCZOS</Value>"
        "       <Value>NEAREST</Value>"
        "   </Option>"
        "   <Option name='VERSION_NUMBER' type='string' description='"
        "Two letter version number (using letters among 0-9, A-H and J). "
        "Only used when PRODUCT_TYPE=CADRG' default='01'/>"
        "   <Option name='PRODUCER_CODE_ID' type='string' description='"
        "One letter code indicating the data producer. Only used when "
        "PRODUCT_TYPE=CADRG' default='0'/>"
        "   <Option name='SECURITY_COUNTRY_CODE' type='string' description='"
        "Two letter country ISO code of the security classification'/>"
        "   <Option name='CURRENCY_DATE' type='string' description='"
        "Date of the most recent revision to the RPF product, as YYYYMMDD. "
        "Can also be set to empty string or special value NOW. "
        "Only used when PRODUCT_TYPE=CADRG'/>"
        "   <Option name='PRODUCTION_DATE' type='string' description='"
        "Date that the source data was transferred to RPF format, as YYYYMMDD. "
        "Can also be set to empty string or special value NOW. "
        "Only used when PRODUCT_TYPE=CADRG'/>"
        "   <Option name='SIGNIFICANT_DATE' type='string' description='"
        "Date describing the basic date of the source produc, as YYYYMMDD. "
        "Can also be set to empty string or special value NOW. "
        "Only used when PRODUCT_TYPE=CADRG'/>"
        "   <Option name='DATA_SERIES_DESIGNATION' type='string' "
        "description='Short title for the identification of a group of products"
        " usually having the same scale and/or cartographic specification "
        "(e.g. JOG 1501A). Up to 10 characters. Only used when "
        "PRODUCT_TYPE=CADRG'/>"
        "   <Option name='MAP_DESIGNATION' type='string' "
        "description='Designation, within the data series, of the hardcopy "
        "source (e.g. G18 if the hardcopy source is ONC G18). Up to 8 "
        "characters. Only used when PRODUCT_TYPE=CADRG'/>"
        "</CreationOptionList>";

    SetMetadataItem(GDAL_DMD_CREATIONOPTIONLIST, osCreationOptions);
}

void GDALRegister_NITF()

{
    if (GDALGetDriverByName(NITF_DRIVER_NAME) != nullptr)
        return;

    GDALDriver *poDriver = new NITFDriver();
    NITFDriverSetCommonMetadata(poDriver);

    poDriver->pfnOpen = NITFDataset::Open;
    poDriver->pfnCreate = NITFDataset::NITFDatasetCreate;
    poDriver->pfnCreateCopy = NITFDataset::NITFCreateCopy;

    GetGDALDriverManager()->RegisterDriver(poDriver);

#ifdef NITF_PLUGIN
    GDALRegister_RPFTOC();
    GDALRegister_ECRGTOC();
#endif
}
