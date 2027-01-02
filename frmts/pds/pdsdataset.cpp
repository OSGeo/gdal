/******************************************************************************
 *
 * Project:  PDS Driver; Planetary Data System Format
 * Purpose:  Implementation of PDSDataset
 * Author:   Trent Hare (thare at usgs.gov),
 *           Robert Soricone (rsoricone at usgs.gov)
 *
 * NOTE: Original code authored by Trent and Robert and placed in the public
 * domain as per US government policy.  I have (within my rights) appropriated
 * it and placed it under the following license.  This is not intended to
 * diminish Trent and Roberts contribution.
 ******************************************************************************
 * Copyright (c) 2007, Frank Warmerdam <warmerdam at pobox.com>
 * Copyright (c) 2008-2013, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

// Set up PDS NULL values
constexpr int PDS_NULL1 = 0;
constexpr int PDS_NULL2 = -32768;
// #define NULL3 -0.3402822655089E+39
// Same as ESRI_GRID_FLOAT_NO_DATA
// #define NULL3 -340282346638528859811704183484516925440.0
constexpr double PDS_NULL3 = -3.4028226550889044521e+38;

#include "cpl_string.h"
#include "gdal_frmts.h"
#include "gdal_proxy.h"
#include "nasakeywordhandler.h"
#include "ogr_spatialref.h"
#include "rawdataset.h"
#include "cpl_safemaths.hpp"
#include "vicardataset.h"
#include "pdsdrivercore.h"

#include <cmath>
#include <optional>

enum PDSLayout
{
    PDS_BSQ,
    PDS_BIP,
    PDS_BIL
};

/************************************************************************/
/* ==================================================================== */
/*                             PDSDataset                               */
/* ==================================================================== */
/************************************************************************/

class PDSDataset final : public RawDataset
{
    VSILFILE *fpImage{};  // image data file.
    GDALDataset *poCompressedDS{};

    NASAKeywordHandler oKeywords{};

    bool bGotTransform{};
    GDALGeoTransform m_gt{};

    OGRSpatialReference m_oSRS{};

    CPLString osTempResult{};

    CPLString osExternalCube{};
    CPLString m_osImageFilename{};

    CPLStringList m_aosPDSMD{};

    void ParseSRS();
    int ParseCompressedImage();
    int ParseImage(const CPLString &osPrefix,
                   const CPLString &osFilenamePrefix);
    static CPLString CleanString(const CPLString &osInput);

    const char *GetKeyword(const std::string &osPath,
                           const char *pszDefault = "");
    const char *GetKeywordSub(const std::string &osPath, int iSubscript,
                              const char *pszDefault = "");
    const char *GetKeywordUnit(const char *pszPath, int iSubscript,
                               const char *pszDefault = "");

    CPL_DISALLOW_COPY_ASSIGN(PDSDataset)

  protected:
    int CloseDependentDatasets() override;

    CPLErr Close(GDALProgressFunc = nullptr, void * = nullptr) override;

  public:
    PDSDataset();
    ~PDSDataset() override;

    CPLErr GetGeoTransform(GDALGeoTransform &gt) const override;
    const OGRSpatialReference *GetSpatialRef() const override;

    char **GetFileList(void) override;

    CPLErr IBuildOverviews(const char *, int, const int *, int, const int *,
                           GDALProgressFunc, void *,
                           CSLConstList papszOptions) override;

    CPLErr IRasterIO(GDALRWFlag, int, int, int, int, void *, int, int,
                     GDALDataType, int, BANDMAP_TYPE, GSpacing nPixelSpace,
                     GSpacing nLineSpace, GSpacing nBandSpace,
                     GDALRasterIOExtraArg *psExtraArg) override;

    bool GetRawBinaryLayout(GDALDataset::RawBinaryLayout &) override;

    char **GetMetadataDomainList() override;
    CSLConstList GetMetadata(const char *pszDomain = "") override;

    static GDALDataset *Open(GDALOpenInfo *);
    static GDALDataset *Create(const char *pszFilename, int nXSize, int nYSize,
                               int nBands, GDALDataType eType,
                               CSLConstList papszParamList);
};

/************************************************************************/
/*                             PDSDataset()                             */
/************************************************************************/

PDSDataset::PDSDataset()
{
    m_oSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
}

/************************************************************************/
/*                            ~PDSDataset()                             */
/************************************************************************/

PDSDataset::~PDSDataset()

{
    PDSDataset::Close();
}

/************************************************************************/
/*                               Close()                                */
/************************************************************************/

CPLErr PDSDataset::Close(GDALProgressFunc, void *)
{
    CPLErr eErr = CE_None;
    if (nOpenFlags != OPEN_FLAGS_CLOSED)
    {
        if (PDSDataset::FlushCache(true) != CE_None)
            eErr = CE_Failure;
        if (fpImage)
        {
            if (VSIFCloseL(fpImage) != 0)
                eErr = CE_Failure;
        }

        PDSDataset::CloseDependentDatasets();
        if (GDALPamDataset::Close() != CE_None)
            eErr = CE_Failure;
    }
    return eErr;
}

/************************************************************************/
/*                       CloseDependentDatasets()                       */
/************************************************************************/

int PDSDataset::CloseDependentDatasets()
{
    int bHasDroppedRef = GDALPamDataset::CloseDependentDatasets();

    if (poCompressedDS)
    {
        bHasDroppedRef = FALSE;
        delete poCompressedDS;
        poCompressedDS = nullptr;
    }

    for (int iBand = 0; iBand < nBands; iBand++)
    {
        delete papoBands[iBand];
    }
    nBands = 0;

    return bHasDroppedRef;
}

/************************************************************************/
/*                            GetFileList()                             */
/************************************************************************/

char **PDSDataset::GetFileList()

{
    char **papszFileList = RawDataset::GetFileList();

    if (poCompressedDS != nullptr)
    {
        char **papszCFileList = poCompressedDS->GetFileList();

        papszFileList = CSLInsertStrings(papszFileList, -1, papszCFileList);
        CSLDestroy(papszCFileList);
    }

    if (!osExternalCube.empty())
    {
        papszFileList = CSLAddString(papszFileList, osExternalCube);
    }

    return papszFileList;
}

/************************************************************************/
/*                          IBuildOverviews()                           */
/************************************************************************/

CPLErr PDSDataset::IBuildOverviews(const char *pszResampling, int nOverviews,
                                   const int *panOverviewList, int nListBands,
                                   const int *panBandList,
                                   GDALProgressFunc pfnProgress,
                                   void *pProgressData,
                                   CSLConstList papszOptions)
{
    if (poCompressedDS != nullptr)
        return poCompressedDS->BuildOverviews(
            pszResampling, nOverviews, panOverviewList, nListBands, panBandList,
            pfnProgress, pProgressData, papszOptions);

    return RawDataset::IBuildOverviews(
        pszResampling, nOverviews, panOverviewList, nListBands, panBandList,
        pfnProgress, pProgressData, papszOptions);
}

/************************************************************************/
/*                             IRasterIO()                              */
/************************************************************************/

CPLErr PDSDataset::IRasterIO(GDALRWFlag eRWFlag, int nXOff, int nYOff,
                             int nXSize, int nYSize, void *pData, int nBufXSize,
                             int nBufYSize, GDALDataType eBufType,
                             int nBandCount, BANDMAP_TYPE panBandMap,
                             GSpacing nPixelSpace, GSpacing nLineSpace,
                             GSpacing nBandSpace,
                             GDALRasterIOExtraArg *psExtraArg)

{
    if (poCompressedDS != nullptr)
        return poCompressedDS->RasterIO(eRWFlag, nXOff, nYOff, nXSize, nYSize,
                                        pData, nBufXSize, nBufYSize, eBufType,
                                        nBandCount, panBandMap, nPixelSpace,
                                        nLineSpace, nBandSpace, psExtraArg);

    return RawDataset::IRasterIO(eRWFlag, nXOff, nYOff, nXSize, nYSize, pData,
                                 nBufXSize, nBufYSize, eBufType, nBandCount,
                                 panBandMap, nPixelSpace, nLineSpace,
                                 nBandSpace, psExtraArg);
}

/************************************************************************/
/*                           GetSpatialRef()                            */
/************************************************************************/

const OGRSpatialReference *PDSDataset::GetSpatialRef() const
{
    if (!m_oSRS.IsEmpty())
        return &m_oSRS;
    return GDALPamDataset::GetSpatialRef();
}

/************************************************************************/
/*                          GetGeoTransform()                           */
/************************************************************************/

CPLErr PDSDataset::GetGeoTransform(GDALGeoTransform &gt) const

{
    if (bGotTransform)
    {
        gt = m_gt;
        return CE_None;
    }

    return GDALPamDataset::GetGeoTransform(gt);
}

/************************************************************************/
/*                              ParseSRS()                              */
/************************************************************************/

void PDSDataset::ParseSRS()

{
    const char *pszFilename = GetDescription();

    CPLString osPrefix;
    if (strlen(GetKeyword("IMAGE_MAP_PROJECTION.MAP_PROJECTION_TYPE")) == 0 &&
        strlen(GetKeyword(
            "UNCOMPRESSED_FILE.IMAGE_MAP_PROJECTION.MAP_PROJECTION_TYPE")) != 0)
        osPrefix = "UNCOMPRESSED_FILE.";

    /* ==================================================================== */
    /*      Get the geotransform.                                           */
    /* ==================================================================== */
    /***********   Grab Cellsize ************/
    // example:
    // MAP_SCALE   = 14.818 <KM/PIXEL>
    // added search for unit (only checks for CM, KM - defaults to Meters)
    // Georef parameters
    double dfXDim = 1.0;
    double dfYDim = 1.0;

    const char *value = GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.MAP_SCALE");
    if (strlen(value) > 0)
    {
        dfXDim = CPLAtof(value);
        dfYDim = CPLAtof(value) * -1;

        CPLString osKey(osPrefix + "IMAGE_MAP_PROJECTION.MAP_SCALE");
        CPLString unit = GetKeywordUnit(osKey, 2);  // KM
        // value = GetKeywordUnit("IMAGE_MAP_PROJECTION.MAP_SCALE",3); //PIXEL
        if ((cpl::equals_ci(unit, "M")) || (cpl::equals_ci(unit, "METER")) ||
            (cpl::equals_ci(unit, "METERS")))
        {
            // do nothing
        }
        else if (cpl::equals_ci(unit, "CM"))
        {
            // convert from cm to m
            dfXDim = dfXDim / 100.0;
            dfYDim = dfYDim / 100.0;
        }
        else
        {
            // defaults to convert km to m
            dfXDim = dfXDim * 1000.0;
            dfYDim = dfYDim * 1000.0;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Calculate upper left corner of pixel in meters from the         */
    /*      upper  left center pixel sample/line offsets.  It doesn't       */
    /*      mean the defaults will work for every PDS image, as these       */
    /*      values are used inconsistently.  Thus we have included          */
    /*      conversion options to allow the user to override the            */
    /*      documented PDS3 default. Jan. 2011, for known mapping issues    */
    /*      see GDAL PDS page or mapping within ISIS3 source (USGS)         */
    /*      $ISIS3DATA/base/translations/pdsProjectionLineSampToXY.def      */
    /* -------------------------------------------------------------------- */

    // defaults should be correct for what is documented in the PDS3 standard

    // https://trac.osgeo.org/gdal/ticket/5941 has the history of the default
    /* value of PDS_SampleProjOffset_Shift and PDS_LineProjOffset_Shift */
    // coverity[tainted_data]
    double dfSampleOffset_Shift =
        CPLAtof(CPLGetConfigOption("PDS_SampleProjOffset_Shift", "0.5"));

    // coverity[tainted_data]
    const double dfLineOffset_Shift =
        CPLAtof(CPLGetConfigOption("PDS_LineProjOffset_Shift", "0.5"));

    // coverity[tainted_data]
    const double dfSampleOffset_Mult =
        CPLAtof(CPLGetConfigOption("PDS_SampleProjOffset_Mult", "-1.0"));

    // coverity[tainted_data]
    const double dfLineOffset_Mult =
        CPLAtof(CPLGetConfigOption("PDS_LineProjOffset_Mult", "1.0"));

    /***********   Grab LINE_PROJECTION_OFFSET ************/
    double dfULYMap = 0.5;

    value =
        GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.LINE_PROJECTION_OFFSET");
    if (strlen(value) > 0)
    {
        const double yulcenter = CPLAtof(value);
        dfULYMap =
            ((yulcenter + dfLineOffset_Shift) * -dfYDim * dfLineOffset_Mult);
        // notice dfYDim is negative here which is why it is again negated here
    }
    /***********   Grab SAMPLE_PROJECTION_OFFSET ************/
    double dfULXMap = 0.5;

    value =
        GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.SAMPLE_PROJECTION_OFFSET");
    if (strlen(value) > 0)
    {
        const double xulcenter = CPLAtof(value);
        dfULXMap =
            ((xulcenter + dfSampleOffset_Shift) * dfXDim * dfSampleOffset_Mult);
    }

    /* ==================================================================== */
    /*      Get the coordinate system.                                      */
    /* ==================================================================== */

    /***********  Grab TARGET_NAME  ************/
    /**** This is the planets name i.e. MARS ***/
    const CPLString target_name = CleanString(GetKeyword("TARGET_NAME"));

    /**********   Grab MAP_PROJECTION_TYPE *****/
    const CPLString map_proj_name = CleanString(
        GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.MAP_PROJECTION_TYPE"));

    /******  Grab semi_major & convert to KM ******/
    const double semi_major =
        CPLAtof(GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.A_AXIS_RADIUS")) *
        1000.0;

    /******  Grab semi-minor & convert to KM ******/
    const double semi_minor =
        CPLAtof(GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.C_AXIS_RADIUS")) *
        1000.0;

    /***********   Grab CENTER_LAT ************/
    const double center_lat =
        CPLAtof(GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.CENTER_LATITUDE"));

    /***********   Grab CENTER_LON ************/
    const double center_lon =
        CPLAtof(GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.CENTER_LONGITUDE"));

    /**********   Grab 1st std parallel *******/
    const double first_std_parallel = CPLAtof(
        GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.FIRST_STANDARD_PARALLEL"));

    /**********   Grab 2nd std parallel *******/
    const double second_std_parallel = CPLAtof(
        GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.SECOND_STANDARD_PARALLEL"));

    /*** grab  PROJECTION_LATITUDE_TYPE = "PLANETOCENTRIC" ****/
    // Need to further study how ocentric/ographic will effect the gdal library.
    // So far we will use this fact to define a sphere or ellipse for some
    // projections Frank - may need to talk this over
    char bIsGeographic = TRUE;
    value =
        GetKeyword(osPrefix + "IMAGE_MAP_PROJECTION.COORDINATE_SYSTEM_NAME");
    if (EQUAL(value, "PLANETOCENTRIC"))
        bIsGeographic = FALSE;

    const double dfLongitudeMulFactor =
        EQUAL(GetKeyword("IMAGE_MAP_PROJECTION.POSITIVE_LONGITUDE_DIRECTION",
                         "EAST"),
              "EAST")
            ? 1
            : -1;

    /**   Set oSRS projection and parameters --- all PDS supported types added
    if apparently supported in oSRS "AITOFF",  ** Not supported in GDAL??
          "ALBERS",
          "BONNE",
          "BRIESEMEISTER",   ** Not supported in GDAL??
          "CYLINDRICAL EQUAL AREA",
          "EQUIDISTANT",
          "EQUIRECTANGULAR",
          "GNOMONIC",
          "HAMMER",    ** Not supported in GDAL??
          "HENDU",     ** Not supported in GDAL??
          "LAMBERT AZIMUTHAL EQUAL AREA",
          "LAMBERT CONFORMAL",
          "MERCATOR",
          "MOLLWEIDE",
          "OBLIQUE CYLINDRICAL",
          "ORTHOGRAPHIC",
          "SIMPLE CYLINDRICAL",
          "SINUSOIDAL",
          "STEREOGRAPHIC",
          "TRANSVERSE MERCATOR",
          "VAN DER GRINTEN",     ** Not supported in GDAL??
          "WERNER"     ** Not supported in GDAL??
    **/
    CPLDebug("PDS", "using projection %s\n\n", map_proj_name.c_str());

    bool bProjectionSet = true;
    OGRSpatialReference oSRS;
    oSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

    if ((cpl::equals_ci(map_proj_name, "EQUIRECTANGULAR")) ||
        (cpl::equals_ci(map_proj_name, "SIMPLE_CYLINDRICAL")) ||
        (cpl::equals_ci(map_proj_name, "EQUIDISTANT")))
    {
        oSRS.SetEquirectangular2(0.0, center_lon, center_lat, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "ORTHOGRAPHIC"))
    {
        oSRS.SetOrthographic(center_lat, center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "SINUSOIDAL"))
    {
        oSRS.SetSinusoidal(center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "MERCATOR"))
    {
        if (center_lat == 0.0 && first_std_parallel != 0.0)
        {
            oSRS.SetMercator2SP(first_std_parallel, center_lat, center_lon, 0,
                                0);
        }
        else
        {
            oSRS.SetMercator(center_lat, center_lon, 1, 0, 0);
        }
    }
    else if (cpl::equals_ci(map_proj_name, "STEREOGRAPHIC"))
    {
        if ((std::fabs(center_lat) - 90) < 0.0000001)
        {
            oSRS.SetPS(center_lat, center_lon, 1, 0, 0);
        }
        else
            oSRS.SetStereographic(center_lat, center_lon, 1, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "POLAR_STEREOGRAPHIC"))
    {
        oSRS.SetPS(center_lat, center_lon, 1, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "TRANSVERSE_MERCATOR"))
    {
        oSRS.SetTM(center_lat, center_lon, 1, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "LAMBERT_CONFORMAL_CONIC"))
    {
        oSRS.SetLCC(first_std_parallel, second_std_parallel, center_lat,
                    center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "LAMBERT_AZIMUTHAL_EQUAL_AREA"))
    {
        oSRS.SetLAEA(center_lat, center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "CYLINDRICAL_EQUAL_AREA"))
    {
        oSRS.SetCEA(first_std_parallel, center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "MOLLWEIDE"))
    {
        oSRS.SetMollweide(center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "ALBERS"))
    {
        oSRS.SetACEA(first_std_parallel, second_std_parallel, center_lat,
                     center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "BONNE"))
    {
        oSRS.SetBonne(first_std_parallel, center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "GNOMONIC"))
    {
        oSRS.SetGnomonic(center_lat, center_lon, 0, 0);
    }
    else if (cpl::equals_ci(map_proj_name, "OBLIQUE_CYLINDRICAL"))
    {
        const double poleLatitude = CPLAtof(GetKeyword(
            osPrefix + "IMAGE_MAP_PROJECTION.OBLIQUE_PROJ_POLE_LATITUDE"));
        const double poleLongitude =
            CPLAtof(GetKeyword(
                osPrefix +
                "IMAGE_MAP_PROJECTION.OBLIQUE_PROJ_POLE_LONGITUDE")) *
            dfLongitudeMulFactor;
        const double poleRotation = CPLAtof(GetKeyword(
            osPrefix + "IMAGE_MAP_PROJECTION.OBLIQUE_PROJ_POLE_ROTATION"));
        CPLString oProj4String;
        // ISIS3 rotated pole doesn't use the same conventions than PROJ ob_tran
        // Compare the sign difference in
        // https://github.com/USGS-Astrogeology/ISIS3/blob/3.8.0/isis/src/base/objs/ObliqueCylindrical/ObliqueCylindrical.cpp#L244
        // and
        // https://github.com/OSGeo/PROJ/blob/6.2/src/projections/ob_tran.cpp#L34
        // They can be compensated by modifying the poleLatitude to
        // 180-poleLatitude There's also a sign difference for the poleRotation
        // parameter The existence of those different conventions is
        // acknowledged in
        // https://pds-imaging.jpl.nasa.gov/documentation/Cassini_BIDRSIS.PDF in
        // the middle of page 10
        oProj4String.Printf("+proj=ob_tran +o_proj=eqc +o_lon_p=%.17g "
                            "+o_lat_p=%.17g +lon_0=%.17g",
                            -poleRotation, 180 - poleLatitude, poleLongitude);
        oSRS.SetFromUserInput(oProj4String);
    }
    else
    {
        CPLDebug("PDS", "Dataset projection %s is not supported. Continuing...",
                 map_proj_name.c_str());
        bProjectionSet = false;
    }

    if (bProjectionSet)
    {
        // Create projection name, i.e. MERCATOR MARS and set as ProjCS keyword
        CPLString proj_target_name = map_proj_name + " " + target_name;
        oSRS.SetProjCS(proj_target_name);  // set ProjCS keyword

        // The geographic/geocentric name will be the same basic name as the
        // body name 'GCS' = Geographic/Geocentric Coordinate System
        const CPLString geog_name = "GCS_" + target_name;

        // The datum and sphere names will be the same basic name as the planet
        const CPLString datum_name = "D_" + target_name;

        CPLString sphere_name = std::move(target_name);

        // calculate inverse flattening from major and minor axis: 1/f = a/(a-b)
        double iflattening;
        if ((semi_major - semi_minor) < 0.0000001)
            iflattening = 0;
        else
            iflattening = semi_major / (semi_major - semi_minor);

        // Set the body size but take into consideration which proj is being
        // used to help w/ compatibility Notice that most PDS projections are
        // spherical based on the fact that ISIS/PICS are spherical Set the body
        // size but take into consideration which proj is being used to help w/
        // proj4 compatibility The use of a Sphere, polar radius or ellipse here
        // is based on how ISIS does it internally
        if (((cpl::equals_ci(map_proj_name, "STEREOGRAPHIC") &&
              (std::fabs(center_lat) == 90))) ||
            (cpl::equals_ci(map_proj_name, "POLAR_STEREOGRAPHIC")))
        {
            if (bIsGeographic)
            {
                // Geograpraphic, so set an ellipse
                oSRS.SetGeogCS(geog_name, datum_name, sphere_name, semi_major,
                               iflattening, "Reference_Meridian", 0.0);
            }
            else
            {
                // Geocentric, so force a sphere using the semi-minor axis. I
                // hope...
                sphere_name += "_polarRadius";
                oSRS.SetGeogCS(geog_name, datum_name, sphere_name, semi_minor,
                               0.0, "Reference_Meridian", 0.0);
            }
        }
        else if ((cpl::equals_ci(map_proj_name, "SIMPLE_CYLINDRICAL")) ||
                 (cpl::equals_ci(map_proj_name, "EQUIDISTANT")) ||
                 (cpl::equals_ci(map_proj_name, "ORTHOGRAPHIC")) ||
                 (cpl::equals_ci(map_proj_name, "STEREOGRAPHIC")) ||
                 (cpl::equals_ci(map_proj_name, "SINUSOIDAL")))
        {
            // isis uses the spherical equation for these projections so force a
            // sphere
            oSRS.SetGeogCS(geog_name, datum_name, sphere_name, semi_major, 0.0,
                           "Reference_Meridian", 0.0);
        }
        else if (cpl::equals_ci(map_proj_name, "EQUIRECTANGULAR"))
        {
            // isis uses local radius as a sphere, which is pre-calculated in
            // the PDS label as the semi-major
            sphere_name += "_localRadius";
            oSRS.SetGeogCS(geog_name, datum_name, sphere_name, semi_major, 0.0,
                           "Reference_Meridian", 0.0);
        }
        else
        {
            // All other projections: Mercator, Transverse Mercator, Lambert
            // Conformal, etc. Geographic, so set an ellipse
            if (bIsGeographic)
            {
                oSRS.SetGeogCS(geog_name, datum_name, sphere_name, semi_major,
                               iflattening, "Reference_Meridian", 0.0);
            }
            else
            {
                // Geocentric, so force a sphere. I hope...
                oSRS.SetGeogCS(geog_name, datum_name, sphere_name, semi_major,
                               0.0, "Reference_Meridian", 0.0);
            }
        }

        // translate back into a projection string.
        m_oSRS = std::move(oSRS);
    }

    /* ==================================================================== */
    /*      Check for a .prj and world file to override the georeferencing. */
    /* ==================================================================== */
    {
        const CPLString osPath = CPLGetPathSafe(pszFilename);
        const CPLString osName = CPLGetBasenameSafe(pszFilename);
        const std::string osPrjFile =
            CPLFormCIFilenameSafe(osPath, osName, "prj");

        VSILFILE *fp = VSIFOpenL(osPrjFile.c_str(), "r");
        if (fp != nullptr)
        {
            VSIFCloseL(fp);

            char **papszLines = CSLLoad(osPrjFile.c_str());

            m_oSRS.importFromESRI(papszLines);
            CSLDestroy(papszLines);
        }
    }

    if (dfULXMap != 0.5 || dfULYMap != 0.5 || dfXDim != 1.0 || dfYDim != 1.0)
    {
        bGotTransform = TRUE;
        m_gt.xorig = dfULXMap;
        m_gt.xscale = dfXDim;
        m_gt.xrot = 0.0;
        m_gt.yorig = dfULYMap;
        m_gt.yrot = 0.0;
        m_gt.yscale = dfYDim;

        const double rotation = CPLAtof(GetKeyword(
            osPrefix + "IMAGE_MAP_PROJECTION.MAP_PROJECTION_ROTATION"));
        if (rotation != 0)
        {
            const double sin_rot =
                rotation == 90 ? 1.0 : std::sin(rotation / 180 * M_PI);
            const double cos_rot =
                rotation == 90 ? 0.0 : std::cos(rotation / 180 * M_PI);
            const double gt_1 = cos_rot * m_gt.xscale - sin_rot * m_gt.yrot;
            const double gt_2 = cos_rot * m_gt.xrot - sin_rot * m_gt.yscale;
            const double gt_0 = cos_rot * m_gt.xorig - sin_rot * m_gt.yorig;
            const double gt_4 = sin_rot * m_gt.xscale + cos_rot * m_gt.yrot;
            const double gt_5 = sin_rot * m_gt.xrot + cos_rot * m_gt.yscale;
            const double gt_3 = sin_rot * m_gt.xorig + cos_rot * m_gt.yorig;
            m_gt.xscale = gt_1;
            m_gt.xrot = gt_2;
            m_gt.xorig = gt_0;
            m_gt.yrot = gt_4;
            m_gt.yscale = gt_5;
            m_gt.yorig = gt_3;
        }
    }

    if (!bGotTransform)
        bGotTransform =
            CPL_TO_BOOL(GDALReadWorldFile(pszFilename, "psw", m_gt.data()));

    if (!bGotTransform)
        bGotTransform =
            CPL_TO_BOOL(GDALReadWorldFile(pszFilename, "wld", m_gt.data()));
}

/************************************************************************/
/*                         GetRawBinaryLayout()                         */
/************************************************************************/

bool PDSDataset::GetRawBinaryLayout(GDALDataset::RawBinaryLayout &sLayout)
{
    if (!RawDataset::GetRawBinaryLayout(sLayout))
        return false;
    sLayout.osRawFilename = m_osImageFilename;
    return true;
}

/************************************************************************/
/*                         PDSConvertFromHex()                          */
/************************************************************************/

static GUInt32 PDSConvertFromHex(const char *pszVal)
{
    if (!STARTS_WITH_CI(pszVal, "16#"))
        return 0;

    pszVal += 3;
    GUInt32 nVal = 0;
    while (*pszVal != '#' && *pszVal != '\0')
    {
        nVal <<= 4;
        if (*pszVal >= '0' && *pszVal <= '9')
            nVal += *pszVal - '0';
        else if (*pszVal >= 'A' && *pszVal <= 'F')
            nVal += *pszVal - 'A' + 10;
        else
            return 0;
        pszVal++;
    }

    return nVal;
}

/************************************************************************/
/*                             ParseImage()                             */
/************************************************************************/

int PDSDataset::ParseImage(const CPLString &osPrefix,
                           const CPLString &osFilenamePrefix)
{
    /* ------------------------------------------------------------------- */
    /*      We assume the user is pointing to the label (i.e. .lbl) file.  */
    /* ------------------------------------------------------------------- */
    // IMAGE can be inline or detached and point to an image name
    // ^IMAGE = 3
    // ^IMAGE             = "GLOBAL_ALBEDO_8PPD.IMG"
    // ^IMAGE             = "MEGT90N000CB.IMG"
    // ^IMAGE             = ("FOO.IMG",1)       -- start at record 1 (1 based)
    // ^IMAGE             = ("FOO.IMG")         -- start at record 1 equiv of
    // ("FOO.IMG",1) ^IMAGE             = ("FOO.IMG", 5 <BYTES>) -- start at
    // byte 5 (the fifth byte in the file) ^IMAGE             = 10851 <BYTES>
    // ^SPECTRAL_QUBE = 5  for multi-band images
    // ^QUBE = 5  for multi-band images

    CPLString osImageKeyword = "IMAGE";
    CPLString osQube = GetKeyword(osPrefix + "^" + osImageKeyword, "");
    m_osImageFilename = GetDescription();

    if (osQube.empty())
    {
        osImageKeyword = "SPECTRAL_QUBE";
        osQube = GetKeyword(osPrefix + "^" + osImageKeyword);
    }

    if (osQube.empty())
    {
        osImageKeyword = "QUBE";
        osQube = GetKeyword(osPrefix + "^" + osImageKeyword);
    }

    const int nQube = atoi(osQube);
    int nDetachedOffset = 0;
    bool bDetachedOffsetInBytes = false;

    if (!osQube.empty() && osQube[0] == '(')
    {
        osQube = "\"";
        osQube += GetKeywordSub(osPrefix + "^" + osImageKeyword, 1);
        osQube += '\"';
        nDetachedOffset =
            atoi(GetKeywordSub(osPrefix + "^" + osImageKeyword, 2, "1"));
        if (nDetachedOffset >= 1)
            nDetachedOffset -= 1;

        // If this is not explicitly in bytes, then it is assumed to be in
        // records, and we need to translate to bytes.
        if (strstr(GetKeywordSub(osPrefix + "^" + osImageKeyword, 2),
                   "<BYTES>") != nullptr)
            bDetachedOffsetInBytes = true;
    }

    if (!osQube.empty() && osQube[0] == '"')
    {
        const CPLString osFilename = CleanString(osQube);
        if (CPLHasPathTraversal(osFilename.c_str()))
        {
            CPLError(CE_Failure, CPLE_NotSupported,
                     "Path traversal detected in %s", osFilename.c_str());
            return false;
        }
        if (!osFilenamePrefix.empty())
        {
            m_osImageFilename = osFilenamePrefix + osFilename;
        }
        else
        {
            CPLString osTPath = CPLGetPathSafe(GetDescription());
            m_osImageFilename =
                CPLFormCIFilenameSafe(osTPath, osFilename, nullptr);
            osExternalCube = m_osImageFilename;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Checks to see if this is raw PDS image not compressed image     */
    /*      so ENCODING_TYPE either does not exist or it equals "N/A".      */
    /*      or "DCT_DECOMPRESSED".                                          */
    /*      Compressed types will not be supported in this routine          */
    /* -------------------------------------------------------------------- */

    const CPLString osEncodingType =
        CleanString(GetKeyword(osPrefix + "IMAGE.ENCODING_TYPE", "N/A"));
    if (!cpl::equals_ci(osEncodingType, "N/A") &&
        !cpl::equals_ci(osEncodingType, "DCT_DECOMPRESSED"))
    {
        CPLError(CE_Failure, CPLE_OpenFailed,
                 "*** PDS image file has an ENCODING_TYPE parameter:\n"
                 "*** GDAL PDS driver does not support compressed image types\n"
                 "found: (%s)\n\n",
                 osEncodingType.c_str());
        return FALSE;
    }
    /**************** end ENCODING_TYPE check ***********************/

    /***********   Grab layout type (BSQ, BIP, BIL) ************/
    //  AXIS_NAME = (SAMPLE,LINE,BAND)
    /***********   Grab samples lines band        **************/
    /** if AXIS_NAME = "" then Bands=1 and Sample and Lines   **/
    /** are there own keywords  "LINES" and "LINE_SAMPLES"    **/
    /** if not NULL then CORE_ITEMS keyword i.e. (234,322,2)  **/
    /***********************************************************/
    int eLayout = PDS_BSQ;  // default to band seq.
    int nRows, nCols, l_nBands = 1;

    CPLString value = GetKeyword(osPrefix + osImageKeyword + ".AXIS_NAME", "");
    if (cpl::equals_ci(value, "(SAMPLE,LINE,BAND)"))
    {
        eLayout = PDS_BSQ;
        nCols =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 1));
        nRows =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 2));
        l_nBands =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 3));
    }
    else if (cpl::equals_ci(value, "(BAND,LINE,SAMPLE)"))
    {
        eLayout = PDS_BIP;
        l_nBands =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 1));
        nRows =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 2));
        nCols =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 3));
    }
    else if (cpl::equals_ci(value, "(SAMPLE,BAND,LINE)"))
    {
        eLayout = PDS_BIL;
        nCols =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 1));
        l_nBands =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 2));
        nRows =
            atoi(GetKeywordSub(osPrefix + osImageKeyword + ".CORE_ITEMS", 3));
    }
    else if (value.empty())
    {
        eLayout = PDS_BSQ;
        nCols =
            atoi(GetKeyword(osPrefix + osImageKeyword + ".LINE_SAMPLES", ""));
        nRows = atoi(GetKeyword(osPrefix + osImageKeyword + ".LINES", ""));
        l_nBands = atoi(GetKeyword(osPrefix + osImageKeyword + ".BANDS", "1"));
    }
    else
    {
        CPLError(CE_Failure, CPLE_OpenFailed,
                 "%s layout not supported. Abort\n\n", value.c_str());
        return FALSE;
    }

    CPLString osBAND_STORAGE_TYPE =
        GetKeyword(osPrefix + "IMAGE.BAND_STORAGE_TYPE", "");
    if (cpl::equals_ci(osBAND_STORAGE_TYPE, "BAND_SEQUENTIAL"))
    {
        eLayout = PDS_BSQ;
    }
    else if (cpl::equals_ci(osBAND_STORAGE_TYPE, "PIXEL_INTERLEAVED"))
    {
        eLayout = PDS_BIP;
    }
    else if (cpl::equals_ci(osBAND_STORAGE_TYPE, "LINE_INTERLEAVED"))
    {
        eLayout = PDS_BIL;
    }
    else if (!osBAND_STORAGE_TYPE.empty())
    {
        CPLDebug("PDS", "Unhandled BAND_STORAGE_TYPE = %s",
                 osBAND_STORAGE_TYPE.c_str());
    }

    /***********   Grab Qube record bytes  **********/
    int record_bytes = atoi(GetKeyword(osPrefix + "IMAGE.RECORD_BYTES"));
    if (record_bytes == 0)
        record_bytes = atoi(GetKeyword(osPrefix + "RECORD_BYTES"));

    // this can happen with "record_type = undefined".
    if (record_bytes < 0)
        return FALSE;
    if (record_bytes == 0)
        record_bytes = 1;

    int nSkipBytes = 0;
    try
    {
        if (nQube > 0)
        {
            if (osQube.find("<BYTES>") != CPLString::npos)
                nSkipBytes = (CPLSM(nQube) - CPLSM(1)).v();
            else
                nSkipBytes = (CPLSM(nQube - 1) * CPLSM(record_bytes)).v();
        }
        else if (nDetachedOffset > 0)
        {
            if (bDetachedOffsetInBytes)
                nSkipBytes = nDetachedOffset;
            else
            {
                nSkipBytes = (CPLSM(nDetachedOffset) * CPLSM(record_bytes)).v();
            }
        }
        else
            nSkipBytes = 0;
    }
    catch (const CPLSafeIntOverflow &)
    {
        return FALSE;
    }

    const int nLinePrefixBytes =
        atoi(GetKeyword(osPrefix + "IMAGE.LINE_PREFIX_BYTES", ""));
    if (nLinePrefixBytes < 0)
        return false;
    nSkipBytes += nLinePrefixBytes;

    /***********   Grab SAMPLE_TYPE *****************/
    /** if keyword not found leave as "M" or "MSB" **/

    CPLString osST = GetKeyword(osPrefix + "IMAGE.SAMPLE_TYPE");
    if (osST.size() >= 2 && osST[0] == '"' && osST.back() == '"')
        osST = osST.substr(1, osST.size() - 2);

    char chByteOrder = 'M';  // default to MSB
    if ((cpl::equals_ci(osST, "LSB_INTEGER")) ||
        (cpl::equals_ci(osST, "LSB")) ||  // just in case
        (cpl::equals_ci(osST, "LSB_UNSIGNED_INTEGER")) ||
        (cpl::equals_ci(osST, "LSB_SIGNED_INTEGER")) ||
        (cpl::equals_ci(osST, "UNSIGNED_INTEGER")) ||
        (cpl::equals_ci(osST, "VAX_REAL")) ||
        (cpl::equals_ci(osST, "VAX_INTEGER")) ||
        (cpl::equals_ci(osST, "PC_INTEGER")) ||  // just in case
        (cpl::equals_ci(osST, "PC_REAL")))
    {
        chByteOrder = 'I';
    }

    /**** Grab format type - pds supports 1,2,4,8,16,32,64 (in theory) **/
    /**** I have only seen 8, 16, 32 (float) in released datasets      **/
    GDALDataType eDataType = GDT_UInt8;
    int nSuffixItems = 0;
    int nSuffixLines = 0;
    int nSuffixBytes = 4;  // Default as per PDS specification
    double dfNoData = 0.0;
    double dfScale = 1.0;
    double dfOffset = 0.0;
    const char *pszUnit = nullptr;
    const char *pszDesc = nullptr;

    CPLString osSB = GetKeyword(osPrefix + "IMAGE.SAMPLE_BITS", "");
    if (!osSB.empty())
    {
        const int itype = atoi(osSB);
        switch (itype)
        {
            case 8:
                eDataType = GDT_UInt8;
                dfNoData = PDS_NULL1;
                break;
            case 16:
                if (strstr(osST, "UNSIGNED") != nullptr)
                {
                    dfNoData = PDS_NULL1;
                    eDataType = GDT_UInt16;
                }
                else
                {
                    eDataType = GDT_Int16;
                    dfNoData = PDS_NULL2;
                }
                break;
            case 32:
                eDataType = GDT_Float32;
                dfNoData = PDS_NULL3;
                break;
            case 64:
                eDataType = GDT_Float64;
                dfNoData = PDS_NULL3;
                break;
            default:
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Sample_bits of %d is not supported in this gdal PDS "
                         "reader.",
                         itype);
                return FALSE;
        }

        dfOffset = CPLAtofM(GetKeyword(osPrefix + "IMAGE.OFFSET", "0.0"));
        dfScale =
            CPLAtofM(GetKeyword(osPrefix + "IMAGE.SCALING_FACTOR", "1.0"));
    }
    else /* No IMAGE object, search for the QUBE. */
    {
        osSB = GetKeyword(osPrefix + "SPECTRAL_QUBE.CORE_ITEM_BYTES", "");
        const int itype = atoi(osSB);
        switch (itype)
        {
            case 1:
                eDataType = GDT_UInt8;
                break;
            case 2:
                if (strstr(osST, "UNSIGNED") != nullptr)
                    eDataType = GDT_UInt16;
                else
                    eDataType = GDT_Int16;
                break;
            case 4:
                eDataType = GDT_Float32;
                break;
            default:
                CPLError(CE_Failure, CPLE_AppDefined,
                         "CORE_ITEM_BYTES of %d is not supported in this gdal "
                         "PDS reader.",
                         itype);
                return FALSE;
        }

        /* Parse suffix dimensions if defined. */
        value = GetKeyword(osPrefix + "SPECTRAL_QUBE.SUFFIX_ITEMS", "");
        if (!value.empty())
        {
            value = GetKeyword(osPrefix + "SPECTRAL_QUBE.SUFFIX_BYTES", "");
            if (!value.empty())
                nSuffixBytes = atoi(value);

            nSuffixItems =
                atoi(GetKeywordSub(osPrefix + "SPECTRAL_QUBE.SUFFIX_ITEMS", 1));
            nSuffixLines =
                atoi(GetKeywordSub(osPrefix + "SPECTRAL_QUBE.SUFFIX_ITEMS", 2));
        }

        value = GetKeyword(osPrefix + "SPECTRAL_QUBE.CORE_NULL", "");
        if (!value.empty())
            dfNoData = CPLAtofM(value);

        dfOffset =
            CPLAtofM(GetKeyword(osPrefix + "SPECTRAL_QUBE.CORE_BASE", "0.0"));
        dfScale = CPLAtofM(
            GetKeyword(osPrefix + "SPECTRAL_QUBE.CORE_MULTIPLIER", "1.0"));
        pszUnit = GetKeyword(osPrefix + "SPECTRAL_QUBE.CORE_UNIT", nullptr);
        pszDesc = GetKeyword(osPrefix + "SPECTRAL_QUBE.CORE_NAME", nullptr);
    }

    /* -------------------------------------------------------------------- */
    /*      Is there a specific nodata value in the file? Either the        */
    /*      MISSING or MISSING_CONSTANT keywords are nodata.                */
    /* -------------------------------------------------------------------- */

    const char *pszMissing = GetKeyword(osPrefix + "IMAGE.MISSING", nullptr);
    if (pszMissing == nullptr)
        pszMissing = GetKeyword(osPrefix + "IMAGE.MISSING_CONSTANT", nullptr);

    if (pszMissing != nullptr)
    {
        if (*pszMissing == '"')
            pszMissing++;

        /* For example : MISSING_CONSTANT             = "16#FF7FFFFB#" */
        if (STARTS_WITH_CI(pszMissing, "16#") &&
            strlen(pszMissing) >= 3 + 8 + 1 && pszMissing[3 + 8] == '#' &&
            (eDataType == GDT_Float32 || eDataType == GDT_Float64))
        {
            GUInt32 nVal = PDSConvertFromHex(pszMissing);
            float fVal;
            memcpy(&fVal, &nVal, 4);
            dfNoData = fVal;
        }
        else
            dfNoData = CPLAtofM(pszMissing);
    }

    /* -------------------------------------------------------------------- */
    /*      Did we get the required keywords?  If not we return with        */
    /*      this never having been considered to be a match. This isn't     */
    /*      an error!                                                       */
    /* -------------------------------------------------------------------- */
    if (!GDALCheckDatasetDimensions(nCols, nRows) ||
        !GDALCheckBandCount(l_nBands, false))
    {
        return FALSE;
    }

    /* -------------------------------------------------------------------- */
    /*      Capture some information from the file that is of interest.     */
    /* -------------------------------------------------------------------- */
    nRasterXSize = nCols;
    nRasterYSize = nRows;

    /* -------------------------------------------------------------------- */
    /*      Open target binary file.                                        */
    /* -------------------------------------------------------------------- */

    if (eAccess == GA_ReadOnly)
    {
        fpImage = VSIFOpenL(m_osImageFilename, "rb");
        if (fpImage == nullptr)
        {
            CPLError(CE_Failure, CPLE_OpenFailed, "Failed to open %s.\n%s",
                     m_osImageFilename.c_str(), VSIStrerror(errno));
            return FALSE;
        }
    }
    else
    {
        fpImage = VSIFOpenL(m_osImageFilename, "r+b");
        if (fpImage == nullptr)
        {
            CPLError(CE_Failure, CPLE_OpenFailed,
                     "Failed to open %s with write permission.\n%s",
                     m_osImageFilename.c_str(), VSIStrerror(errno));
            return FALSE;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Compute the line offset.                                        */
    /* -------------------------------------------------------------------- */
    const int nItemSize = GDALGetDataTypeSizeBytes(eDataType);

    // Needed for N1349177584_2.LBL from
    // https://trac.osgeo.org/gdal/attachment/ticket/3355/PDS-TestFiles.zip
    int nLineOffset = nLinePrefixBytes;

    int nPixelOffset;
    vsi_l_offset nBandOffset;

    const auto CPLSM64 = [](int x) { return CPLSM(static_cast<int64_t>(x)); };

    try
    {
        if (eLayout == PDS_BIP)
        {
            nPixelOffset = (CPLSM(nItemSize) * CPLSM(l_nBands)).v();
            nBandOffset = nItemSize;
            nLineOffset =
                (CPLSM(nLineOffset) + CPLSM(nPixelOffset) * CPLSM(nCols)).v();
        }
        else if (eLayout == PDS_BSQ)
        {
            nPixelOffset = nItemSize;
            nLineOffset =
                (CPLSM(nLineOffset) + CPLSM(nPixelOffset) * CPLSM(nCols)).v();
            nBandOffset = static_cast<vsi_l_offset>(
                (CPLSM64(nLineOffset) * CPLSM64(nRows) +
                 CPLSM64(nSuffixLines) *
                     (CPLSM64(nCols) + CPLSM64(nSuffixItems)) *
                     CPLSM64(nSuffixBytes))
                    .v());
        }
        else /* assume BIL */
        {
            nPixelOffset = nItemSize;
            nBandOffset = (CPLSM(nItemSize) * CPLSM(nCols)).v();
            nLineOffset =
                (CPLSM(nLineOffset) +
                 CPLSM(static_cast<int>(nBandOffset)) * CPLSM(l_nBands))
                    .v();
        }
    }
    catch (const CPLSafeIntOverflow &)
    {
        CPLError(CE_Failure, CPLE_AppDefined, "Integer overflow");
        return FALSE;
    }

    /* -------------------------------------------------------------------- */
    /*      Create band information objects.                                */
    /* -------------------------------------------------------------------- */
    for (int i = 0; i < l_nBands; i++)
    {
        auto poBand = RawRasterBand::Create(
            this, i + 1, fpImage,
            nSkipBytes + static_cast<vsi_l_offset>(nBandOffset) * i,
            nPixelOffset, nLineOffset, eDataType,
            chByteOrder == 'I' || chByteOrder == 'L'
                ? RawRasterBand::ByteOrder::ORDER_LITTLE_ENDIAN
                : RawRasterBand::ByteOrder::ORDER_BIG_ENDIAN,
            RawRasterBand::OwnFP::NO);
        if (!poBand)
            return FALSE;

        if (l_nBands == 1)
        {
            const char *pszMin =
                GetKeyword(osPrefix + "IMAGE.MINIMUM", nullptr);
            const char *pszMax =
                GetKeyword(osPrefix + "IMAGE.MAXIMUM", nullptr);
            const char *pszMean = GetKeyword(osPrefix + "IMAGE.MEAN", nullptr);
            const char *pszStdDev =
                GetKeyword(osPrefix + "IMAGE.STANDARD_DEVIATION", nullptr);
            if (pszMin != nullptr && pszMax != nullptr && pszMean != nullptr &&
                pszStdDev != nullptr)
            {
                poBand->SetStatistics(CPLAtofM(pszMin), CPLAtofM(pszMax),
                                      CPLAtofM(pszMean), CPLAtofM(pszStdDev));
            }
        }

        poBand->SetNoDataValue(dfNoData);

        // Set offset/scale values at the PAM level.
        poBand->SetOffset(dfOffset);
        poBand->SetScale(dfScale);
        if (pszUnit)
            poBand->SetUnitType(pszUnit);
        if (pszDesc)
            poBand->SetDescription(pszDesc);

        SetBand(i + 1, std::move(poBand));
    }

    return TRUE;
}

/************************************************************************/
/* ==================================================================== */
/*                         PDSWrapperRasterBand                         */
/*                                                                      */
/*      proxy for the jp2 or other compressed bands.                    */
/* ==================================================================== */
/************************************************************************/
class PDSWrapperRasterBand final : public GDALProxyRasterBand
{
    GDALRasterBand *poBaseBand{};
    double m_dfOffset = 0.0;
    double m_dfScale = 1.0;
    std::optional<double> m_dfNoData{};

    CPL_DISALLOW_COPY_ASSIGN(PDSWrapperRasterBand)

  protected:
    virtual GDALRasterBand *
    RefUnderlyingRasterBand(bool /*bForceOpen*/) const override;

  public:
    PDSWrapperRasterBand(GDALRasterBand *poBaseBandIn, double dfOffset,
                         double dfScale, std::optional<double> dfNoData)
        : m_dfOffset(dfOffset), m_dfScale(dfScale), m_dfNoData(dfNoData)
    {
        this->poBaseBand = poBaseBandIn;
        eDataType = poBaseBand->GetRasterDataType();
        poBaseBand->GetBlockSize(&nBlockXSize, &nBlockYSize);
    }

    double GetScale(int *pbHasVal) override
    {
        if (pbHasVal)
            *pbHasVal = m_dfScale != 1.0;
        return m_dfScale;
    }

    double GetOffset(int *pbHasVal) override
    {
        if (pbHasVal)
            *pbHasVal = m_dfOffset != 1.0;
        return m_dfOffset;
    }

    double GetNoDataValue(int *pbHasVal) override
    {
        if (pbHasVal)
            *pbHasVal = m_dfNoData.has_value();
        return m_dfNoData.has_value() ? m_dfNoData.value() : 0.0;
    }
};

GDALRasterBand *
PDSWrapperRasterBand::RefUnderlyingRasterBand(bool /*bForceOpen*/) const
{
    return poBaseBand;
}

/************************************************************************/
/*                        ParseCompressedImage()                        */
/************************************************************************/

int PDSDataset::ParseCompressedImage()

{
    const CPLString osFileName =
        CleanString(GetKeyword("COMPRESSED_FILE.FILE_NAME", ""));
    if (CPLHasPathTraversal(osFileName.c_str()))
    {
        CPLError(CE_Failure, CPLE_NotSupported, "Path traversal detected in %s",
                 osFileName.c_str());
        return false;
    }

    double dfOffset = 0;
    double dfScale = 1;
    std::optional<double> dfNoData;
    const std::string osUncompressedFilename =
        GetKeyword("COMPRESSED_FILE.UNCOMPRESSED_FILE_NAME", "");
    if (!osUncompressedFilename.empty() &&
        GetKeyword("UNCOMPRESSED_FILE.FILE_NAME", "") == osUncompressedFilename)

    {
        dfOffset = CPLAtof(GetKeyword("UNCOMPRESSED_FILE.IMAGE.OFFSET", "0.0"));
        dfScale = CPLAtof(
            GetKeyword("UNCOMPRESSED_FILE.IMAGE.SCALING_FACTOR", "1.0"));
        const char *pszNull =
            GetKeyword("UNCOMPRESSED_FILE.IMAGE.CORE_NULL", nullptr);
        if (pszNull)
            dfNoData = CPLAtof(pszNull);
    }

    const CPLString osPath = CPLGetPathSafe(GetDescription());
    const CPLString osFullFileName =
        CPLFormFilenameSafe(osPath, osFileName, nullptr);

    poCompressedDS = GDALDataset::Open(osFullFileName,
                                       GDAL_OF_RASTER | GDAL_OF_VERBOSE_ERROR);

    if (poCompressedDS == nullptr)
        return FALSE;

    nRasterXSize = poCompressedDS->GetRasterXSize();
    nRasterYSize = poCompressedDS->GetRasterYSize();

    for (int iBand = 0; iBand < poCompressedDS->GetRasterCount(); iBand++)
    {
        SetBand(iBand + 1, new PDSWrapperRasterBand(
                               poCompressedDS->GetRasterBand(iBand + 1),
                               dfOffset, dfScale, dfNoData));
    }

    return TRUE;
}

/************************************************************************/
/*                                Open()                                */
/************************************************************************/

GDALDataset *PDSDataset::Open(GDALOpenInfo *poOpenInfo)
{
    if (!PDSDriverIdentify(poOpenInfo))
        return nullptr;

    const char *pszHdr = reinterpret_cast<char *>(poOpenInfo->pabyHeader);
    if (strstr(pszHdr, "PDS_VERSION_ID") != nullptr &&
        strstr(pszHdr, "PDS3") == nullptr)
    {
        CPLError(
            CE_Failure, CPLE_OpenFailed,
            "It appears this is an older PDS image type.  Only PDS_VERSION_ID "
            "= PDS3 are currently supported by this gdal PDS reader.");
        return nullptr;
    }

    /* -------------------------------------------------------------------- */
    /*      Parse the keyword header.  Sometimes there is stuff             */
    /*      before the PDS_VERSION_ID, which we want to ignore.             */
    /* -------------------------------------------------------------------- */
    VSILFILE *fpQube = poOpenInfo->fpL;
    poOpenInfo->fpL = nullptr;

    PDSDataset *poDS = new PDSDataset();
    poDS->SetDescription(poOpenInfo->pszFilename);
    poDS->eAccess = poOpenInfo->eAccess;

    const char *pszPDSVersionID = strstr(pszHdr, "PDS_VERSION_ID");
    int nOffset = 0;
    if (pszPDSVersionID)
        nOffset = static_cast<int>(pszPDSVersionID - pszHdr);

    if (!poDS->oKeywords.Ingest(fpQube, nOffset))
    {
        delete poDS;
        VSIFCloseL(fpQube);
        return nullptr;
    }
    poDS->m_aosPDSMD.InsertString(
        0, poDS->oKeywords.GetJsonObject()
               .Format(CPLJSONObject::PrettyFormat::Pretty)
               .c_str());
    VSIFCloseL(fpQube);

    /* -------------------------------------------------------------------- */
    /*      Is this a compressed image with COMPRESSED_FILE subdomain?      */
    /*                                                                      */
    /*      The corresponding parse operations will read keywords,          */
    /*      establish bands and raster size.                                */
    /* -------------------------------------------------------------------- */
    CPLString osEncodingType =
        poDS->GetKeyword("COMPRESSED_FILE.ENCODING_TYPE", "");

    CPLString osCompressedFilename =
        CleanString(poDS->GetKeyword("COMPRESSED_FILE.FILE_NAME", ""));

    const char *pszImageName =
        poDS->GetKeyword("UNCOMPRESSED_FILE.IMAGE.NAME", "");
    CPLString osUncompressedFilename =
        CleanString(!EQUAL(pszImageName, "")
                        ? pszImageName
                        : poDS->GetKeyword("UNCOMPRESSED_FILE.FILE_NAME", ""));

    VSIStatBufL sStat;
    CPLString osFilenamePrefix;

    if (cpl::equals_ci(osEncodingType, "ZIP") &&
        !osCompressedFilename.empty() && !osUncompressedFilename.empty())
    {
        const CPLString osPath = CPLGetPathSafe(poDS->GetDescription());
        osCompressedFilename =
            CPLFormFilenameSafe(osPath, osCompressedFilename, nullptr);
        osUncompressedFilename =
            CPLFormFilenameSafe(osPath, osUncompressedFilename, nullptr);
        if (VSIStatExL(osCompressedFilename, &sStat, VSI_STAT_EXISTS_FLAG) ==
                0 &&
            VSIStatExL(osUncompressedFilename, &sStat, VSI_STAT_EXISTS_FLAG) !=
                0)
        {
            osFilenamePrefix = "/vsizip/" + osCompressedFilename + "/";
            poDS->osExternalCube = std::move(osCompressedFilename);
        }
        osEncodingType = "";
    }

    if (!osEncodingType.empty())
    {
        if (!poDS->ParseCompressedImage())
        {
            delete poDS;
            return nullptr;
        }
    }
    else
    {
        CPLString osPrefix;

        if (osUncompressedFilename != "")
            osPrefix = "UNCOMPRESSED_FILE.";

        // Added ability to see into OBJECT = FILE section to support
        // CRISM. Example file: hsp00017ba0_01_ra218s_trr3.lbl and *.img
        if (strlen(poDS->GetKeyword("IMAGE.LINE_SAMPLES")) == 0 &&
            strlen(poDS->GetKeyword("FILE.IMAGE.LINE_SAMPLES")) != 0)
            osPrefix = "FILE.";

        if (!poDS->ParseImage(osPrefix, osFilenamePrefix))
        {
            delete poDS;
            return nullptr;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Set the coordinate system and geotransform.                     */
    /* -------------------------------------------------------------------- */
    poDS->ParseSRS();

    /* -------------------------------------------------------------------- */
    /*      Transfer a few interesting keywords as metadata.                */
    /* -------------------------------------------------------------------- */
    static const char *const apszKeywords[] = {"FILTER_NAME",
                                               "DATA_SET_ID",
                                               "PRODUCT_ID",
                                               "PRODUCER_INSTITUTION_NAME",
                                               "PRODUCT_TYPE",
                                               "MISSION_NAME",
                                               "SPACECRAFT_NAME",
                                               "INSTRUMENT_NAME",
                                               "INSTRUMENT_ID",
                                               "TARGET_NAME",
                                               "CENTER_FILTER_WAVELENGTH",
                                               "BANDWIDTH",
                                               "PRODUCT_CREATION_TIME",
                                               "START_TIME",
                                               "STOP_TIME",
                                               "NOTE",
                                               nullptr};

    for (int i = 0; apszKeywords[i] != nullptr; i++)
    {
        const char *pszKeywordValue = poDS->GetKeyword(apszKeywords[i]);

        if (pszKeywordValue != nullptr)
            poDS->SetMetadataItem(apszKeywords[i], pszKeywordValue);
    }

    /* -------------------------------------------------------------------- */
    /*      Initialize any PAM information.                                 */
    /* -------------------------------------------------------------------- */
    poDS->TryLoadXML();

    /* -------------------------------------------------------------------- */
    /*      Check for overviews.                                            */
    /* -------------------------------------------------------------------- */
    poDS->oOvManager.Initialize(poDS, poOpenInfo->pszFilename);

    return poDS;
}

/************************************************************************/
/*                             GetKeyword()                             */
/************************************************************************/

const char *PDSDataset::GetKeyword(const std::string &osPath,
                                   const char *pszDefault)

{
    return oKeywords.GetKeyword(osPath.c_str(), pszDefault);
}

/************************************************************************/
/*                           GetKeywordSub()                            */
/************************************************************************/

const char *PDSDataset::GetKeywordSub(const std::string &osPath, int iSubscript,
                                      const char *pszDefault)

{
    const char *pszResult = oKeywords.GetKeyword(osPath.c_str(), nullptr);

    if (pszResult == nullptr)
        return pszDefault;

    if (pszResult[0] != '(')
        return pszDefault;

    char **papszTokens =
        CSLTokenizeString2(pszResult, "(,)", CSLT_HONOURSTRINGS);

    if (iSubscript <= CSLCount(papszTokens))
    {
        osTempResult = papszTokens[iSubscript - 1];
        CSLDestroy(papszTokens);
        return osTempResult.c_str();
    }

    CSLDestroy(papszTokens);
    return pszDefault;
}

/************************************************************************/
/*                           GetKeywordUnit()                           */
/************************************************************************/

const char *PDSDataset::GetKeywordUnit(const char *pszPath, int iSubscript,
                                       const char *pszDefault)

{
    const char *pszResult = oKeywords.GetKeyword(pszPath, nullptr);

    if (pszResult == nullptr)
        return pszDefault;

    char **papszTokens =
        CSLTokenizeString2(pszResult, "</>", CSLT_HONOURSTRINGS);

    if (iSubscript <= CSLCount(papszTokens))
    {
        osTempResult = papszTokens[iSubscript - 1];
        CSLDestroy(papszTokens);
        return osTempResult.c_str();
    }

    CSLDestroy(papszTokens);
    return pszDefault;
}

/************************************************************************/
/*                            CleanString()                             */
/*                                                                      */
/* Removes single or double quotes, and converts spaces to underscores. */
/************************************************************************/

CPLString PDSDataset::CleanString(const CPLString &osInput)

{
    if ((osInput.size() < 2) ||
        ((osInput.at(0) != '"' || osInput.back() != '"') &&
         (osInput.at(0) != '\'' || osInput.back() != '\'')))
        return osInput;

    char *pszWrk = CPLStrdup(osInput.c_str() + 1);

    pszWrk[strlen(pszWrk) - 1] = '\0';

    for (int i = 0; pszWrk[i] != '\0'; i++)
    {
        if (pszWrk[i] == ' ')
            pszWrk[i] = '_';
    }

    CPLString osOutput(pszWrk);
    CPLFree(pszWrk);
    return osOutput;
}

/************************************************************************/
/*                       GetMetadataDomainList()                        */
/************************************************************************/

char **PDSDataset::GetMetadataDomainList()
{
    return BuildMetadataDomainList(nullptr, FALSE, "", "json:PDS", nullptr);
}

/************************************************************************/
/*                            GetMetadata()                             */
/************************************************************************/

CSLConstList PDSDataset::GetMetadata(const char *pszDomain)
{
    if (pszDomain != nullptr && EQUAL(pszDomain, "json:PDS"))
    {
        return m_aosPDSMD.List();
    }
    return GDALPamDataset::GetMetadata(pszDomain);
}

/************************************************************************/
/*                          GDALRegister_PDS()                          */
/************************************************************************/

void GDALRegister_PDS()

{
    if (GDALGetDriverByName(PDS_DRIVER_NAME) != nullptr)
        return;

    GDALDriver *poDriver = new GDALDriver();
    PDSDriverSetCommonMetadata(poDriver);

    poDriver->pfnOpen = PDSDataset::Open;

    GetGDALDriverManager()->RegisterDriver(poDriver);

#ifdef PDS_PLUGIN
    GDALRegister_ISIS3();
    GDALRegister_ISIS2();
    GDALRegister_PDS4();
    GDALRegister_VICAR();
#endif
}
