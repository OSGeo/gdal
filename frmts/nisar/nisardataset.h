/*
 * Author:   Oleg Pariser <oleg.pariser at jpl.nasa.gov>
 * Copyright 2025, California Institute of Technology.
 * All rights reserved. U.S. Government sponsorship acknowledged.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef NISAR_DATASET_H
#define NISAR_DATASET_H

// S3 / HDF5 Page Buffer Constants
#ifndef NISAR_DEFAULT_PAGE_SIZE
#define NISAR_DEFAULT_PAGE_SIZE 4194304  // 4 MiB (Standard NISAR Page)
#endif

// We want enough pages to hold a "spatial working set."
// 32 pages * 4 MiB = 128 MiB total buffer.
#define NISAR_DEFAULT_PAGE_COUNT 32

// HDF5 Chunk Cache (RDCC) Constants
// This is for uncompressed pixels. 512 MB is a baseline for L2/L3.
#define NISAR_DEFAULT_CHUNK_CACHE_MB 512

// RDCC Slots should be a prime number roughly 10-100x the number of chunks in a cache.
// 524287 is a large prime that should work well for NISAR's massive grids.
#define NISAR_DEFAULT_CHUNK_CACHE_SLOTS 524287

#include <string>
#include <vector>
#include <array>
#include <map>
#include <mutex>
#include <cstring>  // For memcpy

#include "cpl_string.h"
#include "cpl_error.h"
#include "cpl_list.h"
#include "cpl_conv.h"  // For CPLsetenv, CPLMalloc, etc.
#include "ogr_spatialref.h"
#include "hdf5.h"
#include "gdal_pam.h"
#include "gdal_priv.h"
#include "gdal.h"  // Include GDAL header for CPLErr and error codes
#include "gdal_version.h"

class NisarRasterBand;

// Splits NISAR:"filename":/hdf5/path (or its unquoted form) into its parts.
bool NisarSplitConnectionString(const char *pszInput, std::string &osFilename,
                                std::string &osHDF5Path);

// Serialises libhdf5 calls when the library is not thread-safe, as
// HDF5_GLOBAL_LOCK() does in GDAL's frmts/hdf5. Taken at the top of every
// entry point that reaches libhdf5 (the mutex is recursive, so helpers called
// from there need no lock of their own).
//
// Same build switch as frmts/hdf5: -DGDAL_ENABLE_HDF5_GLOBAL_LOCK=ON defines
// ENABLE_HDF5_GLOBAL_LOCK (always lock), =OFF defines DISABLE_HDF5_GLOBAL_LOCK
// (never lock). When the switch is not set, the decision is taken at run time
// from H5is_library_threadsafe().
bool NisarNeedsHDF5GlobalLock();
std::recursive_mutex &NisarGetHDF5GlobalMutex();

class NisarHDF5GlobalLock
{
    std::unique_lock<std::recursive_mutex> m_oLock;

  public:
    NisarHDF5GlobalLock() : m_oLock(NisarGetHDF5GlobalMutex(), std::defer_lock)
    {
        if (NisarNeedsHDF5GlobalLock())
            m_oLock.lock();
    }
};

#define NISAR_HDF5_GLOBAL_LOCK() NisarHDF5GlobalLock oHDF5GlobalLock

// Nearest ancestor group of sPath (its parent first) holding every named member; "" if none.
std::string NisarFindGroupUpward(hid_t hFile, const std::string &sPath,
                                 const std::vector<const char *> &apszNames);

/**************************************************************************/
/* ====================================================================   */
/*                              NisarDataset                             */
/* ====================================================================   */
/* This class inherits from GDALPamDataset and represents a NISAR HDF5    */
/* dataset. It stores handles to the HDF5 file and the main data dataset. */
/* It also includes methods for opening the dataset, retrieving metadata, */
/* and managing subdatasets.                                              */
/**************************************************************************/

class NisarDataset final : public GDALPamDataset
{
    friend class NisarRasterBand;
    CPL_DISALLOW_COPY_ASSIGN(NisarDataset)

    hid_t m_hHDF5 = -1;
    hid_t m_hDataset = -1;
    char *m_pszFilename = nullptr;
    std::string m_osVSIPath{};  // m_pszFilename as opened through VSI / HDF5
    GDALDataType m_eDataType = GDT_Unknown;
    char **m_papszSubDatasets = nullptr;

    mutable bool m_bGotSRS = false;
    mutable bool m_bGotGlobalMetadata = false;
    mutable bool m_bGotMetadata = false;  // Flag for default domain HDF5 read
    // GeoTransform Caching
    mutable bool m_bGotGeoTransform = false;
    mutable double m_adfGeoTransform[6] = {0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
    mutable std::mutex m_GeoTransformMutex{};
    mutable OGRSpatialReference *m_poSRS = nullptr;
    // Cached list for global attrs
    mutable char **m_papszGlobalMetadata = nullptr;
    // Cached h5dump-style listing (NISAR_DUMP domain)
    mutable bool m_bGotDumpMetadata = false;
    mutable char **m_papszDumpMetadata = nullptr;

    mutable std::mutex m_SRSMutex{};
    mutable std::mutex m_GlobalMetadataMutex{};
    mutable std::mutex m_MetadataMutex{};
    mutable std::mutex m_DumpMetadataMutex{};

    // Product identification
    std::string m_sProductType{};  // e.g., "GSLC", "RSLC"
    bool m_bIsLevel1 = false;
    bool m_bIsLevel2 = false;
    bool m_bIsLevel3 = false;

    // Open options used
    std::string m_sInst{};        // LSAR or SSAR
    std::string m_sFreq{};        // A or B
    std::string m_sPol{};         // HH, HV, etc.
    bool m_bMaskEnabled = false;  //Default to NO
    bool m_bDumpEnabled = false;  // DUMP=YES
    std::string m_sDumpRoot{};    // DUMP_ROOT (HDF5 group path)
    bool m_bDumpFull = false;     // DUMP_MODE=FULL

  private:  // Keep static helpers private if only used internally
    struct MetadataCategory
    {
        std::string sHDF5Path{};
        std::string sGDALDomain{};
    };

    std::map<std::string, MetadataCategory> m_oMetadataMap{};

    void InitializeMetadataMap();
    void LoadMetadataDomain(const std::string &sKeyword);

    static herr_t MetadataVisitCallback(hid_t hObject, const char *name,
                                        const H5O_info2_t *info, void *op_data);

    bool LoadDumpMetadata();
    // H5Lvisit callback: emits a record per link (object, soft/external link
    // or hard-link alias) and dispatches objects to DumpObject.
    static herr_t DumpLinkCallback(hid_t hGroup, const char *name,
                                   const H5L_info2_t *info, void *op_data);
    static herr_t DumpObject(hid_t hLoc, const char *name,
                             const H5O_info2_t *info, void *op_data);

    void ReadIdentificationMetadata();
    std::string ReadHDF5StringArrayAsList(hid_t hParentGroup,
                                          const char *pszDatasetName);
    std::string ReadHDF5StringDataset(hid_t hParentGroup,
                                      const char *pszDatasetName);

    CPLErr ReadGeoTransformAttribute(hid_t hObjectID, const char *pszAttrName,
                                     GDALGeoTransform &gt) const;

  public:
    NisarDataset();
    ~NisarDataset() override;

    static int Identify(GDALOpenInfo *poOpenInfo);
    static GDALDataType GetGDALDataType(hid_t hH5Type);

    static GDALDataset *Open(GDALOpenInfo *);

    CPLErr GetGeoTransform(GDALGeoTransform &gt) const override;

    hid_t GetHDF5Handle() const
    {
        return m_hHDF5;
    }

    hid_t GetDatasetHandle() const
    {
        return m_hDataset;
    }

    // Product identification (from /science/<INST>/identification)
    const std::string &GetInstrument() const
    {
        return m_sInst;
    }

    const std::string &GetProductType() const
    {
        return m_sProductType;
    }

    bool IsLevel1() const
    {
        return m_bIsLevel1;
    }

    bool IsLevel2() const
    {
        return m_bIsLevel2;
    }

    bool IsLevel3() const
    {
        return m_bIsLevel3;
    }

    char **GetMetadataDomainList() override;
    CSLConstList GetMetadata(const char *pszDomain = "") override;
    const OGRSpatialReference *GetSpatialRef() const override;

    CPLErr GenerateGCPsFromGeolocationGrid(const char *pszProductGroup,
                                           const char *pszRasterPath);
    char **GetFileList() override;
};

#endif  // NISAR_DATASET_H
