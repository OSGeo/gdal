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

#ifndef NISAR_OVERVIEW_BAND_H
#define NISAR_OVERVIEW_BAND_H

#include "gdal_priv.h"
#include <algorithm>  // For std::min
#include <cstring>    // For memset

class NisarOverviewBand final : public GDALRasterBand
{
    GDALRasterBand *m_poBaseBand;
    int m_nDecimationFactor;
    CPL_DISALLOW_COPY_ASSIGN(NisarOverviewBand)

  public:
    NisarOverviewBand(GDALRasterBand *poBaseBand, int nDecimationFactor)
        : m_poBaseBand(poBaseBand), m_nDecimationFactor(nDecimationFactor)
    {
        poDS = poBaseBand->GetDataset();
        nBand = poBaseBand->GetBand();
        eDataType = poBaseBand->GetRasterDataType();

        nRasterXSize = poBaseBand->GetXSize() / m_nDecimationFactor;
        nRasterYSize = poBaseBand->GetYSize() / m_nDecimationFactor;

        // Keep the same chunk size as the base band for UI rendering efficiency
        int nBaseBlockXSize, nBaseBlockYSize;
        poBaseBand->GetBlockSize(&nBaseBlockXSize, &nBaseBlockYSize);
        nBlockXSize = nBaseBlockXSize;
        nBlockYSize = nBaseBlockYSize;

        CPLDebug("NISAR",
                 "Created Overview Band | Decimation: %d | Size: %dx%d | "
                 "Block: %dx%d",
                 m_nDecimationFactor, nRasterXSize, nRasterYSize, nBlockXSize,
                 nBlockYSize);
    }

    // Intercept the block read and map it down to the base resolution
    CPLErr IReadBlock(int nBlockXOff, int nBlockYOff, void *pImage) override
    {
        int nPixelSize = GDALGetDataTypeSizeBytes(eDataType);

        // Zero the buffer so that edge blocks carry no garbage
        size_t nBytesToZero =
            static_cast<size_t>(nBlockXSize) * nBlockYSize * nPixelSize;
        memset(pImage, 0, nBytesToZero);

        // Bounding box of this overview block at base resolution
        int nXOff = nBlockXOff * nBlockXSize * m_nDecimationFactor;
        int nYOff = nBlockYOff * nBlockYSize * m_nDecimationFactor;

        int nXSize = std::min(nBlockXSize * m_nDecimationFactor,
                              m_poBaseBand->GetXSize() - nXOff);
        int nYSize = std::min(nBlockYSize * m_nDecimationFactor,
                              m_poBaseBand->GetYSize() - nYOff);

        int nBufXSize = nXSize / m_nDecimationFactor;
        int nBufYSize = nYSize / m_nDecimationFactor;

        // Average, not nearest neighbour
        GDALRasterIOExtraArg sExtraArg;
        INIT_RASTERIO_EXTRA_ARG(sExtraArg);
        sExtraArg.eResampleAlg = GRIORA_Average;

        // Make GDAL respect the block stride for edge blocks
        GSpacing nPixelSpace = nPixelSize;
        GSpacing nLineSpace =
            nPixelSpace * nBlockXSize;  // Block width, not buffer width

        // Bypass guard (prevents infinite recursion)
        struct OverviewBypassGuard
        {
            OverviewBypassGuard()
            {
                NisarRasterBand::bDisableOverviewRouting = true;
            }

            ~OverviewBypassGuard()
            {
                NisarRasterBand::bDisableOverviewRouting = false;
            }
        };

        OverviewBypassGuard oGuard;

        // Read from the base band
        CPLErr eErr = m_poBaseBand->RasterIO(
            GF_Read, nXOff, nYOff, nXSize, nYSize, pImage, nBufXSize, nBufYSize,
            eDataType, nPixelSpace, nLineSpace, &sExtraArg);

        return eErr;
    }
};

#endif  // NISAR_OVERVIEW_BAND_H
