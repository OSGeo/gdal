.. _vector.mbtiles:

================================================================================
MBTiles
================================================================================

.. shortname:: MBTiles

.. build_dependencies:: libsqlite3

The MBTiles driver supports reading and writing vector tile datasets stored in
SQLite databases following the
`MBTiles specification <https://github.com/mapbox/mbtiles-spec>`__. Vector
write support requires GDAL to be built with GEOS.

Refer to the :ref:`MBTiles raster <raster.mbtiles>` documentation page for
full details on opening options, creation options, layer configuration, layer
creation options, and examples.

For standalone Mapbox Vector Tile files or a directory of MVT files, see the
:ref:`MVT <vector.mvt>` driver.

Driver capabilities
-------------------

.. supports_create::

.. supports_georeferencing::

.. supports_virtualio::

See Also
--------

-  :ref:`MBTiles raster driver <raster.mbtiles>`
-  :ref:`Mapbox Vector tiles driver <vector.mvt>`
-  `MBTiles specification <https://github.com/mapbox/mbtiles-spec>`__
