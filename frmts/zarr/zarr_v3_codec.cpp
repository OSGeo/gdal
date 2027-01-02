/******************************************************************************
 *
 * Project:  GDAL
 * Purpose:  Zarr driver, ZarrV3Codec class
 * Author:   Even Rouault <even dot rouault at spatialys.com>
 *
 ******************************************************************************
 * Copyright (c) 2023, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#include "zarr_v3_codec.h"

#include <set>

/************************************************************************/
/*                            ZarrV3Codec()                             */
/************************************************************************/

ZarrV3Codec::ZarrV3Codec(const std::string &osName) : m_osName(osName)
{
}

/************************************************************************/
/*                            ~ZarrV3Codec()                            */
/************************************************************************/

ZarrV3Codec::~ZarrV3Codec() = default;

/************************************************************************/
/*                     ZarrV3Codec::DecodePartial()                     */
/************************************************************************/

bool ZarrV3Codec::DecodePartial(VSIVirtualHandle *,
                                const ZarrByteVectorQuickResize &,
                                ZarrByteVectorQuickResize &,
                                std::vector<size_t> &, std::vector<size_t> &)
{
    // Normally we should not hit that...
    CPLError(CE_Failure, CPLE_NotSupported,
             "Codec %s does not support partial decoding", m_osName.c_str());
    return false;
}

/************************************************************************/
/*               ZarrV3Codec::CheckConfigurationIsValid()               */
/************************************************************************/

bool ZarrV3Codec::CheckConfigurationIsValid(
    const CPLJSONObject &configuration,
    const std::set<std::string> &oSetValidMembers) const
{
    if (!configuration.IsValid())
    {
        CPLError(CE_Failure, CPLE_AppDefined, "Codec %s: configuration missing",
                 m_osName.c_str());
        return false;
    }

    if (configuration.GetType() != CPLJSONObject::Type::Object)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Codec %s: configuration is not an object", m_osName.c_str());
        return false;
    }

    for (const auto &oChild : configuration.GetChildren())
    {
        if (!cpl::contains(oSetValidMembers, oChild.GetName()))
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Codec %s: configuration contains a unhandled member: %s",
                     m_osName.c_str(), oChild.GetName().c_str());
            return false;
        }
    }

    return true;
}
