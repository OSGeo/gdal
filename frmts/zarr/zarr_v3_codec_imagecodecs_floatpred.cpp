/******************************************************************************
 *
 * Project:  GDAL
 * Purpose:  Zarr driver, "imagecodecs_floatpred" codec
 * Author:   Even Rouault <even dot rouault at spatialys.com>
 *
 ******************************************************************************
 * Copyright (c) 2026, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#include "zarr_v3_codec.h"

// Implements https://www.cgohlke.com/docs/imagecodecs/#imagecodecs.FLOATPRED
// (~ TIFF Predict 3=Float)

/************************************************************************/
/*                  ZarrV3CodecImagecodecsFloatpred()                   */
/************************************************************************/

ZarrV3CodecImagecodecsFloatpred::ZarrV3CodecImagecodecsFloatpred()
    : ZarrV3Codec(NAME)
{
}

/************************************************************************/
/*       ZarrV3CodecImagecodecsFloatpred::InitFromConfiguration()       */
/************************************************************************/

bool ZarrV3CodecImagecodecsFloatpred::InitFromConfiguration(
    const std::string & /* osArrayName */, const CPLJSONObject &configuration,
    const ZarrArrayMetadata &oInputArrayMetadata,
    ZarrArrayMetadata &oOutputArrayMetadata, bool /* bEmitWarnings */)
{
    m_oConfiguration = configuration.Clone();
    m_oInputArrayMetadata = oInputArrayMetadata;
    oOutputArrayMetadata = oInputArrayMetadata;

    if (oInputArrayMetadata.oElt.nativeType != DtypeElt::NativeType::IEEEFP)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "Codec %s: only supports floating point data type", NAME);
        return false;
    }

    if (configuration.IsValid())
    {
        if (configuration.GetType() != CPLJSONObject::Type::Object)
        {
            CPLError(CE_Failure, CPLE_AppDefined,
                     "Codec %s: configuration is not an object", NAME);
            return false;
        }

        for (const auto &oChild : configuration.GetChildren())
        {
            if (oChild.GetName() != "axis" && oChild.GetName() != "dist")
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Codec %s: configuration contains a unhandled "
                         "member: %s",
                         NAME, oChild.GetName().c_str());
                return false;
            }
        }

        const auto oAxis = configuration.GetObj("axis");
        if (oAxis.IsValid())
        {
            if (oAxis.GetType() != CPLJSONObject::Type::Integer)
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Codec %s: axis is not an integer", NAME);
                return false;
            }
            const int nAxis = oAxis.ToInteger();
            if (nAxis != -1)
            {
                CPLError(CE_Failure, CPLE_NotSupported,
                         "Codec %s: current implementation only supports "
                         "axis=-1, not %d",
                         NAME, nAxis);
                return false;
            }
        }

        const auto oDistance = configuration.GetObj("dist");
        if (oDistance.IsValid())
        {
            if (oDistance.GetType() != CPLJSONObject::Type::Integer)
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Codec %s: dist is not an integer", NAME);
                return false;
            }
            const int nDistance = oDistance.ToInteger();
            if (nDistance != 1)
            {
                CPLError(CE_Failure, CPLE_NotSupported,
                         "Codec %s: current implementation only supports "
                         "dist=1, not %d",
                         NAME, nDistance);
                return false;
            }
        }
    }

    return true;
}

/************************************************************************/
/*               ZarrV3CodecImagecodecsFloatpred::Clone()               */
/************************************************************************/

std::unique_ptr<ZarrV3Codec> ZarrV3CodecImagecodecsFloatpred::Clone() const
{
    auto psClone = std::make_unique<ZarrV3CodecImagecodecsFloatpred>();
    ZarrArrayMetadata oOutputArrayMetadata;
    psClone->InitFromConfiguration(std::string(), m_oConfiguration,
                                   m_oInputArrayMetadata, oOutputArrayMetadata,
                                   /* bEmitWarnings = */ false);
    return psClone;
}

/************************************************************************/
/*              ZarrV3CodecImagecodecsFloatpred::Decode()               */
/************************************************************************/

bool ZarrV3CodecImagecodecsFloatpred::Decode(
    const ZarrByteVectorQuickResize &abySrc,
    ZarrByteVectorQuickResize &abyDst) const
{
    const size_t nEltCount =
        MultiplyElements(m_oInputArrayMetadata.anBlockSizes);
    const size_t nNativeSize = m_oInputArrayMetadata.oElt.nativeSize;
    if (abySrc.size() < nEltCount * nNativeSize)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "ZarrV3CodecImagecodecsFloatpred::Decode(): input buffer too "
                 "small");
        return false;
    }

    abyDst.resize(nEltCount * nNativeSize);

    const size_t nEltCountFastDims =
        m_oInputArrayMetadata.anBlockSizes.empty()
            ? 1
            : static_cast<size_t>(m_oInputArrayMetadata.anBlockSizes.back());
    const size_t nEltCountSlowDims = nEltCount / nEltCountFastDims;
    size_t nSrcIdx = 0;
    for (size_t j = 0; j < nEltCountSlowDims; ++j)
    {
        const size_t nRowOffset = j * nEltCountFastDims * nNativeSize;
        uint8_t nVal = 0;

        for (size_t iByte = 0; iByte < nNativeSize; ++iByte)
        {
#ifdef CPL_LSB
            const size_t iByteNative = nNativeSize - 1 - iByte;
#else
            const size_t iByteNative = iByte;
#endif
            for (size_t i = 0; i < nEltCountFastDims; ++i)
            {
                nVal = static_cast<uint8_t>((nVal + abySrc[nSrcIdx]) & 0xff);
                ++nSrcIdx;

                abyDst[nRowOffset + i * nNativeSize + iByteNative] = nVal;
            }
        }
    }

    return true;
}

/************************************************************************/
/*              ZarrV3CodecImagecodecsFloatpred::Encode()               */
/************************************************************************/

bool ZarrV3CodecImagecodecsFloatpred::Encode(const ZarrByteVectorQuickResize &,
                                             ZarrByteVectorQuickResize &) const
{
    CPLError(CE_Failure, CPLE_NotSupported,
             "Codec %s does not support encoding", m_osName.c_str());
    return false;
}
