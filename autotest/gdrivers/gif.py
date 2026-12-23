#!/usr/bin/env pytest
###############################################################################
#
# Project:  GDAL/OGR Test Suite
# Purpose:  Test read/write functionality for GIF driver.
# Author:   Frank Warmerdam <warmerdam@pobox.com>
#
###############################################################################
# Copyright (c) 2004, Frank Warmerdam <warmerdam@pobox.com>
# Copyright (c) 2008-2011, Even Rouault <even dot rouault at spatialys.com>
#
# SPDX-License-Identifier: MIT
###############################################################################

import os

import gdaltest
import pytest

from osgeo import gdal

pytestmark = pytest.mark.require_driver("GIF")


###############################################################################
# Get the GIF driver, and verify a few things about it.


def test_gif_1():

    gif_drv = gdal.GetDriverByName("GIF")
    drv_md = gif_drv.GetMetadata()
    assert drv_md["DMD_MIMETYPE"] == "image/gif"


###############################################################################
# Read test of simple byte reference data.


def test_gif_2():

    tst = gdaltest.GDALTest("GIF", "gif/bug407.gif", 1, 57921)
    tst.testOpen()


###############################################################################
# Test lossless copying.


def test_gif_3(tmp_path):

    tst = gdaltest.GDALTest(
        "GIF", "gif/bug407.gif", 1, 57921, options=["INTERLACING=NO"], tmpdir=tmp_path
    )

    tst.testCreateCopy()


###############################################################################
# Verify the colormap, and nodata setting for test file.


def test_gif_4():

    ds = gdal.Open("data/gif/bug407.gif")
    cm = ds.GetRasterBand(1).GetRasterColorTable()
    assert (
        cm.GetCount() == 16
        and cm.GetColorEntry(0) == (255, 255, 255, 255)
        and cm.GetColorEntry(1) == (255, 255, 208, 255)
    ), "Wrong colormap entries"

    cm = None

    assert ds.GetRasterBand(1).GetNoDataValue() is None, "Wrong nodata value."

    md = ds.GetRasterBand(1).GetMetadata()
    assert (
        "GIF_BACKGROUND" in md and md["GIF_BACKGROUND"] == "0"
    ), "background metadata missing."


###############################################################################
# Test creating an in memory copy.


def test_gif_5():

    tst = gdaltest.GDALTest("GIF", "byte.tif", 1, 4672)

    tst.testCreateCopy(vsimem=1)


###############################################################################
# Verify nodata support


def test_gif_6(tmp_path):

    src_ds = gdal.Open("../gcore/data/nodata_byte.tif")

    new_ds = gdaltest.gif_drv.CreateCopy(tmp_path / "nodata_byte.gif", src_ds)
    assert new_ds is not None, "Create copy operation failure"

    bnd = new_ds.GetRasterBand(1)
    assert bnd.Checksum() == 4440, "Wrong checksum"

    bnd = None
    new_ds = None
    src_ds = None

    new_ds = gdal.Open(tmp_path / "nodata_byte.gif")

    bnd = new_ds.GetRasterBand(1)
    assert bnd.Checksum() == 4440, "Wrong checksum"

    # NOTE - mloskot: condition may fail as nodata is a float-point number
    nodata = bnd.GetNoDataValue()
    assert nodata == 0, "Got unexpected nodata value."

    bnd = None
    new_ds = None


###############################################################################
# Confirm reading with the BIGGIF driver.


def test_gif_7(tmp_path):

    with gdal.config_option("CPL_TMPDIR", tmp_path):
        # Move the GIF driver after the BIGGIF driver.
        try:
            drv = gdal.GetDriverByName("GIF")
            drv.Deregister()
            drv.Register()

            tst = gdaltest.GDALTest("BIGGIF", "gif/bug407.gif", 1, 57921)
            tst.testOpen()

            ds = gdal.Open("data/gif/bug407.gif")
            assert ds is not None

            assert ds.GetDriver().ShortName == "BIGGIF"
        finally:
            drv = gdal.GetDriverByName("BIGGIF")
            drv.Deregister()
            drv.Register()


###############################################################################
# Confirm that BIGGIF driver is selected for huge gifs


def test_gif_8():

    ds = gdal.Open("data/gif/fakebig.gif")
    assert ds is not None

    assert ds.GetDriver().ShortName == "BIGGIF"


###############################################################################
# Test writing to /vsistdout/


def test_gif_9():

    src_ds = gdal.Open("data/byte.tif")
    ds = gdal.GetDriverByName("GIF").CreateCopy(
        "/vsistdout_redirect//vsimem/tmp.gif", src_ds
    )
    assert ds.GetRasterBand(1).Checksum() == 0
    src_ds = None
    ds = None

    ds = gdal.Open("/vsimem/tmp.gif")
    assert ds is not None
    assert ds.GetRasterBand(1).Checksum() == 4672

    gdal.Unlink("/vsimem/tmp.gif")


###############################################################################
# Test interlacing


def test_gif_10():

    tst = gdaltest.GDALTest("GIF", "byte.tif", 1, 4672, options=["INTERLACING=YES"])

    tst.testCreateCopy(vsimem=1)


###############################################################################
# Test extracting georeferencing from a .TAB file


@pytest.mark.require_driver("MapInfo File")
def test_gif_11(tmp_path):

    gdal.GetDriverByName("GIF").CreateCopy(
        tmp_path / "gif_read_from_tab.gif", gdal.Open("data/byte.tif")
    )

    f = open(tmp_path / "gif_read_from_tab.tab", "wt")
    f.write("""!table
!version 300
!charset WindowsLatin1

Definition Table
  File "gif_read_from_tab.gif"
  Type "RASTER"
  (400000,1200000) (0,4000) Label "Pt 1",
  (500000,1200000) (4000,4000) Label "Pt 2",
  (500000,1300000) (4000,0) Label "Pt 3",
  (400000,1300000) (0,0) Label "Pt 4"
  CoordSys Earth Projection 8, 79, "m", -2, 49, 0.9996012717, 400000, -100000
  Units "m"
""")
    f.close()

    ds = gdal.Open(tmp_path / "gif_read_from_tab.gif")
    gt = ds.GetGeoTransform()
    wkt = ds.GetProjectionRef()
    ds = None

    gdal.GetDriverByName("GIF").Delete(tmp_path / "gif_read_from_tab.gif")

    assert not os.path.exists(tmp_path / "gif_read_from_tab.tab")

    assert gt == (
        400000.0,
        25.0,
        0.0,
        1300000.0,
        0.0,
        -25.0,
    ), "did not get expected geotransform"

    assert "_1936" in wkt, "did not get expected SRS"
