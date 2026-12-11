/******************************************************************************
 *
 * Project:  GDAL
 * Purpose:  Zarr driver, "imagecodecs_delta" codec
 *
 ******************************************************************************
 * SPDX-License-Identifier: MIT
 ****************************************************************************/

#include "zarr_v3_codec.h"
#include "zarr.h"

#include "cpl_float.h"

/************************************************************************/
/*                     ZarrV3CodecImagecodecsDelta                      */
/************************************************************************/

ZarrV3CodecImagecodecsDelta::ZarrV3CodecImagecodecsDelta() : ZarrV3Codec(NAME)
{
}

/************************************************************************/
/*         ZarrV3CodecImagecodecsDelta::InitFromConfiguration()         */
/************************************************************************/

bool ZarrV3CodecImagecodecsDelta::InitFromConfiguration(
    const std::string & /* osArrayName */, const CPLJSONObject &configuration,
    const ZarrArrayMetadata &oInputArrayMetadata,
    ZarrArrayMetadata &oOutputArrayMetadata, bool /* bEmitWarnings */)
{
    const auto nativeType = oInputArrayMetadata.oElt.nativeType;
    if (nativeType != DtypeElt::NativeType::UNSIGNED_INT &&
        nativeType != DtypeElt::NativeType::SIGNED_INT &&
        nativeType != DtypeElt::NativeType::IEEEFP)
    {
        CPLError(CE_Failure, CPLE_NotSupported,
                 "Codec %s: used with a non numeric data type", NAME);
        return false;
    }

    m_oConfiguration = configuration.Clone();
    m_oInputArrayMetadata = oInputArrayMetadata;
    // array->array codec
    oOutputArrayMetadata = oInputArrayMetadata;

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
/*                 ZarrV3CodecImagecodecsDelta::Clone()                 */
/************************************************************************/

std::unique_ptr<ZarrV3Codec> ZarrV3CodecImagecodecsDelta::Clone() const
{
    auto psClone = std::make_unique<ZarrV3CodecImagecodecsDelta>();
    ZarrArrayMetadata oOutputArrayMetadata;
    psClone->InitFromConfiguration(std::string(), m_oConfiguration,
                                   m_oInputArrayMetadata, oOutputArrayMetadata,
                                   /* bEmitWarnings = */ false);
    return psClone;
}

/************************************************************************/
/*                               Decode()                               */
/************************************************************************/

template <class T>
static void Decode(const T *pSrc, T *pDst, const ZarrArrayMetadata &metadata)
{
    const size_t nDims = metadata.anBlockSizes.size();

    struct Stack
    {
        size_t nIters = 0;
        const T *src_ptr = nullptr;
        T *dst_ptr = nullptr;
        size_t inc_offset = 0;
    };

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
    std::vector<Stack> stack(nDims);

    size_t nStride = 1;
    for (size_t i = nDims; i > 0;)
    {
        --i;
        stack[i].inc_offset = nStride;
        nStride *= metadata.anBlockSizes[i];
    }

    stack[0].src_ptr = pSrc;
    stack[0].dst_ptr = pDst;
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

    size_t dimIdx = 0;
lbl_next_depth:
    if (dimIdx == nDims - 1)
    {
        stack[dimIdx].dst_ptr[0] = stack[dimIdx].src_ptr[0];
        for (size_t i = 1; i < metadata.anBlockSizes[dimIdx]; ++i)
        {
            stack[dimIdx].dst_ptr[i] = CPLUnsanitizedAdd<T>(
                stack[dimIdx].dst_ptr[i - 1], stack[dimIdx].src_ptr[i]);
        }
    }
    else
    {
        stack[dimIdx].nIters = metadata.anBlockSizes[dimIdx];
        while (true)
        {
            dimIdx++;
            stack[dimIdx].src_ptr = stack[dimIdx - 1].src_ptr;
            stack[dimIdx].dst_ptr = stack[dimIdx - 1].dst_ptr;
            goto lbl_next_depth;
        lbl_return_to_caller:
            dimIdx--;
            if ((--stack[dimIdx].nIters) == 0)
                break;
            stack[dimIdx].src_ptr += stack[dimIdx].inc_offset;
            stack[dimIdx].dst_ptr += stack[dimIdx].inc_offset;
        }
    }
    if (dimIdx > 0)
        goto lbl_return_to_caller;
}

/************************************************************************/
/*                ZarrV3CodecImagecodecsDelta::Decode()                 */
/************************************************************************/

bool ZarrV3CodecImagecodecsDelta::Decode(
    const ZarrByteVectorQuickResize &abySrc,
    ZarrByteVectorQuickResize &abyDst) const
{
    try
    {
        abyDst.resize(abySrc.size());
    }
    catch (const std::exception &)
    {
        CPLError(CE_Failure, CPLE_OutOfMemory,
                 "ZarrV3CodecImagecodecsDelta: cannot allocate memory for "
                 "destination array");
        return false;
    }

    if (m_oInputArrayMetadata.anBlockSizes.empty())
    {
        memcpy(abyDst.data(), abySrc.data(), abySrc.size());
    }
    else
    {
        switch (m_oInputArrayMetadata.oElt.gdalType.GetNumericDataType())
        {
            case GDT_UInt8:
            case GDT_Int8:
                ::Decode(reinterpret_cast<const uint8_t *>(abySrc.data()),
                         reinterpret_cast<uint8_t *>(abyDst.data()),
                         m_oInputArrayMetadata);
                break;

            case GDT_UInt16:
            case GDT_Int16:
            case GDT_Float16:
                ::Decode(reinterpret_cast<const uint16_t *>(abySrc.data()),
                         reinterpret_cast<uint16_t *>(abyDst.data()),
                         m_oInputArrayMetadata);
                break;

            case GDT_UInt32:
            case GDT_Int32:
            case GDT_Float32:
                ::Decode(reinterpret_cast<const uint32_t *>(abySrc.data()),
                         reinterpret_cast<uint32_t *>(abyDst.data()),
                         m_oInputArrayMetadata);
                break;

            case GDT_UInt64:
            case GDT_Int64:
            case GDT_Float64:
                ::Decode(reinterpret_cast<const uint64_t *>(abySrc.data()),
                         reinterpret_cast<uint64_t *>(abyDst.data()),
                         m_oInputArrayMetadata);
                break;

            case GDT_Unknown:
            case GDT_CInt16:
            case GDT_CInt32:
            case GDT_CFloat16:
            case GDT_CFloat32:
            case GDT_CFloat64:
            case GDT_TypeCount:
                CPLError(CE_Failure, CPLE_AppDefined,
                         "ZarrV3CodecImagecodecsDelta: unhandled data type");
                return false;
        }
    }

    return true;
}

/************************************************************************/
/*                ZarrV3CodecImagecodecsDelta::Encode()                 */
/************************************************************************/

bool ZarrV3CodecImagecodecsDelta::Encode(const ZarrByteVectorQuickResize &,
                                         ZarrByteVectorQuickResize &) const
{
    CPLError(CE_Failure, CPLE_NotSupported,
             "Codec %s does not support encoding", m_osName.c_str());
    return false;
}
