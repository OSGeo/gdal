#!/usr/bin/env pytest
# -*- coding: utf-8 -*-
###############################################################################
#
# Project:  GDAL/OGR Test Suite
# Purpose:  MapInfo driver testing.
# Author:   Frank Warmerdam <warmerdam@pobox.com>
#
###############################################################################
# Copyright (c) 2004, Frank Warmerdam <warmerdam@pobox.com>
# Copyright (c) 2012-2014, Even Rouault <even dot rouault at spatialys.com>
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
import random
import shutil
import sys
import time

import gdaltest
import ogrtest
import pytest
import test_cli_utilities

from osgeo import gdal, ogr, osr

pytestmark = pytest.mark.require_driver("MapInfo File")


###############################################################################
@pytest.fixture(autouse=True, scope="module")
def module_disable_exceptions():
    with gdaltest.disable_exceptions():
        yield


###############################################################################
# Create table from data/poly.shp


@pytest.fixture()
def mapinfo_ds(request, tmp_path, poly_feat):

    ds_loc = tmp_path

    if hasattr(request, "param"):
        if request.param == "MIF":
            ds_loc = tmp_path / "wrk.mif"
        else:
            assert request.param == "TAB"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(ds_loc)

    # This should convert to MapInfo datum name 'New_Zealand_GD49'
    WEIRD_SRS = 'PROJCS["NZGD49 / UTM zone 59S",GEOGCS["NZGD49",DATUM["NZGD49",SPHEROID["International 1924",6378388,297,AUTHORITY["EPSG","7022"]],TOWGS84[59.47,-5.04,187.44,0.47,-0.1,1.024,-4.5993],AUTHORITY["EPSG","6272"]],PRIMEM["Greenwich",0,AUTHORITY["EPSG","8901"]],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]],AUTHORITY["EPSG","4272"]],PROJECTION["Transverse_Mercator"],PARAMETER["latitude_of_origin",0],PARAMETER["central_meridian",171],PARAMETER["scale_factor",0.9996],PARAMETER["false_easting",500000],PARAMETER["false_northing",10000000],UNIT["metre",1,AUTHORITY["EPSG","9001"]],AXIS["Easting",EAST],AXIS["Northing",NORTH],AUTHORITY["EPSG","27259"]]'
    mapinfo_srs = osr.SpatialReference()
    mapinfo_srs.ImportFromWkt(WEIRD_SRS)

    #######################################################
    # Create memory Layer
    mapinfo_lyr = ds.CreateLayer("tpoly", mapinfo_srs)
    assert mapinfo_lyr.GetDataset().GetDescription() == ds.GetDescription()

    #######################################################
    # Setup Schema
    ogrtest.quick_create_layer_def(
        mapinfo_lyr,
        [("AREA", ogr.OFTReal), ("EAS_ID", ogr.OFTInteger), ("PRFEDEA", ogr.OFTString)],
    )

    #######################################################
    # Copy in poly.shp

    dst_feat = ogr.Feature(feature_def=mapinfo_lyr.GetLayerDefn())

    for feat in poly_feat:

        dst_feat.SetFrom(feat)
        mapinfo_lyr.CreateFeature(dst_feat)

    #######################################################
    # Close file.

    ds = None

    return tmp_path


###############################################################################
# Verify that stuff we just wrote is still OK.
#
# Note that we allow a fairly significant error since projected
# coordinates are not stored with much precision in Mapinfo format.


@pytest.mark.parametrize("mapinfo_ds", ("TAB", "MIF"), indirect=True)
def test_ogr_mitab_3(mapinfo_ds, poly_feat):

    ds = ogr.Open(mapinfo_ds)
    mapinfo_lyr = ds.GetLayer(0)

    expect = [168, 169, 166, 158, 165]

    with ogrtest.attribute_filter(mapinfo_lyr, "EAS_ID < 170"):
        ogrtest.check_features_against_list(mapinfo_lyr, "EAS_ID", expect)

    for i in range(len(poly_feat)):
        orig_feat = poly_feat[i]
        read_feat = mapinfo_lyr.GetNextFeature()

        ogrtest.check_feature_geometry(
            read_feat, orig_feat.GetGeometryRef(), max_error=0.02, context=f"i={i}"
        )

        for fld in range(3):
            assert orig_feat.GetField(fld) == read_feat.GetField(fld), (
                "Attribute %d does not match" % fld
            )


###############################################################################
# Test ExecuteSQL() results layers with geometry.


def test_ogr_mitab_4(mapinfo_ds):

    ds = ogr.Open(mapinfo_ds)

    with ds.ExecuteSQL("select * from tpoly where prfedea = '35043413'") as sql_lyr:

        ogrtest.check_features_against_list(sql_lyr, "prfedea", ["35043413"])

        sql_lyr.ResetReading()
        feat_read = sql_lyr.GetNextFeature()
        ogrtest.check_feature_geometry(
            feat_read,
            "POLYGON ((479750.688 4764702.000,479658.594 4764670.000,479640.094 4764721.000,479735.906 4764752.000,479750.688 4764702.000))",
            max_error=0.02,
        )


###############################################################################
# Test spatial filtering.


def test_ogr_mitab_5(mapinfo_ds):

    ds = ogr.Open(mapinfo_ds)
    mapinfo_lyr = ds.GetLayer(0)

    with ogrtest.spatial_filter(mapinfo_lyr, 479505, 4763195, 480526, 4762819):

        ogrtest.check_features_against_list(mapinfo_lyr, "eas_id", [158])


###############################################################################
# Verify that Non-WGS84 datums are populated correctly


def test_ogr_mitab_6(mapinfo_ds):

    ds = ogr.Open(mapinfo_ds)
    mapinfo_lyr = ds.GetLayer(0)

    srs = mapinfo_lyr.GetSpatialRef()
    datum_name = srs.GetAttrValue("PROJCS|GEOGCS|DATUM")

    assert datum_name == "New_Zealand_GD49", (
        "Datum name does not match (expected 'New_Zealand_GD49', got '%s')" % datum_name
    )


###############################################################################
# Read mif file with 2 character .mid delimiter and verify operation.


def test_ogr_mitab_10():

    ds = ogr.Open("data/mitab/small.mif")
    lyr = ds.GetLayer(0)

    feat = lyr.GetNextFeature()

    assert feat.NAME == " S. 11th St.", "name attribute wrong."

    assert feat.FLOODZONE == 10, "FLOODZONE attribute wrong."

    ogrtest.check_feature_geometry(
        feat,
        "POLYGON ((407131.721 155322.441,407134.468 155329.616,407142.741 155327.242,407141.503 155322.467,407140.875 155320.049,407131.721 155322.441))",
        max_error=0.000000001,
    )

    feat = lyr.GetNextFeature()

    assert feat.OWNER == 'Guarino "Chucky" Sandra', "owner attribute wrong."

    lyr = None
    ds = None


###############################################################################
# Verify support for NTF datum with non-greenwich datum per
#    http://trac.osgeo.org/gdal/ticket/1416
#
# This test also exercises SRS reference counting as described in issue:
#    http://trac.osgeo.org/gdal/ticket/1680


def test_ogr_mitab_11():

    ds = ogr.Open("data/mitab/small_ntf.mif")
    srs = ds.GetLayer(0).GetSpatialRef()
    ds = None

    pm_value = srs.GetAttrValue("PROJCS|GEOGCS|PRIMEM", 1)
    assert pm_value[:6] == "2.3372", (
        "got unexpected prime meridian, not paris: " + pm_value
    )


###############################################################################
# Verify that a newly created mif layer returns a non null layer definition


def test_ogr_mitab_12(tmp_path):

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
        tmp_path, options=["FORMAT=MIF"]
    )
    lyr = ds.CreateLayer("testlyrdef")
    defn = lyr.GetLayerDefn()

    assert defn is not None

    ogrtest.quick_create_layer_def(lyr, [("AREA", ogr.OFTReal)])

    ds = None


###############################################################################
# Verify that field widths and precisions are propagated correctly in TAB and MIF


@pytest.mark.parametrize("fmt", ("TAB", "MIF"))
def test_ogr_mitab_13(tmp_path, fmt):

    ds = ogr.Open("../ogr/data/mitab/testlyrdef.gml")
    if ds is None:
        pytest.skip()

    if test_cli_utilities.get_ogr2ogr_path() is None:
        pytest.skip()

    fname = tmp_path / ("testlyrdef." + fmt.lower())

    if fmt == "MIF":
        dsco = "-dsco FORMAT=MIF"
    else:
        dsco = ""

    gdaltest.runexternal(
        test_cli_utilities.get_ogr2ogr_path()
        + f' -f "MapInfo File" {dsco} {fname} ../ogr/data/mitab/testlyrdef.gml'
    )

    ds = ogr.Open(fname)

    # Check if the width and precision are as preserved.
    lyr = ds.GetLayer("testlyrdef")
    assert lyr is not None, "Layer missing."

    defn = lyr.GetLayerDefn()

    data = [
        ["AREA", ogr.OFTReal, 9, 4],
        ["VOLUME", ogr.OFTReal, 0, 0],
        ["LENGTH", ogr.OFTInteger, 10, 0],
        ["WIDTH", ogr.OFTInteger, 4, 0],
    ]

    for field in data:
        fld = defn.GetFieldDefn(defn.GetFieldIndex(field[0]))

        if fmt == "MIF" and fld.GetType() == ogr.OFTInteger:
            expected_width = 0
        else:
            expected_width = field[2]

        assert fld.GetType() == field[1], f"{field[0]} field type wrong."
        assert fld.GetWidth() == expected_width, f"{field[0]} field width wrong."

        assert fld.GetPrecision() == field[3], f"{field[0]} field precision wrong."

    ds = None


###############################################################################
# Test .mif without .mid (#5141)


def test_ogr_mitab_15(tmp_vsimem):

    ds = ogr.Open("data/mitab/nomid.mif")
    lyr = ds.GetLayer(0)
    feat = lyr.GetNextFeature()
    assert feat is not None
    ds = None

    # Test opening .mif without .mid even if there are declared attributes
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(tmp_vsimem / "nomid.mif")
    lyr = ds.CreateLayer("empty")
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetField(0, 1)
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(1 2)"))
    lyr.CreateFeature(f)
    ds = None

    gdal.Unlink(tmp_vsimem / "nomid.mid")
    ds = ogr.Open(tmp_vsimem / "nomid.mif")
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    if f.IsFieldSet(0) or f.GetGeometryRef() is None:
        f.DumpReadable()
        pytest.fail()


###############################################################################
# Test empty .mif


def test_ogr_mitab_16(tmp_path):

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(tmp_path / "empty.mif")
    lyr = ds.CreateLayer("empty")
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    ds = None

    ds = ogr.Open(tmp_path / "empty.mif")
    assert ds is not None
    ds = None


###############################################################################
# Run test_ogrsf


@pytest.mark.parametrize("mapinfo_ds", ("MIF", "TAB"), indirect=True)
def test_ogr_mitab_17(mapinfo_ds):

    if test_cli_utilities.get_test_ogrsf_path() is None:
        pytest.skip()

    ret = gdaltest.runexternal(
        test_cli_utilities.get_test_ogrsf_path() + " " + str(mapinfo_ds)
    )
    assert ret.find("INFO") != -1 and ret.find("ERROR") == -1


###############################################################################
# Test EPSG:2154
# (https://github.com/mapgears/mitab/issues/1)


def test_ogr_mitab_18(tmp_vsimem):

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
        tmp_vsimem / "ogr_mitab_18.tab"
    )
    sr = osr.SpatialReference()
    sr.ImportFromEPSG(2154)
    lyr = ds.CreateLayer("test", srs=sr)
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    ds = None

    # Test with our generated file, and with one generated by MapInfo
    for filename in [
        tmp_vsimem / "ogr_mitab_18.tab",
        "data/mitab/lambert93_francais.TAB",
    ]:
        ds = ogr.Open(filename, update=1)
        lyr = ds.GetLayer(0)
        sr_got = lyr.GetSpatialRef()
        wkt = sr_got.ExportToWkt()
        if "2154" not in wkt:
            print(filename)
            pytest.fail(sr_got)
        proj4 = sr_got.ExportToProj4()
        assert proj4.startswith(
            "+proj=lcc +lat_0=46.5 +lon_0=3 +lat_1=49 +lat_2=44 +x_0=700000 +y_0=6600000 +ellps=GRS80 +towgs84=0,0,0,0,0,0,0 +units=m +no_defs"
        )
        ds = None


###############################################################################
# Check that we correctly round coordinate to the appropriate precision
# (https://github.com/mapgears/mitab/issues/2)


def test_ogr_mitab_19():

    ds = ogr.Open("data/mitab/utm31.TAB")
    lyr = ds.GetLayer(0)
    feat = lyr.GetNextFeature()
    # Strict text comparison to check precision
    if feat.GetGeometryRef().ExportToWkt() != "POINT (485248.12 2261.45)":
        feat.DumpReadable()
        pytest.fail()


###############################################################################
# Check that we take into account the user defined bound file
# (https://github.com/mapgears/mitab/issues/3)
# Also test BOUNDS layer creation option (http://trac.osgeo.org/gdal/ticket/5642)


@pytest.mark.parametrize("fmt", ("TAB", "MIF"))
@pytest.mark.parametrize("i", (1, 2, 3, 4, 5, 6, 7))
def test_ogr_mitab_20(tmp_vsimem, tmp_path, fmt, i):

    # Pass i==0: without MITAB_BOUNDS_FILE
    # Pass i==1: with MITAB_BOUNDS_FILE and French bounds : first load
    # Pass i==2: with MITAB_BOUNDS_FILE and French bounds : should use already loaded file
    # Pass i==3: without MITAB_BOUNDS_FILE : should unload the file
    # Pass i==4: use BOUNDS layer creation option
    # Pass i==5: with MITAB_BOUNDS_FILE and European bounds
    # Pass i==6: with MITAB_BOUNDS_FILE and generic EPSG:2154 (Europe bounds expected)

    if i == 1 or i == 2 or i == 5 or i == 6:
        gdal.SetConfigOption("MITAB_BOUNDS_FILE", "data/mitab/mitab_bounds.txt")
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
        tmp_vsimem / ("ogr_mitab_20." + fmt.lower())
    )
    sr = osr.SpatialReference()
    if i == 1 or i == 2:  # French bounds
        sr.SetFromUserInput("""PROJCS["RGF93 / Lambert-93",
    GEOGCS["RGF93",
        DATUM["Reseau_Geodesique_Francais_1993",
            SPHEROID["GRS 80",6378137,298.257222101],
            TOWGS84[0,0,0,0,0,0,0]],
        PRIMEM["Greenwich",0],
        UNIT["degree",0.0174532925199433]],
    PROJECTION["Lambert_Conformal_Conic_2SP"],
    PARAMETER["standard_parallel_1",49.00000000002],
    PARAMETER["standard_parallel_2",44],
    PARAMETER["latitude_of_origin",46.5],
    PARAMETER["central_meridian",3],
    PARAMETER["false_easting",700000],
    PARAMETER["false_northing",6600000],
    UNIT["Meter",1.0],
    AUTHORITY["EPSG","2154"]]""")
    elif i == 5:  # European bounds
        sr.SetFromUserInput("""PROJCS["RGF93 / Lambert-93",
    GEOGCS["RGF93",
        DATUM["Reseau_Geodesique_Francais_1993",
            SPHEROID["GRS 80",6378137,298.257222101],
            TOWGS84[0,0,0,0,0,0,0]],
        PRIMEM["Greenwich",0],
        UNIT["degree",0.0174532925199433]],
    PROJECTION["Lambert_Conformal_Conic_2SP"],
    PARAMETER["standard_parallel_1",49.00000000001],
    PARAMETER["standard_parallel_2",44],
    PARAMETER["latitude_of_origin",46.5],
    PARAMETER["central_meridian",3],
    PARAMETER["false_easting",700000],
    PARAMETER["false_northing",6600000],
    UNIT["Meter",1.0],
    AUTHORITY["EPSG","2154"]]""")
    else:
        sr.ImportFromEPSG(2154)
    if i == 4:
        lyr = ds.CreateLayer(
            "test", srs=sr, options=["BOUNDS=75000,6000000,1275000,7200000"]
        )
    else:
        lyr = ds.CreateLayer("test", srs=sr)
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    feat = ogr.Feature(lyr.GetLayerDefn())
    feat.SetGeometryDirectly(
        ogr.CreateGeometryFromWkt("POINT (700000.001 6600000.001)")
    )
    lyr.CreateFeature(feat)
    ds = None
    gdal.SetConfigOption("MITAB_BOUNDS_FILE", None)

    ds = ogr.Open(tmp_vsimem / ("ogr_mitab_20." + fmt.lower()))
    lyr = ds.GetLayer(0)
    feat = lyr.GetNextFeature()
    assert not (
        i == 6 and lyr.GetSpatialRef().ExportToWkt().find("49.00000000001") < 0
    ), fmt
    # Strict text comparison to check precision
    if fmt == "TAB":
        if i == 1 or i == 2 or i == 4:
            if feat.GetGeometryRef().ExportToWkt() != "POINT (700000.001 6600000.001)":
                print(i)
                feat.DumpReadable()
                pytest.fail(fmt)
        else:
            if feat.GetGeometryRef().ExportToWkt() == "POINT (700000.001 6600000.001)":
                print(i)
                feat.DumpReadable()
                pytest.fail(fmt)

    ds = None


# Test bounds file caching


@pytest.mark.parametrize("reload_file", (True, False))
def test_ogr_mitab_20bis(tmp_vsimem, tmp_path, reload_file):

    if (not reload_file) and (not sys.platform.startswith("linux")):
        pytest.skip("Requires Linux")

    bounds_fname = str(tmp_path / "mitab_bounds.txt")

    for i in range(2):
        with gdal.config_option("MITAB_BOUNDS_FILE", bounds_fname):

            if reload_file and i == 1:
                time.sleep(1)

            with open(bounds_fname, "wb") as f:
                if i == 0:
                    f.write(
                        """Source = CoordSys Earth Projection 3, 33, "m", 3, 46.5, 44, 49, 700000, 6600000
Destination=CoordSys Earth Projection 3, 33, "m", 3, 46.5, 44, 49.00000000001, 700000, 6600000 Bounds (-792421, 5278231) (3520778, 9741029)""".encode(
                            "ascii"
                        )
                    )
                else:
                    f.write(
                        """Source = CoordSys Earth Projection 3, 33, "m", 3, 46.5, 44, 49, 700000, 6600000
Destination=CoordSys Earth Projection 3, 33, "m", 3, 46.5, 44, 49.00000000002, 700000, 6600000 Bounds (75000, 6000000) (1275000, 7200000)""".encode(
                            "ascii"
                        )
                    )

            if not reload_file:
                # Set the modification time of the bounds file to a constant
                # value. This will prevent MITABLookupCoordSysBounds from
                # loading the changed file, so the i == 0 bounds will continue
                # to be used.
                os.system(f'touch -d "1970-01-01 00:00:01" {bounds_fname}')

            ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
                tmp_vsimem / "ogr_mitab_20.tab"
            )
            sr = osr.SpatialReference()
            sr.ImportFromEPSG(2154)
            lyr = ds.CreateLayer("test", srs=sr)
            lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
            feat = ogr.Feature(lyr.GetLayerDefn())
            feat.SetGeometryDirectly(
                ogr.CreateGeometryFromWkt("POINT (700000.001 6600000.001)")
            )
            lyr.CreateFeature(feat)
            ds = None
            ds = ogr.Open(tmp_vsimem / "ogr_mitab_20.tab")
            lyr = ds.GetLayer(0)
            if i == 0 or not reload_file:
                expected = "49.00000000001"  # value from original file
            else:
                expected = "49.00000000002"  # value from overwritten file
            assert expected in lyr.GetSpatialRef().ExportToWkt()

            ds = None


###############################################################################
# Test BOUNDS metadata item


def test_ogr_mitab_bounds_metadata(tmp_vsimem):

    bounds = "475000,4760000,482000,4770000"

    ds = gdal.VectorTranslate(
        tmp_vsimem / "poly.tab",
        "data/poly.shp",
        layerCreationOptions={"BOUNDS": bounds},
    )

    assert ds.GetLayer(0).GetMetadataItem("BOUNDS") == bounds

    ds.Close()

    with ogr.Open(tmp_vsimem / "poly.tab") as ds:
        assert ds.GetLayer(0).GetMetadataItem("BOUNDS") == bounds

    # custom bounds are preserved with TAB->TAB translation
    ds2 = gdal.VectorTranslate(tmp_vsimem / "poly2.tab", tmp_vsimem / "poly.tab")
    assert ds2.GetLayer(0).GetMetadataItem("BOUNDS") == bounds

    # bounds invalidated if we reproject
    ds3 = gdal.VectorTranslate(
        tmp_vsimem / "poly3.tab",
        tmp_vsimem / "poly.tab",
        dstSRS="EPSG:4326",
        reproject=True,
    )
    assert ds3.GetLayer(0).GetMetadataItem("BOUNDS") != bounds


@pytest.mark.require_geos()
def test_ogr_mitab_bounds_metadata_pipeline(tmp_vsimem):

    pipeline = gdal.Algorithm("vector", "pipeline")

    src_fname = "/vsizip/data/mitab/all_geoms_block_32256.zip"
    dst_fname = tmp_vsimem / "out.tab"

    with gdal.Open(src_fname) as src_ds:
        src_bounds = src_ds.GetLayer(0).GetMetadataItem("BOUNDS")
        assert src_bounds

    assert pipeline.ParseRunAndFinalize(
        ["read", src_fname, "!", "buffer", 20, "!", "write", dst_fname]
    )

    with gdal.Open(dst_fname) as dst_ds:
        dst_bounds = dst_ds.GetLayer(0).GetMetadataItem("BOUNDS")
        assert dst_bounds
        assert dst_bounds != src_bounds


###############################################################################
# Create .tab without explicit field


def test_ogr_mitab_21(tmp_vsimem):

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
        tmp_vsimem / "ogr_mitab_21.tab"
    )
    lyr = ds.CreateLayer("test")
    feat = ogr.Feature(lyr.GetLayerDefn())
    feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (0 0)"))
    with gdal.quiet_errors():
        lyr.CreateFeature(feat)
    ds = None

    ds = ogr.Open(tmp_vsimem / "ogr_mitab_21.tab")
    lyr = ds.GetLayer(0)
    feat = lyr.GetNextFeature()
    if feat.GetField("FID") != 1:
        feat.DumpReadable()
        pytest.fail()
    ds = None


###############################################################################
# Test append in update mode


@pytest.mark.parametrize("nb_features", (2, 1000))
def test_ogr_mitab_22(tmp_vsimem, nb_features):

    filename = tmp_vsimem / "ogr_mitab_22.tab"

    if nb_features == 2:
        nb_runs = 2
    else:
        nb_runs = 1

    # When doing 2 runs, in the second one, we create an empty
    # .tab and then open it for update. This can trigger specific bugs
    for j in range(nb_runs):
        ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
        lyr = ds.CreateLayer("test")
        lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
        if j == 0:
            i = 0
            feat = ogr.Feature(lyr.GetLayerDefn())
            feat.SetField("ID", i + 1)
            feat.SetGeometryDirectly(
                ogr.CreateGeometryFromWkt("POINT (%d %d)" % (i, i))
            )
            if lyr.CreateFeature(feat) != 0:
                print(i)
                pytest.fail(nb_features)
        ds = None

        for i in range(nb_features - (1 - j)):
            ds = ogr.Open(filename, update=1)
            lyr = ds.GetLayer(0)
            feat = ogr.Feature(lyr.GetLayerDefn())
            feat.SetField("ID", i + 1 + (1 - j))
            feat.SetGeometryDirectly(
                ogr.CreateGeometryFromWkt("POINT (%d %d)" % (i + (1 - j), i + (1 - j)))
            )
            if lyr.CreateFeature(feat) != 0:
                print(i)
                pytest.fail(nb_features)
            ds = None

        ds = ogr.Open(filename)
        lyr = ds.GetLayer(0)
        for i in range(nb_features):
            f = lyr.GetNextFeature()
            assert f is not None and f.GetField("ID") == i + 1, nb_features
        ds = None


###############################################################################
# Test creating features then reading


@pytest.mark.parametrize("nb_features", (0, 1, 2, 100, 1000))
def test_ogr_mitab_23(tmp_vsimem, nb_features):

    filename = tmp_vsimem / "ogr_mitab_23.tab"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    for i in range(nb_features):
        feat = ogr.Feature(lyr.GetLayerDefn())
        feat.SetField("ID", i + 1)
        feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (0 0)"))
        lyr.CreateFeature(feat)

    lyr.ResetReading()
    for i in range(nb_features):
        f = lyr.GetNextFeature()
        assert f is not None and f.GetField("ID") == i + 1, nb_features
    f = lyr.GetNextFeature()
    assert f is None
    ds = None


###############################################################################
# Test creating features then reading then creating again then reading


@pytest.mark.parametrize("nb_features", (2, 100, 1000))
def test_ogr_mitab_24(tmp_vsimem, nb_features):

    filename = tmp_vsimem / "ogr_mitab_24.tab"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    for i in range(int(nb_features / 2)):
        feat = ogr.Feature(lyr.GetLayerDefn())
        feat.SetField("ID", i + 1)
        feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (0 0)"))
        lyr.CreateFeature(feat)

    lyr.ResetReading()
    for i in range(int(nb_features / 2)):
        f = lyr.GetNextFeature()
        assert f is not None and f.GetField("ID") == i + 1, nb_features
    f = lyr.GetNextFeature()
    assert f is None

    for i in range(int(nb_features / 2)):
        feat = ogr.Feature(lyr.GetLayerDefn())
        feat.SetField("ID", nb_features / 2 + i + 1)
        feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (0 0)"))
        lyr.CreateFeature(feat)

    lyr.ResetReading()
    for i in range(nb_features):
        f = lyr.GetNextFeature()
        assert f is not None and f.GetField("ID") == i + 1, nb_features
    f = lyr.GetNextFeature()
    assert f is None

    ds = None


###############################################################################
# Test that opening in update mode without doing any change does not alter
# file


@pytest.mark.parametrize("nb_features", (2, 1000))
def test_ogr_mitab_25(tmp_path, nb_features):

    filename = tmp_path / "ogr_mitab_25.tab"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    for i in range(int(nb_features / 2)):
        feat = ogr.Feature(lyr.GetLayerDefn())
        feat.SetField("ID", i + 1)
        feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (%d %d)" % (i, i)))
        lyr.CreateFeature(feat)
    ds = None

    if sys.platform.startswith("linux"):
        for ext in (".map", ".tab", ".dat", ".id"):
            os.system(f'touch -d "1 minute ago" {filename.with_suffix(ext)}')

    mtime_dict = {}
    for ext in (".map", ".tab", ".dat", ".id"):
        mtime_dict[ext] = filename.with_suffix(ext).stat().st_mtime

    if not sys.platform.startswith("linux"):
        time.sleep(1)

    # Try without doing anything
    ds = ogr.Open(filename, update=1)
    ds = None
    for ext in (".map", ".tab", ".dat", ".id"):
        mtime = filename.with_suffix(ext).stat().st_mtime
        assert mtime_dict[ext] == mtime, f"mtime of {ext} has changed !"

    # Try by reading all features
    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    lyr.GetFeatureCount(1)
    ds = None
    for ext in (".map", ".tab", ".dat", ".id"):
        mtime = filename.with_suffix(ext).stat().st_mtime
        assert mtime_dict[ext] == mtime, f"mtime of {ext} has changed !"

    # Try by reading all features with a spatial index
    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    lyr.SetSpatialFilterRect(0.5, 0.5, 1.5, 1.5)
    lyr.GetFeatureCount(1)
    ds = None
    for ext in (".map", ".tab", ".dat", ".id"):
        mtime = filename.with_suffix(ext).stat().st_mtime
        assert mtime_dict[ext] == mtime, f"mtime of {ext} has changed !"

    if test_cli_utilities.get_test_ogrsf_path() is not None:
        ret = gdaltest.runexternal(
            test_cli_utilities.get_test_ogrsf_path() + f" -ro -fsf {filename}"
        )
        assert ret.find("INFO") != -1 and ret.find("ERROR") == -1


###############################################################################
# Test DeleteFeature()


@pytest.mark.parametrize("nb_features", (2, 1000))
def test_ogr_mitab_26(tmp_vsimem, nb_features):

    filename = tmp_vsimem / "ogr_mitab_26.tab"

    if nb_features == 2:
        nb_runs = 2
    else:
        nb_runs = 1
    for j in range(nb_runs):
        ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
        lyr = ds.CreateLayer("test")
        lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
        for i in range(nb_features):
            feat = ogr.Feature(lyr.GetLayerDefn())
            feat.SetField("ID", i + 1)
            feat.SetGeometryDirectly(
                ogr.CreateGeometryFromWkt("POINT (%d %d)" % (i, i))
            )
            lyr.CreateFeature(feat)

        if nb_features == 2:
            assert lyr.DeleteFeature(int(nb_features / 2)) == 0, j
        else:
            for k in range(int(nb_features / 2)):
                assert lyr.DeleteFeature(int(nb_features / 4) + k) == 0, j

        if j == 1:
            # Expected failure : already deleted feature
            ret = lyr.DeleteFeature(int(nb_features / 2))
            if ret != ogr.OGRERR_NON_EXISTING_FEATURE:
                print(j)
                pytest.fail(nb_features)

            feat = lyr.GetFeature(int(nb_features / 2))
            if feat is not None:
                print(j)
                pytest.fail(nb_features)

            # Expected failure : illegal feature id
            ret = lyr.DeleteFeature(nb_features + 1)
            if ret != ogr.OGRERR_NON_EXISTING_FEATURE:
                print(j)
                pytest.fail(nb_features)

        ds = None

        ds = ogr.Open(filename)
        lyr = ds.GetLayer(0)
        assert lyr.GetFeatureCount() == nb_features / 2
        ds = None

        # This used to trigger a bug in DAT record deletion during implementation...
        if nb_features == 1000:
            ds = ogr.Open(filename, update=1)
            lyr = ds.GetLayer(0)
            lyr.DeleteFeature(245)
            ds = None

            ds = ogr.Open(filename)
            lyr = ds.GetLayer(0)
            assert lyr.GetFeatureCount() == nb_features / 2 - 1
            ds = None


###############################################################################
# Test SetFeature()


def test_ogr_mitab_27(tmp_vsimem):

    filename = tmp_vsimem / "ogr_mitab_27.tab"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("intfield", ogr.OFTInteger))
    lyr.CreateField(ogr.FieldDefn("realfield", ogr.OFTReal))
    lyr.CreateField(ogr.FieldDefn("stringfield", ogr.OFTString))

    # Invalid call : feature without FID
    f = ogr.Feature(lyr.GetLayerDefn())
    with gdal.quiet_errors():
        ret = lyr.SetFeature(f)
    assert ret != 0

    # Invalid call : feature with FID <= 0
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetFID(0)
    with gdal.quiet_errors():
        ret = lyr.SetFeature(f)
    assert ret != 0

    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetField("intfield", 1)
    f.SetField("realfield", 2.34)
    f.SetField("stringfield", "foo")
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (1 2)"))
    lyr.CreateFeature(f)
    fid = f.GetFID()

    # Invalid call : feature with FID > feature_count
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetFID(2)
    with gdal.quiet_errors():
        ret = lyr.SetFeature(f)
    assert ret != 0

    # Update previously created object with blank feature
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetFID(fid)
    lyr.SetFeature(f)

    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    if (
        f.GetField("intfield") != 0
        or f.GetField("realfield") != 0
        or f.GetField("stringfield") != ""
        or f.GetGeometryRef() is not None
    ):
        f.DumpReadable()
        pytest.fail()

    f.SetField("intfield", 1)
    f.SetField("realfield", 2.34)
    f.SetField("stringfield", "foo")
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (2 3)"))
    lyr.SetFeature(f)
    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    if (
        f.GetField("intfield") != 1
        or f.GetField("realfield") != 2.34
        or f.GetField("stringfield") != "foo"
        or f.GetGeometryRef() is None
    ):
        f.DumpReadable()
        pytest.fail()

    lyr.DeleteFeature(f.GetFID())
    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    # SetFeature() on a deleted feature
    lyr.SetFeature(f)

    f = lyr.GetFeature(1)
    if (
        f.GetField("intfield") != 1
        or f.GetField("realfield") != 2.34
        or f.GetField("stringfield") != "foo"
        or f.GetGeometryRef() is None
    ):
        f.DumpReadable()
        pytest.fail()
    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)

    f = lyr.GetFeature(1)
    # SetFeature() with identical feature : no-op
    assert lyr.SetFeature(f) == 0
    ds = None

    stat = gdal.VSIStatL(filename.with_suffix(".map"))
    old_size = stat.size

    # This used to trigger a bug: when using SetFeature() repeatedly, we
    # can create object blocks in the .map that are made only of deleted
    # objects.
    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)

    f = lyr.GetFeature(1)
    for _ in range(100):
        f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (2 3)"))
        assert lyr.SetFeature(f) == 0
    ds = None

    stat = gdal.VSIStatL(filename.with_suffix(".map"))
    assert stat.size == old_size

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)

    f = lyr.GetFeature(1)
    # SetFeature() with identical geometry : rewrite only attributes
    f.SetField("intfield", -1)
    assert lyr.SetFeature(f) == 0

    f = lyr.GetFeature(1)
    if (
        f.GetField("intfield") != -1
        or f.GetField("realfield") != 2.34
        or f.GetField("stringfield") != "foo"
        or f.GetGeometryRef() is None
    ):
        f.DumpReadable()
        pytest.fail()

    ds = None


###############################################################################


def generate_permutation(n):
    tab = [i for i in range(n)]
    for _ in range(10 * n):
        ind = random.randint(0, n - 1)
        tmp = tab[0]
        tab[0] = tab[ind]
        tab[ind] = tmp
    return tab


###############################################################################
# Test updating object blocks with deleted objects


def test_ogr_mitab_28(tmp_vsimem):

    filename = tmp_vsimem / "ogr_mitab_28.tab"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    # Generate 10x10 grid
    N2 = 10
    N = N2 * N2
    for n in generate_permutation(N):
        x = int(n / N2)
        y = n % N2
        f = ogr.Feature(lyr.GetLayerDefn())
        # f.SetGeometry(ogr.CreateGeometryFromWkt('POINT(%d %d)' % (x,y)))
        f.SetGeometry(
            ogr.CreateGeometryFromWkt(
                "LINESTRING(%d %d,%f %f,%f %f)" % (x, y, x + 0.1, y, x + 0.2, y)
            )
        )
        lyr.CreateFeature(f)

    # Delete all features
    for i in range(N):
        lyr.DeleteFeature(i + 1)

    # Set deleted features
    i = 0
    permutation = generate_permutation(N)
    for n in permutation:
        x = int(n / N2)
        y = n % N2
        f = ogr.Feature(lyr.GetLayerDefn())
        # f.SetGeometry(ogr.CreateGeometryFromWkt('POINT(%d %d)' % (x,y)))
        f.SetGeometry(
            ogr.CreateGeometryFromWkt(
                "LINESTRING(%d %d,%f %f,%f %f)" % (x, y, x + 0.1, y, x + 0.2, y)
            )
        )
        f.SetFID(i + 1)
        i = i + 1
        lyr.SetFeature(f)

    ds = None

    ds = ogr.Open(filename)
    lyr = ds.GetLayer(0)
    i = 0
    # Check sequential enumeration
    for f in lyr:
        g = f.GetGeometryRef()
        x, y, _ = g.GetPoint(0)
        n = permutation[i]
        x_ref = int(n / N2)
        y_ref = n % N2
        assert abs(x - x_ref) + abs(y - y_ref) <= 0.1
        i = i + 1

    # Check spatial index integrity
    for n in range(N):
        x = int(n / N2)
        y = n % N2
        lyr.SetSpatialFilterRect(x - 0.5, y - 0.5, x + 0.5, y + 0.5)
        assert lyr.GetFeatureCount() == 1

    ds = None


###############################################################################
# Test updating a file with compressed geometries.


def test_ogr_mitab_29(tmp_path):

    gdaltest.unzip(tmp_path / "cache", "data/mitab/compr_symb_deleted_records.zip")
    if not (tmp_path / "cache" / "compr_symb_deleted_records.tab").exists():
        pytest.skip("Failed to extract compr_symb_deleted_records.tab")

    shutil.copy(tmp_path / "cache" / "compr_symb_deleted_records.tab", tmp_path)
    shutil.copy(tmp_path / "cache" / "compr_symb_deleted_records.dat", tmp_path)
    shutil.copy(tmp_path / "cache" / "compr_symb_deleted_records.id", tmp_path)
    shutil.copy(tmp_path / "cache" / "compr_symb_deleted_records.map", tmp_path)

    # Is a 100x100 point grid with only the 4 edge lines left (compressed points)
    ds = ogr.Open(tmp_path / "compr_symb_deleted_records.tab", update=1)
    lyr = ds.GetLayer(0)
    # Re-add the 98x98 interior points
    N2 = 98
    N = N2 * N2
    permutation = generate_permutation(N)
    for n in permutation:
        x = 1 + int(n / N2)
        y = 1 + n % N2
        f = ogr.Feature(lyr.GetLayerDefn())
        f.SetGeometry(ogr.CreateGeometryFromWkt("POINT(%d %d)" % (x, y)))
        lyr.CreateFeature(f)
    ds = None

    # Check grid integrity that after reopening
    ds = ogr.Open(tmp_path / "compr_symb_deleted_records.tab")
    lyr = ds.GetLayer(0)
    N2 = 100
    N = N2 * N2
    for n in range(N):
        x = int(n / N2)
        y = n % N2
        lyr.SetSpatialFilterRect(x - 0.01, y - 0.01, x + 0.01, y + 0.01)
        if lyr.GetFeatureCount() != 1:
            print(n)
            pytest.fail(x - 0.01, y - 0.01, x + 0.01, y + 0.01)
    ds = None


###############################################################################
# Test SyncToDisk() in create/update mode


@pytest.mark.parametrize("update", (0, 1), ids=("create_mode", "update_mode"))
def test_ogr_mitab_30(tmp_path, update):

    filename = tmp_path / "ogr_mitab_30.tab"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test", options=["BOUNDS=0,0,100,100"])
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    assert lyr.SyncToDisk() == 0

    ds2 = ogr.Open(filename)
    lyr2 = ds2.GetLayer(0)
    assert lyr2.GetFeatureCount() == 0 and lyr2.GetLayerDefn().GetFieldCount() == 1
    ds2 = None

    # Check that the files are not updated in between
    if sys.platform.startswith("linux"):
        for ext in (".map", ".tab", ".dat", ".id"):
            os.system(f'touch -d "1 minute ago" {filename.with_suffix(ext)}')

    stat = {}
    for ext in (".map", ".tab", ".dat", ".id"):
        stat[ext] = gdal.VSIStatL(filename.with_suffix(ext))

    if not sys.platform.startswith("linux"):
        time.sleep(1)

    assert lyr.SyncToDisk() == 0
    for ext in (".map", ".tab", ".dat", ".id"):
        stat2 = gdal.VSIStatL(filename.with_suffix(ext))
        assert stat[ext].size == stat2.size and stat[ext].mtime == stat2.mtime

    if update == 1:
        ds = None
        ds = ogr.Open(filename, update=1)
        lyr = ds.GetLayer(0)

    for j in range(100):
        feat = ogr.Feature(lyr.GetLayerDefn())
        feat.SetField("ID", j + 1)
        feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (%d %d)" % (j, j)))
        lyr.CreateFeature(feat)
        feat = None

        if not (j <= 10 or (j % 5) == 0):
            continue

        for i in range(2):
            ret = lyr.SyncToDisk()
            assert ret == 0

            if i == 0:
                for ext in (".map", ".tab", ".dat", ".id"):
                    stat[ext] = gdal.VSIStatL(filename.with_suffix(ext))
            else:
                for ext in (".map", ".tab", ".dat", ".id"):
                    stat2 = gdal.VSIStatL(filename.with_suffix(ext))
                    if stat[ext].size != stat2.size:
                        print(j)
                        pytest.fail(i)

            ds2 = ogr.Open(filename)
            lyr2 = ds2.GetLayer(0)
            assert lyr2.GetFeatureCount() == j + 1, i
            feat2 = lyr2.GetFeature(j + 1)
            if feat2.GetField(
                "ID"
            ) != j + 1 or feat2.GetGeometryRef().ExportToWkt() != "POINT (%d %d)" % (
                j,
                j,
            ):
                print(i)
                feat2.DumpReadable()
                pytest.fail(j)
            lyr2.ResetReading()
            for _ in range(j + 1):
                feat2 = lyr2.GetNextFeature()
            if feat2.GetField(
                "ID"
            ) != j + 1 or feat2.GetGeometryRef().ExportToWkt() != "POINT (%d %d)" % (
                j,
                j,
            ):
                print(i)
                feat2.DumpReadable()
                pytest.fail(j)
            ds2 = None

    ds = None


###############################################################################
# Check read support of non-spatial .tab/.data without .map or .id (#5718)
# We only check read-only behaviour though.


def test_ogr_mitab_32():

    for update in (0, 1):
        ds = ogr.Open("data/mitab/aspatial-table.tab", update=update)
        lyr = ds.GetLayer(0)
        assert lyr.GetFeatureCount() == 2, update
        f = lyr.GetNextFeature()
        assert (
            f.GetField("a") == 1 and f.GetField("b") == 2 and f.GetField("d") == "hello"
        ), update
        f = lyr.GetFeature(2)
        assert f.GetField("a") == 4, update
    ds = None


###############################################################################
# Test opening and modifying a file created with MapInfo that consists of
# a single object block, without index block


def test_ogr_mitab_33(tmp_path):

    for update in (0, 1):
        ds = ogr.Open("data/mitab/single_point_mapinfo.tab", update=update)
        lyr = ds.GetLayer(0)
        assert lyr.GetFeatureCount() == 1, update
        f = lyr.GetNextFeature()
        assert f.GetField("toto") == "", update
    ds = None

    # Test adding a new object
    shutil.copy("data/mitab/single_point_mapinfo.tab", tmp_path)
    shutil.copy("data/mitab/single_point_mapinfo.dat", tmp_path)
    shutil.copy("data/mitab/single_point_mapinfo.id", tmp_path)
    shutil.copy("data/mitab/single_point_mapinfo.map", tmp_path)

    ds = ogr.Open(tmp_path / "single_point_mapinfo.tab", update=1)
    lyr = ds.GetLayer(0)
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(1363180 7509810)"))
    lyr.CreateFeature(f)
    f = None
    ds = None

    ds = ogr.Open(tmp_path / "single_point_mapinfo.tab")
    lyr = ds.GetLayer(0)
    assert lyr.GetFeatureCount() == 2
    f = lyr.GetNextFeature()
    assert f is not None
    f = lyr.GetNextFeature()
    assert f is not None
    ds = None

    # Test replacing the existing object
    shutil.copy("data/mitab/single_point_mapinfo.tab", tmp_path)
    shutil.copy("data/mitab/single_point_mapinfo.dat", tmp_path)
    shutil.copy("data/mitab/single_point_mapinfo.id", tmp_path)
    shutil.copy("data/mitab/single_point_mapinfo.map", tmp_path)

    ds = ogr.Open(tmp_path / "single_point_mapinfo.tab", update=1)
    lyr = ds.GetLayer(0)
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetFID(1)
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(1363180 7509810)"))
    lyr.SetFeature(f)
    f = None
    ds = None

    ds = ogr.Open(tmp_path / "single_point_mapinfo.tab")
    lyr = ds.GetLayer(0)
    assert lyr.GetFeatureCount() == 1
    f = lyr.GetNextFeature()
    assert f is not None
    ds = None


###############################################################################
# Test updating a line that spans over several coordinate blocks


def test_ogr_mitab_34(tmp_vsimem):

    filename = tmp_vsimem / "ogr_mitab_34.tab"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("ogr_mitab_34", options=["BOUNDS=-1000,0,1000,3000"])
    lyr.CreateField(ogr.FieldDefn("dummy", ogr.OFTString))
    geom = ogr.Geometry(ogr.wkbLineString)
    for i in range(1000):
        geom.AddPoint_2D(i, i)
    for _ in range(2):
        f = ogr.Feature(lyr.GetLayerDefn())
        f.SetGeometry(geom)
        lyr.CreateFeature(f)
        f = None
    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    lyr.GetNextFeature()  # seek to another object
    geom = f.GetGeometryRef()
    geom.SetPoint_2D(0, -1000, 3000)
    lyr.SetFeature(f)
    ds = None

    ds = ogr.Open(filename)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    geom = f.GetGeometryRef()
    assert geom.GetX(0) == pytest.approx(-1000, abs=1e-2) and geom.GetY(
        0
    ) == pytest.approx(3000, abs=1e-2)
    for i in range(999):
        assert geom.GetX(i + 1) == pytest.approx((i + 1), abs=1e-2) and geom.GetY(
            i + 1
        ) == pytest.approx((i + 1), abs=1e-2)
    f = lyr.GetNextFeature()
    geom = f.GetGeometryRef()
    for i in range(1000):
        assert geom.GetX(i) == pytest.approx((i), abs=1e-2) and geom.GetY(
            i
        ) == pytest.approx((i), abs=1e-2)
    ds = None


###############################################################################
# Test SRS support


def get_srs_from_coordsys(workdir, coordsys):
    mif_filename = workdir / "foo.mif"
    f = gdal.VSIFOpenL(mif_filename, "wb")
    content = """Version 300
Charset "Neutral"
Delimiter ","
%s
Columns 1
  foo Char(254)
Data

NONE
""" % coordsys
    content = content.encode("ascii")
    gdal.VSIFWriteL(content, 1, len(content), f)
    gdal.VSIFCloseL(f)

    f = gdal.VSIFOpenL(mif_filename.with_suffix(".mid"), "wb")
    content = '""\n'
    content = content.encode("ascii")
    gdal.VSIFWriteL(content, 1, len(content), f)
    gdal.VSIFCloseL(f)

    ds = ogr.Open(mif_filename)
    srs = ds.GetLayer(0).GetSpatialRef()
    if srs is not None:
        srs = srs.Clone()

    gdal.Unlink(mif_filename)
    gdal.Unlink(mif_filename.with_suffix(".mid"))

    return srs


def get_coordsys_from_srs(workdir, srs):
    mif_filename = workdir / "foo.mif"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(mif_filename)
    lyr = ds.CreateLayer("foo", srs=srs)
    lyr.CreateField(ogr.FieldDefn("foo"))
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(0 0)"))
    lyr.CreateFeature(f)
    ds = None
    f = gdal.VSIFOpenL(mif_filename, "rb")
    data = gdal.VSIFReadL(1, 10000, f).decode("ascii")
    gdal.VSIFCloseL(f)
    gdal.Unlink(mif_filename)
    gdal.Unlink(mif_filename.with_suffix(".mid"))
    data = data[data.find("CoordSys") :]
    data = data[0 : data.find("\n")]
    return data


def test_ogr_mitab_35(tmp_vsimem):

    # Local/non-earth
    srs = osr.SpatialReference()
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == 'CoordSys NonEarth Units "m"'

    srs = osr.SpatialReference('LOCAL_CS["foo"]')
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == 'CoordSys NonEarth Units "m"'
    srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
    wkt = srs.ExportToWkt()
    assert wkt in (
        'LOCAL_CS["Nonearth",UNIT["Meter",1]]',
        'LOCAL_CS["Nonearth",UNIT["Meter",1],AXIS["Easting",EAST],AXIS["Northing",NORTH]]',
    )

    # Test units
    for mif_unit in [
        "mi",
        "km",
        "in",
        "ft",
        "yd",
        "mm",
        "cm",
        "m",
        "survey ft",
        "nmi",
        "li",
        "ch",
        "rd",
    ]:
        coordsys = 'CoordSys NonEarth Units "%s"' % mif_unit
        srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
        # print(srs)
        got_coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
        assert coordsys == got_coordsys, srs

    # Geographic
    srs = osr.SpatialReference()
    srs.ImportFromEPSG(4326)
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == "CoordSys Earth Projection 1, 104"
    srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
    wkt = srs.ExportToWkt()
    assert (
        wkt
        == 'GEOGCS["unnamed",DATUM["WGS_1984",SPHEROID["WGS 84",6378137,298.257223563]],PRIMEM["Greenwich",0],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]],AXIS["Latitude",NORTH],AXIS["Longitude",EAST]]'
    )
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == "CoordSys Earth Projection 1, 104"

    # Projected
    srs = osr.SpatialReference()
    srs.ImportFromEPSG(32631)
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == 'CoordSys Earth Projection 8, 104, "m", 3, 0, 0.9996, 500000, 0'
    srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
    wkt = srs.ExportToWkt()
    assert (
        wkt
        == 'PROJCS["unnamed",GEOGCS["unnamed",DATUM["WGS_1984",SPHEROID["WGS 84",6378137,298.257223563]],PRIMEM["Greenwich",0],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]]],PROJECTION["Transverse_Mercator"],PARAMETER["latitude_of_origin",0],PARAMETER["central_meridian",3],PARAMETER["scale_factor",0.9996],PARAMETER["false_easting",500000],PARAMETER["false_northing",0],UNIT["metre",1,AUTHORITY["EPSG","9001"]],AXIS["Easting",EAST],AXIS["Northing",NORTH]]'
    )
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == 'CoordSys Earth Projection 8, 104, "m", 3, 0, 0.9996, 500000, 0'

    # Test round-tripping of projection methods and a few units
    for coordsys in [
        "CoordSys Earth Projection 1, 104",
        'CoordSys Earth Projection 2, 104, "survey ft", 1, 2',
        'CoordSys Earth Projection 3, 104, "ft", 1, 2, 3, 4, 5, 6',
        'CoordSys Earth Projection 4, 104, "m", 1, 90, 90',
        'CoordSys Earth Projection 5, 104, "m", 1, 90, 90',
        'CoordSys Earth Projection 6, 104, "m", 1, 2, 3, 4, 5, 6',
        'CoordSys Earth Projection 7, 104, "m", 1, 2, 3, 4, 5, 6',
        'CoordSys Earth Projection 8, 104, "m", 1, 2, 3, 4, 5',
        'CoordSys Earth Projection 9, 104, "m", 1, 2, 3, 4, 5, 6',
        'CoordSys Earth Projection 10, 104, "m", 1',
        'CoordSys Earth Projection 11, 104, "m", 1',
        'CoordSys Earth Projection 12, 104, "m", 1',
        'CoordSys Earth Projection 13, 104, "m", 1',
        'CoordSys Earth Projection 14, 104, "m", 1',
        'CoordSys Earth Projection 15, 104, "m", 1',
        'CoordSys Earth Projection 16, 104, "m", 1',
        'CoordSys Earth Projection 17, 104, "m", 1',
        'CoordSys Earth Projection 18, 104, "m", 1, 2, 3, 4',
        'CoordSys Earth Projection 19, 104, "m", 1, 2, 3, 4, 5, 6',
        'CoordSys Earth Projection 20, 104, "m", 1, 2, 3, 4, 5',
        #'CoordSys Earth Projection 21, 104, "m", 1, 2, 3, 4, 5',
        #'CoordSys Earth Projection 22, 104, "m", 1, 2, 3, 4, 5',
        #'CoordSys Earth Projection 23, 104, "m", 1, 2, 3, 4, 5',
        #'CoordSys Earth Projection 24, 104, "m", 1, 2, 3, 4, 5',
        'CoordSys Earth Projection 25, 104, "m", 1, 2, 3, 4',
        'CoordSys Earth Projection 26, 104, "m", 1, 2',
        'CoordSys Earth Projection 27, 104, "m", 1, 2, 3, 4',
        'CoordSys Earth Projection 28, 104, "m", 1, 2, 90',
        # 'CoordSys Earth Projection 29, 104, "m", 1, 90, 90', # alias of 4
        'CoordSys Earth Projection 30, 104, "m", 1, 2, 3, 4',
        'CoordSys Earth Projection 31, 104, "m", 1, 2, 3, 4, 5',
        'CoordSys Earth Projection 32, 104, "m", 1, 2, 3, 4, 5, 6',
        'CoordSys Earth Projection 33, 104, "m", 1, 2, 3, 4',
    ]:
        srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
        # print(srs)
        got_coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
        # if got_coordsys.find(' Bounds') >= 0:
        #    got_coordsys = got_coordsys[0:got_coordsys.find(' Bounds')]
        assert coordsys == got_coordsys, srs

    # Test TOWGS84
    srs = osr.SpatialReference()
    srs.ImportFromEPSG(4322)
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == "CoordSys Earth Projection 1, 103"
    srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
    wkt = srs.ExportToWkt()
    assert wkt in (
        'GEOGCS["unnamed",DATUM["WGS_1972",SPHEROID["WGS 72",6378135,298.26]],PRIMEM["Greenwich",0],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]],AXIS["Latitude",NORTH],AXIS["Longitude",EAST]]',
        'GEOGCS["unnamed",DATUM["World_Geodetic_System_1972",SPHEROID["WGS 72",6378135,298.26]],PRIMEM["Greenwich",0],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]],AXIS["Latitude",NORTH],AXIS["Longitude",EAST]]',
    )
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == "CoordSys Earth Projection 1, 103"

    # Test Lambert 93
    srs = osr.SpatialReference()
    srs.ImportFromEPSG(2154)
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert (
        coordsys
        == 'CoordSys Earth Projection 3, 33, "m", 3, 46.5, 44, 49, 700000, 6600000'
    )
    srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
    assert srs.GetAuthorityCode() == "2154"
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert (
        coordsys
        == 'CoordSys Earth Projection 3, 33, "m", 3, 46.5, 44, 49, 700000, 6600000'
    )

    srs = osr.SpatialReference(
        'PROJCS["RGF93 / Lambert-93",GEOGCS["RGF93",DATUM["Reseau_Geodesique_Francais_1993",SPHEROID["GRS 80",6378137,298.257222101]],PRIMEM["Greenwich",0],UNIT["degree",0.0174532925199433]],PROJECTION["Lambert_Conformal_Conic_2SP"],PARAMETER["standard_parallel_1",49.00000000002],PARAMETER["standard_parallel_2",44],PARAMETER["latitude_of_origin",46.5],PARAMETER["central_meridian",3],PARAMETER["false_easting",700000],PARAMETER["false_northing",6600000],UNIT["Meter",1.0],AUTHORITY["EPSG","2154"]]'
    )
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert (
        coordsys
        == 'CoordSys Earth Projection 3, 33, "m", 3, 46.5, 44, 49.00000000002, 700000, 6600000'
    )
    with gdal.config_option("MITAB_BOUNDS_FILE", "data/mitab/mitab_bounds.txt"):
        coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert (
        coordsys
        == 'CoordSys Earth Projection 3, 33, "m", 3, 46.5, 44, 49.00000000002, 700000, 6600000 Bounds (75000, 6000000) (1275000, 7200000)'
    )

    # http://trac.osgeo.org/gdal/ticket/4115
    srs = get_srs_from_coordsys(tmp_vsimem, 'CoordSys Earth Projection 10, 157, "m", 0')
    wkt = srs.ExportToWkt()
    assert (
        wkt
        == 'PROJCS["WGS 84 / Pseudo-Mercator",GEOGCS["WGS 84",DATUM["WGS_1984",SPHEROID["WGS 84",6378137,298.257223563,AUTHORITY["EPSG","7030"]],AUTHORITY["EPSG","6326"]],PRIMEM["Greenwich",0,AUTHORITY["EPSG","8901"]],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]],AUTHORITY["EPSG","4326"]],PROJECTION["Mercator_1SP"],PARAMETER["central_meridian",0],PARAMETER["scale_factor",1],PARAMETER["false_easting",0],PARAMETER["false_northing",0],UNIT["metre",1,AUTHORITY["EPSG","9001"]],AXIS["Easting",EAST],AXIS["Northing",NORTH],EXTENSION["PROJ4","+proj=merc +a=6378137 +b=6378137 +lat_ts=0 +lon_0=0 +x_0=0 +y_0=0 +k=1 +units=m +nadgrids=@null +wktext +no_defs"]]'
    )
    # We don't round-trip currently

    # MIF 999
    srs = osr.SpatialReference("""GEOGCS["unnamed",
        DATUM["MIF 999,1,1,2,3",
            SPHEROID["WGS 72",6378135,298.26]],
        PRIMEM["Greenwich",0],
        UNIT["degree",0.0174532925199433]]""")
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == "CoordSys Earth Projection 1, 999, 1, 1, 2, 3"
    srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
    wkt = srs.ExportToWkt()
    assert (
        wkt
        == 'GEOGCS["unnamed",DATUM["MIF 999,1,1,2,3",SPHEROID["WGS 72",6378135,298.26],TOWGS84[1,2,3,0,0,0,0]],PRIMEM["Greenwich",0],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]],AXIS["Latitude",NORTH],AXIS["Longitude",EAST]]'
    )

    # MIF 9999
    srs = osr.SpatialReference("""GEOGCS["unnamed",
        DATUM["MIF 9999,1,1,2,3,4,5,6,7,3",
            SPHEROID["WGS 72",6378135,298.26]],
        PRIMEM["Greenwich",0],
        UNIT["degree",0.0174532925199433]]""")
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == "CoordSys Earth Projection 1, 9999, 1, 1, 2, 3, 4, 5, 6, 7, 3"
    srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
    wkt = srs.ExportToWkt()
    assert (
        wkt
        == 'GEOGCS["unnamed",DATUM["MIF 9999,1,1,2,3,4,5,6,7,3",SPHEROID["WGS 72",6378135,298.26],TOWGS84[1,2,3,-4,-5,-6,7]],PRIMEM["non-Greenwich",3],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]],AXIS["Latitude",NORTH],AXIS["Longitude",EAST]]'
    )

    # Test EPSG:2393 / KKJ
    srs = osr.SpatialReference(
        """PROJCS["KKJ / Finland Uniform Coordinate System",GEOGCS["KKJ",DATUM["Kartastokoordinaattijarjestelma_1966",SPHEROID["International 1924",6378388,297,AUTHORITY["EPSG","7022"]],AUTHORITY["EPSG","6123"]],PRIMEM["Greenwich",0,AUTHORITY["EPSG","8901"]],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]],AUTHORITY["EPSG","4123"]],PROJECTION["Transverse_Mercator"],PARAMETER["latitude_of_origin",0],PARAMETER["central_meridian",27],PARAMETER["scale_factor",1],PARAMETER["false_easting",3500000],PARAMETER["false_northing",0],UNIT["metre",1,AUTHORITY["EPSG","9001"]],AXIS["Northing",NORTH],AXIS["Easting",EAST],AUTHORITY["EPSG","2393"]]"""
    )
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == 'CoordSys Earth Projection 24, 1016, "m", 27, 0, 1, 3500000, 0'
    srs = get_srs_from_coordsys(tmp_vsimem, coordsys)
    wkt = srs.ExportToWkt()
    assert (
        wkt
        == 'PROJCS["unnamed",GEOGCS["unnamed",DATUM["Kartastokoordinaattijarjestelma_1966",SPHEROID["International 1924",6378388,297]],PRIMEM["Greenwich",0],UNIT["degree",0.0174532925199433,AUTHORITY["EPSG","9122"]]],PROJECTION["Transverse_Mercator"],PARAMETER["latitude_of_origin",0],PARAMETER["central_meridian",27],PARAMETER["scale_factor",1],PARAMETER["false_easting",3500000],PARAMETER["false_northing",0],UNIT["metre",1,AUTHORITY["EPSG","9001"]],AXIS["Easting",EAST],AXIS["Northing",NORTH]]'
    )
    coordsys = get_coordsys_from_srs(tmp_vsimem, srs)
    assert coordsys == 'CoordSys Earth Projection 24, 1016, "m", 27, 0, 1, 3500000, 0'


###############################################################################
# Test opening and modifying a file with polygons created with MapInfo that consists of
# a single object block, without index block


def test_ogr_mitab_36(tmp_path):

    # Test modifying a new object
    for ext in ("tab", "dat", "id", "map"):
        shutil.copy(f"data/mitab/polygon_without_index.{ext}", tmp_path)

    ds = ogr.Open(tmp_path / "polygon_without_index.tab", update=1)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    g = f.GetGeometryRef()
    ring = g.GetGeometryRef(0)
    ring.SetPoint_2D(1, ring.GetX(1) + 100, ring.GetY())
    g = g.Clone()
    f.SetGeometry(g)
    lyr.SetFeature(f)
    f = None
    ds = None

    ds = ogr.Open(tmp_path / "polygon_without_index.tab")
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    got_g = f.GetGeometryRef()
    ogrtest.check_feature_geometry(f, got_g, max_error=0.1)
    while True:
        f = lyr.GetNextFeature()
        if f is None:
            break
    ds = None


###############################################################################
# Simple testing of Seamless tables


def test_ogr_mitab_37():

    ds = ogr.Open("data/mitab/seamless.tab")
    lyr = ds.GetLayer(0)
    assert lyr.GetFeatureCount() == 4

    f = lyr.GetNextFeature()
    assert f.GetFID() == 4294967297 and f.id == "1"

    f = lyr.GetNextFeature()
    assert f.GetFID() == 4294967298 and f.id == "2"

    f = lyr.GetNextFeature()
    assert f.GetFID() == 8589934593 and f.id == "3"

    f = lyr.GetNextFeature()
    assert f.GetFID() == 8589934594 and f.id == "4"

    f = lyr.GetFeature(4294967297)
    assert f.GetFID() == 4294967297 and f.id == "1"

    f = lyr.GetFeature(8589934594)
    assert f.GetFID() == 8589934594 and f.id == "4"

    f = lyr.GetFeature(8589934594 + 1)
    assert f is None

    f = lyr.GetFeature(4294967297 * 2 + 1)
    assert f is None


###############################################################################
# Open MIF with MID with TAB delimiter and empty first field (#5405)


def test_ogr_mitab_38():

    ds = ogr.Open("data/mitab/empty_first_field_with_tab_delimiter.mif")
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    if f["field1"] != "" or f["field2"] != "foo":
        f.DumpReadable()
        pytest.fail()


###############################################################################
# Read various geometry types from .mif


@pytest.mark.require_driver("CSV")
def test_ogr_mitab_39():

    ds = ogr.Open("data/mitab/all_geoms.mif")
    lyr = ds.GetLayer(0)
    ds_ref = ogr.Open("data/mitab/all_geoms.mif.golden.csv")
    lyr_ref = ds_ref.GetLayer(0)

    while True:
        f = lyr.GetNextFeature()
        f_ref = lyr_ref.GetNextFeature()
        if f is None:
            assert f_ref is None
            break

        ogrtest.check_feature_geometry(f, f_ref.GetGeometryRef())
        assert f.GetStyleString() == f_ref.GetStyleString()


###############################################################################
# Read various geometry types from .mif but potentially truncated


def test_ogr_mitab_40(tmp_vsimem):

    content = open("data/mitab/all_geoms.mif", "rt").read()

    for i in range(len(content)):
        gdal.FileFromMemBuffer(tmp_vsimem / "ogr_mitab_40.mif", content[0:i])
        with gdal.quiet_errors():
            ds = ogr.Open(tmp_vsimem / "ogr_mitab_40.mif")
            if ds is not None:
                lyr = ds.GetLayer(0)
                for _ in lyr:
                    pass


###############################################################################
# Read various geometry types from .tab


@pytest.mark.require_driver("CSV")
def test_ogr_mitab_41():

    ds = ogr.Open("data/mitab/all_geoms.tab")
    lyr = ds.GetLayer(0)
    ds_ref = ogr.Open("data/mitab/all_geoms.mif.golden.csv")
    lyr_ref = ds_ref.GetLayer(0)

    while True:
        f = lyr.GetNextFeature()
        f_ref = lyr_ref.GetNextFeature()
        if f is None:
            assert f_ref is None
            break

        ogrtest.check_feature_geometry(f, f_ref.GetGeometryRef())
        assert f.GetStyleString() == f_ref.GetStyleString()


###############################################################################
# Read various geometry types from .tab with block size = 32256


@pytest.mark.require_driver("CSV")
def test_ogr_mitab_42():

    ds = ogr.Open("/vsizip/data/mitab/all_geoms_block_32256.zip")
    lyr = ds.GetLayer(0)
    ds_ref = ogr.Open("data/mitab/all_geoms.mif.golden.csv")
    lyr_ref = ds_ref.GetLayer(0)

    while True:
        f = lyr.GetNextFeature()
        f_ref = lyr_ref.GetNextFeature()
        if f is None:
            assert f_ref is None
            break

        ogrtest.check_feature_geometry(f, f_ref.GetGeometryRef())
        assert f.GetStyleString() == f_ref.GetStyleString()


###############################################################################
# Test creating tab with block size = 32256


def test_ogr_mitab_43(tmp_vsimem):

    src_ds = gdal.Open("/vsizip/data/mitab/all_geoms_block_32256.zip")
    gdal.VectorTranslate(
        tmp_vsimem / "all_geoms_block_512.tab", src_ds, format="MapInfo File"
    )
    gdal.VectorTranslate(
        tmp_vsimem / "all_geoms_block_32256.tab",
        src_ds,
        format="MapInfo File",
        datasetCreationOptions=["BLOCKSIZE=32256"],
    )
    with gdal.quiet_errors():
        out_ds = gdal.VectorTranslate(
            tmp_vsimem / "all_geoms_block_invalid.tab",
            src_ds,
            format="MapInfo File",
            datasetCreationOptions=["BLOCKSIZE=32768"],
        )
    assert out_ds is None
    gdal.Unlink(tmp_vsimem / "all_geoms_block_invalid.dat")
    src_ds = None

    size = gdal.VSIStatL(tmp_vsimem / "all_geoms_block_512.map").size
    assert size == 7168

    size = gdal.VSIStatL(tmp_vsimem / "all_geoms_block_32256.map").size
    assert size == 161280

    ds = ogr.Open(tmp_vsimem / "all_geoms_block_32256.tab")
    lyr = ds.GetLayer(0)
    ds_ref = ogr.Open(tmp_vsimem / "all_geoms_block_512.tab")
    lyr_ref = ds_ref.GetLayer(0)

    while True:
        f = lyr.GetNextFeature()
        f_ref = lyr_ref.GetNextFeature()
        if f is None:
            assert f_ref is None
            break

        ogrtest.check_feature_geometry(f, f_ref.GetGeometryRef())
        assert f.GetStyleString() == f_ref.GetStyleString()


###############################################################################
# Test limitation on width and precision of numeric fields in creation (#6392)


def test_ogr_mitab_44(tmp_vsimem):

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
        tmp_vsimem / "ogr_mitab_44.mif"
    )
    lyr = ds.CreateLayer("test")
    fld_defn = ogr.FieldDefn("test", ogr.OFTReal)
    fld_defn.SetWidth(30)
    fld_defn.SetPrecision(29)
    lyr.CreateField(fld_defn)
    ds = None

    ds = ogr.Open(tmp_vsimem / "ogr_mitab_44.mif")
    lyr = ds.GetLayer(0)
    fld_defn = lyr.GetLayerDefn().GetFieldDefn(0)
    assert fld_defn.GetWidth() == 20 and fld_defn.GetPrecision() == 16
    ds = None


###############################################################################
# Test read/write MapInfo layers with encoding specified


@pytest.mark.parametrize("frmt", ("MIF", "TAB"))
@pytest.mark.parametrize("lyrCount", (1, 2))
def test_ogr_mitab_45(tmp_vsimem, frmt, lyrCount):

    lyrNames = ["lyr1", "lyr2"]
    fldNames = ["field1", "абвгдежзийклмнопрстуфхцчшщьъэюя"]
    featNames = ["аз", "буки", "веди"]

    if lyrCount == 1:
        dsName = tmp_vsimem / f"ogr_mitab_45_{frmt}_{lyrCount}.{frmt.lower()}"
    else:
        dsName = tmp_vsimem / f"ogr_mitab_45_{frmt}_{lyrCount}"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
        dsName, options=["FORMAT=" + frmt]
    )

    assert ds is not None, "Can't create dataset: " + dsName

    for i in range(lyrCount):
        lyr = ds.CreateLayer(lyrNames[i], options=["ENCODING=CP1251"])
        assert lyr is not None, f"Can't create layer {lyrNames[i]} for {dsName}"

        if lyr.TestCapability(ogr.OLCStringsAsUTF8) != 1:
            pytest.skip("skipping test: recode is not possible")

        for fldName in fldNames:
            fld_defn = ogr.FieldDefn(fldName, ogr.OFTString)
            fld_defn.SetWidth(254)
            lyr.CreateField(fld_defn)

        for featName in featNames:
            feat = ogr.Feature(lyr.GetLayerDefn())
            feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (25 72)"))
            for fldName in fldNames:
                featValue = fldName + " " + featName
                feat.SetField(fldName, featValue)
            lyr.CreateFeature(feat)
    ds = None

    # reopen and check
    ds = ogr.Open(dsName)
    assert ds is not None, "Can't reopen dataset: " + dsName

    for i in range(lyrCount):
        lyr = ds.GetLayer(i)
        assert lyr is not None, "Can't get layer " + lyrNames[i] + " from " + dsName

        for fldN, expectedName in enumerate(fldNames):
            fldName = lyr.GetLayerDefn().GetFieldDefn(fldN).GetName()
            assert fldName == expectedName, (
                "Can't get field name\n" + ' result name:   "' + fldName + '"\n'
                ' expected name: "' + expectedName + '"\n'
                " from layer : " + lyrNames[i] + " from dataset :" + dsName
            )

        for featName in featNames:
            feat = lyr.GetNextFeature()
            for fldN, fldName in enumerate(fldNames):
                expectedValue = fldName + " " + featName
                # column value by number
                value = feat.GetField(fldN)
                assert value == expectedValue, (
                    "Can't get field value by number\n"
                    + ' result value:   "'
                    + value
                    + '"\n'
                    ' expected value: "' + expectedValue + '"\n'
                    " from layer : " + lyrNames[i] + " from dataset :" + dsName
                )
                # column value by name
                value = feat.GetField(fldNames[fldN])
                assert value == expectedValue, (
                    "Can't get field value by name\n"
                    + ' result value:   "'
                    + value
                    + '"\n'
                    ' expected value: "' + expectedValue + '"\n'
                    " from layer : " + lyrNames[i] + " from dataset :" + dsName
                )


###############################################################################
# Test read MapInfo layers with encoding specified


@pytest.mark.parametrize("fname", ("tab-win1251.TAB", "win1251.mif", "utf8.mif"))
def test_ogr_mitab_46(fname):

    fldNames = ["Поле_А", "Поле_Б", "Поле_В", "Поле_Г", "Поле_Д"]
    fldVal = [
        ["Значение А", "Значение Б", "Значение В", "Значение Г", "Значение Д"],
        ["Значение 1", "Значение 2", "Значение 3", "Значение 4", "Значение 5"],
        ["Полигон", "Синий", "Заливка", "А а Б б", "ЪЫЁЩ"],
    ]

    dsName = os.path.join("data/mitab", fname)

    ds = ogr.Open(dsName)
    assert ds is not None, "Can't open dataset: " + dsName

    lyr = ds.GetLayer(0)
    assert lyr is not None, "Can't get layer 0 from " + dsName

    if lyr.TestCapability(ogr.OLCStringsAsUTF8) != 1:
        pytest.skip("skipping test: recode is not possible")

    for fldN, expectedName in enumerate(fldNames):
        fldName = lyr.GetLayerDefn().GetFieldDefn(fldN).GetName()
        assert fldName == expectedName, (
            "Can't get field\n" + ' result name:   "' + fldName + '"\n'
            ' expected name: "' + expectedName + '"\n'
            " from dataset :" + dsName
        )

    for featFldVal in fldVal:
        feat = lyr.GetNextFeature()
        for fldN, fldName in enumerate(fldNames):
            expectedValue = featFldVal[fldN]
            # column value by number
            value = feat.GetField(fldN)
            assert value == expectedValue, (
                "Can't get field value by number\n"
                + ' result value:   "'
                + value
                + '"\n'
                ' expected value: "' + expectedValue + '"\n'
                " from dataset :" + dsName
            )
            # column value by name
            value = feat.GetField(fldName)
            assert value == expectedValue, (
                "Can't get field value by name\n" + ' result value:   "' + value + '"\n'
                ' expected value: "' + expectedValue + '"\n'
                " from dataset :" + dsName
            )


###############################################################################
# Test opening a dataset with a .ind file


def test_ogr_mitab_47(tmp_vsimem):

    ds = ogr.Open("data/mitab/poly_indexed.tab")
    lyr = ds.GetLayer(0)
    lyr.SetAttributeFilter("PRFEDEA = '35043413'")
    assert lyr.GetFeatureCount() == 1

    for ext in ("tab", "dat", "map", "id"):
        gdal.FileFromMemBuffer(
            tmp_vsimem / f"poly_indexed.{ext}",
            open("data/mitab/poly_indexed." + ext, "rb").read(),
        )
    ds = ogr.Open(tmp_vsimem / "poly_indexed.tab")
    lyr = ds.GetLayer(0)
    lyr.SetAttributeFilter("PRFEDEA = '35043413'")
    assert lyr.GetFeatureCount() == 1
    ds = None


###############################################################################
# Test writing and reading LCC_1SP


def test_ogr_mitab_48(tmp_vsimem):

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(tmp_vsimem / "test.mif")
    sr = osr.SpatialReference()
    sr.SetFromUserInput("""PROJCS["NTF (Paris) / France IV (deprecated)",
    GEOGCS["NTF (Paris)",
        DATUM["Nouvelle_Triangulation_Francaise_Paris",
            SPHEROID["Clarke 1880 (IGN)",6378249.2,293.4660212936269,
                AUTHORITY["EPSG","7011"]],
            TOWGS84[-168,-60,320,0,0,0,0],
            AUTHORITY["EPSG","6807"]],
        PRIMEM["Paris",2.33722917,
            AUTHORITY["EPSG","8903"]],
        UNIT["grad",0.01570796326794897,
            AUTHORITY["EPSG","9105"]],
        AUTHORITY["EPSG","4807"]],
    PROJECTION["Lambert_Conformal_Conic_1SP"],
    PARAMETER["latitude_of_origin",46.85],
    PARAMETER["central_meridian",0],
    PARAMETER["scale_factor",0.99994471],
    PARAMETER["false_easting",234.358],
    PARAMETER["false_northing",4185861.369],
    UNIT["metre",1,
        AUTHORITY["EPSG","9001"]],
    AXIS["X",EAST],
    AXIS["Y",NORTH],
    AUTHORITY["EPSG","27584"]]""")
    lyr = ds.CreateLayer("foo", srs=sr)
    lyr.CreateField(ogr.FieldDefn("foo", ogr.OFTString))
    ds = None

    ds = ogr.Open(tmp_vsimem / "test.mif")
    lyr = ds.GetLayer(0)
    sr_got = lyr.GetSpatialRef()
    ds = None

    sr_expected = osr.SpatialReference()
    sr_expected.SetFromUserInput("""PROJCS["unnamed",
    GEOGCS["unnamed",
        DATUM["NTF_Paris_Meridian",
            SPHEROID["Clarke 1880 (modified for IGN)",6378249.2,293.4660213],
            TOWGS84[-168,-60,320,0,0,0,0]],
        PRIMEM["Paris",2.33722917],
        UNIT["degree",0.0174532925199433]],
    PROJECTION["Lambert_Conformal_Conic_1SP"],
    PARAMETER["latitude_of_origin",42.165],
    PARAMETER["central_meridian",0],
    PARAMETER["scale_factor",0.99994471],
    PARAMETER["false_easting",234.358],
    PARAMETER["false_northing",4185861.369],
    UNIT["metre",1]]""")

    assert sr_got.IsSame(sr_expected) != 0, sr_got.ExportToPrettyWkt()


###############################################################################
# Test reading an aspatial TAB file.


def test_ogr_mitab_49_aspatial():

    ds = ogr.GetDriverByName("MapInfo File").Open("data/mitab/aspatial.tab")
    lyr = ds.GetLayer(0)

    geom_type = lyr.GetLayerDefn().GetGeomType()
    assert geom_type == ogr.wkbNone

    assert lyr.GetSpatialRef() is None

    assert lyr.GetExtent(can_return_null=True) is None


###############################################################################
# Test creating an indexed field


def test_ogr_mitab_tab_field_index_creation(tmp_vsimem):

    layername = "ogr_mitab_tab_field_index_creation"
    filename = tmp_vsimem / f"{layername}.tab"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer(layername)
    lyr.CreateField(ogr.FieldDefn("id", ogr.OFTInteger))
    lyr.CreateField(ogr.FieldDefn("other_field", ogr.OFTInteger))
    with gdal.quiet_errors():
        ds.ExecuteSQL("CREATE INDEX ON foo USING id")
        ds.ExecuteSQL("CREATE INDEX ON " + layername + " USING foo")
    ds.ExecuteSQL("CREATE INDEX ON " + layername + " USING id")
    ds.ExecuteSQL("CREATE INDEX ON " + layername + " USING id")
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetField(0, 100)
    lyr.CreateFeature(f)
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetField(0, 200)
    lyr.CreateFeature(f)
    ds = None

    assert gdal.VSIStatL(tmp_vsimem / f"{layername}.ind") is not None, "no ind file"

    ds = ogr.Open(filename)
    with gdal.quiet_errors():
        ds.ExecuteSQL("CREATE INDEX ON " + layername + " USING other_field")
    lyr = ds.GetLayer(0)
    lyr.SetAttributeFilter("id = 200")
    assert lyr.GetFeatureCount() == 1, "bad feature count"
    ds = None


###############################################################################
# Test reading a tab_view file


def test_ogr_mitab_tab_view():

    ds = ogr.Open("data/mitab/view_first_table_second_table.tab")
    lyr = ds.GetLayer(0)
    assert lyr.GetLayerDefn().GetFieldCount() == 2, "bad field count"
    f = lyr.GetNextFeature()
    if f["ID"] != 100 or f["foo"] != "foo":
        f.DumpReadable()
        pytest.fail("bad feature")
    ds = None

    ds = ogr.Open("data/mitab/view_select_all_first_table_second_table.tab")
    lyr = ds.GetLayer(0)
    assert lyr.GetLayerDefn().GetFieldCount() == 3, "bad field count"
    f = lyr.GetNextFeature()
    if f["joint_field"] != 1 or f["ID"] != 100 or f["foo"] != "foo":
        f.DumpReadable()
        pytest.fail("bad feature")
    ds = None


###############################################################################


def test_ogr_mitab_style(tmp_vsimem):

    tmpfile = tmp_vsimem / "ogr_mitab_style.tab"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(tmpfile)
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("id", ogr.OFTInteger))
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POLYGON((0 0,0 1,1 1,0 0))"))
    f.SetStyleString("BRUSH(fc:#AABBCC,bc:#DDEEFF);PEN(c:#DDEEFF)")
    lyr.CreateFeature(f)
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POLYGON((0 0,0 1,1 1,0 0))"))
    f.SetStyleString('BRUSH(fc:#AABBCC,id:"mapinfo-brush-1");PEN(w:2px)')
    lyr.CreateFeature(f)
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POLYGON((0 0,0 1,1 1,0 0))"))
    f.SetStyleString("BRUSH(fc:#AABBCC00,bc:#ddeeff00);PEN(w:2.5pt)")
    lyr.CreateFeature(f)
    ds = None

    ds = ogr.Open(tmpfile)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    if (
        f.GetStyleString()
        != 'BRUSH(fc:#aabbcc,bc:#ddeeff,id:"mapinfo-brush-2,ogr-brush-0");PEN(w:1px,c:#ddeeff,id:"mapinfo-pen-2,ogr-pen-0",cap:r,j:r)'
    ):
        f.DumpReadable()
        pytest.fail()
    f = lyr.GetNextFeature()
    if (
        f.GetStyleString()
        != 'BRUSH(fc:#aabbcc,id:"mapinfo-brush-1,ogr-brush-1");PEN(w:2px,c:#000000,id:"mapinfo-pen-2,ogr-pen-0",cap:r,j:r)'
    ):
        f.DumpReadable()
        pytest.fail()
    f = lyr.GetNextFeature()
    if (
        f.GetStyleString()
        != 'BRUSH(fc:#aabbcc,id:"mapinfo-brush-1,ogr-brush-1");PEN(w:2.5pt,c:#000000,id:"mapinfo-pen-2,ogr-pen-0",cap:r,j:r)'
    ):
        f.DumpReadable()
        pytest.fail()
    ds = None


###############################################################################


def test_ogr_mitab_tab_write_field_name_with_dot(tmp_vsimem):

    tmpfile = tmp_vsimem / "ogr_mitab_tab_write_field_name_with_dot.tab"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(tmpfile)
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("with.dot", ogr.OFTInteger))
    f = ogr.Feature(lyr.GetLayerDefn())
    f["with.dot"] = 1
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(2 3)"))
    lyr.CreateFeature(f)
    with gdal.quiet_errors():
        ds = None

    ds = ogr.Open(tmpfile)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    assert f["with_dot"] == 1
    ds = None


###############################################################################


@pytest.mark.parametrize("ext", ["mif", "tab"])
def test_ogr_mitab_write_utf8_field_name(tmp_vsimem, ext):

    tmpfile = tmp_vsimem / f"ogr_mitab_tab_write_utf8_field_name.{ext}"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
        tmpfile, options=["ENCODING=UTF-8", f"FORMAT={ext}"]
    )
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("地市", ogr.OFTInteger))
    f = ogr.Feature(lyr.GetLayerDefn())
    f["地市"] = 1
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(2 3)"))
    lyr.CreateFeature(f)
    with gdal.quiet_errors():
        ds = None

    ds = ogr.Open(tmpfile)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    assert f["地市"] == 1
    ds = None


###############################################################################


@pytest.mark.parametrize("ext", ["mif", "tab"])
@pytest.mark.parametrize("dsStrictOpt", [False, True])
def test_ogr_mitab_non_strict_fields_laundering(tmp_vsimem, ext, dsStrictOpt):

    tmpfile = tmp_vsimem / f"ogr_mitab_non_strict_fields_laundering.{ext}"
    dsOpt = [f"FORMAT={ext}"]
    lyrOpt = []
    if dsStrictOpt:
        dsOpt.append("STRICT_FIELDS_NAME_LAUNDERING=NO")
    else:
        lyrOpt.append("STRICT_FIELDS_NAME_LAUNDERING=NO")
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(tmpfile, options=dsOpt)
    lyr = ds.CreateLayer("test", options=lyrOpt)
    lyr.CreateField(ogr.FieldDefn("dot.and space", ogr.OFTInteger))
    f = ogr.Feature(lyr.GetLayerDefn())
    f["dot.and space"] = 1
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(2 3)"))
    lyr.CreateFeature(f)
    with gdal.quiet_errors():
        ds = None

    ds = ogr.Open(tmpfile)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    assert f["dot.and_space"] == 1
    ds = None


###############################################################################
# Test read text labels with local encoding from mif/mid file


@pytest.mark.parametrize(
    "fname,expectedStyle",
    (
        (
            "win1251_text.mif",
            'LABEL(t:"Поле",a:0.000000,s:2.070000g,c:#ff0000,p:2,f:"DejaVu Serif")',
        ),
        (
            "tab-win1251_text.tab",
            'LABEL(t:"Поле",a:0.000000,s:0.015375g,c:#000000,p:1,f:"Times New Roman")',
        ),
    ),
    ids=lambda x: x[0],
)
def test_ogr_mitab_local_encoding_label(fname, expectedStyle):

    dsName = os.path.join("data/mitab", fname)

    ds = ogr.Open(dsName)
    assert ds is not None, "Can't open dataset: " + dsName

    lyr = ds.GetLayer(0)
    assert lyr is not None, "Can't get layer 0 from " + dsName

    if lyr.TestCapability(ogr.OLCStringsAsUTF8) != 1:
        pytest.skip("skipping test: recode is not possible")

    feat = lyr.GetNextFeature()
    assert lyr is not None, "Can't find text feature in" + dsName

    assert feat.GetStyleString() == expectedStyle, (
        feat.GetStyleString(),
        expectedStyle,
    )


###############################################################################
# Check fix for https://github.com/OSGeo/gdal/issues/1232


def test_ogr_mitab_delete_feature_no_geometry(tmp_vsimem):

    filename = tmp_vsimem / "test.tab"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test", geom_type=ogr.wkbNone)
    lyr.CreateField(ogr.FieldDefn("id", ogr.OFTInteger))
    f = ogr.Feature(lyr.GetLayerDefn())
    f["id"] = 1
    lyr.CreateFeature(f)
    f = ogr.Feature(lyr.GetLayerDefn())
    f["id"] = 2
    lyr.CreateFeature(f)
    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    assert lyr.DeleteFeature(1) == 0
    ds = None

    ds = ogr.Open(filename)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    assert f["id"] == 2
    ds = None


###############################################################################
# Check fix for https://github.com/OSGeo/gdal/issues/1636


def test_ogr_mitab_too_large_value_for_decimal_field(tmp_vsimem):

    filename = tmp_vsimem / "test.tab"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test", geom_type=ogr.wkbNone)
    fld = ogr.FieldDefn("f", ogr.OFTReal)
    fld.SetWidth(20)
    fld.SetPrecision(12)
    lyr.CreateField(fld)

    f = ogr.Feature(lyr.GetLayerDefn())
    f["f"] = 1234567.012
    assert lyr.CreateFeature(f) == ogr.OGRERR_NONE
    f = None

    f = ogr.Feature(lyr.GetLayerDefn())
    f["f"] = 123456789.012
    with gdal.quiet_errors():
        assert lyr.CreateFeature(f) != ogr.OGRERR_NONE
    f = None

    ds = None


###############################################################################
# Check custom datum/spheroid parameters export


def test_ogr_mitab_custom_datum_export():

    sr = osr.SpatialReference()
    sr.SetGeogCS("Custom", "Custom", "Sphere", 6370997.0, 0.0)
    sr.SetTOWGS84(1, 2, 3, 4, 5, 6, 7)
    proj = sr.ExportToMICoordSys()
    assert proj == "Earth Projection 1, 9999, 12, 1, 2, 3, -4, -5, -6, 7, 0"

    sr = osr.SpatialReference()
    sr.ImportFromMICoordSys(proj)
    assert sr.GetTOWGS84() == (
        1,
        2,
        3,
        4,
        5,
        6,
        7,
    ), "Wrong ExportToMICoordSys / ImportFromMICoordSys pair"

    sr = osr.SpatialReference()
    sr.SetGeogCS("Custom", "Custom", "NWL-9D or WGS-66", 6378145.0, 298.25)
    sr.SetTOWGS84(1, 2, 3, 4, 5, 6, 7)
    sr.SetUTM(33)
    proj = sr.ExportToMICoordSys()
    assert (
        proj
        == 'Earth Projection 8, 9999, 42, 1, 2, 3, -4, -5, -6, 7, 0, "m", 15, 0, 0.9996, 500000, 0'
    )


###############################################################################
# Check write/read description


def test_ogr_mitab_description(tmp_vsimem):
    filename = tmp_vsimem / "test_description.tab"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    assert ds is not None, "Can't create dataset: " + filename

    test_description = 'Состав данных: Топокарты (растр) 1:50К, 100К, 250К, 500К, Топокарты (вектор) 1:100К, 1:250К, ЦМР 10м, Реестр географических названий 1:100000, АТД 1:10000, лидарная съемка, ортофото. Лицензия: на геоданные - ограничительная, не соответствующая определению "открытых данных", так как запрещено распространение данных.'

    lyr = ds.CreateLayer(
        "test_description",
        options=["ENCODING=CP1251", "DESCRIPTION={}".format(test_description)],
    )
    assert lyr is not None, 'Can\'t create layer "test_description"'
    if lyr.TestCapability(ogr.OLCStringsAsUTF8) != 1:
        pytest.skip("skipping test: recode is not possible")

    lyr.CreateField(ogr.FieldDefn("feature_id", ogr.OFTInteger))
    lyr.CreateField(ogr.FieldDefn("other_field", ogr.OFTInteger))

    # Check description truncate.
    check_text = 'Состав данных: Топокарты (растр) 1:50К, 100К, 250К, 500К, Топокарты (вектор) 1:100К, 1:250К, ЦМР 10м, Реестр географических названий 1:100000, АТД 1:10000, лидарная съемка, ортофото. Лицензия: на геоданные - ограничительная, не соответствующая определению "открытых данных", так как запрещено распростр'
    assert check_text == lyr.GetMetadataItem("DESCRIPTION")
    ds = None

    # Check storing description in tab file.
    ds = ogr.Open(filename, update=1)
    assert ds is not None, "Can't open dataset: " + filename
    lyr = ds.GetLayer(0)
    assert lyr is not None, "Can't get layer 0 from " + filename
    assert check_text == lyr.GetMetadataItem("DESCRIPTION")

    # Check update description in tab file.
    check_short_text = "Состав данных: Топокарты (растр) 1:50К, 100К, 250К, 500К"
    lyr.SetMetadataItem("DESCRIPTION", check_short_text)
    ds = None

    ds = ogr.Open(filename)
    assert ds is not None, "Can't open dataset: " + filename
    lyr = ds.GetLayer(0)
    assert lyr is not None, "Can't get layer 0 from " + filename
    assert check_short_text == lyr.GetMetadataItem("DESCRIPTION")
    ds = None

    # Check line breaks and double quotes
    test_description = (
        'Состав данных: "Топокарты (растр)"\n1:50К,\n100К,\n250К,\n500К\r\n"new line"'
    )
    check_description = (
        'Состав данных: "Топокарты (растр)" 1:50К, 100К, 250К, 500К  "new line"'
    )

    ds = ogr.Open(filename, update=1)
    assert ds is not None, "Can't open dataset: " + filename
    lyr = ds.GetLayer(0)
    assert lyr is not None, "Can't get layer 0 from " + filename
    lyr.SetMetadataItem("DESCRIPTION", test_description)
    ds = None

    ds = ogr.Open(filename)
    assert ds is not None, "Can't open dataset: " + filename
    lyr = ds.GetLayer(0)
    assert lyr is not None, "Can't get layer 0 from " + filename
    assert check_description == lyr.GetMetadataItem("DESCRIPTION")
    ds = None


###############################################################################
# Check write/read description


def test_ogr_mitab_all_double_quotes(tmp_vsimem):
    filename = tmp_vsimem / "test_description.tab"

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test_description", options=["DESCRIPTION=" + ('"' * 100)])
    lyr.CreateField(ogr.FieldDefn("test", ogr.OFTInteger))
    assert lyr.GetMetadataItem("DESCRIPTION") == ('"' * 100)


###############################################################################
# Test writing and reading back unset/null date, time, datetime


def test_ogr_mitab_nulldatetime(tmp_vsimem):

    filename = tmp_vsimem / "nulldatetime.tab"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("nulldatetime")
    lyr.CreateField(ogr.FieldDefn("time", ogr.OFTTime))
    lyr.CreateField(ogr.FieldDefn("date", ogr.OFTDate))
    lyr.CreateField(ogr.FieldDefn("datetime", ogr.OFTDateTime))
    f = ogr.Feature(lyr.GetLayerDefn())
    lyr.CreateFeature(f)
    ds = None

    ds = ogr.Open(filename)
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    assert not f.IsFieldSet("time")
    assert not f.IsFieldSet("date")
    assert not f.IsFieldSet("datetime")
    ds = None


###############################################################################
# Test reading .mid files where a field has a newline character


def test_ogr_mitab_read_multi_line_mid():

    ds = ogr.Open("data/mitab/multilinemid.mif")
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    assert f["Name"] == "NAME1"
    assert f["Notes"] == "MULTI\n\nLINE"
    assert f["Awesome"] is False
    f = lyr.GetNextFeature()
    assert f["Name"] == "NAME2"
    assert f["Notes"] == "MULTI\nLINE2"
    assert f["Awesome"] is False


###############################################################################
# Test reading a .mid file with a single field, and an empty line for a record


def test_ogr_mitab_read_single_field_mid():

    ds = ogr.Open("data/mitab/single_field.mif")
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    assert f["foo"] == "1"
    f = lyr.GetNextFeature()
    assert f["foo"] == ""
    f = lyr.GetNextFeature()
    assert f["foo"] == "3"


###############################################################################
# Test reading a .mif/.tab with all data types


@pytest.mark.parametrize("ext", ["mif", "tab"])
def test_ogr_mitab_read_write_all_data_types(tmp_vsimem, ext):
    def check_features(lyr):
        f = lyr.GetNextFeature()
        assert f["field1"] == "test"
        assert f["Field2"] == 120
        assert f["Field3"] == 12345
        assert (
            lyr.GetLayerDefn()
            .GetFieldDefn(lyr.GetLayerDefn().GetFieldIndex("Field4"))
            .GetType()
            == ogr.OFTInteger64
        )
        assert f["Field4"] == 123456789012345
        assert f["Field5"] == 12.34
        assert f["Field6"] == 12.34
        assert f["Field7"] == "2022/12/31"
        assert f["Field8"] == "23:59:00"
        assert f["Field9"] == "2022/03/23 14:56:00"
        assert f["Field10"] is True

        f = lyr.GetNextFeature()
        assert f["Field10"] is False

    ds = ogr.Open("data/mitab/all_possible_fields." + ext)
    lyr = ds.GetLayer(0)
    check_features(lyr)

    filename = tmp_vsimem / f"test_ogr_mitab_read_write_all_data_types.{ext}"
    out_ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    out_lyr = out_ds.CreateLayer("test", geom_type=ogr.wkbNone)
    for i in range(lyr.GetLayerDefn().GetFieldCount()):
        out_lyr.CreateField(lyr.GetLayerDefn().GetFieldDefn(i))
    for f in lyr:
        out_f = ogr.Feature(out_lyr.GetLayerDefn())
        out_f.SetFrom(f)
        assert out_lyr.CreateFeature(out_f) == ogr.OGRERR_NONE
        out_f = None
    out_ds = None

    ds = ogr.Open(filename)
    lyr = ds.GetLayer(0)
    check_features(lyr)


###############################################################################


def _test_srs(workdir, srs, input_srs=None, ext="tab"):
    """srs = srs used for writing (unless input_srs is defined) and comparing
    output"""

    filename = workdir / f"test_srs.{ext}"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    assert srs
    if isinstance(srs, str):
        tmp = osr.SpatialReference()
        tmp.SetAxisMappingStrategy(osr.OAMS_TRADITIONAL_GIS_ORDER)
        tmp.SetFromUserInput(srs)
        srs = tmp
    if input_srs and isinstance(input_srs, str):
        tmp = osr.SpatialReference()
        tmp.SetFromUserInput(input_srs)
        input_srs = tmp
    lyr = ds.CreateLayer(
        "test", srs=(input_srs if input_srs else srs), geom_type=ogr.wkbPoint
    )
    lyr.CreateField(ogr.FieldDefn("foo"))
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometry(ogr.CreateGeometryFromWkt("POINT(0 0)"))
    lyr.CreateFeature(f)
    f = None
    ds = None

    ds = ogr.Open(filename)
    lyr = ds.GetLayer(0)
    got_srs = lyr.GetSpatialRef()
    assert got_srs.IsSame(srs), got_srs.ExportToWkt()
    ds = None

    ogr.GetDriverByName("MapInfo File").DeleteDataSource(filename)


###############################################################################


@pytest.mark.parametrize("ext", ["tab", "mif"])
def test_ogr_mitab_write_etrs89_from_crs_epsg_code(tmp_vsimem, ext):

    _test_srs(tmp_vsimem, "EPSG:25832", ext=ext)


###############################################################################


def test_ogr_mitab_write_etrs89_from_crs_wkt1(tmp_vsimem):

    srs = osr.SpatialReference()
    srs.ImportFromEPSG(25832)
    srs.ImportFromWkt(srs.ExportToWkt(["FORMAT=WKT1"]))
    _test_srs(tmp_vsimem, srs, "EPSG:25832")


###############################################################################


def test_ogr_mitab_write_etrs89_from_crs_wkt2(tmp_vsimem):

    srs = osr.SpatialReference()
    srs.ImportFromEPSG(25832)
    srs.ImportFromWkt(srs.ExportToWkt(["FORMAT=WKT2"]))
    _test_srs(tmp_vsimem, srs, "EPSG:25832")


###############################################################################


def test_ogr_mitab_write_etrs89_from_custom_wkt_geogcs_code(tmp_vsimem):

    srs = osr.SpatialReference()
    srs.ImportFromWkt("""PROJCS["ETRS89 / UTM zone 32N",
        GEOGCS["ETRS89",
            DATUM["European_Terrestrial_Reference_System_1989",
                SPHEROID["GRS 1980",6378137,298.257222101,
                    AUTHORITY["EPSG","7019"]]],
            PRIMEM["Greenwich",0,
                AUTHORITY["EPSG","8901"]],
            UNIT["degree",0.0174532925199433,
                AUTHORITY["EPSG","9122"]],
            AUTHORITY["EPSG","4258"]],
        PROJECTION["Transverse_Mercator"],
        PARAMETER["latitude_of_origin",0],
        PARAMETER["central_meridian",9],
        PARAMETER["scale_factor",0.9996],
        PARAMETER["false_easting",500000],
        PARAMETER["false_northing",0],
        UNIT["metre",1,
            AUTHORITY["EPSG","9001"]],
        AXIS["Easting",EAST],
        AXIS["Northing",NORTH]]""")
    _test_srs(tmp_vsimem, srs, "EPSG:25832")


###############################################################################


def test_ogr_mitab_write_etrs89_from_custom_wkt_no_geogcs_code(tmp_vsimem):

    srs = osr.SpatialReference()
    srs.ImportFromWkt("""PROJCS["ETRS89 / UTM zone 32N",
        GEOGCS["ETRS89",
            DATUM["European_Terrestrial_Reference_System_1989",
                SPHEROID["GRS 1980",6378137,298.257222101,
                    AUTHORITY["EPSG","7019"]],
                AUTHORITY["EPSG","6258"]],
            PRIMEM["Greenwich",0,
                AUTHORITY["EPSG","8901"]],
            UNIT["degree",0.0174532925199433,
                AUTHORITY["EPSG","9122"]]],
        PROJECTION["Transverse_Mercator"],
        PARAMETER["latitude_of_origin",0],
        PARAMETER["central_meridian",9],
        PARAMETER["scale_factor",0.9996],
        PARAMETER["false_easting",500000],
        PARAMETER["false_northing",0],
        UNIT["metre",1,
            AUTHORITY["EPSG","9001"]],
        AXIS["Easting",EAST],
        AXIS["Northing",NORTH]]""")
    _test_srs(tmp_vsimem, srs, "EPSG:25832")


###############################################################################


def test_ogr_mitab_write_estonia_1977(tmp_vsimem):

    srs = osr.SpatialReference()
    srs.ImportFromEPSG(3301)
    srs.SetAxisMappingStrategy(osr.OAMS_TRADITIONAL_GIS_ORDER)
    _test_srs(tmp_vsimem, srs, "EPSG:3301")


###############################################################################
# Test writing point with LABEL style string


def test_ogr_mitab_point_label(tmp_vsimem):

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(
        tmp_vsimem / "test_ogr_mitab_point_label.tab"
    )
    lyr = ds.CreateLayer("test")
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(1 2)"))
    f.SetStyleString(
        'LABEL(t:"my text",a:2,s:1.5g,c:#123456,b:#234567,o:#234567,bo:1,it:1,un:1,p:2,f:"My Font")'
    )
    lyr.CreateFeature(f)
    ds = None

    ds = ogr.Open(tmp_vsimem / "test_ogr_mitab_point_label.tab")
    lyr = ds.GetLayer(0)
    f = lyr.GetNextFeature()
    assert (
        f.GetStyleString()
        == 'LABEL(t:"my text",a:2.000000,s:1.490400g,c:#123456,b:#234567,o:#234567,bo:1,it:1,un:1,p:2,f:"My Font")'
    )
    assert f.GetGeometryRef().GetX(0) == pytest.approx(1, 1e-2)
    assert f.GetGeometryRef().GetY(0) == pytest.approx(2, 1e-2)
    ds = None


###############################################################################


def test_ogr_mitab_write_epsg_3125_philippine_reference_system_1992(tmp_vsimem):

    _test_srs(tmp_vsimem, "EPSG:3125")


###############################################################################


def test_ogr_mitab_read_read_extended_transverse_mercator():

    ds = ogr.Open("data/mitab/proj_34.mif")
    lyr = ds.GetLayer(0)
    ref_srs = lyr.GetSpatialRef()
    assert ref_srs.ExportToProj4() == "+proj=utm +zone=1 +datum=WGS84 +units=m +no_defs"
    ds = None


###############################################################################


@pytest.mark.parametrize("ext", ["mif", "tab"])
def test_ogr_mitab_read_write_hotine_oblique_mercator_with_rectified_grid_angle(
    tmp_vsimem, ext
):

    ds = ogr.Open("data/mitab/proj_35.mif")
    lyr = ds.GetLayer(0)
    ref_srs = lyr.GetSpatialRef()
    assert (
        ref_srs.ExportToProj4()
        == "+proj=omerc +no_uoff +lat_0=4 +lonc=102.25 +alpha=323.025796466667 +gamma=323.130102361111 +k=0.99984 +x_0=804671 +y_0=123456 +ellps=evrst69 +units=m +no_defs"
    )
    ds = None

    filename = (
        tmp_vsimem
        / f"test_ogr_mitab_read_write_hotine_oblique_mercator_with_rectified_grid_angle.{ext}"
    )
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("test", srs=ref_srs, geom_type=ogr.wkbPoint)
    lyr.CreateField(ogr.FieldDefn("foo"))
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometry(ogr.CreateGeometryFromWkt("POINT(0 0)"))
    lyr.CreateFeature(f)
    f = None
    ds = None

    ds = ogr.Open(filename)
    lyr = ds.GetLayer(0)
    got_srs = lyr.GetSpatialRef()
    assert got_srs.ExportToProj4() == ref_srs.ExportToProj4()
    ds = None


###############################################################################
# Test LABEL without text


def test_ogr_mitab_label_without_text(tmp_vsimem):

    filename = tmp_vsimem / "test_ogr_mitab_label_without_text.tab"
    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("label")
    lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
    f = ogr.Feature(lyr.GetLayerDefn())
    f.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT(1 2)"))
    f.SetStyleString("LABEL(f:DejaVu Sans,s:0.705557,c:#FF0000FF,b:#000000FF)")
    lyr.CreateFeature(f)
    ds = None


###############################################################################
# Test fix for https://github.com/OSGeo/gdal/issues/7715


@pytest.mark.parametrize("ext", ["tab", "mif"])
def test_ogr_mitab_write_LCC_2SP_non_metre_unit(tmp_vsimem, ext):

    _test_srs(tmp_vsimem, "EPSG:2277", ext=ext)  # "NAD83 / Texas Central (ftUS)"


###############################################################################


def test_ogr_mitab_alter_field_defn_integer_width_4(tmp_vsimem):

    filename = str(tmp_vsimem / "foo.tab")

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("foo")
    fld_defn = ogr.FieldDefn("int_field", ogr.OFTInteger)
    fld_defn.SetWidth(5)
    lyr.CreateField(fld_defn)

    # Changing field defn while no feature has been written is OK
    idx = lyr.GetLayerDefn().GetFieldIndex("int_field")

    new_fld_defn = ogr.FieldDefn("real_field", ogr.OFTReal)
    new_fld_defn.SetWidth(15)
    new_fld_defn.SetPrecision(6)
    assert lyr.AlterFieldDefn(idx, new_fld_defn, ogr.ALTER_ALL_FLAG) == ogr.OGRERR_NONE
    fld_defn = lyr.GetLayerDefn().GetFieldDefn(idx)
    assert fld_defn.GetType() == ogr.OFTReal
    assert fld_defn.GetWidth() == 15
    assert fld_defn.GetPrecision() == 6

    new_fld_defn = ogr.FieldDefn("real_field", ogr.OFTReal)
    new_fld_defn.SetWidth(30)
    new_fld_defn.SetPrecision(6)
    assert lyr.AlterFieldDefn(idx, new_fld_defn, ogr.ALTER_ALL_FLAG) == ogr.OGRERR_NONE
    fld_defn = lyr.GetLayerDefn().GetFieldDefn(idx)
    assert fld_defn.GetType() == ogr.OFTReal
    assert fld_defn.GetWidth() == 20
    assert fld_defn.GetPrecision() == 6

    new_fld_defn = ogr.FieldDefn("int_field", ogr.OFTInteger)
    # Use 4 as this is also sizeof(int32) and there was a confusion before
    # the fix linked with that test between decimal width and binary width.
    new_fld_defn.SetWidth(4)
    assert lyr.AlterFieldDefn(idx, new_fld_defn, ogr.ALTER_ALL_FLAG) == ogr.OGRERR_NONE
    fld_defn = lyr.GetLayerDefn().GetFieldDefn(idx)
    assert fld_defn.GetType() == ogr.OFTInteger
    assert fld_defn.GetWidth() == 4

    f = ogr.Feature(lyr.GetLayerDefn())
    f["int_field"] = 1234
    lyr.CreateFeature(f)
    f = None

    new_fld_defn = ogr.FieldDefn("int_field", ogr.OFTInteger64)
    with gdal.quiet_errors():
        assert (
            lyr.AlterFieldDefn(idx, new_fld_defn, ogr.ALTER_ALL_FLAG) != ogr.OGRERR_NONE
        )
    fld_defn = lyr.GetLayerDefn().GetFieldDefn(idx)
    assert fld_defn.GetType() == ogr.OFTInteger
    assert fld_defn.GetWidth() == 4

    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    idx = lyr.GetLayerDefn().GetFieldIndex("int_field")
    fld_defn = lyr.GetLayerDefn().GetFieldDefn(idx)
    assert fld_defn.GetWidth() == 4
    # We don't change anything actually
    assert lyr.AlterFieldDefn(idx, fld_defn, ogr.ALTER_ALL_FLAG) == ogr.OGRERR_NONE
    fld_defn = lyr.GetLayerDefn().GetFieldDefn(idx)
    assert fld_defn.GetType() == ogr.OFTInteger
    assert fld_defn.GetWidth() == 4
    f = lyr.GetNextFeature()
    assert f["int_field"] == 1234


###############################################################################


def test_ogr_mitab_alter_field_defn_to_string(tmp_vsimem):

    filename = str(tmp_vsimem / "foo.tab")

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(filename)
    lyr = ds.CreateLayer("foo")
    fld_defn = ogr.FieldDefn("int_field", ogr.OFTInteger)
    fld_defn.SetWidth(5)
    lyr.CreateField(fld_defn)
    f = ogr.Feature(lyr.GetLayerDefn())
    f["int_field"] = 1234
    lyr.CreateFeature(f)
    f = None
    ds = None

    ds = ogr.Open(filename, update=1)
    lyr = ds.GetLayer(0)
    idx = lyr.GetLayerDefn().GetFieldIndex("int_field")
    new_fld_defn = ogr.FieldDefn("str_field", ogr.OFTString)
    assert (
        lyr.AlterFieldDefn(idx, new_fld_defn, ogr.ALTER_NAME_FLAG | ogr.ALTER_TYPE_FLAG)
        == ogr.OGRERR_NONE
    )
    fld_defn = lyr.GetLayerDefn().GetFieldDefn(idx)
    assert fld_defn.GetType() == ogr.OFTString
    assert fld_defn.GetWidth() == 254
    f = lyr.GetNextFeature()
    assert f["str_field"] == "1234"


###############################################################################


@gdaltest.enable_exceptions()
def test_ogr_mitab_read_dbf_with_delete_column():

    with ogr.Open("data/mitab/tab_with_dbf_with_delete_column.tab") as ds:
        lyr = ds.GetLayer(0)
        assert lyr.GetLayerDefn().GetFieldCount() == 2
        f = lyr.GetNextFeature()
        assert f["id"] == 1
        assert f["str"] == "foo"


###############################################################################


@gdaltest.enable_exceptions()
def test_ogr_mitab_creation_illegal_layer_name(tmp_vsimem):

    ds = ogr.GetDriverByName("MapInfo File").CreateDataSource(tmp_vsimem / "out")
    with pytest.raises(Exception, match="Illegal character"):
        ds.CreateLayer("illegal/with/slash")


###############################################################################


@gdaltest.enable_exceptions()
def test_ogr_mitab_mif_linestring_one_point(tmp_vsimem):

    with gdal.GetDriverByName("MapInfo File").CreateVector(
        tmp_vsimem / "out.mif"
    ) as ds:
        lyr = ds.CreateLayer("out")
        lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
        f = ogr.Feature(lyr.GetLayerDefn())
        f.SetGeometry(ogr.CreateGeometryFromWkt("LINESTRING (1 2)"))
        lyr.CreateFeature(f)

    with gdal.VSIFile(tmp_vsimem / "out.mif", "rb") as f:
        data = f.read()

    assert (
        data
        == b'Version 300\nCharset "Neutral"\nDelimiter ","\nColumns 1\n  ID Integer\nData\n\nPline 1\n1 2\n    Pen (1,2,0)\n'
    )

    with ogr.Open(tmp_vsimem / "out.mif") as ds:
        lyr = ds.GetLayer(0)
        f = lyr.GetNextFeature()
        assert f.GetGeometryRef().ExportToWkt() == "LINESTRING (1 2)"


###############################################################################


@gdaltest.enable_exceptions()
def test_ogr_mitab_mif_multilinestring_one_point(tmp_vsimem):

    with gdal.GetDriverByName("MapInfo File").CreateVector(
        tmp_vsimem / "out.mif"
    ) as ds:
        lyr = ds.CreateLayer("out")
        lyr.CreateField(ogr.FieldDefn("ID", ogr.OFTInteger))
        f = ogr.Feature(lyr.GetLayerDefn())
        f.SetGeometry(ogr.CreateGeometryFromWkt("MULTILINESTRING ((1 2))"))
        lyr.CreateFeature(f)

    with gdal.VSIFile(tmp_vsimem / "out.mif", "rb") as f:
        data = f.read()

    assert (
        data
        == b'Version 300\nCharset "Neutral"\nDelimiter ","\nColumns 1\n  ID Integer\nData\n\nPLINE MULTIPLE 1\n  1\n1 2\n    Pen (1,2,0)\n'
    )

    with ogr.Open(tmp_vsimem / "out.mif") as ds:
        lyr = ds.GetLayer(0)
        f = lyr.GetNextFeature()
        assert f.GetGeometryRef().ExportToWkt() == "MULTILINESTRING ((1 2))"


###############################################################################


@gdaltest.enable_exceptions()
def test_ogr_mitab_used_layer_creation_option_instead_of_creation_option(tmp_vsimem):

    with gdal.GetDriverByName("MapInfo File").CreateVector(
        tmp_vsimem / "out.mif"
    ) as ds:
        with gdaltest.error_raised(
            gdal.CE_Warning, match="but a creation option of that name exists"
        ):
            lyr = ds.CreateLayer("out", options=["FORMAT=TAB"])
            lyr.CreateField(ogr.FieldDefn("x"))


###############################################################################


@gdaltest.disable_exceptions()
def test_ogr_mitab_gh_14529(tmp_vsimem):

    with gdal.quiet_errors():
        with ogr.Open("data/mitab/poc_14529") as ds:
            for lyr in ds:
                for f in lyr:
                    pass


###############################################################################
# Check that field names in the .dat header are zero-padded to 11 bytes,
# rather than leaving uninitialized memory after the terminating nul.


@gdaltest.enable_exceptions()
def test_ogr_mitab_dat_field_names_zero_padded(tmp_vsimem):

    filename = tmp_vsimem / "field_name_padding.tab"

    with gdal.GetDriverByName("MapInfo File").CreateVector(filename) as ds:
        lyr = ds.CreateLayer("field_name_padding")
        # A one-character name leaves 9 padding bytes after its nul,
        # so it is the least likely to pass by luck.
        lyr.CreateField(ogr.FieldDefn("name", ogr.OFTString))
        lyr.CreateField(ogr.FieldDefn("x", ogr.OFTString))
    # The dataset is closed here, so the .dat header has been flushed.

    with gdal.VSIFile(filename.with_suffix(".dat"), "rb") as f:
        data = f.read()

    for i, name in enumerate((b"name", b"x")):
        got = data[32 + 32 * i : 43 + 32 * i]
        expected = name.ljust(11, b"\x00")
        assert got == expected, f"field {i}: got {got!r}, expected {expected!r}"
