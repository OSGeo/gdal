#!/usr/bin/env pytest
###############################################################################
#
# Project:  GDAL/OGR Test Suite
# Purpose:  Test OGR AVCE00 and AVCBin drivers
# Author:   Even Rouault, <even dot rouault at spatialys.com>
#
###############################################################################
# Copyright (c) 2008-2012, Even Rouault <even dot rouault at spatialys.com>
#
# SPDX-License-Identifier: MIT
###############################################################################


import ogrtest
import pytest

from osgeo import ogr

pytestmark = [
    pytest.mark.require_driver("AVCE00"),
    pytest.mark.require_driver("AVCBIN"),
]

###############################################################################
#


def check_content(ds):

    lyr = ds.GetLayerByName("ARC")
    expect = ["1", "2", "3", "4", "5", "6", "7"]

    ogrtest.check_features_against_list(lyr, "UserID", expect)

    lyr.ResetReading()

    feat = lyr.GetNextFeature()

    ogrtest.check_feature_geometry(
        feat,
        "LINESTRING (340099.875 4100200.0,340400.0625 4100399.5,340900.125 4100200.0,340700.03125 4100199.5)",
        max_error=0.01,
    )


###############################################################################
# Open AVCE00 datasource.


def test_ogr_avc_1():

    # Example given at Annex A of http://avce00.maptools.org/docs/v7_e00_cover.html
    avc_ds = ogr.Open("data/avc/test.e00")
    assert avc_ds.GetLayer(0).GetSpatialRef() is not None, "expected SRS"

    if avc_ds is not None:
        return check_content(avc_ds)
    pytest.fail()


###############################################################################
# Open AVCBin datasource.


def test_ogr_avc_2():

    avc_ds = ogr.Open("data/avc/testavc/testavc")
    assert avc_ds.GetLayer(0).GetSpatialRef() is not None, "expected SRS"

    if avc_ds is not None:
        return check_content(avc_ds)
    pytest.fail()


###############################################################################
# Try opening a compressed E00 (which is not supported)


def test_ogr_avc_3():

    with pytest.raises(Exception):
        ogr.Open("data/avc/compressed.e00")


###############################################################################
# Open larger AVCBin datasource.


def test_ogr_avc_4():

    for filename in ["data/avc/testpointavc/testpointavc", "data/avc/testpoint.e00"]:
        avc_ds = ogr.Open(filename)
        lyr = avc_ds.GetLayer(0)
        last_feature = None
        count = 0
        for f in lyr:
            count += 1
            last_feature = f
        assert count == 80, filename
        count = lyr.GetFeatureCount()
        assert count == 80, filename
        if last_feature.GetFieldCount() != 7:
            f.DumpReadable()
            pytest.fail(filename)
        if filename == "data/avc/testpointavc/testpointavc":
            fld_name = "TESTPOINTAVC-ID"
        else:
            fld_name = "WELLS-ID"
        if (
            last_feature.GetField("ValueId") != 80
            or last_feature.GetField(fld_name) != 80
        ):
            f.DumpReadable()
            pytest.fail(filename)


###############################################################################
# Open AVCBin datasource with polygon


def test_ogr_avc_5():

    for filename in ["data/avc/testpolyavc/testpolyavc", "data/avc/testpoly.e00"]:
        avc_ds = ogr.Open(filename)
        lyr = avc_ds.GetLayerByName("PAL")
        last_feature = None
        count = 0
        for f in lyr:
            count += 1
            last_feature = f
        assert count == 3, filename
        count = lyr.GetFeatureCount()
        assert count == 3, filename
        if last_feature.GetFieldCount() != 5:
            f.DumpReadable()
            pytest.fail(filename)
        if last_feature.GetField("ArcIds") != [-4, -5] or last_feature.GetField(
            "AREA"
        ) != pytest.approx(9939.059, abs=1e-3):
            f.DumpReadable()
            pytest.fail(filename)
        if filename == "data/avc/testpolyavc/testpolyavc":
            expected_wkt = "POLYGON ((340700.03125 4100199.5,340500.0 4100199.75,340599.96875 4100100.25,340700.03125 4100199.5))"
        else:
            expected_wkt = "POLYGON ((340700.03 4100199.5,340500.0 4100199.8,340599.97 4100100.2,340700.03 4100199.5))"
        if last_feature.GetGeometryRef().ExportToWkt() != expected_wkt:
            f.DumpReadable()
            pytest.fail(filename)


###############################################################################
# Reading PAL (which assembles polygons from ARC) in the middle of an ARC
# iteration must not disturb the ARC layer's read position.


def test_ogr_avc_e00_pal_read_does_not_reset_arc_iteration():

    filename = "data/avc/testpoly.e00"

    # Reference: a plain, uninterrupted pass over ARC on its own datasource.
    ref_ds = ogr.Open(filename)
    expected_fids = [f.GetFID() for f in ref_ds.GetLayerByName("ARC")]
    ref_ds = None
    n_before_pal = 2
    assert len(expected_fids) > n_before_pal

    avc_ds = ogr.Open(filename)
    arc_lyr = avc_ds.GetLayerByName("ARC")
    pal_lyr = avc_ds.GetLayerByName("PAL")

    fids = []
    for _ in range(n_before_pal):
        fids.append(arc_lyr.GetNextFeature().GetFID())

    pal_count = 0
    for f in pal_lyr:
        assert f.GetGeometryRef() is not None
        pal_count += 1
    assert pal_count == 3

    f = arc_lyr.GetNextFeature()
    while f is not None:
        fids.append(f.GetFID())
        f = arc_lyr.GetNextFeature()

    assert len(fids) == len(expected_fids)
    assert fids == expected_fids
