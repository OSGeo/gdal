/*
 * Copyright (c) 1991-1997 Sam Leffler
 * Copyright (c) 1991-1997 Silicon Graphics, Inc.
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/*
 * TIFF Library.
 *
 * Tiled Image Support Routines.
 */
/**
 * @file tif_tile.c
 * @brief Compute tile geometry, coordinate checks, and default dimensions.
 */

#include "tiffiop.h"

/*
 * Compute which tile an (x,y,z,s) value is in.
 */
uint32_t TIFFComputeTile(TIFF *tif, uint32_t x, uint32_t y, uint32_t z,
                         uint16_t s)
{
    return _TIFFComputeTileExt(tif, x, y, z, s, NULL);
}

/*
 * Same as TIFFComputeTile(), and also sets *pOverflowed to true when the tile
 * index overflows. 0 is a valid tile index, so the return value alone cannot
 * tell. Other errors, such as a sample out of range, do not set the flag:
 * callers are expected to have checked the coordinates with TIFFCheckTile().
 */
uint32_t _TIFFComputeTileExt(TIFF *tif, uint32_t x, uint32_t y, uint32_t z,
                             uint16_t s, bool *pOverflowed)
{
    static const char module[] = "TIFFComputeTile";
    TIFFDirectory *td = &tif->tif_dir;
    uint32_t dx = td->td_tilewidth;
    uint32_t dy = td->td_tilelength;
    uint32_t dz = td->td_tiledepth;
    uint32_t tile = 1;
    bool overflow = false;

    if (td->td_imagedepth == 1)
    {
        z = 0;
    }
    if (dx == (uint32_t)-1)
    {
        dx = td->td_imagewidth;
    }
    if (dy == (uint32_t)-1)
    {
        dy = td->td_imagelength;
    }
    if (dz == (uint32_t)-1)
    {
        dz = td->td_imagedepth;
    }
    if (dx != 0 && dy != 0 && dz != 0)
    {
        uint32_t xpt = TIFFhowmany_32(td->td_imagewidth, dx);
        uint32_t ypt = TIFFhowmany_32(td->td_imagelength, dy);
        uint32_t zpt = TIFFhowmany_32(td->td_imagedepth, dz);
        uint32_t xpt_ypt = _TIFFMultiply32Ext(tif, xpt, ypt, module, &overflow);
        uint32_t xpt_ypt_zpt =
            _TIFFMultiply32Ext(tif, xpt_ypt, zpt, module, &overflow);
        uint64_t tile64;

        if (overflow)
        {
            goto overflowed;
        }
        /* A product of two uint32_t values cannot overflow uint64_t. */
        tile64 = _TIFFAdd64Ext(tif, (uint64_t)xpt_ypt * (z / dz),
                               (uint64_t)xpt * (y / dy), module, &overflow);
        tile64 = _TIFFAdd64Ext(tif, tile64, x / dx, module, &overflow);
        if (overflow)
        {
            goto overflowed;
        }
        if (td->td_planarconfig == PLANARCONFIG_SEPARATE)
        {
            if (s >= td->td_samplesperpixel)
            {
                TIFFErrorExtR(tif, module, "%lu: Sample out of range, max %lu",
                              (unsigned long)s,
                              (unsigned long)td->td_samplesperpixel);
                return (0);
            }
            /* A uint32_t times a uint16_t cannot overflow uint64_t. */
            tile64 = _TIFFAdd64Ext(tif, (uint64_t)xpt_ypt_zpt * s, tile64,
                                   module, &overflow);
        }
        tile = _TIFFCastUInt64ToUInt32Ext(tif, tile64, module, &overflow);
        if (overflow)
        {
            goto overflowed;
        }
    }
    return (tile);

overflowed:
    if (pOverflowed != NULL)
    {
        *pOverflowed = true;
    }
    return (0);
}

/*
 * Check an (x,y,z,s) coordinate
 * against the image bounds.
 */
int TIFFCheckTile(TIFF *tif, uint32_t x, uint32_t y, uint32_t z, uint16_t s)
{
    static const char module[] = "TIFFCheckTile";
    TIFFDirectory *td = &tif->tif_dir;

    if (x >= td->td_imagewidth)
    {
        TIFFErrorExtR(tif, module, "%s: %lu: Col out of range, max %lu",
                      tif->tif_name, (unsigned long)x,
                      (unsigned long)(td->td_imagewidth - 1));
        return (0);
    }
    if (y >= td->td_imagelength)
    {
        TIFFErrorExtR(tif, module, "%s: %lu: Row out of range, max %lu",
                      tif->tif_name, (unsigned long)y,
                      (unsigned long)(td->td_imagelength - 1));
        return (0);
    }
    if (z >= td->td_imagedepth)
    {
        TIFFErrorExtR(tif, module, "%s: %lu: Depth out of range, max %lu",
                      tif->tif_name, (unsigned long)z,
                      (unsigned long)(td->td_imagedepth - 1));
        return (0);
    }
    if (td->td_planarconfig == PLANARCONFIG_SEPARATE &&
        s >= td->td_samplesperpixel)
    {
        TIFFErrorExtR(tif, module, "%s: %lu: Sample out of range, max %lu",
                      tif->tif_name, (unsigned long)s,
                      (unsigned long)(td->td_samplesperpixel - 1));
        return (0);
    }
    return (1);
}

/*
 * Compute how many tiles are in an image.
 */
uint32_t TIFFNumberOfTiles(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;
    uint32_t dx = td->td_tilewidth;
    uint32_t dy = td->td_tilelength;
    uint32_t dz = td->td_tiledepth;
    uint32_t ntiles;

    if (dx == (uint32_t)-1)
    {
        dx = td->td_imagewidth;
    }
    if (dy == (uint32_t)-1)
    {
        dy = td->td_imagelength;
    }
    if (dz == (uint32_t)-1)
    {
        dz = td->td_imagedepth;
    }
    ntiles =
        (dx == 0 || dy == 0 || dz == 0)
            ? 0
            : _TIFFMultiply32(
                  tif,
                  _TIFFMultiply32(tif, TIFFhowmany_32(td->td_imagewidth, dx),
                                  TIFFhowmany_32(td->td_imagelength, dy),
                                  "TIFFNumberOfTiles"),
                  TIFFhowmany_32(td->td_imagedepth, dz), "TIFFNumberOfTiles");
    if (td->td_planarconfig == PLANARCONFIG_SEPARATE)
    {
        ntiles = _TIFFMultiply32(tif, ntiles, td->td_samplesperpixel,
                                 "TIFFNumberOfTiles");
    }
    return (ntiles);
}

/*
 * Compute the # bytes in each row of a tile.
 */
uint64_t TIFFTileRowSize64(TIFF *tif)
{
    static const char module[] = "TIFFTileRowSize64";
    TIFFDirectory *td = &tif->tif_dir;
    uint64_t rowsize;
    uint64_t tilerowsize;

    if (td->td_tilelength == 0)
    {
        TIFFErrorExtR(tif, module, "Tile length is zero");
        return 0;
    }
    if (td->td_tilewidth == 0)
    {
        TIFFErrorExtR(tif, module, "Tile width is zero");
        return (0);
    }
    /* Packed YCbCr data hold one Cb+Cr pair for every
     * HorizontalSampling*VerticalSampling Y values, so the size of one tile
     * row is not simply tilewidth*bps*spp/8.  Mirror TIFFScanlineSize64():
     * compute the size of one row of sampling blocks, which covers
     * VerticalSampling image rows, and divide by VerticalSampling, so that
     * the invariant
     *     TIFFTileSize(tif) == TIFFTileRowSize(tif) * td_tilelength
     * holds for subsampled YCbCr as it does for every other layout (tile
     * dimensions are multiples of 16, so the division is exact for the
     * supported sampling factors).  Without this, a consumer that allocates
     * TIFFTileSize and strides rows by TIFFTileRowSize walks past the end
     * of its buffer.  As with TIFFScanlineSize64(), the result is not the
     * byte size of one visual row of interleaved pixels; it only makes
     * sense multiplied by a multiple of VerticalSampling. */
    if ((td->td_planarconfig == PLANARCONFIG_CONTIG) &&
        (td->td_photometric == PHOTOMETRIC_YCBCR) &&
        (td->td_samplesperpixel == 3) && (!isUpSampled(tif)))
    {
        uint16_t ycbcrsubsampling[2];
        uint16_t samplingblock_samples;
        uint32_t samplingblocks_hor;
        uint64_t samplingrow_samples;

        TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING,
                              ycbcrsubsampling + 0, ycbcrsubsampling + 1);
        if ((ycbcrsubsampling[0] != 1 && ycbcrsubsampling[0] != 2 &&
             ycbcrsubsampling[0] != 4) ||
            (ycbcrsubsampling[1] != 1 && ycbcrsubsampling[1] != 2 &&
             ycbcrsubsampling[1] != 4) ||
            (ycbcrsubsampling[0] == 0 || ycbcrsubsampling[1] == 0))
        {
            TIFFErrorExtR(tif, module, "Invalid YCbCr subsampling (%u*%u)",
                          ycbcrsubsampling[0], ycbcrsubsampling[1]);
            return 0;
        }
        samplingblock_samples =
            (uint16_t)(ycbcrsubsampling[0] * ycbcrsubsampling[1] + 2);
        samplingblocks_hor =
            TIFFhowmany_32(td->td_tilewidth, ycbcrsubsampling[0]);
        samplingrow_samples = _TIFFMultiply64(tif, samplingblocks_hor,
                                              samplingblock_samples, module);
        tilerowsize =
            TIFFhowmany8_64(_TIFFMultiply64(tif, samplingrow_samples,
                                            td->td_bitspersample, module)) /
            ycbcrsubsampling[1];
        if (tilerowsize == 0)
        {
            TIFFErrorExtR(tif, module, "Computed tile row size is zero");
            return 0;
        }
        return (tilerowsize);
    }
    rowsize = _TIFFMultiply64(tif, td->td_bitspersample, td->td_tilewidth,
                              "TIFFTileRowSize");
    if (td->td_planarconfig == PLANARCONFIG_CONTIG)
    {
        if (td->td_samplesperpixel == 0)
        {
            TIFFErrorExtR(tif, module, "Samples per pixel is zero");
            return 0;
        }
        rowsize = _TIFFMultiply64(tif, rowsize, td->td_samplesperpixel,
                                  "TIFFTileRowSize");
    }
    tilerowsize = TIFFhowmany8_64(rowsize);
    if (tilerowsize == 0)
    {
        TIFFErrorExtR(tif, module, "Computed tile row size is zero");
        return 0;
    }
    return (tilerowsize);
}
tmsize_t TIFFTileRowSize(TIFF *tif)
{
    static const char module[] = "TIFFTileRowSize";
    uint64_t m;
    m = TIFFTileRowSize64(tif);
    return _TIFFCastUInt64ToSSize(tif, m, module);
}

/*
 * Compute the # bytes in a variable length, row-aligned tile.
 */
uint64_t TIFFVTileSize64(TIFF *tif, uint32_t nrows)
{
    return _TIFFStrileSize64(tif, nrows, /* isStrip = */ FALSE);
}

tmsize_t TIFFVTileSize(TIFF *tif, uint32_t nrows)
{
    static const char module[] = "TIFFVTileSize";
    uint64_t m;
    m = TIFFVTileSize64(tif, nrows);
    return _TIFFCastUInt64ToSSize(tif, m, module);
}

/*
 * Compute the # bytes in a row-aligned tile.
 */
uint64_t TIFFTileSize64(TIFF *tif)
{
    return (TIFFVTileSize64(tif, tif->tif_dir.td_tilelength));
}
tmsize_t TIFFTileSize(TIFF *tif)
{
    static const char module[] = "TIFFTileSize";
    uint64_t m;
    m = TIFFTileSize64(tif);
    return _TIFFCastUInt64ToSSize(tif, m, module);
}

/*
 * Compute a default tile size based on the image
 * characteristics and a requested value.  If a
 * request is <1 then we choose a size according
 * to certain heuristics.
 */
void TIFFDefaultTileSize(TIFF *tif, uint32_t *tw, uint32_t *th)
{
    (*tif->tif_deftilesize)(tif, tw, th);
}

void _TIFFDefaultTileSize(TIFF *tif, uint32_t *tw, uint32_t *th)
{
    (void)tif;
    if (*(int32_t *)tw < 1)
    {
        *tw = 256;
    }
    if (*(int32_t *)th < 1)
    {
        *th = 256;
    }
    /* roundup to a multiple of 16 per the spec */
    if (*tw & 0xf)
    {
        *tw = TIFFroundup_32(*tw, 16);
    }
    if (*th & 0xf)
    {
        *th = TIFFroundup_32(*th, 16);
    }
}
