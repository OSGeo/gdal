# Issue #15723 — Proximity Algorithm Fix

- **Branch:** ix/issue-15723-proximity
- **Modified file:** lg/gdalproximity.cpp (ProcessProximityLine)
- **Build artifacts:** Excluded (uild/ and .pytest_cache/ are not committed or merged)
- **Verification:** Built with Clang 21.1.8 + LLD; passed:
  - utotest/alg/proximity.py (4 passed)
  - utotest/utilities/test_gdalalg_raster_proximity.py (30 passed)
  - utotest/pyscripts/test_gdal_proximity.py (5 passed)
