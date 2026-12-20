/******************************************************************************
 *
 * Project:  OpenGIS Simple Features Reference Implementation
 * Purpose:  Definitions of OGR OGRGeoJSON driver types.
 * Author:   Mateusz Loskot, mateusz@loskot.net
 *
 ******************************************************************************
 * Copyright (c) 2007, Mateusz Loskot
 * Copyright (c) 2010-2013, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#ifndef OGR_GEOJSON_H_INCLUDED
#define OGR_GEOJSON_H_INCLUDED

#include "cpl_port.h"
#include "ogrsf_frmts.h"
#include "memdataset.h"

#include <cstdio>
#include <string>
#include <vector>  // Used by OGRGeoJSONLayer.
#include "ogrgeojsonutils.h"
#include "ogrgeojsonwriter.h"

constexpr const char *INVALID_CONTENT_FOR_JSON_LIKE =
    "__INVALID_CONTENT_FOR_JSON_LIKE__";

class OGRGeoJSONDataSource;

GDALDataset *OGRGeoJSONDriverOpenInternal(GDALOpenInfo *poOpenInfo,
                                          GeoJSONSourceType nSrcType,
                                          const char *pszJSonFlavor);
void OGRGeoJSONDriverStoreContent(const char *pszSource, char *pszText);
char *OGRGeoJSONDriverStealStoredContent(const char *pszSource);

/************************************************************************/
/*                           OGRGeoJSONLayer                            */
/************************************************************************/

class OGRGeoJSONReader;

class OGRGeoJSONLayer final : public OGRMemLayer
{
    friend class OGRGeoJSONDataSource;

  public:
    static const char *const DefaultName;
    static const OGRwkbGeometryType DefaultGeometryType;

    static const char *GetValidLayerName(const char *pszName)
    {
        if (pszName == nullptr || pszName[0] == 0)
        {
            // Can happen for example if reading from /vsistdin/
            pszName = OGRGeoJSONLayer::DefaultName;
        }
        return pszName;
    }

    OGRGeoJSONLayer(const char *pszName, OGRSpatialReference *poSRS,
                    OGRwkbGeometryType eGType, OGRGeoJSONDataSource *poDS,
                    OGRGeoJSONReader *poReader);
    ~OGRGeoJSONLayer() override;

    //
    // OGRLayer Interface
    //
    const char *GetFIDColumn() const override;
    bool TestCapability(const char *pszCap) const override;

    OGRErr SyncToDisk() override;

    void ResetReading() override;
    OGRFeature *GetNextFeature() override;
    OGRFeature *GetFeature(GIntBig nFID) override;
    GIntBig GetFeatureCount(int bForce) override;

    OGRErr ISetFeature(OGRFeature *poFeature) override;
    OGRErr ICreateFeature(OGRFeature *poFeature) override;
    OGRErr IUpdateFeature(OGRFeature *poFeature, int nUpdatedFieldsCount,
                          const int *panUpdatedFieldsIdx,
                          int nUpdatedGeomFieldsCount,
                          const int *panUpdatedGeomFieldsIdx,
                          bool bUpdateStyleString) override;
    OGRErr DeleteFeature(GIntBig nFID) override;
    OGRErr CreateField(const OGRFieldDefn *poField,
                       int bApproxOK = TRUE) override;
    OGRErr DeleteField(int iField) override;
    OGRErr ReorderFields(int *panMap) override;
    OGRErr AlterFieldDefn(int iField, OGRFieldDefn *poNewFieldDefn,
                          int nFlags) override;
    OGRErr CreateGeomField(const OGRGeomFieldDefn *poGeomField,
                           int bApproxOK = TRUE) override;

    OGRErr IGetExtent(int iGeomField, OGREnvelope *psExtent,
                      bool bForce = true) override;
    OGRErr IGetExtent3D(int iGeomField, OGREnvelope3D *psExtent3D,
                        bool bForce = true) override;

    GDALDataset *GetDataset() override;

    //
    // OGRGeoJSONLayer Interface
    //
    void SetFIDColumn(const char *pszFIDColumn);
    void AddFeature(std::unique_ptr<OGRFeature> poFeature);
    void DetectGeometryType();

    void IncFeatureCount()
    {
        nTotalFeatureCount_++;
    }

    void UnsetReader()
    {
        poReader_ = nullptr;
    }

    void InvalidateFeatureCount()
    {
        nTotalFeatureCount_ = -1;
    }

    void SetWriteOptions(const OGRGeoJSONWriteOptions &options)
    {
        oWriteOptions_ = options;
    }

    void SetSupportsMGeometries(bool bSupportsMGeometries)
    {
        m_bSupportsMGeometries = bSupportsMGeometries;
    }

    void SetSupportsZGeometries(bool bSupportsZGeometries)
    {
        m_bSupportsZGeometries = bSupportsZGeometries;
    }

  private:
    OGRGeoJSONDataSource *poDS_ = nullptr;
    OGRGeoJSONReader *poReader_ = nullptr;
    bool bHasAppendedFeatures_ = false;
    CPLString sFIDColumn_{};
    bool bOriginalIdModified_ = false;
    GIntBig nTotalFeatureCount_ = 0;
    GIntBig nFeatureReadSinceReset_ = 0;
    bool m_bSupportsMGeometries = false;
    bool m_bSupportsZGeometries = true;

    //! Write options used by ICreateFeature() in append scenarios
    OGRGeoJSONWriteOptions oWriteOptions_{};

    bool IngestAll();
    void TerminateAppendSession();
    bool SetOrUpdateFeaturePreparation();

    CPL_DISALLOW_COPY_ASSIGN(OGRGeoJSONLayer)
};

/************************************************************************/
/*                         OGRGeoJSONWriteLayer                         */
/************************************************************************/

class OGRGeoJSONWriteLayer final : public OGRLayer
{
  public:
    OGRGeoJSONWriteLayer(const char *pszName, OGRwkbGeometryType eGType,
                         CSLConstList papszOptions, bool bWriteFC_BBOXIn,
                         OGRCoordinateTransformation *poCT,
                         OGRGeoJSONDataSource *poDS);
    ~OGRGeoJSONWriteLayer() override;

    //
    // OGRLayer Interface
    //
    using OGRLayer::GetLayerDefn;

    const OGRFeatureDefn *GetLayerDefn() const override
    {
        return poFeatureDefn_;
    }

    const OGRSpatialReference *GetSpatialRef() const override
    {
        return nullptr;
    }

    void ResetReading() override
    {
    }

    OGRFeature *GetNextFeature() override
    {
        return nullptr;
    }

    OGRErr ICreateFeature(OGRFeature *poFeature) override;
    OGRErr CreateField(const OGRFieldDefn *poField, int bApproxOK) override;
    bool TestCapability(const char *pszCap) const override;

    OGRErr IGetExtent(int iGeomField, OGREnvelope *psExtent,
                      bool bForce) override;

    OGRErr SyncToDisk() override;

    GDALDataset *GetDataset() override;

  private:
    OGRGeoJSONDataSource *poDS_ = nullptr;
    OGRFeatureDefn *poFeatureDefn_ = nullptr;
    int nOutCounter_ = 0;
    /** Offset at which the '] }' terminating sequence has already been
     * written by SyncToDisk(). 0 if it has not been written.
     */
    vsi_l_offset m_nPositionBeforeFCClosed = 0;

    bool bWriteBBOX = false;
    bool bBBOX3D = false;
    bool bWriteFC_BBOX = false;
    OGREnvelope3D sEnvelopeLayer{};

    int nSignificantFigures_ = 0;

    bool bRFC7946_ = false;
    bool bWrapDateLine_ = false;
    std::string osForeignMembers_{};
    OGRCoordinateTransformation *poCT_ = nullptr;
    OGRGeometryFactory::TransformWithOptionsCache oTransformCache_{};
    OGRGeoJSONWriteOptions oWriteOptions_{};

    CPL_DISALLOW_COPY_ASSIGN(OGRGeoJSONWriteLayer)

    void FinishWriting();
};

/************************************************************************/
/*                         OGRGeoJSONDataSource                         */
/************************************************************************/

class OGRGeoJSONDataSource final : public GDALDataset
{
  public:
    OGRGeoJSONDataSource();
    ~OGRGeoJSONDataSource() override;

    int Open(GDALOpenInfo *poOpenInfo, GeoJSONSourceType nSrcType,
             const char *pszJSonFlavor);
    int GetLayerCount() const override;

    using GDALDataset::GetLayer;
    const OGRLayer *GetLayer(int nLayer) const override;
    OGRLayer *ICreateLayer(const char *pszName,
                           const OGRGeomFieldDefn *poGeomFieldDefn,
                           CSLConstList papszOptions) override;
    bool TestCapability(const char *pszCap) const override;

    void AddLayer(OGRGeoJSONLayer *poLayer);

    //
    // OGRGeoJSONDataSource Interface
    //
    int Create(const char *pszName, CSLConstList papszOptions);

    VSILFILE *GetOutputFile() const
    {
        return fpOut_;
    }

    enum GeometryTranslation
    {
        eGeometryPreserve,
        eGeometryAsCollection,
    };

    void SetGeometryTranslation(GeometryTranslation type);

    enum AttributesTranslation
    {
        eAttributesPreserve,
        eAttributesSkip
    };

    void SetAttributesTranslation(AttributesTranslation type);

    int GetFpOutputIsSeekable() const
    {
        return bFpOutputIsSeekable_;
    }

    int GetBBOXInsertLocation() const
    {
        return nBBOXInsertLocation_;
    }

    int HasOtherPages() const
    {
        return bOtherPages_;
    }

    /** Return the code of the error object returned by an ESRI service in
     * place of features, or 0 if there is none (or if it has no code). */
    int GetServerErrorCode() const
    {
        return nServerErrorCode_;
    }

    /** Return the message describing the error object returned by an ESRI
     * service in place of features, or an empty string if there is none. */
    const std::string &GetServerErrorMsg() const
    {
        return osServerErrorMsg_;
    }

    bool IsUpdatable() const
    {
        return bUpdatable_;
    }

    const CPLString &GetJSonFlavor() const
    {
        return osJSonFlavor_;
    }

    void SetSupportsMGeometries(bool bSupportsMGeometries)
    {
        m_bSupportsMGeometries = bSupportsMGeometries;
    }

    void SetSupportsZGeometries(bool bSupportsZGeometries)
    {
        m_bSupportsZGeometries = bSupportsZGeometries;
    }

    CPLErr FlushCache(bool bAtClosing) override;

    CPLErr Close(GDALProgressFunc = nullptr, void * = nullptr) override;

    // Analyze the OGR_SCHEMA open options and apply changes to the feature definition, return false in case of a critical error
    bool DealWithOgrSchemaOpenOption(const GDALOpenInfo *poOpenInfo);

    static const size_t SPACE_FOR_BBOX = 130;

  private:
    //
    // Private data members
    //
    char *pszName_ = nullptr;
    char *pszGeoData_ = nullptr;
    vsi_l_offset nGeoDataLen_ = 0;
    OGRGeoJSONLayer **papoLayers_ = nullptr;
    OGRGeoJSONWriteLayer **papoLayersWriter_ = nullptr;
    int nLayers_ = 0;
    VSILFILE *fpOut_ = nullptr;

    //
    // Translation/Creation control flags
    //
    GeometryTranslation flTransGeom_ = OGRGeoJSONDataSource::eGeometryPreserve;
    AttributesTranslation flTransAttrs_ =
        OGRGeoJSONDataSource::eAttributesPreserve;
    bool bOtherPages_ = false;        // ESRI Feature Service specific.
    int nServerErrorCode_ = 0;        // ESRI Feature Service specific.
    std::string osServerErrorMsg_{};  // ESRI Feature Service specific.

    bool bFpOutputIsSeekable_ = false;
    int nBBOXInsertLocation_ = 0;

    bool bUpdatable_ = false;

    CPLString osJSonFlavor_{};

    bool m_bSupportsMGeometries = false;
    bool m_bSupportsZGeometries = true;

    //
    // Private utility functions
    //
    bool Clear();
    int ReadFromFile(GDALOpenInfo *poOpenInfo, const char *pszUnprefixed);
    int ReadFromService(GDALOpenInfo *poOpenInfo, const char *pszSource);
    void LoadLayers(GDALOpenInfo *poOpenInfo, GeoJSONSourceType nSrcType,
                    const char *pszUnprefixed, const char *pszJSonFlavor);
    void SetOptionsOnReader(GDALOpenInfo *poOpenInfo,
                            OGRGeoJSONReader *poReader);
    void CheckExceededTransferLimit(json_object *poObj);
    bool CheckServerError(json_object *poObj);
    void RemoveJSonPStuff();

    CPL_DISALLOW_COPY_ASSIGN(OGRGeoJSONDataSource)
};

#endif  // OGR_GEOJSON_H_INCLUDED
