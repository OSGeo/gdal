#!/usr/bin/env pytest
###############################################################################
#
# Project:  GDAL/OGR Test Suite
# Purpose:  Test ComputeProximity() algorithm.
# Author:   Frank Warmerdam <warmerdam@pobox.com>
#
###############################################################################
# Copyright (c) 2008, Frank Warmerdam <warmerdam@pobox.com>
#
# SPDX-License-Identifier: MIT
###############################################################################

import struct

import gdaltest
import pytest

from osgeo import gdal


@pytest.fixture(scope="module", autouse=True)
def set_cpl_tmpdir(tmp_path_factory):
    with gdaltest.set_cpl_tmpdir(tmp_path_factory, "proximity"):
        yield


###############################################################################
# Test a fairly default case.


def test_proximity_1(tmp_path):

    drv = gdal.GetDriverByName("GTiff")
    src_ds = gdal.Open("data/pat.tif")
    src_band = src_ds.GetRasterBand(1)

    dst_ds = drv.Create(tmp_path / "proximity_1.tif", 25, 25, 1, gdal.GDT_UInt8)
    dst_band = dst_ds.GetRasterBand(1)

    gdal.ComputeProximity(src_band, dst_band)

    cs_expected = 1941
    cs = dst_band.Checksum()

    dst_band = None
    dst_ds = None

    assert cs == cs_expected


###############################################################################
# Try several options


def test_proximity_2(tmp_path):

    drv = gdal.GetDriverByName("GTiff")
    src_ds = gdal.Open("data/pat.tif")
    src_band = src_ds.GetRasterBand(1)

    dst_ds = drv.Create(tmp_path / "proximity_2.tif", 25, 25, 1, gdal.GDT_Float32)
    dst_band = dst_ds.GetRasterBand(1)

    gdal.ComputeProximity(
        src_band,
        dst_band,
        options=["VALUES=65,64", "MAXDIST=12", "NODATA=-1", "FIXED_BUF_VAL=255"],
    )

    cs_expected = 3256
    cs = dst_band.Checksum()

    dst_band = None
    dst_ds = None

    assert cs == cs_expected


###############################################################################
# Try input nodata option


def test_proximity_3(tmp_path):

    drv = gdal.GetDriverByName("GTiff")
    src_ds = gdal.Open("data/pat.tif")
    src_band = src_ds.GetRasterBand(1)

    dst_ds = drv.Create(tmp_path / "proximity_3.tif", 25, 25, 1, gdal.GDT_UInt8)
    dst_band = dst_ds.GetRasterBand(1)

    gdal.ComputeProximity(
        src_band,
        dst_band,
        options=["VALUES=65,64", "MAXDIST=12", "USE_INPUT_NODATA=YES", "NODATA=0"],
    )

    cs_expected = 1465
    cs = dst_band.Checksum()

    dst_band = None
    dst_ds = None

    assert cs == cs_expected


###############################################################################
# Input nodata pixels must not be treated as targets when VALUES is not set
# (https://github.com/OSGeo/gdal/issues/15722)


def test_proximity_input_nodata_not_target():

    src_ds = gdal.GetDriverByName("MEM").Create("", 5, 1, 1, gdal.GDT_Int16)
    src_band = src_ds.GetRasterBand(1)
    src_band.WriteRaster(0, 0, 5, 1, struct.pack("5h", 1, 0, -9999, 0, 0))
    src_band.SetNoDataValue(-9999)

    dst_ds = gdal.GetDriverByName("MEM").Create("", 5, 1, 1, gdal.GDT_Float32)
    dst_band = dst_ds.GetRasterBand(1)

    gdal.ComputeProximity(
        src_band, dst_band, options=["USE_INPUT_NODATA=YES", "NODATA=-1"]
    )

    result = struct.unpack(
        "5f", dst_band.ReadRaster(0, 0, 5, 1, buf_type=gdal.GDT_Float32)
    )
    assert result == (0, 1, -1, 3, 4)
