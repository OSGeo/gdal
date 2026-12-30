# coding: utf-8
import glob
import os
import sys
import tempfile
from pathlib import Path

import pytest

from osgeo import gdal, ogr, osr

# Explicitly enable exceptions since autotest/ now assumes them to be
# enabled
gdal.UseExceptions()

# Put the pymod dir on the path, so modules can `import gdaltest`
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "pymod"))

# put the autotest dir on the path too. This lets us import all test modules
sys.path.insert(1, os.path.dirname(__file__))

from ogr.ogr_mssqlspatial import (  # noqa
    mssql_ds,
)

# import fixtures that need to be used outside the test module where they were defined
from ogr.ogr_pg import (  # noqa
    pg_autotest_ds,
    pg_ds,
    pg_has_postgis,
    pg_postgis_version,
    use_postgis,
)

# These files may be non-importable, and don't contain tests anyway.
# So we skip searching them during test collection.
collect_ignore = [
    "kml_generate_test_files.py",
    "gdrivers/netcdf_cfchecks.py",
    "gdrivers/generate_bag.py",
    "gdrivers/generate_fits.py",
]
collect_ignore_glob = ["pymod/*.py"]

if "APPLY_LOCALE" in os.environ:
    import locale

    locale.setlocale(locale.LC_ALL, "")


def setup_proj_search_paths():

    from osgeo import osr

    proj_grids_path = os.path.join(os.path.dirname(__file__), "proj_grids")
    assert os.path.exists(proj_grids_path)

    proj_db_tmpdir = os.path.join(
        tempfile.gettempdir(), "gdaltest", "gcore", "tmp", "proj_db_tmpdir"
    )
    proj_db_tmpdir_filename = os.path.join(proj_db_tmpdir, "proj.db")
    src_proj_db_filename = None
    for path in osr.GetPROJSearchPaths():
        if os.path.exists(os.path.join(path, "proj.db")):
            src_proj_db_filename = os.path.join(path, "proj.db")
            break

    if src_proj_db_filename is None:
        print("Cannot find source proj.db")
        sys.exit(1)

    if (
        not os.path.exists(proj_db_tmpdir_filename)
        or os.stat(proj_db_tmpdir_filename).st_mtime
        < os.stat(src_proj_db_filename).st_mtime
        or os.stat(proj_db_tmpdir_filename).st_size
        != os.stat(src_proj_db_filename).st_size
    ):
        import shutil

        from filelock import FileLock

        # We need to do the copy of proj.db from its source directory to
        # gcore/tmp/proj_db_tmpdir under a lock to prevent pytest invocations
        # run concurrently to overwrite in parallel, leading to PROJ being
        # confused by the file being overwritten after opening, whereas PROJ
        # assumes it to be immutable.
        lock = FileLock(proj_db_tmpdir + ".lock")
        with lock:
            if (
                not os.path.exists(proj_db_tmpdir_filename)
                or os.stat(proj_db_tmpdir_filename).st_mtime
                < os.stat(src_proj_db_filename).st_mtime
                or os.stat(proj_db_tmpdir_filename).st_size
                != os.stat(src_proj_db_filename).st_size
            ):
                print("Copying %s to %s" % (src_proj_db_filename, proj_db_tmpdir))
                if not os.path.exists(proj_db_tmpdir):
                    os.mkdir(proj_db_tmpdir, 0o755)
                shutil.copy(src_proj_db_filename, proj_db_tmpdir)

    assert os.path.exists(proj_db_tmpdir_filename)
    osr.SetPROJSearchPaths([proj_db_tmpdir, proj_grids_path])


setup_proj_search_paths()


@pytest.fixture(scope="module", autouse=True)
def chdir_to_test_file(request):
    """
    Changes to the same directory as the test file.
    Also puts that directory at the start of sys.path,
    so that imports of other files in the same directory are easy.

    Tests have grown to expect this.

    NOTE: This happens when the test is *run*, not during collection.
    So test modules must not rely on it at module level.
    """
    old = os.getcwd()

    new_cwd = os.path.dirname(request.module.__file__)
    os.chdir(new_cwd)
    sys.path.insert(0, new_cwd)
    yield
    if sys.path and sys.path[0] == new_cwd:
        sys.path.pop(0)
    os.chdir(old)


def _list_files(root_dir, include_dir=True):

    res = set()
    for filename in glob.glob(root_dir + "/**", recursive=True):
        if (
            "/tmp" not in filename
            and "\\tmp" not in filename
            and "__pycache__" not in filename
            and (include_dir or not os.path.isdir(filename))
        ):
            res.add(
                frozenset(
                    {"filename": filename, "mtime": os.stat(filename).st_mtime}.items()
                )
            )

    return res


def _get_check_no_unintended_files():
    check_no_unintended_files = gdal.GetConfigOption(
        "CHECK_NO_UNINTENDED_FILES", "SESSION"
    )
    assert check_no_unintended_files in ("NO", "SESSION", "FULL", "PARTIAL")
    return check_no_unintended_files


@pytest.fixture(autouse=True, scope="session")
def check_no_unintended_files_session(request):
    """Detect if any test generates, modifies or deletes files in autotest/"""

    check_no_unintended_files = _get_check_no_unintended_files()
    if check_no_unintended_files != "SESSION":
        yield
        return

    root_dir = os.path.dirname(Path(__file__).resolve())
    files_before = _list_files(root_dir, include_dir=False)

    yield

    files_after = _list_files(root_dir, include_dir=False)
    if files_before != files_after:
        sym_diff = files_before.symmetric_difference(files_after)
        assert False, f"Files {sym_diff} have been created/modified/deleted"


@pytest.fixture(autouse=True, scope="function")
def check_no_unintended_files_function(request):
    """Detect if each test generates, modifies or deletes files in autotest/"""

    check_no_unintended_files = _get_check_no_unintended_files()
    if check_no_unintended_files not in ("FULL", "PARTIAL"):
        yield
        return

    if check_no_unintended_files == "FULL":
        root_dir = os.path.dirname(Path(__file__).resolve())
    else:
        # If running tests from autotest/xxxxx, only check that subdirectory
        cur_dir = os.getcwd()
        while os.path.basename(os.path.dirname(cur_dir)) != "autotest":
            cur_dir = os.path.dirname(cur_dir)
        cur_subdir = os.path.basename(cur_dir)
        root_dir = os.path.join(os.path.dirname(Path(__file__).resolve()), cur_subdir)

    files_before = _list_files(root_dir)

    yield

    files_after = _list_files(root_dir)
    if files_before != files_after:
        sym_diff = files_before.symmetric_difference(files_after)
        assert False, f"Files {sym_diff} have been created/modified/deleted"


@pytest.hookimpl(wrapper=True)
def pytest_runtest_makereport(item, call):
    report = yield
    if (
        report.failed
        and call.excinfo is not None
        and call.when in ("setup", "call")
        and item.get_closest_marker("network") is not None
        and os.getenv("CI")
    ):
        import gdaltest

        if gdaltest.is_network_error(call.excinfo.value):
            report.outcome = "skipped"
            path, lineno, _ = item.reportinfo()
            report.longrepr = (str(path), lineno, f"Skipped: {str(call.excinfo.value)}")

    return report


# Drivers that are present even in builds with GDAL_BUILD_OPTIONAL_DRIVERS=OFF
# and OGR_BUILD_OPTIONAL_DRIVERS=OFF. Tests do not need to declare them.
NON_OPTIONAL_DRIVERS = {
    "COG",
    "ESRI Shapefile",
    "ESRIJSON",
    "GNMDatabase",
    "GNMFile",
    "GTiff",
    "GeoJSON",
    "GeoJSONSeq",
    "MEM",
    "TopoJSON",
    "VRT",
}

# Drivers that are always built together. Declaring one of them is enough.
DRIVER_FAMILIES = [
    {"BAG", "HDF5", "HDF5Image", "S102", "S104", "S111"},
    {"BIGGIF", "GIF"},
    {"ECW", "JP2ECW"},
    {"HDF4", "HDF4Image"},
]

# Drivers that cannot be built without others, cf. gdal_dependent_format() and
# ogr_dependent_driver() in the CMake files. Declaring the former is enough.
DRIVER_DEPENDENCIES = {
    "AIG": {"AVCBin", "AVCE00"},
    "AmigoCloud": {"PGDUMP"},
    "Carto": {"PGDUMP"},
    "GMLAS": {"PGDUMP"},
    "GPKG": {"SQLite"},
    "GTFS": {"CSV"},
    "Icechunk": {"Zarr"},
    "MBTiles": {"GPKG", "MVT", "SQLite"},
    "NAS": {"GML"},
    "OSM": {"SQLite"},
    "PMTiles": {"MVT"},
    "PostgreSQL": {"PGDUMP"},
}


def _get_drivers():
    return [gdal.GetDriver(i) for i in range(gdal.GetDriverCount())]


@pytest.hookimpl(wrapper=True, tryfirst=True)
def pytest_runtest_call(item):
    """With --hide-undeclared-drivers, unregister the optional drivers that the
    test does not declare, so that it fails if it uses one of them. Fixtures
    see all drivers, because other tests may share what they set up."""

    if not item.config.getoption("--hide-undeclared-drivers") or (
        item.get_closest_marker("uses_any_driver")
    ):
        return (yield)

    visible = {mark.args[0] for mark in item.iter_markers("require_driver")}
    visible |= {mark.args[0] for mark in item.iter_markers("require_creation_option")}
    for family in DRIVER_FAMILIES:
        if visible & family:
            visible |= family
    visible = {name.upper() for name in visible | NON_OPTIONAL_DRIVERS}
    for name, dependencies in DRIVER_DEPENDENCIES.items():
        if name.upper() in visible:
            visible |= {dependency.upper() for dependency in dependencies}

    drivers = _get_drivers()
    for driver in drivers:
        if driver.ShortName.upper() not in visible:
            driver.Deregister()
    try:
        return (yield)
    finally:
        # Register all of them again, in the original order, and keep those that
        # the test itself may have registered
        names = {driver.ShortName for driver in drivers}
        for driver in _get_drivers():
            driver.Deregister()
            if driver.ShortName not in names:
                drivers.append(driver)
        for driver in drivers:
            driver.Register()


def pytest_collection_modifyitems(config, items):
    if config.getoption("--hide-undeclared-drivers"):
        # gdal.alg and the metadata of some drivers (e.g. GRIB) are determined on
        # first use, from the drivers present. Do it before any driver is hidden.
        dir(gdal.alg)
        for driver in _get_drivers():
            driver.GetMetadata()

    # skip test with @ptest.mark.require_run_on_demand when RUN_ON_DEMAND is not set
    skip_run_on_demand_not_set = pytest.mark.skip("RUN_ON_DEMAND not set")
    import gdaltest
    import ogrtest

    drivers_checked = {}
    # Note: when adding a new custom marker, document it in cmake/template/pytest.ini.in
    for item in items:
        for mark in item.iter_markers("require_driver"):
            driver_name = mark.args[0]
            if driver_name not in drivers_checked:
                driver = gdal.GetDriverByName(driver_name) or ogr.GetDriverByName(
                    driver_name
                )
                drivers_checked[driver_name] = bool(driver)
                if driver:
                    # Store the driver on gdaltest module so test functions can assume it's there.
                    setattr(gdaltest, "%s_drv" % driver_name.lower(), driver)
            if not drivers_checked[driver_name]:
                # skip tests with @pytest.mark.require_driver(name) when the driver isn't available
                item.add_marker(pytest.mark.skip(f"Driver {driver_name} not present"))
        if not gdal.GetConfigOption("RUN_ON_DEMAND"):
            for mark in item.iter_markers("require_run_on_demand"):
                item.add_marker(skip_run_on_demand_not_set)

        for mark in item.iter_markers("slow"):
            if not gdaltest.run_slow_tests():
                item.add_marker(pytest.mark.skip("GDAL_RUN_SLOW_TESTS not set"))

        for mark in item.iter_markers("require_creation_option"):

            driver, option = mark.args

            drv = gdal.GetDriverByName(driver)
            if drv is None:
                item.add_marker(
                    pytest.mark.skip(f"{driver} driver is not included in this build")
                )
            elif option not in drv.GetMetadata()["DMD_CREATIONOPTIONLIST"]:
                item.add_marker(
                    pytest.mark.skip(
                        f"{driver} creation option {option} not supported in this build"
                    )
                )

        for mark in item.iter_markers("require_geos"):
            if not ogrtest.have_geos():
                item.add_marker(pytest.mark.skip("GEOS not available"))

            required_version = (
                mark.args[0] if len(mark.args) > 0 else 0,
                mark.args[1] if len(mark.args) > 1 else 0,
                mark.args[2] if len(mark.args) > 2 else 0,
            )

            actual_version = (
                ogr.GetGEOSVersionMajor(),
                ogr.GetGEOSVersionMinor(),
                ogr.GetGEOSVersionMicro(),
            )

            if actual_version < required_version:
                item.add_marker(
                    pytest.mark.skip(
                        f"Requires GEOS >= {'.'.join(str(x) for x in required_version)}"
                    )
                )

        for mark in item.iter_markers("require_proj"):
            required_version = (
                mark.args[0],
                mark.args[1] if len(mark.args) > 1 else 0,
                mark.args[2] if len(mark.args) > 2 else 0,
            )

            actual_version = (
                osr.GetPROJVersionMajor(),
                osr.GetPROJVersionMinor(),
                osr.GetPROJVersionMicro(),
            )

            if actual_version < required_version:
                item.add_marker(
                    pytest.mark.skip(
                        f"Requires PROJ >= {'.'.join(str(x) for x in required_version)}"
                    )
                )

        for mark in item.iter_markers("require_32bit"):
            if sys.maxsize > (1 << 32) - 1:
                item.add_marker(pytest.mark.skip("test requires a 32-bit system"))

        for mark in item.iter_markers("require_64bit"):
            if sys.maxsize < (1 << 63) - 1:
                item.add_marker(pytest.mark.skip("test requires a 64-bit system"))

        for mark in item.iter_markers("require_curl"):
            if not gdaltest.built_against_curl():
                item.add_marker(pytest.mark.skip("curl support not available"))

            required_version = [
                mark.args[0] if len(mark.args) > 0 else 0,
                mark.args[1] if len(mark.args) > 1 else 0,
                mark.args[2] if len(mark.args) > 2 else 0,
            ]

            actual_version = [0, 0, 0]
            for build_info_item in gdal.VersionInfo("BUILD_INFO").strip().split("\n"):
                if build_info_item.startswith("CURL_VERSION="):
                    curl_version = build_info_item[len("CURL_VERSION=") :]
                    # Remove potential -rcX postfix.
                    dashrc_pos = curl_version.find("-rc")
                    if dashrc_pos > 0:
                        curl_version = curl_version[0:dashrc_pos]
                    actual_version = [int(x) for x in curl_version.split(".")]

            if actual_version < required_version:
                item.add_marker(
                    pytest.mark.skip(
                        f"Requires curl >= {'.'.join(str(x) for x in required_version)}"
                    )
                )

        # For any tests marked to run sequentially (pytest.mark.random_order(disabled=True)
        # check to make sure they are also marked with pytest.mark.xdist_group()
        # so they are sent to the same xdist worker.
        unmarked_modules = set()
        xdist = config.pluginmanager.getplugin("xdist")
        if xdist and xdist.is_xdist_worker(item.session):
            for mark in item.iter_markers("random_order"):
                if (
                    mark.kwargs["disabled"]
                    and not next(item.iter_markers("xdist_group"), None)
                    and item.module.__name__ not in unmarked_modules
                ):
                    unmarked_modules.add(item.module.__name__)
                    import warnings

                    warnings.warn(
                        f"module {item.module.__name__} marked as random_order(disabled=True) but does not have an assigned xdist_group"
                    )


def pytest_addoption(parser):
    parser.addini("gdal_version", "GDAL version for which pytest.ini was generated")

    parser.addoption(
        "--hide-undeclared-drivers",
        action="store_true",
        help="Make tests fail that use an optional driver without declaring it "
        "with @pytest.mark.require_driver()",
    )

    # our pytest.ini specifies --dist=loadgroup but we don't want to fail if the
    # user doesn't have this extension installed.
    try:
        import xdist  # noqa: F401
    except ImportError:
        parser.addoption("--dist")


def pytest_configure(config):
    test_version = config.getini("gdal_version")
    lib_version = gdal.__version__

    if not lib_version.startswith(test_version):
        raise Exception(
            f"Attempting to run tests for GDAL {test_version} but library version is "
            f"{lib_version}. Do you need to run setdevenv.sh ?"
        )


def list_loaded_dlls():
    try:
        import psutil
    except ImportError:
        return None
    process = psutil.Process()
    loaded_dlls = []
    for dll in process.memory_maps():
        if os.path.exists(dll.path):
            loaded_dlls.append(dll.path)
    loaded_dlls = sorted(loaded_dlls)
    return "\n".join(loaded_dlls)


def pytest_report_header(config):
    gdal_header_info = "GDAL Build Info:"
    for item in gdal.VersionInfo("BUILD_INFO").strip().split("\n"):
        gdal_header_info += "\n  " + item.replace("=", ": ")

    import gdaltest

    gdal_download_test_data = gdal.GetConfigOption("GDAL_DOWNLOAD_TEST_DATA")
    if gdal_download_test_data is None:
        gdal_download_test_data = "undefined"
    gdal_header_info += f"\nGDAL_DOWNLOAD_TEST_DATA: {gdal_download_test_data}"
    if not gdaltest.download_test_data():
        gdal_header_info += " (tests relying on downloaded data may be skipped)"

    gdal_run_slow_tests = gdal.GetConfigOption("GDAL_RUN_SLOW_TESTS")
    if gdal_run_slow_tests is None:
        gdal_run_slow_tests = "undefined"
    gdal_header_info += f"\nGDAL_RUN_SLOW_TESTS: {gdal_run_slow_tests}"
    if not gdaltest.run_slow_tests():
        gdal_header_info += ' (tests marked as "slow" will be skipped)'

    if gdal.GetConfigOption("CI"):
        loaded_dlls = list_loaded_dlls()
        if loaded_dlls:
            gdal_header_info += "\nLoaded shared objects:\n" + loaded_dlls

    return gdal_header_info


@pytest.fixture()
def tmp_vsimem(request):
    import pathlib
    import re

    # sanitize test name using same method as pytest's tmp_path
    subdir = re.sub(r"[\W]", "_", request.node.name)

    # return a pathlib object so that behavior matches tmp_path
    # and we can easily switch between the two
    path = pathlib.PurePosixPath("/vsimem") / subdir

    gdal.Mkdir(str(path), 0o755)

    yield path

    gdal.RmdirRecursive(str(path))


# Fixture to run a test function with pytest_benchmark
@pytest.fixture(scope="function")
def decorate_with_benchmark(request, benchmark):
    def run_under_benchmark(f, benchmark):
        def test_with_benchmark_fixture(*args, **kwargs):
            @benchmark
            def do():
                f(*args, **kwargs)

        return test_with_benchmark_fixture

    request.node.obj = run_under_benchmark(request.node.obj, benchmark)
