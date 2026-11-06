#!/usr/bin/env pytest
###############################################################################
#
# Project:  GDAL/OGR Test Suite
# Purpose:  Test basic read support for all datatypes from a BMP file.
# Author:   Andrey Kiselev, dron@remotesensing.org
#
###############################################################################
# Copyright (c) 2003, Andrey Kiselev <dron@remotesensing.org>
# Copyright (c) 2008-2009, Even Rouault <even dot rouault at spatialys.com>
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Library General Public
# License as published by the Free Software Foundation; either
# version 2 of the License, or (at your option) any later version.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Library General Public License for more details.
#
# You should have received a copy of the GNU Library General Public
# License along with this library; if not, write to the
# Free Software Foundation, Inc., 59 Temple Place - Suite 330,
# Boston, MA 02111-1307, USA.
###############################################################################

import os

import gdaltest
import pytest

from osgeo import gdal

pytestmark = pytest.mark.require_driver("BMP")

init_list = [
    ("1bit.bmp", 200),
    ("4bit_pal.bmp", 2587),
    ("4bit_rle4.bmp", 2587),
    ("8bit_pal.bmp", 4672),
    ("byte_rle8.bmp", 4672),
    ("bmp/red_rgb_1x1.bmp", 3),
]


@pytest.mark.parametrize(
    "filename,checksum",
    init_list,
    ids=[tup[0].split(".")[0] for tup in init_list],
)
def test_bmp_open(filename, checksum):
    ut = gdaltest.GDALTest("BMP", filename, 1, checksum)
    ut.testOpen()


def test_bmp_read_more_than_4GB():

    ds = gdal.Open("/vsisparse/data/bmp/huge_sparse.xml")
    assert ds.RasterXSize == 65536
    assert ds.RasterYSize == 65536
    assert ds.GetRasterBand(1).ReadRaster(65535, 65535, 1, 1) == b"\0"


def test_bmp_online_1():

    gdaltest.download_or_skip(
        "http://download.osgeo.org/gdal/data/bmp/8bit_pal_rle.bmp", "8bit_pal_rle.bmp"
    )

    tmp_dir = gdaltest.get_cache_dir()

    tst = gdaltest.GDALTest(
        "BMP", "{}/8bit_pal_rle.bmp".format(tmp_dir), 1, 17270, filename_absolute=1
    )

    tst.testOpen()


def test_bmp_online_2():

    gdaltest.download_or_skip(
        "http://download.osgeo.org/gdal/data/bmp/24bit.bmp", "24bit.bmp"
    )

    tmp_dir = gdaltest.get_cache_dir()

    tst = gdaltest.GDALTest(
        "BMP", "{}/24bit.bmp".format(tmp_dir), 1, 7158, filename_absolute=1
    )
    tst.testOpen()

    tst = gdaltest.GDALTest(
        "BMP", "{}/24bit.bmp".format(tmp_dir), 3, 27670, filename_absolute=1
    )

    tst.testOpen()


###############################################################################
# Test extracting georeferencing from a .TAB file


@pytest.mark.require_driver("MapInfo File")
def test_bmp_read_from_tab(tmp_path):

    ds = gdal.GetDriverByName("BMP").Create(tmp_path / "bmp_read_from_tab.bmp", 1, 1)
    ds = None

    f = open(tmp_path / "bmp_read_from_tab.tab", "wt")
    f.write("""!table
!version 300
!charset WindowsLatin1

Definition Table
  File "bmp_read_from_tab.bmp"
  Type "RASTER"
  (400000,1200000) (0,4000) Label "Pt 1",
  (500000,1200000) (4000,4000) Label "Pt 2",
  (500000,1300000) (4000,0) Label "Pt 3",
  (400000,1300000) (0,0) Label "Pt 4"
  CoordSys Earth Projection 8, 79, "m", -2, 49, 0.9996012717, 400000, -100000
  Units "m"
""")
    f.close()

    ds = gdal.Open(tmp_path / "bmp_read_from_tab.bmp")
    gt = ds.GetGeoTransform()
    wkt = ds.GetProjectionRef()
    ds = None

    gdal.GetDriverByName("GTiff").Delete(tmp_path / "bmp_read_from_tab.bmp")

    assert not os.path.exists(tmp_path / "bmp_read_from_tab.tab")

    assert gt == (
        400000.0,
        25.0,
        0.0,
        1300000.0,
        0.0,
        -25.0,
    ), "did not get expected geotransform"

    assert "_1936" in wkt, "did not get expected SRS"
