#!/usr/bin/env pytest
# -*- coding: utf-8 -*-
###############################################################################
# Project:  GDAL/OGR Test Suite
# Purpose:  'gdal vector select' testing
# Author:   Even Rouault <even dot rouault @ spatialys.com>
#
###############################################################################
# Copyright (c) 2025, Even Rouault <even dot rouault at spatialys.com>
#
# SPDX-License-Identifier: MIT
###############################################################################

import gdaltest
import pytest

from osgeo import gdal, ogr


def get_select_alg():
    return gdal.GetGlobalAlgorithmRegistry()["vector"]["select"]


@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_fields(use_deprecated_fields):

    select_alg = get_select_alg()
    if use_deprecated_fields:
        select_alg["fields"] = ["EAS_ID", "_ogr_geometry_"]
    else:
        select_alg["field"] = "EAS_ID"
        select_alg["geometry-field"] = "_ogr_geometry_"
    assert select_alg.ParseCommandLineArguments(
        [
            "--of=stream",
            "../ogr/data/poly.shp",
            "streamed_output",
        ]
    )
    assert select_alg.Run()

    ds = select_alg.GetArg("output").Get().GetDataset()

    lyr = ds.GetLayer(0)
    assert lyr.GetLayerDefn().GetFieldCount() == 1
    assert lyr.GetLayerDefn().GetGeomFieldCount() == 1
    assert lyr.GetFeatureCount() == 10
    f = lyr.GetNextFeature()
    assert f["EAS_ID"] == 168
    assert f.GetGeometryRef() is not None
    lyr.ResetReading()
    assert len([f for f in lyr]) == 10
    f = lyr.GetFeature(0)
    assert f["EAS_ID"] == 168
    with pytest.raises(Exception):
        lyr.GetFeature(10)
    assert lyr.TestCapability(ogr.OLCFastFeatureCount) == 1
    assert lyr.TestCapability(ogr.OLCRandomWrite) == 0
    assert lyr.GetExtent() == (478315.53125, 481645.3125, 4762880.5, 4765610.5)
    assert lyr.GetExtent(0) == (478315.53125, 481645.3125, 4762880.5, 4765610.5)
    assert lyr.GetExtent3D() == (
        478315.53125,
        481645.3125,
        4762880.5,
        4765610.5,
        float("inf"),
        float("-inf"),
    )

    # Test attribute select on result layer
    lyr.SetAttributeFilter("EAS_ID = 170")
    lyr.ResetReading()
    f = lyr.GetNextFeature()
    assert f["EAS_ID"] == 170
    assert lyr.GetNextFeature() is None
    assert lyr.TestCapability(ogr.OLCFastFeatureCount) == 0
    assert lyr.GetFeatureCount() == 1
    lyr.SetAttributeFilter(None)

    # Test spatial select on result layer
    lyr.SetSpatialFilterRect(-1, -1, -1, -1)
    lyr.ResetReading()
    assert lyr.GetNextFeature() is None
    assert lyr.TestCapability(ogr.OLCFastFeatureCount) == 0
    assert lyr.GetFeatureCount() == 0
    lyr.SetSpatialFilter(None)


def test_gdalalg_vector_select_geom():

    alg = get_select_alg()

    alg["geometry"] = True
    alg["input"] = "../ogr/data/poly.shp"
    alg["output-format"] = "stream"

    assert alg.Run()

    dst_ds = alg.Output()
    dst_lyr = dst_ds.GetLayer(0)
    assert dst_lyr.GetLayerDefn().GetFieldCount() == 0

    f = dst_lyr.GetNextFeature()
    assert f.GetGeometryRef() is not None


def test_gdalalg_vector_select_named_geom():

    alg = get_select_alg()

    src_ds = gdal.GetDriverByName("MEM").CreateVector("")
    src_lyr = src_ds.CreateLayer("lyr", geom_type=ogr.wkbNone, options=["FID=my_fid"])
    src_lyr.CreateGeomField(ogr.GeomFieldDefn("custom_geom", ogr.wkbLineString))
    f = ogr.Feature(src_lyr.GetLayerDefn())
    f.SetFID(100)
    f.SetGeometry(ogr.CreateGeometryFromWkt("LINESTRING (0 0, 1 1)"))
    src_lyr.CreateFeature(f)

    alg["geometry"] = True
    alg["input"] = src_ds
    alg["output-format"] = "stream"

    assert alg.Run()

    dst_ds = alg.Output()
    dst_lyr = dst_ds.GetLayer(0)
    assert dst_lyr.GetFIDColumn() == "my_fid"

    f = dst_lyr.GetNextFeature()
    assert f.GetFID() == 100
    assert f.GetGeometryRef() is not None
    assert dst_lyr.GetLayerDefn().GetGeomFieldDefn(0).GetName() == "custom_geom"


def test_gdalalg_vector_select_no_fields_or_geom():

    alg = get_select_alg()

    alg["input"] = "../ogr/data/poly.shp"
    alg["output-format"] = "stream"

    with pytest.raises(
        Exception, match="Must specify --field, --geometry-field and/or --geometry"
    ):
        alg.Run()


@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_fields_geom_named(tmp_vsimem, use_deprecated_fields):

    src_ds = gdal.GetDriverByName("MEM").Create("", 0, 0, 0, gdal.GDT_Unknown)
    src_lyr = src_ds.CreateLayer("test", geom_type=ogr.wkbNone, srs=None)
    src_lyr.CreateGeomField(ogr.GeomFieldDefn("geom_field"))
    src_lyr.CreateGeomField(ogr.GeomFieldDefn("geom_field2"))
    out_filename = str(tmp_vsimem / "out.shp")

    select_alg = get_select_alg()
    select_alg["input"] = src_ds
    select_alg["output"] = out_filename
    select_alg["fields" if use_deprecated_fields else "geometry-field"] = [
        "geom_field2"
    ]
    assert select_alg.ParseCommandLineArguments(["--of", "MEM"])
    assert select_alg.Run()

    ds = select_alg["output"].GetDataset()
    lyr = ds.GetLayer(0)
    assert lyr.GetLayerDefn().GetGeomFieldCount() == 1
    assert lyr.GetLayerDefn().GetGeomFieldDefn(0).GetName() == "geom_field2"


@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_fields_non_existing(tmp_vsimem, use_deprecated_fields):

    out_filename = str(tmp_vsimem / "out.shp")

    select_alg = get_select_alg()
    select_alg["fields" if use_deprecated_fields else "field"] = [
        "EAS_ID",
        "i_do_not_exist",
    ]
    with pytest.raises(
        Exception,
        match="Field 'i_do_not_exist' does not exist in layer 'poly'. You may specify --ignore-missing-fields to skip it",
    ):
        select_alg.ParseRunAndFinalize(["../ogr/data/poly.shp", out_filename])


@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_fields_non_existing_ignore_missing_fields(
    tmp_vsimem, use_deprecated_fields
):

    out_filename = str(tmp_vsimem / "out.shp")

    select_alg = get_select_alg()
    select_alg["fields" if use_deprecated_fields else "geometry-field"] = [
        "EAS_ID",
        "_ogr_geometry_",
        "i_do_not_exist",
    ]
    with gdaltest.error_handler():
        assert select_alg.ParseRunAndFinalize(
            [
                "--ignore-missing-fields",
                "../ogr/data/poly.shp",
                out_filename,
            ]
        )

    with gdal.Open(out_filename) as ds:
        lyr = ds.GetLayer(0)
        assert lyr.GetLayerDefn().GetFieldCount() == 1
        assert lyr.GetLayerDefn().GetGeomFieldCount() == 1


@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_fields_exclude(tmp_vsimem, use_deprecated_fields):

    out_filename = str(tmp_vsimem / "out.shp")

    select_alg = get_select_alg()
    select_alg["fields" if use_deprecated_fields else "field"] = [
        "EAS_ID",
        "i_do_not_exist",
    ]
    assert select_alg.ParseRunAndFinalize(
        [
            "--exclude",
            "../ogr/data/poly.shp",
            out_filename,
        ]
    )

    with gdal.Open(out_filename) as ds:
        lyr = ds.GetLayer(0)
        lyr_defn = lyr.GetLayerDefn()
        assert [
            lyr_defn.GetFieldDefn(i).GetName() for i in range(lyr_defn.GetFieldCount())
        ] == ["AREA", "PRFEDEA"]
        assert lyr_defn.GetGeomFieldCount() == 1


@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_fields_exclude_ogr_geometry(
    tmp_vsimem, use_deprecated_fields
):

    out_filename = str(tmp_vsimem / "out.dbf")

    select_alg = get_select_alg()
    select_alg["fields" if use_deprecated_fields else "geometry-field"] = [
        "_ogr_geometry_"
    ]
    assert select_alg.ParseRunAndFinalize(
        ["--exclude", "../ogr/data/poly.shp", out_filename]
    )

    with gdal.Open(out_filename) as ds:
        lyr = ds.GetLayer(0)
        lyr_defn = lyr.GetLayerDefn()
        assert [
            lyr_defn.GetFieldDefn(i).GetName() for i in range(lyr_defn.GetFieldCount())
        ] == ["AREA", "EAS_ID", "PRFEDEA"]
        assert lyr_defn.GetGeomFieldCount() == 0


@pytest.mark.require_driver("GPKG")
@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_fields_exclude_name_geom_fields(
    tmp_vsimem, use_deprecated_fields
):

    tmp_filename = str(tmp_vsimem / "tmp.gpkg")
    out_filename = str(tmp_vsimem / "out.dbf")

    gdal.VectorTranslate(tmp_filename, "../ogr/data/poly.shp")

    select_alg = get_select_alg()
    select_alg["fields" if use_deprecated_fields else "geometry-field"] = ["geom"]
    assert select_alg.ParseRunAndFinalize(["--exclude", tmp_filename, out_filename])

    with gdal.Open(out_filename) as ds:
        lyr = ds.GetLayer(0)
        lyr_defn = lyr.GetLayerDefn()
        assert [
            lyr_defn.GetFieldDefn(i).GetName() for i in range(lyr_defn.GetFieldCount())
        ] == ["AREA", "EAS_ID", "PRFEDEA"]
        assert lyr_defn.GetGeomFieldCount() == 0


@pytest.mark.require_driver("GPKG")
@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_fields_exclude_name_geom_fields_not_excluded(
    tmp_vsimem, use_deprecated_fields
):

    tmp_filename = str(tmp_vsimem / "tmp.gpkg")
    out_filename = str(tmp_vsimem / "out.dbf")

    gdal.VectorTranslate(tmp_filename, "../ogr/data/poly.shp")

    select_alg = get_select_alg()
    if use_deprecated_fields:
        select_alg["fields"] = "i_do_not_exist"
    else:
        select_alg["field"] = "i_do_not_exist"
        select_alg["geometry-field"] = "i_do_not_exist"
    assert select_alg.ParseRunAndFinalize(["--exclude", tmp_filename, out_filename])

    with gdal.Open(out_filename) as ds:
        lyr = ds.GetLayer(0)
        lyr_defn = lyr.GetLayerDefn()
        assert [
            lyr_defn.GetFieldDefn(i).GetName() for i in range(lyr_defn.GetFieldCount())
        ] == ["AREA", "EAS_ID", "PRFEDEA"]
        assert lyr_defn.GetGeomFieldCount() == 1


@pytest.mark.parametrize("use_deprecated_fields", [True, False])
def test_gdalalg_vector_select_active_layer(use_deprecated_fields):

    src_ds = gdal.GetDriverByName("MEM").Create("", 0, 0, 0, gdal.GDT_Unknown)
    src_lyr = src_ds.CreateLayer("the_layer")
    src_lyr.CreateField(ogr.FieldDefn("a"))
    src_lyr.CreateField(ogr.FieldDefn("b"))
    src_lyr.CreateField(ogr.FieldDefn("c"))

    src_lyr = src_ds.CreateLayer("other_layer")
    src_lyr.CreateField(ogr.FieldDefn("b"))
    src_lyr.CreateField(ogr.FieldDefn("c"))

    select_alg = get_select_alg()
    select_alg["input"] = src_ds
    select_alg["active-layer"] = "the_layer"

    select_alg["fields" if use_deprecated_fields else "field"] = "b"
    assert select_alg.ParseCommandLineArguments(
        ["--of", "MEM", "--output", "memory_ds"]
    )
    assert select_alg.Run()

    out_ds = select_alg["output"].GetDataset()
    out_lyr = out_ds.GetLayer(0)
    assert out_lyr.GetLayerDefn().GetFieldCount() == 1

    out_lyr = out_ds.GetLayer(1)
    assert out_lyr.GetLayerDefn().GetFieldCount() == 2


def test_gdalalg_vector_select_pipeline_output_layer():

    with gdal.alg.vector.pipeline(
        pipeline="read ../ogr/data/poly.shp ! select --output-layer foo --fields EAS_ID"
    ) as alg:
        ds = alg.Output()
        lyr = ds.GetLayer(0)
        assert lyr.GetDescription() == "foo"
        assert lyr.GetLayerDefn().GetName() == "foo"


def test_gdalalg_vector_select_pipeline_output_layer_multiple_input_layers():

    src_ds = gdal.GetDriverByName("MEM").Create("", 0, 0, 0, gdal.GDT_Unknown)
    src_ds.CreateLayer("a").CreateField(ogr.FieldDefn("x"))
    src_ds.CreateLayer("b")

    with pytest.raises(
        Exception,
        match="Argument 'output-layer' cannot be used when the input dataset has multiple layers, unless argument 'active-layer' is specified",
    ):
        gdal.alg.vector.pipeline(
            input=src_ds, pipeline="read ! select --output-layer foo --fields x"
        )

    with gdal.alg.vector.pipeline(
        input=src_ds,
        pipeline="read ! select --active-layer a --output-layer foo --fields x",
    ) as alg:
        ds = alg.Output()
        lyr = ds.GetLayer(0)
        assert lyr.GetDescription() == "foo"
        assert lyr.GetLayerDefn().GetName() == "foo"

        lyr = ds.GetLayer(1)
        assert lyr.GetDescription() == "b"
        assert lyr.GetLayerDefn().GetName() == "b"


@pytest.mark.require_driver("OSM")
def test_gdalalg_vector_select_pipeline_layer_interleaved(tmp_vsimem):

    with gdal.alg.vector.pipeline(
        input="../ogr/data/osm/test.pbf",
        pipeline='read --layer lines  ! select --fields osm_id,highway,_ogr_geometry_ ! filter --where "highway IS NOT NULL" ! write --format=MEM --output=""',
    ) as alg:
        ds = alg.Output()
        lyr = ds.GetLayer(0)
        assert lyr.GetFeatureCount() == 1
        f = lyr.GetNextFeature()
        assert f["osm_id"] == "1"
        assert f["highway"] == "motorway"


def test_gdalalg_vector_select_multiple_geometries():

    src_ds = gdal.GetDriverByName("MEM").CreateVector("")
    src_lyr = src_ds.CreateLayer("test", geom_type=ogr.wkbNone)
    src_lyr.CreateGeomField(ogr.GeomFieldDefn("geom_a"))
    src_lyr.CreateGeomField(ogr.GeomFieldDefn("geom_b"))
    f = ogr.Feature(src_lyr.GetLayerDefn())
    f["geom_a"] = ogr.CreateGeometryFromWkt("POINT (0 1)")
    f["geom_b"] = ogr.CreateGeometryFromWkt("POINT (2 3)")
    src_lyr.CreateFeature(f)

    with gdal.alg.vector.select(
        input=src_ds, output="", output_format="MEM", fields="geom_b"
    ) as alg:
        ds = alg.Output()
        lyr = ds.GetLayer(0)
        assert lyr.GetLayerDefn().GetGeomFieldCount() == 1
        assert lyr.GetLayerDefn().GetGeomFieldDefn(0).GetName() == "geom_b"
        f = lyr.GetNextFeature()
        assert f.GetGeometryRef().ExportToWkt() == "POINT (2 3)"

    with gdal.alg.vector.select(
        input=src_ds, output="", output_format="MEM", fields="geom_a", exclude=True
    ) as alg:
        ds = alg.Output()
        lyr = ds.GetLayer(0)
        assert lyr.GetLayerDefn().GetGeomFieldCount() == 1
        assert lyr.GetLayerDefn().GetGeomFieldDefn(0).GetName() == "geom_b"
        f = lyr.GetNextFeature()
        assert f.GetGeometryRef().ExportToWkt() == "POINT (2 3)"
