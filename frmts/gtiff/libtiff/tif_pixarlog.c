/*
 * Copyright (c) 1996-1997 Sam Leffler
 * Copyright (c) 1996 Pixar
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Pixar, Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Pixar, Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL PIXAR, SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/**
 * @file tif_pixarlog.c
 * @brief Compand PixarLog samples and transfer zlib-compressed code streams.
 */

#include "tiffiop.h"
#ifdef PIXARLOG_SUPPORT

/*
 * TIFF Library.
 * PixarLog Compression Support
 *
 * Contributed by Dan McCoy.
 *
 * PixarLog film support uses the TIFF library to store companded
 * 11 bit values into a tiff file, which are compressed using the
 * zip compressor.
 *
 * The codec can take as input and produce as output 32-bit IEEE float values
 * as well as 16-bit or 8-bit unsigned integer values.
 *
 * On writing any of the above are converted into the internal
 * 11-bit log format.   In the case of  8 and 16 bit values, the
 * input is assumed to be unsigned linear color values that represent
 * the range 0-1.  In the case of IEEE values, the 0-1 range is assumed to
 * be the normal linear color range, in addition over 1 values are
 * accepted up to a value of about 25.0 to encode "hot" highlights and such.
 * The encoding is lossless for 8-bit values, slightly lossy for the
 * other bit depths.  The actual color precision should be better
 * than the human eye can perceive with extra room to allow for
 * error introduced by further image computation.  As with any quantized
 * color format, it is possible to perform image calculations which
 * expose the quantization error. This format should certainly be less
 * susceptible to such errors than standard 8-bit encodings, but more
 * susceptible than straight 16-bit or 32-bit encodings.
 *
 * On reading the internal format is converted to the desired output format.
 * The program can request which format it desires by setting the internal
 * pseudo tag TIFFTAG_PIXARLOGDATAFMT to one of these possible values:
 *  PIXARLOGDATAFMT_FLOAT     = provide IEEE float values.
 *  PIXARLOGDATAFMT_16BIT     = provide unsigned 16-bit integer values
 *  PIXARLOGDATAFMT_8BIT      = provide unsigned 8-bit integer values
 *
 * alternately PIXARLOGDATAFMT_8BITABGR provides unsigned 8-bit integer
 * values with the difference that if there are exactly three or four channels
 * (rgb or rgba) it swaps the channel order (bgr or abgr).
 *
 * PIXARLOGDATAFMT_11BITLOG provides the internal encoding directly
 * packed in 16-bit values.   However no tools are supplied for interpreting
 * these values.
 *
 * "hot" (over 1.0) areas written in floating point get clamped to
 * 1.0 in the integer data types.
 *
 * When the file is closed after writing, the bit depth and sample format
 * are set always to appear as if 8-bit data has been written into it.
 * That way a naive program unaware of the particulars of the encoding
 * gets the format it is most likely able to handle.
 *
 * The codec does it's own horizontal differencing step on the coded
 * values so the libraries predictor stuff should be turned off.
 * The codec also handle byte swapping the encoded values as necessary
 * since the library does not have the information necessary
 * to know the bit depth of the raw unencoded buffer.
 *
 * NOTE: This decoder does not appear to update tif_rawcp, and tif_rawcc.
 * This can cause problems with the implementation of CHUNKY_STRIP_READ_SUPPORT
 * as noted in http://trac.osgeo.org/gdal/ticket/3894.   FrankW - Jan'11
 */

#include "tif_predict.h"
#include "zlib.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* Tables for converting to/from 11 bit coded values */

#define TSIZE 2048   /* decode table size (11-bit tokens) */
#define TSIZEP1 2049 /* Plus one for slop */
#define ONE 1250     /* token value of 1.0 exactly */
#define RATIO 1.004  /* nominal ratio for log part */

#define CODE_MASK 0x7ff /* 11 bits. */

/**
 * @brief Scale low-range float lookup indices.
 * @ingroup libtiff_private_pixarlog
 *
 * Process-global coefficient written by every PixarLogMakeTables call
 * (always with the same value) and read by horizontalDifferenceF. The writes
 * are unsynchronised, so serialise table construction against float encoding
 * on other handles.
 */
static float Fltsize;
/**
 * @brief Scale logarithmic float companding.
 * @ingroup libtiff_private_pixarlog
 *
 * Process-global coefficient written by every PixarLogMakeTables call
 * (always with the same value) and read by horizontalDifferenceF. The writes
 * are unsynchronised, so serialise table construction against float encoding
 * on other handles.
 */
static float LogK1;
/**
 * @brief Normalise logarithmic float companding.
 * @ingroup libtiff_private_pixarlog
 *
 * Process-global coefficient with the same lifetime and synchronisation
 * requirements as LogK1.
 */
static float LogK2;

#define REPEAT(n, op)                                                          \
    {                                                                          \
        int i;                                                                 \
        i = n;                                                                 \
        do                                                                     \
        {                                                                      \
            i--;                                                               \
            op;                                                                \
        } while (i > 0);                                                       \
    }

/*
 * PIXARLOGDATAFMT_* buffers are application-facing user data buffers in
 * native byte order.  Use fixed-size memcpy() calls directly so optimizing
 * compilers can expand them in these per-sample paths while callers remain
 * free to provide unaligned public buffers.  _TIFFmemcpy() is an out-of-line
 * wrapper in non-LTO builds.
 */
/**
 * @brief Read one unaligned native-order float.
 * @ingroup libtiff_private_pixarlog
 *
 * Uses fixed-size memcpy and requires enough live byte storage. Does not
 * convert byte order, allocate, do I/O, diagnose, retain pointers or
 * transfer ownership.
 *
 * @param[in] cp Readable bytes for one native value; unaligned allowed.
 * @return Loaded value.
 */
static float PixarLogLoadFloatNativeUnaligned(const uint8_t *cp)
{
    float v;
    memcpy(&v, cp, sizeof(v));
    return v;
}

/**
 * @brief Write one unaligned native-order float.
 * @ingroup libtiff_private_pixarlog
 *
 * Uses fixed-size memcpy and requires enough live byte storage. Does not
 * convert byte order, allocate, do I/O, diagnose, retain pointers or
 * transfer ownership.
 *
 * @param[out] cp Writable bytes for one native value; unaligned allowed.
 * @param[in] v Native value to store.
 */
static void PixarLogStoreFloatNativeUnaligned(uint8_t *cp, float v)
{
    memcpy(cp, &v, sizeof(v));
}

/**
 * @brief Read one unaligned native-order sixteen-bit sample.
 * @ingroup libtiff_private_pixarlog
 *
 * Uses fixed-size memcpy and requires enough live byte storage. Does not
 * convert byte order, allocate, do I/O, diagnose, retain pointers or
 * transfer ownership.
 *
 * @param[in] cp Readable bytes for one native value; unaligned allowed.
 * @return Loaded value.
 */
static uint16_t PixarLogLoad16NativeUnaligned(const uint8_t *cp)
{
    uint16_t v;
    memcpy(&v, cp, sizeof(v));
    return v;
}

/**
 * @brief Write one unaligned native-order sixteen-bit sample.
 * @ingroup libtiff_private_pixarlog
 *
 * Uses fixed-size memcpy and requires enough live byte storage. Does not
 * convert byte order, allocate, do I/O, diagnose, retain pointers or
 * transfer ownership.
 *
 * @param[out] cp Writable bytes for one native value; unaligned allowed.
 * @param[in] v Native value to store.
 */
static void PixarLogStore16NativeUnaligned(uint8_t *cp, uint16_t v)
{
    memcpy(cp, &v, sizeof(v));
}

/**
 * @brief Accumulate PixarLog prediction into float32 linear samples.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, with disjoint
 * code/output storage. Recovers horizontal prediction modulo 2048; generic
 * stride paths update the input code array in place. Does nothing when n is
 * less than stride. Maps codes through ToLinearF and stores native floats
 * through the unaligned store helper. No allocation, I/O, diagnostics,
 * retained pointers, ownership transfer or independent extent validation;
 * void result.
 *
 * @param[in,out] wp Aligned n-entry uint16_t code input; generic-stride
 * paths update it in place.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] op Writable format-specific output for n samples.
 * @param[in] ToLinearF Borrowed initialised float decode table of TSIZEP1
 * entries.
 */
static void horizontalAccumulateF(uint16_t *wp, tmsize_t n, int stride,
                                  uint8_t *op, float *ToLinearF)
{
    unsigned int cr, cg, cb, ca, mask;
    float t0, t1, t2, t3;

    if (n >= stride)
    {
        mask = CODE_MASK;
        if (stride == 3)
        {
            t0 = ToLinearF[cr = (wp[0] & mask)];
            t1 = ToLinearF[cg = (wp[1] & mask)];
            t2 = ToLinearF[cb = (wp[2] & mask)];
            PixarLogStoreFloatNativeUnaligned(op, t0);
            PixarLogStoreFloatNativeUnaligned(op + sizeof(float), t1);
            PixarLogStoreFloatNativeUnaligned(op + 2 * sizeof(float), t2);
            n -= 3;
            while (n > 0)
            {
                wp += 3;
                op += 3 * sizeof(float);
                n -= 3;
                t0 = ToLinearF[(cr += wp[0]) & mask];
                t1 = ToLinearF[(cg += wp[1]) & mask];
                t2 = ToLinearF[(cb += wp[2]) & mask];
                PixarLogStoreFloatNativeUnaligned(op, t0);
                PixarLogStoreFloatNativeUnaligned(op + sizeof(float), t1);
                PixarLogStoreFloatNativeUnaligned(op + 2 * sizeof(float), t2);
            }
        }
        else if (stride == 4)
        {
            t0 = ToLinearF[cr = (wp[0] & mask)];
            t1 = ToLinearF[cg = (wp[1] & mask)];
            t2 = ToLinearF[cb = (wp[2] & mask)];
            t3 = ToLinearF[ca = (wp[3] & mask)];
            PixarLogStoreFloatNativeUnaligned(op, t0);
            PixarLogStoreFloatNativeUnaligned(op + sizeof(float), t1);
            PixarLogStoreFloatNativeUnaligned(op + 2 * sizeof(float), t2);
            PixarLogStoreFloatNativeUnaligned(op + 3 * sizeof(float), t3);
            n -= 4;
            while (n > 0)
            {
                wp += 4;
                op += 4 * sizeof(float);
                n -= 4;
                t0 = ToLinearF[(cr += wp[0]) & mask];
                t1 = ToLinearF[(cg += wp[1]) & mask];
                t2 = ToLinearF[(cb += wp[2]) & mask];
                t3 = ToLinearF[(ca += wp[3]) & mask];
                PixarLogStoreFloatNativeUnaligned(op, t0);
                PixarLogStoreFloatNativeUnaligned(op + sizeof(float), t1);
                PixarLogStoreFloatNativeUnaligned(op + 2 * sizeof(float), t2);
                PixarLogStoreFloatNativeUnaligned(op + 3 * sizeof(float), t3);
            }
        }
        else
        {
            REPEAT(stride,
                   PixarLogStoreFloatNativeUnaligned(op, ToLinearF[*wp & mask]);
                   wp++; op += sizeof(float))
            n -= stride;
            while (n > 0)
            {
                REPEAT(stride, *wp = (uint16_t)(*wp + wp[-stride]);
                       PixarLogStoreFloatNativeUnaligned(op,
                                                         ToLinearF[*wp & mask]);
                       wp++; op += sizeof(float))
                n -= stride;
            }
        }
    }
}

/**
 * @brief Accumulate PixarLog prediction into twelve-bit PICIO values scaled by
 * 2048 and capped at 3071.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, with disjoint
 * code/output storage. Recovers horizontal prediction modulo 2048; generic
 * stride paths update the input code array in place. Does nothing when n is
 * less than stride. Maps codes through ToLinearF, scales by SCALE12 and caps
 * with CLAMP12, storing native 16-bit values through the unaligned store
 * helper. No allocation, I/O, diagnostics, retained pointers, ownership
 * transfer or independent extent validation; void result.
 *
 * @param[in,out] wp Aligned n-entry uint16_t code input; generic-stride
 * paths update it in place.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] op Writable format-specific output for n samples.
 * @param[in] ToLinearF Borrowed initialised float decode table of TSIZEP1
 * entries.
 */
static void horizontalAccumulate12(uint16_t *wp, tmsize_t n, int stride,
                                   uint8_t *op, float *ToLinearF)
{
    unsigned int cr, cg, cb, ca, mask;
    float t0, t1, t2, t3;

#define SCALE12 2048.0f
#define CLAMP12(t) (((t) < 3071) ? (int16_t)(uint16_t)(t) : (int16_t)3071)

    if (n >= stride)
    {
        mask = CODE_MASK;
        if (stride == 3)
        {
            t0 = ToLinearF[cr = (wp[0] & mask)] * SCALE12;
            t1 = ToLinearF[cg = (wp[1] & mask)] * SCALE12;
            t2 = ToLinearF[cb = (wp[2] & mask)] * SCALE12;
            PixarLogStore16NativeUnaligned(op, (uint16_t)CLAMP12(t0));
            PixarLogStore16NativeUnaligned(op + sizeof(uint16_t),
                                           (uint16_t)CLAMP12(t1));
            PixarLogStore16NativeUnaligned(op + 2 * sizeof(uint16_t),
                                           (uint16_t)CLAMP12(t2));
            n -= 3;
            while (n > 0)
            {
                wp += 3;
                op += 3 * sizeof(uint16_t);
                n -= 3;
                t0 = ToLinearF[(cr += wp[0]) & mask] * SCALE12;
                t1 = ToLinearF[(cg += wp[1]) & mask] * SCALE12;
                t2 = ToLinearF[(cb += wp[2]) & mask] * SCALE12;
                PixarLogStore16NativeUnaligned(op, (uint16_t)CLAMP12(t0));
                PixarLogStore16NativeUnaligned(op + sizeof(uint16_t),
                                               (uint16_t)CLAMP12(t1));
                PixarLogStore16NativeUnaligned(op + 2 * sizeof(uint16_t),
                                               (uint16_t)CLAMP12(t2));
            }
        }
        else if (stride == 4)
        {
            t0 = ToLinearF[cr = (wp[0] & mask)] * SCALE12;
            t1 = ToLinearF[cg = (wp[1] & mask)] * SCALE12;
            t2 = ToLinearF[cb = (wp[2] & mask)] * SCALE12;
            t3 = ToLinearF[ca = (wp[3] & mask)] * SCALE12;
            PixarLogStore16NativeUnaligned(op, (uint16_t)CLAMP12(t0));
            PixarLogStore16NativeUnaligned(op + sizeof(uint16_t),
                                           (uint16_t)CLAMP12(t1));
            PixarLogStore16NativeUnaligned(op + 2 * sizeof(uint16_t),
                                           (uint16_t)CLAMP12(t2));
            PixarLogStore16NativeUnaligned(op + 3 * sizeof(uint16_t),
                                           (uint16_t)CLAMP12(t3));
            n -= 4;
            while (n > 0)
            {
                wp += 4;
                op += 4 * sizeof(uint16_t);
                n -= 4;
                t0 = ToLinearF[(cr += wp[0]) & mask] * SCALE12;
                t1 = ToLinearF[(cg += wp[1]) & mask] * SCALE12;
                t2 = ToLinearF[(cb += wp[2]) & mask] * SCALE12;
                t3 = ToLinearF[(ca += wp[3]) & mask] * SCALE12;
                PixarLogStore16NativeUnaligned(op, (uint16_t)CLAMP12(t0));
                PixarLogStore16NativeUnaligned(op + sizeof(uint16_t),
                                               (uint16_t)CLAMP12(t1));
                PixarLogStore16NativeUnaligned(op + 2 * sizeof(uint16_t),
                                               (uint16_t)CLAMP12(t2));
                PixarLogStore16NativeUnaligned(op + 3 * sizeof(uint16_t),
                                               (uint16_t)CLAMP12(t3));
            }
        }
        else
        {
            REPEAT(stride, t0 = ToLinearF[*wp & mask] * SCALE12;
                   PixarLogStore16NativeUnaligned(op, (uint16_t)CLAMP12(t0));
                   wp++; op += sizeof(uint16_t))
            n -= stride;
            while (n > 0)
            {
                REPEAT(
                    stride, *wp = (uint16_t)(*wp + wp[-stride]);
                    t0 = ToLinearF[*wp & mask] * SCALE12;
                    PixarLogStore16NativeUnaligned(op, (uint16_t)CLAMP12(t0));
                    wp++; op += sizeof(uint16_t))
                n -= stride;
            }
        }
    }
}

/**
 * @brief Accumulate PixarLog prediction into clipped unsigned sixteen-bit
 * linear samples.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, with disjoint
 * code/output storage. Recovers horizontal prediction modulo 2048; generic
 * stride paths update the input code array in place. Does nothing when n is
 * less than stride. Maps codes through ToLinear16 and stores native uint16_t
 * values through the unaligned store helper. No allocation, I/O,
 * diagnostics, retained pointers, ownership transfer or independent extent
 * validation; void result.
 *
 * @param[in,out] wp Aligned n-entry uint16_t code input; generic-stride
 * paths update it in place.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] op Writable format-specific output for n samples.
 * @param[in] ToLinear16 Borrowed initialised uint16_t decode table of
 * TSIZEP1 entries.
 */
static void horizontalAccumulate16(uint16_t *wp, tmsize_t n, int stride,
                                   uint8_t *op, uint16_t *ToLinear16)
{
    unsigned int cr, cg, cb, ca, mask;

    if (n >= stride)
    {
        mask = CODE_MASK;
        if (stride == 3)
        {
            PixarLogStore16NativeUnaligned(op, ToLinear16[cr = (wp[0] & mask)]);
            PixarLogStore16NativeUnaligned(op + sizeof(uint16_t),
                                           ToLinear16[cg = (wp[1] & mask)]);
            PixarLogStore16NativeUnaligned(op + 2 * sizeof(uint16_t),
                                           ToLinear16[cb = (wp[2] & mask)]);
            n -= 3;
            while (n > 0)
            {
                wp += 3;
                op += 3 * sizeof(uint16_t);
                n -= 3;
                PixarLogStore16NativeUnaligned(
                    op, ToLinear16[(cr += wp[0]) & mask]);
                PixarLogStore16NativeUnaligned(
                    op + sizeof(uint16_t), ToLinear16[(cg += wp[1]) & mask]);
                PixarLogStore16NativeUnaligned(
                    op + 2 * sizeof(uint16_t),
                    ToLinear16[(cb += wp[2]) & mask]);
            }
        }
        else if (stride == 4)
        {
            PixarLogStore16NativeUnaligned(op, ToLinear16[cr = (wp[0] & mask)]);
            PixarLogStore16NativeUnaligned(op + sizeof(uint16_t),
                                           ToLinear16[cg = (wp[1] & mask)]);
            PixarLogStore16NativeUnaligned(op + 2 * sizeof(uint16_t),
                                           ToLinear16[cb = (wp[2] & mask)]);
            PixarLogStore16NativeUnaligned(op + 3 * sizeof(uint16_t),
                                           ToLinear16[ca = (wp[3] & mask)]);
            n -= 4;
            while (n > 0)
            {
                wp += 4;
                op += 4 * sizeof(uint16_t);
                n -= 4;
                PixarLogStore16NativeUnaligned(
                    op, ToLinear16[(cr += wp[0]) & mask]);
                PixarLogStore16NativeUnaligned(
                    op + sizeof(uint16_t), ToLinear16[(cg += wp[1]) & mask]);
                PixarLogStore16NativeUnaligned(
                    op + 2 * sizeof(uint16_t),
                    ToLinear16[(cb += wp[2]) & mask]);
                PixarLogStore16NativeUnaligned(
                    op + 3 * sizeof(uint16_t),
                    ToLinear16[(ca += wp[3]) & mask]);
            }
        }
        else
        {
            REPEAT(stride,
                   PixarLogStore16NativeUnaligned(op, ToLinear16[*wp & mask]);
                   wp++; op += sizeof(uint16_t))
            n -= stride;
            while (n > 0)
            {
                REPEAT(
                    stride, *wp = (uint16_t)(*wp + wp[-stride]);
                    PixarLogStore16NativeUnaligned(op, ToLinear16[*wp & mask]);
                    wp++; op += sizeof(uint16_t))
                n -= stride;
            }
        }
    }
}

/*
 * Returns the log encoded 11-bit values with the horizontal
 * differencing undone.
 */
/**
 * @brief Accumulate PixarLog prediction into raw eleven-bit code words in
 * native uint16_t slots.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, with disjoint
 * code/output storage. Recovers horizontal prediction modulo 2048; generic
 * stride paths update the input code array in place. Does nothing when n is
 * less than stride. Stores the accumulated codes themselves (no lookup
 * table) as native uint16_t values through the unaligned store helper. For
 * stride 3 and 4 the first pixel's codes are copied unmasked, so output from
 * malformed streams can exceed 11 bits; later pixels and the generic-stride
 * path are masked. No allocation, I/O, diagnostics, retained pointers,
 * ownership transfer or independent extent validation; void result.
 *
 * @param[in,out] wp Aligned n-entry uint16_t code input; generic-stride
 * paths update it in place.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] op Writable format-specific output for n samples.
 */
static void horizontalAccumulate11(uint16_t *wp, tmsize_t n, int stride,
                                   uint8_t *op)
{
    unsigned int cr, cg, cb, ca, mask;

    if (n >= stride)
    {
        mask = CODE_MASK;
        if (stride == 3)
        {
            PixarLogStore16NativeUnaligned(op, wp[0]);
            PixarLogStore16NativeUnaligned(op + sizeof(uint16_t), wp[1]);
            PixarLogStore16NativeUnaligned(op + 2 * sizeof(uint16_t), wp[2]);
            cr = wp[0];
            cg = wp[1];
            cb = wp[2];
            n -= 3;
            while (n > 0)
            {
                wp += 3;
                op += 3 * sizeof(uint16_t);
                n -= 3;
                PixarLogStore16NativeUnaligned(
                    op, (uint16_t)((cr += wp[0]) & mask));
                PixarLogStore16NativeUnaligned(
                    op + sizeof(uint16_t), (uint16_t)((cg += wp[1]) & mask));
                PixarLogStore16NativeUnaligned(
                    op + 2 * sizeof(uint16_t),
                    (uint16_t)((cb += wp[2]) & mask));
            }
        }
        else if (stride == 4)
        {
            PixarLogStore16NativeUnaligned(op, wp[0]);
            PixarLogStore16NativeUnaligned(op + sizeof(uint16_t), wp[1]);
            PixarLogStore16NativeUnaligned(op + 2 * sizeof(uint16_t), wp[2]);
            PixarLogStore16NativeUnaligned(op + 3 * sizeof(uint16_t), wp[3]);
            cr = wp[0];
            cg = wp[1];
            cb = wp[2];
            ca = wp[3];
            n -= 4;
            while (n > 0)
            {
                wp += 4;
                op += 4 * sizeof(uint16_t);
                n -= 4;
                PixarLogStore16NativeUnaligned(
                    op, (uint16_t)((cr += wp[0]) & mask));
                PixarLogStore16NativeUnaligned(
                    op + sizeof(uint16_t), (uint16_t)((cg += wp[1]) & mask));
                PixarLogStore16NativeUnaligned(
                    op + 2 * sizeof(uint16_t),
                    (uint16_t)((cb += wp[2]) & mask));
                PixarLogStore16NativeUnaligned(
                    op + 3 * sizeof(uint16_t),
                    (uint16_t)((ca += wp[3]) & mask));
            }
        }
        else
        {
            REPEAT(stride,
                   PixarLogStore16NativeUnaligned(op, (uint16_t)(*wp & mask));
                   wp++; op += sizeof(uint16_t))
            n -= stride;
            while (n > 0)
            {
                REPEAT(
                    stride, *wp = (uint16_t)(*wp + wp[-stride]);
                    PixarLogStore16NativeUnaligned(op, (uint16_t)(*wp & mask));
                    wp++; op += sizeof(uint16_t))
                n -= stride;
            }
        }
    }
}

/**
 * @brief Accumulate PixarLog prediction into clipped unsigned eight-bit linear
 * samples.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, with disjoint
 * code/output storage. Recovers horizontal prediction modulo 2048; generic
 * stride paths update the input code array in place. Does nothing when n is
 * less than stride. Maps codes through ToLinear8 and writes one byte per
 * sample. No allocation, I/O, diagnostics, retained pointers, ownership
 * transfer or independent extent validation; void result.
 *
 * @param[in,out] wp Aligned n-entry uint16_t code input; generic-stride
 * paths update it in place.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] op Writable format-specific output for n samples.
 * @param[in] ToLinear8 Borrowed initialised byte decode table of TSIZEP1
 * entries.
 */
static void horizontalAccumulate8(uint16_t *wp, tmsize_t n, int stride,
                                  unsigned char *op, unsigned char *ToLinear8)
{
    unsigned int cr, cg, cb, ca, mask;

    if (n >= stride)
    {
        mask = CODE_MASK;
        if (stride == 3)
        {
            op[0] = ToLinear8[cr = (wp[0] & mask)];
            op[1] = ToLinear8[cg = (wp[1] & mask)];
            op[2] = ToLinear8[cb = (wp[2] & mask)];
            n -= 3;
            while (n > 0)
            {
                n -= 3;
                wp += 3;
                op += 3;
                op[0] = ToLinear8[(cr += wp[0]) & mask];
                op[1] = ToLinear8[(cg += wp[1]) & mask];
                op[2] = ToLinear8[(cb += wp[2]) & mask];
            }
        }
        else if (stride == 4)
        {
            op[0] = ToLinear8[cr = (wp[0] & mask)];
            op[1] = ToLinear8[cg = (wp[1] & mask)];
            op[2] = ToLinear8[cb = (wp[2] & mask)];
            op[3] = ToLinear8[ca = (wp[3] & mask)];
            n -= 4;
            while (n > 0)
            {
                n -= 4;
                wp += 4;
                op += 4;
                op[0] = ToLinear8[(cr += wp[0]) & mask];
                op[1] = ToLinear8[(cg += wp[1]) & mask];
                op[2] = ToLinear8[(cb += wp[2]) & mask];
                op[3] = ToLinear8[(ca += wp[3]) & mask];
            }
        }
        else
        {
            REPEAT(stride, *op = ToLinear8[*wp & mask]; wp++; op++)
            n -= stride;
            while (n > 0)
            {
                REPEAT(stride, *wp = (uint16_t)(*wp + wp[-stride]);
                       *op = ToLinear8[*wp & mask]; wp++; op++)
                n -= stride;
            }
        }
    }
}

/**
 * @brief Accumulate PixarLog prediction into eight-bit ABGR bytes.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, with disjoint
 * code/output storage. Recovers horizontal prediction modulo 2048; generic
 * stride paths update the input code array in place. Does nothing when n is
 * less than stride. Maps codes through ToLinear8 and writes bytes. Stride
 * three expands each RGB triplet to four bytes with a leading zero; stride
 * four reverses RGBA to ABGR; other strides preserve order. No allocation,
 * I/O, diagnostics, retained pointers, ownership transfer or independent
 * extent validation; void result.
 *
 * @param[in,out] wp Aligned n-entry uint16_t code input; generic-stride
 * paths update it in place.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] op Borrowed writable format-specific output for the requested
 * complete samples/rows; ABGR stride three requires four bytes per pixel.
 * @param[in] ToLinear8 Borrowed initialised byte decode table of TSIZEP1
 * entries.
 */
static void horizontalAccumulate8abgr(uint16_t *wp, tmsize_t n, int stride,
                                      unsigned char *op,
                                      unsigned char *ToLinear8)
{
    unsigned int cr, cg, cb, ca, mask;
    unsigned char t0, t1, t2, t3;

    if (n >= stride)
    {
        mask = CODE_MASK;
        if (stride == 3)
        {
            op[0] = 0;
            t1 = ToLinear8[cb = (wp[2] & mask)];
            t2 = ToLinear8[cg = (wp[1] & mask)];
            t3 = ToLinear8[cr = (wp[0] & mask)];
            op[1] = t1;
            op[2] = t2;
            op[3] = t3;
            n -= 3;
            while (n > 0)
            {
                n -= 3;
                wp += 3;
                op += 4;
                op[0] = 0;
                t1 = ToLinear8[(cb += wp[2]) & mask];
                t2 = ToLinear8[(cg += wp[1]) & mask];
                t3 = ToLinear8[(cr += wp[0]) & mask];
                op[1] = t1;
                op[2] = t2;
                op[3] = t3;
            }
        }
        else if (stride == 4)
        {
            t0 = ToLinear8[ca = (wp[3] & mask)];
            t1 = ToLinear8[cb = (wp[2] & mask)];
            t2 = ToLinear8[cg = (wp[1] & mask)];
            t3 = ToLinear8[cr = (wp[0] & mask)];
            op[0] = t0;
            op[1] = t1;
            op[2] = t2;
            op[3] = t3;
            n -= 4;
            while (n > 0)
            {
                n -= 4;
                wp += 4;
                op += 4;
                t0 = ToLinear8[(ca += wp[3]) & mask];
                t1 = ToLinear8[(cb += wp[2]) & mask];
                t2 = ToLinear8[(cg += wp[1]) & mask];
                t3 = ToLinear8[(cr += wp[0]) & mask];
                op[0] = t0;
                op[1] = t1;
                op[2] = t2;
                op[3] = t3;
            }
        }
        else
        {
            REPEAT(stride, *op = ToLinear8[*wp & mask]; wp++; op++)
            n -= stride;
            while (n > 0)
            {
                REPEAT(stride, *wp = (uint16_t)(*wp + wp[-stride]);
                       *op = ToLinear8[*wp & mask]; wp++; op++)
                n -= stride;
            }
        }
    }
}

/*
 * State block for each open TIFF
 * file using PixarLog compression/decompression.
 */
/**
 * @brief Own PixarLog companding tables predictor prefix and zlib progress.
 * @ingroup libtiff_private_pixarlog
 *
 * Codec-owned state must remain live until cleanup. Internal buffers and
 * dependency objects have the individual ownership described below;
 * borrowed parent methods must remain callable.
 */
typedef struct
{
    /** @brief Predictor prefix, first in codec allocation. */
    TIFFPredictorState predict;
    /** @brief Zlib stream whose internal allocation ends during cleanup. */
    z_stream stream;
    /**
     * @brief Byte capacity of tbuf; set by decode setup and grown on demand by
     * the encoder.
     */
    tmsize_t tbuf_size;
    /** @brief Owned Ext aligned uint16_t code staging, released by cleanup. */
    uint16_t *tbuf;
    /** @brief Samples per interleaved pixel or one for separate data. */
    uint16_t stride;
    /**
     * @brief PLSTATE_INIT_DECODE or PLSTATE_INIT_ENCODE after dependency
     * setup for that direction; never both.
     */
    int state;
    /** @brief Cached application-facing format, initially UNKNOWN. */
    int user_datafmt;
    /** @brief Nonzero if user_datafmt was guessed from the tags. */
    int datafmt_guessed;
    /** @brief BitsPerSample that user_datafmt was guessed from. */
    uint16_t guessed_bitspersample;
    /** @brief SampleFormat that user_datafmt was guessed from. */
    uint16_t guessed_sampleformat;
    /**
     * @brief Cached zlib quality, applied at setup or active parameter update.
     */
    int quality;
#define PLSTATE_INIT_DECODE 0x01
#define PLSTATE_INIT_ENCODE 0x02
#define PLSTATE_INIT (PLSTATE_INIT_DECODE | PLSTATE_INIT_ENCODE)

    /**
     * @brief Borrowed parent getter stored under the declared compatible method
     * typedef.
     */
    TIFFVSetMethod vgetparent;
    /** @brief Borrowed parent setter restored during cleanup. */
    TIFFVSetMethod vsetparent;

    /** @brief Owned Ext float decode table, TSIZEP1 entries. */
    float *ToLinearF;
    /** @brief Owned Ext clipped sixteen-bit decode table. */
    uint16_t *ToLinear16;
    /** @brief Owned Ext clipped eight-bit decode table. */
    unsigned char *ToLinear8;
    /** @brief Owned Ext low-range float-to-code mapping. */
    uint16_t *FromLT2;
    /** @brief Owned Ext 16384-entry lookup for input shifted right two bits. */
    uint16_t *From14;
    /** @brief Owned Ext 256-entry byte-to-code lookup. */
    uint16_t *From8;

} PixarLogState;

/*
 * GCC's static analyser warns that the size of the first table is
 * computed with floating-point arithmetic.  It is computed only from
 * constants, so its value does not depend on the input.
 */
#if defined(__GNUC__) && __GNUC__ >= 13
TIFF_ANALYZER_IGNORE("-Wanalyzer-imprecise-fp-arithmetic")
#endif
/**
 * @brief Build linear/log companding tables for PixarLog sample formats.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires fresh NULL table pointers. Allocates six Ext tables, derives
 * linear low-end and logarithmic high-end mapping, clamps integer decode
 * outputs and reduces sixteen-bit encode lookup to fourteen significant
 * bits. Failure frees new tables and clears state pointers. Writes
 * process-global Fltsize/LogK coefficients; serialise concurrent table
 * initialisation and float encoding externally. Codec owns tables until
 * cleanup; no pixel I/O.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle whose Ext allocator
 * receives the table allocations; serialise handle operations.
 * @param[in,out] sp Borrowed live codec state with fresh table pointers.
 * @return One after table construction, zero on allocation failure.
 */
static int PixarLogMakeTables(TIFF *tif, PixarLogState *sp)
{

    /*
     *    We make several tables here to convert between various external
     *    representations (float, 16-bit, and 8-bit) and the internal
     *    11-bit companded representation.  The 11-bit representation has two
     *    distinct regions.  A linear bottom end up through .018316 in steps
     *    of about .000073, and a region of constant ratio up to about 25.
     *    These floating point numbers are stored in the main table ToLinearF.
     *    All other tables are derived from this one.  The tables (and the
     *    ratios) are continuous at the internal seam.
     */

    int nlin, lt2size;
    int i, j;
    double b, c, linstep, v;
    float *ToLinearF;
    uint16_t *ToLinear16;
    unsigned char *ToLinear8;
    uint16_t *FromLT2;
    uint16_t *From14; /* Really for 16-bit data, but we shift down 2 */
    uint16_t *From8;

    c = log(RATIO);
    nlin = (int)(1. / c); /* nlin must be an integer */
    c = 1. / nlin;
    b = exp(-c * ONE); /* multiplicative scale factor [b*exp(c*ONE) = 1] */
    linstep = b * c * exp(1.);

    LogK1 = (float)(1. / c); /* if (v >= 2)  token = k1*log(v*k2) */
    LogK2 = (float)(1. / b);
    lt2size = (int)(2. / linstep) + 1;
    FromLT2 = (uint16_t *)_TIFFmallocExt(tif, (tmsize_t)lt2size *
                                                  (tmsize_t)sizeof(uint16_t));
    From14 = (uint16_t *)_TIFFmallocExt(tif, 16384 * sizeof(uint16_t));
    From8 = (uint16_t *)_TIFFmallocExt(tif, 256 * sizeof(uint16_t));
    ToLinearF = (float *)_TIFFmallocExt(tif, TSIZEP1 * sizeof(float));
    ToLinear16 = (uint16_t *)_TIFFmallocExt(tif, TSIZEP1 * sizeof(uint16_t));
    ToLinear8 =
        (unsigned char *)_TIFFmallocExt(tif, TSIZEP1 * sizeof(unsigned char));
    if (FromLT2 == NULL || From14 == NULL || From8 == NULL ||
        ToLinearF == NULL || ToLinear16 == NULL || ToLinear8 == NULL)
    {
        if (FromLT2)
        {
            _TIFFfreeExt(tif, FromLT2);
        }
        if (From14)
        {
            _TIFFfreeExt(tif, From14);
        }
        if (From8)
        {
            _TIFFfreeExt(tif, From8);
        }
        if (ToLinearF)
        {
            _TIFFfreeExt(tif, ToLinearF);
        }
        if (ToLinear16)
        {
            _TIFFfreeExt(tif, ToLinear16);
        }
        if (ToLinear8)
        {
            _TIFFfreeExt(tif, ToLinear8);
        }
        sp->FromLT2 = NULL;
        sp->From14 = NULL;
        sp->From8 = NULL;
        sp->ToLinearF = NULL;
        sp->ToLinear16 = NULL;
        sp->ToLinear8 = NULL;
        return 0;
    }

    j = 0;

    for (i = 0; i < nlin; i++)
    {
        v = i * linstep;
        ToLinearF[j++] = (float)v;
    }

    for (i = nlin; i < TSIZE; i++)
    {
        ToLinearF[j++] = (float)(b * exp(c * i));
    }

    ToLinearF[2048] = ToLinearF[2047];

    for (i = 0; i < TSIZEP1; i++)
    {
        v = (double)ToLinearF[i] * 65535.0 + 0.5;
        ToLinear16[i] = (v > 65535.0) ? 65535 : (uint16_t)v;
        v = (double)ToLinearF[i] * 255.0 + 0.5;
        ToLinear8[i] = (v > 255.0) ? 255 : (unsigned char)v;
    }

    j = 0;
    for (i = 0; i < lt2size; i++)
    {
        if ((i * linstep) * (i * linstep) >
            (double)ToLinearF[j] * (double)ToLinearF[j + 1])
        {
            j++;
        }
        FromLT2[i] = (uint16_t)j;
    }

    /*
     * Since we lose info anyway on 16-bit data, we set up a 14-bit
     * table and shift 16-bit values down two bits on input.
     * saves a little table space.
     */
    j = 0;
    for (i = 0; i < 16384; i++)
    {
        while ((i / 16383.) * (i / 16383.) >
               (double)ToLinearF[j] * (double)ToLinearF[j + 1])
        {
            j++;
        }
        From14[i] = (uint16_t)j;
    }

    j = 0;
    for (i = 0; i < 256; i++)
    {
        while ((i / 255.) * (i / 255.) >
               (double)ToLinearF[j] * (double)ToLinearF[j + 1])
        {
            j++;
        }
        From8[i] = (uint16_t)j;
    }

    /* The truncating division is intended: it defines the encoding. */
    /* NOLINTNEXTLINE(bugprone-integer-division) */
    Fltsize = (float)(lt2size / 2);

    sp->ToLinearF = ToLinearF;
    sp->ToLinear16 = ToLinear16;
    sp->ToLinear8 = ToLinear8;
    sp->FromLT2 = FromLT2;
    sp->From14 = From14;
    sp->From8 = From8;

    return 1;
}
#if defined(__GNUC__) && __GNUC__ >= 13
TIFF_ANALYZER_IGNORE_END
#endif

#define PixarLogDecoderState(tif) ((PixarLogState *)(tif)->tif_data)
#define PixarLogEncoderState(tif) ((PixarLogState *)(tif)->tif_data)

static int PixarLogEncode(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s);
static int PixarLogDecode(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s);

#define PIXARLOGDATAFMT_UNKNOWN (-1)

/**
 * @brief Infer the PixarLog user format from depth and sample format.
 * @ingroup libtiff_private_pixarlog
 *
 * Recognises float32, unsigned/void 8/11/16, and signed/void twelve-bit
 * combinations. Reads borrowed directory only, without allocation,
 * diagnostics, I/O or ownership effects.
 *
 * @param[in] td Borrowed current directory metadata.
 * @return Matching PIXARLOGDATAFMT value, or PIXARLOGDATAFMT_UNKNOWN.
 */
static int PixarLogGuessDataFmt(TIFFDirectory *td)
{
    int guess = PIXARLOGDATAFMT_UNKNOWN;
    int format = td->td_sampleformat;

    /* If the user didn't tell us his datafmt,
     * take our best guess from the bitspersample.
     */
    switch (td->td_bitspersample)
    {
        case 32:
            if (format == SAMPLEFORMAT_IEEEFP)
            {
                guess = PIXARLOGDATAFMT_FLOAT;
            }
            break;
        case 16:
            if (format == SAMPLEFORMAT_VOID || format == SAMPLEFORMAT_UINT)
            {
                guess = PIXARLOGDATAFMT_16BIT;
            }
            break;
        case 12:
            if (format == SAMPLEFORMAT_VOID || format == SAMPLEFORMAT_INT)
            {
                guess = PIXARLOGDATAFMT_12BITPICIO;
            }
            break;
        case 11:
            if (format == SAMPLEFORMAT_VOID || format == SAMPLEFORMAT_UINT)
            {
                guess = PIXARLOGDATAFMT_11BITLOG;
            }
            break;
        case 8:
            if (format == SAMPLEFORMAT_VOID || format == SAMPLEFORMAT_UINT)
            {
                guess = PIXARLOGDATAFMT_8BIT;
            }
            break;
        default:
            break;
    }

    return guess;
}

/**
 * @brief Find the size of the application's samples in a PixarLog data format.
 * @ingroup libtiff_private_pixarlog
 *
 * No diagnostics, I/O or ownership effects.
 *
 * @param[in] datafmt PIXARLOGDATAFMT value.
 * @return Bits per sample in memory, or zero for an unknown format.
 */
static uint16_t PixarLogSampleBits(int datafmt)
{
    switch (datafmt)
    {
        case PIXARLOGDATAFMT_FLOAT:
            return 32;
        case PIXARLOGDATAFMT_16BIT:
        case PIXARLOGDATAFMT_12BITPICIO:
        case PIXARLOGDATAFMT_11BITLOG:
            return 16;
        case PIXARLOGDATAFMT_8BIT:
        case PIXARLOGDATAFMT_8BITABGR:
            return 8;
        default:
            return 0;
    }
}

/**
 * @brief Count the rows of the current strip or tile.
 * @ingroup libtiff_private_pixarlog
 *
 * No diagnostics, I/O or ownership effects.
 *
 * @param[in] tif Non-NULL live PixarLog handle whose td_row is the first row
 * of the current strip; not used for a tile.
 * @return Rows, fewer than RowsPerStrip for a short last strip, or zero if
 * ImageLength is not known yet.
 */
static uint32_t PixarLogStrileRows(TIFF *tif)
{
    const TIFFDirectory *td = &tif->tif_dir;
    uint32_t rows;

    if (isTiled(tif))
    {
        return td->td_tilelength;
    }
    rows =
        td->td_row < td->td_imagelength ? td->td_imagelength - td->td_row : 0;
    return rows < td->td_rowsperstrip ? rows : td->td_rowsperstrip;
}

/**
 * @brief Find the size that the tags give the current strip or tile.
 * @ingroup libtiff_private_pixarlog
 *
 * Matches the sizes that TIFFReadEncodedStrip(), TIFFReadEncodedTile() and
 * TIFFWriteEncodedTile() limit a request to, and those that applications get
 * from TIFFVStripSize() and TIFFTileSize(). No I/O or ownership effects.
 *
 * @param[in] tif Non-NULL live PixarLog handle whose td_row is the first row
 * of the current strip.
 * @return Size in bytes, or -1 if the strip has no known size.
 */
static tmsize_t PixarLogStrileTagSize(TIFF *tif)
{
    uint32_t rows;

    if (isTiled(tif))
    {
        return tif->tif_dir.td_tilesize;
    }
    rows = PixarLogStrileRows(tif);
    return rows == 0 ? (tmsize_t)-1 : TIFFVStripSize(tif, rows);
}

/**
 * @brief Refuse a buffer size that was taken from a BitsPerSample which does
 * not match the data format.
 * @ingroup libtiff_private_pixarlog
 *
 * The codec converts samples of the size that the data format gives, but the
 * library and the application can take the size of a scanline, strip or tile
 * from the tags. Setting PIXARLOGDATAFMT makes the two agree. If BitsPerSample
 * is changed afterwards, or the format was guessed from 11 or 12 bits, a size
 * from the tags covers the wrong number of rows, or is larger than a buffer
 * that is right for the samples. Any other size was worked out by the
 * application for its own samples, and is accepted: it does not depend on the
 * tags. If the tags match the format, every size is accepted. Diagnoses a
 * refusal; no allocation, I/O or ownership effects.
 *
 * @param[in] tif Non-NULL live PixarLog handle after a successful setup;
 * serialise handle operations.
 * @param[in] cc Size of the caller's data in bytes.
 * @param[in] scanline Nonzero for a scanline, whose size always comes from
 * the tags, zero for the current strip or tile.
 * @return One if the size can be used, zero if it is refused.
 */
static int PixarLogCheckSize(TIFF *tif, tmsize_t cc, int scanline)
{
    static const char module[] = "PixarLogCheckSize";
    const PixarLogState *sp = PixarLogDecoderState(tif);
    const TIFFDirectory *td = &tif->tif_dir;
    const uint16_t bits = PixarLogSampleBits(sp->user_datafmt);

    /* The codec diagnoses an unknown format itself. */
    if (bits == 0 || bits == td->td_bitspersample ||
        (!scanline && cc != PixarLogStrileTagSize(tif)))
    {
        return (1);
    }
    TIFFErrorExtR(tif, module,
                  "A size of %" TIFF_SSIZE_FORMAT
                  " bytes comes from BitsPerSample %" PRIu16
                  ", but the PixarLog data format has %" PRIu16 "-bit samples",
                  cc, td->td_bitspersample, bits);
    return (0);
}

#ifndef multiply_ms_defined

/** @brief prevents duplicated definition in CMake unity builds */
#define multiply_ms_defined

/* to make -Wunused-macros happy... */
#ifdef multiply_ms_defined
#endif

/**
 * @brief Multiply positive buffer extents with signed-size checking.
 * @ingroup libtiff_private_pixarlog
 *
 * Delegates to _TIFFMultiplySSize with the calling handle and label, so a
 * rejected or overflowed product is reported through the per-handle error
 * handler. No allocation, I/O, state or ownership effects.
 *
 * @param[in] tif Open TIFF handle used to report a rejection.
 * @param[in] module Name of the calling function, used as the message label.
 * @param[in] m1 Nonnegative first extent.
 * @param[in] m2 Nonnegative second extent.
 * @return Positive checked product, or zero for zero/rejected/overflowed
 * operands.
 */
static tmsize_t multiply_ms(TIFF *tif, const char *module, tmsize_t m1,
                            tmsize_t m2)
{
    return _TIFFMultiplySSize(tif, m1, m2, module);
}

#endif /* multiply_ms_defined */

/**
 * @brief Add positive buffer extents with signed overflow rejection.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires nonnegative operands, asserted in debug builds. Treats either
 * zero as a prior failure sentinel rather than an arithmetic identity. No
 * allocation, I/O, diagnostics, state or ownership effects.
 *
 * @param[in] m1 Nonnegative first extent.
 * @param[in] m2 Nonnegative second extent.
 * @return Positive sum, or zero for a zero operand or overflow.
 */
static tmsize_t add_ms(tmsize_t m1, tmsize_t m2)
{
    assert(m1 >= 0 && m2 >= 0);
    /* if either input is zero, assume overflow already occurred */
    if (m1 == 0 || m2 == 0 || m1 > TIFF_TMSIZE_T_MAX - m2)
    {
        return 0;
    }

    return m1 + m2;
}

/**
 * @brief Accept PixarLog tag fixup without changes.
 * @ingroup libtiff_private_pixarlog
 *
 * No allocation, I/O, diagnostics, state or ownership effects.
 *
 * @param[in] tif Unused PixarLog handle.
 * @return One unconditionally.
 */
static int PixarLogFixupTags(TIFF *tif)
{
    (void)tif;
    return (1);
}

/**
 * @brief Allocate companded row storage and initialise PixarLog inflation.
 * @ingroup libtiff_private_pixarlog
 *
 * Ends a stream set up for encoding, then returns immediately if the stream
 * is already set up for decoding. Disables ordinary postdecode swapping,
 * derives positive sample stride, sizes tile/strip staging with an extra
 * stride through checked size helpers, replaces any staging with new Ext
 * storage, guesses user format if needed and calls inflateInit. Detected
 * format/dependency errors and extent multiplication overflow diagnose; an
 * add overflow and ordinary allocation failure have no explicit diagnostic.
 * Failure can change postdecode/stride and releases staging on specified
 * format/dependency paths; no rollback or caller ownership transfer.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 * @return One after setup/already initialised, zero on
 * extent/allocation/format/dependency failure.
 */
static int PixarLogSetupDecode(TIFF *tif)
{
    static const char module[] = "PixarLogSetupDecode";
    TIFFDirectory *td = &tif->tif_dir;
    PixarLogState *sp = PixarLogDecoderState(tif);
    tmsize_t tbuf_size;
    uint32_t segment_width, segment_height;

    assert(sp != NULL);

    /* If we were last encoding, terminate this mode. */
    if (sp->state & PLSTATE_INIT_ENCODE)
    {
        deflateEnd(&sp->stream);
        sp->state &= ~PLSTATE_INIT_ENCODE;
    }

    /* This function can possibly be called several times by */
    /* PredictorSetupDecode() if this function succeeds but */
    /* PredictorSetup() fails */
    if ((sp->state & PLSTATE_INIT_DECODE) != 0)
    {
        return 1;
    }

    if (isTiled(tif))
    {
        segment_width = td->td_tilewidth;
        segment_height = td->td_tilelength;
    }
    else
    {
        segment_width = td->td_imagewidth;
        segment_height = td->td_rowsperstrip;
        if (segment_height > td->td_imagelength)
        {
            segment_height = td->td_imagelength;
        }
    }

    /* Make sure no byte swapping happens on the data
     * after decompression. */
    tif->tif_postdecode = _TIFFNoPostDecode;

    /* for some reason, we can't do this in TIFFInitPixarLog */

    sp->stride =
        (td->td_planarconfig == PLANARCONFIG_CONTIG ? td->td_samplesperpixel
                                                    : 1);
    /* multiply_ms() reports its own failures. Stop at the first one rather
     * than pass its zero result on to be reported again. */
    tbuf_size = multiply_ms(tif, module, sp->stride, segment_width);
    if (tbuf_size != 0)
    {
        tbuf_size = multiply_ms(tif, module, tbuf_size, segment_height);
    }
    if (tbuf_size != 0)
    {
        tbuf_size =
            multiply_ms(tif, module, tbuf_size, (tmsize_t)sizeof(uint16_t));
    }
    /* add one more stride in case input ends mid-stride */
    tbuf_size =
        add_ms(tbuf_size, (tmsize_t)sizeof(uint16_t) * (tmsize_t)sp->stride);
    if (tbuf_size == 0)
    {
        return (0); /* TODO: this is an error return without error report
                       through TIFFErrorExt */
    }
    /* Release any buffer the encoder sized for its own input. */
    _TIFFfreeExt(tif, sp->tbuf);
    sp->tbuf_size = 0;
    sp->tbuf = (uint16_t *)_TIFFmallocExt(tif, tbuf_size);
    if (sp->tbuf == NULL)
    {
        return (0);
    }
    sp->tbuf_size = tbuf_size;
    if (sp->user_datafmt == PIXARLOGDATAFMT_UNKNOWN)
    {
        sp->user_datafmt = PixarLogGuessDataFmt(td);
        sp->datafmt_guessed = 1;
        sp->guessed_bitspersample = td->td_bitspersample;
        sp->guessed_sampleformat = td->td_sampleformat;
    }
    if (sp->user_datafmt == PIXARLOGDATAFMT_UNKNOWN)
    {
        _TIFFfreeExt(tif, sp->tbuf);
        sp->tbuf = NULL;
        sp->tbuf_size = 0;
        TIFFErrorExtR(tif, module,
                      "PixarLog compression can't handle bits depth/data "
                      "format combination (depth: %" PRIu16 ")",
                      td->td_bitspersample);
        return (0);
    }

    if (inflateInit(&sp->stream) != Z_OK)
    {
        _TIFFfreeExt(tif, sp->tbuf);
        sp->tbuf = NULL;
        sp->tbuf_size = 0;
        TIFFErrorExtR(tif, module, "%s",
                      sp->stream.msg ? sp->stream.msg : "(null)");
        return (0);
    }
    else
    {
        sp->state |= PLSTATE_INIT_DECODE;
        return (1);
    }
}

/*
 * Setup state for decoding a strip.
 */
/**
 * @brief Reset PixarLog inflation over the current raw strile.
 * @ingroup libtiff_private_pixarlog
 *
 * Runs decode setup first if the stream is not set up for decoding, as
 * after a write on the same handle. Attaches raw input, rejects a raw
 * extent that does not round-trip through zlib uInt and calls inflateReset.
 * Dependency state can change; no direct client I/O or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 * @param[in] s Unused sample-plane argument.
 * @return One on reset success, zero on setup failure or size/reset
 * rejection.
 */
static int PixarLogPreDecode(TIFF *tif, uint16_t s)
{
    static const char module[] = "PixarLogPreDecode";
    PixarLogState *sp = PixarLogDecoderState(tif);

    (void)s;
    assert(sp != NULL);
    /* The stream may have been set up for encoding instead, by a write
     * on the same handle. */
    if ((sp->state & PLSTATE_INIT_DECODE) == 0 && !tif->tif_setupdecode(tif))
    {
        tif->tif_flags &= ~TIFF_CODERSETUP;
        return (0);
    }
    sp->stream.next_in = tif->tif_rawdata;
    assert(sizeof(sp->stream.avail_in) == 4); /* if this assert gets raised,
         we need to simplify this code to reflect a ZLib that is likely updated
         to deal with 8byte memory sizes, though this code will respond
         appropriately even before we simplify it */
    sp->stream.avail_in = (uInt)tif->tif_rawcc;
    if ((tmsize_t)sp->stream.avail_in != tif->tif_rawcc)
    {
        TIFFErrorExtR(tif, module, "ZLib cannot deal with buffers this size");
        return (0);
    }
    return (inflateReset(&sp->stream) == Z_OK);
}

/**
 * @brief Inflate companded samples and convert complete PixarLog output rows.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires successful predecode, positive stride/row width, representable
 * whole-row extents and adequate format-specific caller storage. Inflates
 * into bounded tbuf, commits raw cursors on success, swaps code words when
 * needed, accumulates prediction and converts to the selected output
 * format. A partial final sample row is warned/truncated and its unproduced
 * output tail zeroed. Error paths generally clear requested output and
 * diagnose after dependency state can change. For three-channel ABGR
 * output, occ must be a positive whole number of expanded rows (four bytes
 * per pixel), and that many rows of three-sample codes are decoded; note
 * that TIFFReadEncodedStrip() limits occ to the three-byte-per-pixel strip
 * size. No ownership transfer; dependency allocations can occur, no direct
 * client I/O.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 * @param[out] op Borrowed writable format-specific output for the requested
 * complete samples/rows; ABGR stride three requires four bytes per pixel.
 * @param[in] occ Nonnegative requested output bytes in the selected user
 * format.
 * @param[in] s Unused sample-plane argument.
 * @return One after accepted conversion including warned truncation, zero
 * on detected format/extent/inflate failure.
 */
static int PixarLogDecode(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s)
{
    static const char module[] = "PixarLogDecode";
    TIFFDirectory *td = &tif->tif_dir;
    PixarLogState *sp = PixarLogDecoderState(tif);
    tmsize_t i;
    tmsize_t nsamples;
    tmsize_t llen;
    uint32_t row_width;
    uint16_t *up;
    uint8_t *op_start = op;

    switch (sp->user_datafmt)
    {
        case PIXARLOGDATAFMT_FLOAT:
            nsamples = (tmsize_t)((uint64_t)occ /
                                  sizeof(float)); /* XXX float == 32 bits */
            break;
        case PIXARLOGDATAFMT_16BIT:
        case PIXARLOGDATAFMT_12BITPICIO:
        case PIXARLOGDATAFMT_11BITLOG:
            nsamples =
                (tmsize_t)((uint64_t)occ /
                           sizeof(uint16_t)); /* XXX uint16_t == 16 bits */
            break;
        case PIXARLOGDATAFMT_8BIT:
        case PIXARLOGDATAFMT_8BITABGR:
            nsamples = occ;
            break;
        default:
            TIFFErrorExtR(tif, module,
                          "%" PRIu16 " bit input not supported in PixarLog",
                          td->td_bitspersample);
            memset(op, 0, (size_t)occ);
            return 0;
    }

    row_width = isTiled(tif) ? td->td_tilewidth : td->td_imagewidth;
    /* stride (≤ td_samplesperpixel, max 65535) × row_width: fits tmsize_t */
    llen = (tmsize_t)sp->stride * row_width;

    /* Fix: ABGR with stride=3 expands 3 samples to 4 output bytes per pixel */
    if (sp->user_datafmt == PIXARLOGDATAFMT_8BITABGR && sp->stride == 3)
    {
        /* row_width × 4: fits tmsize_t (row_width is uint32) */
        tmsize_t required = (tmsize_t)row_width * 4;
        tmsize_t max_rows;

        /*
         * Ensure at least one expanded output row fits.
         */
        if (occ < required)
        {
            TIFFErrorExtR(tif, module,
                          "Output buffer too small for PixarLog ABGR data");
            memset(op, 0, (size_t)occ);
            return (0);
        }

        /*
         * The caller-provided output buffer size must represent a whole
         * number of expanded ABGR scanlines.
         */
        if (occ % required)
        {
            TIFFErrorExtR(
                tif, module,
                "Fractional scanline not supported for PixarLog ABGR data");
            memset(op, 0, (size_t)occ);
            return (0);
        }

        /*
         * PixarLogDecode() may process multiple rows per call
         * (e.g. strip decoding). nsamples was set from occ, which counts
         * output bytes (four per pixel), but it must count decoded
         * samples (three per pixel). Decode exactly the whole expanded
         * rows that fit in occ, so the loop below, which writes
         * `required` bytes per row of llen samples, writes max_rows *
         * required == occ bytes and never more.
         */
        max_rows = occ / required;
        nsamples = max_rows * llen;
    }

    (void)s;
    assert(sp != NULL);

    sp->stream.next_in = tif->tif_rawcp;
    sp->stream.avail_in = (uInt)tif->tif_rawcc;

    sp->stream.next_out = (unsigned char *)sp->tbuf;
    assert(sizeof(sp->stream.avail_out) == 4); /* if this assert gets raised,
         we need to simplify this code to reflect a ZLib that is likely updated
         to deal with 8byte memory sizes, though this code will respond
         appropriately even before we simplify it */
    sp->stream.avail_out = (uInt)((unsigned long)nsamples * sizeof(uint16_t));
    if (sp->stream.avail_out != (unsigned long)nsamples * sizeof(uint16_t))
    {
        TIFFErrorExtR(tif, module, "ZLib cannot deal with buffers this size");
        memset(op, 0, (size_t)occ);
        return (0);
    }
    /* Check that we will not fill more than what was allocated */
    if ((tmsize_t)sp->stream.avail_out > sp->tbuf_size)
    {
        TIFFErrorExtR(tif, module, "sp->stream.avail_out > sp->tbuf_size");
        memset(op, 0, (size_t)occ);
        return (0);
    }
    do
    {
        int state = inflate(&sp->stream, Z_PARTIAL_FLUSH);
        if (state == Z_STREAM_END)
        {
            break; /* XXX */
        }
        if (state == Z_DATA_ERROR)
        {
            TIFFErrorExtR(tif, module,
                          "Decoding error at scanline %" PRIu32 ", %s",
                          tif->tif_dir.td_row,
                          sp->stream.msg ? sp->stream.msg : "(null)");
            memset(op, 0, (size_t)occ);
            return (0);
        }
        if (state != Z_OK)
        {
            TIFFErrorExtR(tif, module, "ZLib error: %s",
                          sp->stream.msg ? sp->stream.msg : "(null)");
            memset(op, 0, (size_t)occ);
            return (0);
        }
    } while (sp->stream.avail_out > 0);

    /* hopefully, we got all the bytes we needed */
    if (sp->stream.avail_out != 0)
    {
        TIFFErrorExtR(tif, module,
                      "Not enough data at scanline %" PRIu32
                      " (short %u bytes)",
                      tif->tif_dir.td_row, sp->stream.avail_out);
        memset(op, 0, (size_t)occ);
        return (0);
    }

    tif->tif_rawcp = sp->stream.next_in;
    tif->tif_rawcc = sp->stream.avail_in;

    up = sp->tbuf;
    /* Swap bytes in the data if from a different endian machine. */
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfShort(up, nsamples);
    }

    /*
     * if llen is not an exact multiple of nsamples, the decode operation
     * may overflow the output buffer, so truncate it enough to prevent
     * that but still salvage as much data as possible.
     */
    if (nsamples % llen)
    {
        TIFFWarningExtR(tif, module,
                        "stride %" TIFF_SSIZE_FORMAT
                        " is not a multiple of sample count, "
                        "%" TIFF_SSIZE_FORMAT ", data truncated.",
                        llen, nsamples);
        nsamples -= nsamples % llen;
    }

    for (i = 0; i < nsamples; i += llen, up += llen)
    {
        switch (sp->user_datafmt)
        {
            case PIXARLOGDATAFMT_FLOAT:
                horizontalAccumulateF(up, llen, sp->stride, op, sp->ToLinearF);
                op += (unsigned long)llen * sizeof(float);
                break;
            case PIXARLOGDATAFMT_16BIT:
                horizontalAccumulate16(up, llen, sp->stride, op,
                                       sp->ToLinear16);
                op += (unsigned long)llen * sizeof(uint16_t);
                break;
            case PIXARLOGDATAFMT_12BITPICIO:
                horizontalAccumulate12(up, llen, sp->stride, op, sp->ToLinearF);
                op += (unsigned long)llen * sizeof(int16_t);
                break;
            case PIXARLOGDATAFMT_11BITLOG:
                horizontalAccumulate11(up, llen, sp->stride, op);
                op += (unsigned long)llen * sizeof(uint16_t);
                break;
            case PIXARLOGDATAFMT_8BIT:
                horizontalAccumulate8(up, llen, sp->stride, (unsigned char *)op,
                                      sp->ToLinear8);
                op += (unsigned long)llen * sizeof(unsigned char);
                break;
            case PIXARLOGDATAFMT_8BITABGR:
                horizontalAccumulate8abgr(up, llen, sp->stride,
                                          (unsigned char *)op, sp->ToLinear8);

                /* For stride == 3 (RGB), horizontalAccumulate8abgr expands to 4
                 * bytes/pixel (ABGR) */
                if (sp->stride == 3)
                {
                    op += (unsigned long)row_width * 4;
                }
                else
                {
                    op += (unsigned long)llen * sizeof(unsigned char);
                }
                break;
            default:
                TIFFErrorExtR(tif, module, "Unsupported bits/sample: %" PRIu16,
                              td->td_bitspersample);
                memset(op, 0, (size_t)occ);
                return (0);
        }
    }

    /* A partial final row was not reconstructed. Do not expose its old data. */
    if (op - op_start < occ)
    {
        memset(op, 0, (size_t)(occ - (op - op_start)));
    }

    return (1);
}

/**
 * @brief Clear the output of a decode whose size was refused.
 * @ingroup libtiff_private_pixarlog
 *
 * Clears no more than the samples of the data format need: the refused size
 * can be larger than the caller's buffer.
 *
 * @param[in] tif Non-NULL live PixarLog handle after a successful setup.
 * @param[out] op Writable buffer for rows rows of samples or occ bytes,
 * whichever is smaller.
 * @param[in] occ Positive refused size in bytes.
 * @param[in] rows Rows requested.
 */
static void PixarLogClearRefused(TIFF *tif, uint8_t *op, tmsize_t occ,
                                 uint32_t rows)
{
    const PixarLogState *sp = PixarLogDecoderState(tif);
    const TIFFDirectory *td = &tif->tif_dir;
    const uint32_t width = isTiled(tif) ? td->td_tilewidth : td->td_imagewidth;
    /* At most 65535 * 4 * width: fits uint64_t. */
    const uint64_t rowsize =
        sp->user_datafmt == PIXARLOGDATAFMT_8BITABGR && sp->stride == 3
            ? (uint64_t)width * 4
            : (uint64_t)width * sp->stride *
                  (PixarLogSampleBits(sp->user_datafmt) / 8U);
    uint64_t size = (uint64_t)occ;

    if (rows != 0 && size / rows >= rowsize)
    {
        size = rowsize * rows;
    }
    memset(op, 0, (size_t)size);
}

/**
 * @brief Decode one PixarLog scanline.
 * @ingroup libtiff_private_pixarlog
 *
 * TIFFReadScanline() takes the size from the tags, so it is refused if they do
 * not match the data format; see PixarLogCheckSize(). Otherwise as
 * PixarLogDecode().
 *
 * @param[in,out] tif Non-NULL live PixarLog handle after a successful
 * predecode; serialise handle operations.
 * @param[out] op Writable buffer for one row of samples.
 * @param[in] occ Scanline size in bytes.
 * @param[in] s Unused sample-plane argument.
 * @return One on success, zero on failure.
 */
static int PixarLogDecodeRow(TIFF *tif, uint8_t *op, tmsize_t occ, uint16_t s)
{
    if (!PixarLogCheckSize(tif, occ, 1))
    {
        PixarLogClearRefused(tif, op, occ, 1);
        return (0);
    }
    return PixarLogDecode(tif, op, occ, s);
}

/**
 * @brief Decode a PixarLog strip or tile, or its first rows.
 * @ingroup libtiff_private_pixarlog
 *
 * Refuses a size that was taken from tags which do not match the data format;
 * see PixarLogCheckSize(). Otherwise as PixarLogDecode().
 *
 * @param[in,out] tif Non-NULL live PixarLog handle after a successful
 * predecode; serialise handle operations.
 * @param[out] op Writable buffer for the samples.
 * @param[in] occ Requested size in bytes.
 * @param[in] s Unused sample-plane argument.
 * @return One on success, zero on failure.
 */
static int PixarLogDecodeStrile(TIFF *tif, uint8_t *op, tmsize_t occ,
                                uint16_t s)
{
    if (!PixarLogCheckSize(tif, occ, 0))
    {
        PixarLogClearRefused(tif, op, occ, PixarLogStrileRows(tif));
        return (0);
    }
    return PixarLogDecode(tif, op, occ, s);
}

/**
 * @brief Allocate PixarLog code staging and initialise zlib deflation.
 * @ingroup libtiff_private_pixarlog
 *
 * Disables ordinary pre-encode swapping of the caller's host-order samples
 * and ends a stream set up for decoding, keeping its code staging. Guesses
 * the user format, then, unless the stream is already set up
 * for encoding, calls deflateInit at cached quality. Does not allocate code
 * staging: PixarLogEncode() sizes it from the data actually supplied, since
 * RowsPerStrip may be unset or (uint32_t)-1 and a tiled image is not sized
 * by strips. Failure can leave modified state for cleanup. No pixel I/O or
 * caller ownership transfer.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 * @return One after setup, zero on format/dependency failure.
 */
static int PixarLogSetupEncode(TIFF *tif)
{
    static const char module[] = "PixarLogSetupEncode";
    TIFFDirectory *td = &tif->tif_dir;
    PixarLogState *sp = PixarLogEncoderState(tif);

    assert(sp != NULL);

    /* The caller's samples are in host byte order. Make sure the write
     * path does not byte swap them before encoding: PixarLogEncode()
     * swaps the code words instead. */
    tif->tif_postdecode = _TIFFNoPostDecode;

    /* If we were last decoding, terminate this mode. The decoder's tbuf
     * is kept: PixarLogEncode() grows it as needed. */
    if (sp->state & PLSTATE_INIT_DECODE)
    {
        inflateEnd(&sp->stream);
        sp->state &= ~PLSTATE_INIT_DECODE;
    }

    /* sp->tbuf is sized in PixarLogEncode() from the amount of data to
     * encode: td_rowsperstrip is (uint32_t)-1 for tiled images and when
     * RowsPerStrip is not set, and the image may still grow. */
    if (sp->user_datafmt == PIXARLOGDATAFMT_UNKNOWN)
    {
        sp->user_datafmt = PixarLogGuessDataFmt(td);
        sp->datafmt_guessed = 1;
        sp->guessed_bitspersample = td->td_bitspersample;
        sp->guessed_sampleformat = td->td_sampleformat;
    }
    if (sp->user_datafmt == PIXARLOGDATAFMT_UNKNOWN)
    {
        TIFFErrorExtR(tif, module,
                      "PixarLog compression can't handle %" PRIu16
                      " bit linear encodings",
                      td->td_bitspersample);
        return (0);
    }

    /* This function can possibly be called several times by */
    /* PredictorSetupEncode() if this function succeeds but */
    /* PredictorSetup() fails. Do not initialise the stream twice. */
    if ((sp->state & PLSTATE_INIT_ENCODE) != 0)
    {
        return 1;
    }

    if (deflateInit(&sp->stream, sp->quality) != Z_OK)
    {
        TIFFErrorExtR(tif, module, "%s",
                      sp->stream.msg ? sp->stream.msg : "(null)");
        return (0);
    }
    else
    {
        sp->state |= PLSTATE_INIT_ENCODE;
        return (1);
    }
}

/*
 * Reset encoding state at the start of a strip.
 */
/**
 * @brief Reset PixarLog deflation with the current raw output buffer.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive usable raw capacity. Runs encode setup first if the
 * stream is not set up for encoding, as after a read on the same handle, and
 * sets the sample stride for this strip or tile.
 * Attaches raw output, checks uInt round-trip conversion and calls
 * deflateReset. No payload flush or ownership transfer; dependency state
 * can change on reset failure.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 * @param[in] s Unused sample-plane argument.
 * @return One on reset success, zero on setup failure or size/reset
 * rejection.
 */
static int PixarLogPreEncode(TIFF *tif, uint16_t s)
{
    static const char module[] = "PixarLogPreEncode";
    const TIFFDirectory *td = &tif->tif_dir;
    PixarLogState *sp = PixarLogEncoderState(tif);

    (void)s;
    assert(sp != NULL);
    /* The stream may have been set up for decoding instead, by a read
     * on the same handle. */
    if ((sp->state & PLSTATE_INIT_ENCODE) == 0 && !tif->tif_setupencode(tif))
    {
        tif->tif_flags &= ~TIFF_CODERSETUP;
        return (0);
    }
    /* Not done in the setup: TIFFFlush() in update mode lets these tags
     * change while the encoder stays set up. */
    sp->stride =
        (td->td_planarconfig == PLANARCONFIG_CONTIG ? td->td_samplesperpixel
                                                    : 1);
    sp->stream.next_out = tif->tif_rawdata;
    assert(sizeof(sp->stream.avail_out) == 4); /* if this assert gets raised,
         we need to simplify this code to reflect a ZLib that is likely updated
         to deal with 8byte memory sizes, though this code will respond
         appropriately even before we simplify it */
    sp->stream.avail_out = (uInt)tif->tif_rawdatasize;
    if ((tmsize_t)sp->stream.avail_out != tif->tif_rawdatasize)
    {
        TIFFErrorExtR(tif, module, "ZLib cannot deal with buffers this size");
        return (0);
    }
    return (deflateReset(&sp->stream) == Z_OK);
}

/**
 * @brief Compand native float32 samples and difference eleven-bit codes.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, disjoint
 * input/code storage and initialised mapping coefficients/tables. Keeps
 * first-pixel codes then stores horizontal code differences modulo 2048.
 * Float negatives and NaNs clamp to zero, values above 24.2 cap at 2047 and
 * intermediate values use linear/log mapping.
 * Reads global coefficients that table setup writes. Native memcpy load
 * helpers allow unaligned public wide input; code output remains uint16_t
 * aligned. No allocation, I/O, diagnostics, retained pointers, ownership
 * transfer or status result.
 *
 * @param[in] ip Borrowed complete n-sample input, native byte order.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] wp Aligned n-entry uint16_t code output.
 * @param[in] FromLT2 Borrowed initialised low-range float companding table
 * matching global coefficients.
 */
static void horizontalDifferenceF(const uint8_t *ip, tmsize_t n, int stride,
                                  uint16_t *wp, uint16_t *FromLT2)
{
    int32_t r1, g1, b1, a1, r2, g2, b2, a2, mask;
    float fltsize = Fltsize;

#define CLAMP(v)                                                               \
    (!((v) >= (float)0.) ? 0                                                   \
     : ((v) < (float)2.) ? FromLT2[(int)((v) * fltsize)]                       \
     : ((v) > (float)24.2)                                                     \
         ? 2047                                                                \
         : (double)LogK1 * log((double)(v) * (double)LogK2) + 0.5)

    mask = CODE_MASK;
    if (n >= stride)
    {
        if (stride == 3)
        {
            r2 = wp[0] = (uint16_t)CLAMP(PixarLogLoadFloatNativeUnaligned(ip));
            g2 = wp[1] = (uint16_t)CLAMP(
                PixarLogLoadFloatNativeUnaligned(ip + sizeof(float)));
            b2 = wp[2] = (uint16_t)CLAMP(
                PixarLogLoadFloatNativeUnaligned(ip + 2 * sizeof(float)));
            n -= 3;
            while (n > 0)
            {
                n -= 3;
                wp += 3;
                ip += 3 * sizeof(float);
                r1 = (int32_t)CLAMP(PixarLogLoadFloatNativeUnaligned(ip));
                wp[0] = (uint16_t)((r1 - r2) & mask);
                r2 = r1;
                g1 = (int32_t)CLAMP(
                    PixarLogLoadFloatNativeUnaligned(ip + sizeof(float)));
                wp[1] = (uint16_t)((g1 - g2) & mask);
                g2 = g1;
                b1 = (int32_t)CLAMP(
                    PixarLogLoadFloatNativeUnaligned(ip + 2 * sizeof(float)));
                wp[2] = (uint16_t)((b1 - b2) & mask);
                b2 = b1;
            }
        }
        else if (stride == 4)
        {
            r2 = wp[0] = (uint16_t)CLAMP(PixarLogLoadFloatNativeUnaligned(ip));
            g2 = wp[1] = (uint16_t)CLAMP(
                PixarLogLoadFloatNativeUnaligned(ip + sizeof(float)));
            b2 = wp[2] = (uint16_t)CLAMP(
                PixarLogLoadFloatNativeUnaligned(ip + 2 * sizeof(float)));
            a2 = wp[3] = (uint16_t)CLAMP(
                PixarLogLoadFloatNativeUnaligned(ip + 3 * sizeof(float)));
            n -= 4;
            while (n > 0)
            {
                n -= 4;
                wp += 4;
                ip += 4 * sizeof(float);
                r1 = (int32_t)CLAMP(PixarLogLoadFloatNativeUnaligned(ip));
                wp[0] = (uint16_t)((r1 - r2) & mask);
                r2 = r1;
                g1 = (int32_t)CLAMP(
                    PixarLogLoadFloatNativeUnaligned(ip + sizeof(float)));
                wp[1] = (uint16_t)((g1 - g2) & mask);
                g2 = g1;
                b1 = (int32_t)CLAMP(
                    PixarLogLoadFloatNativeUnaligned(ip + 2 * sizeof(float)));
                wp[2] = (uint16_t)((b1 - b2) & mask);
                b2 = b1;
                a1 = (int32_t)CLAMP(
                    PixarLogLoadFloatNativeUnaligned(ip + 3 * sizeof(float)));
                wp[3] = (uint16_t)((a1 - a2) & mask);
                a2 = a1;
            }
        }
        else
        {
            REPEAT(stride, wp[0] = (uint16_t)CLAMP(
                               PixarLogLoadFloatNativeUnaligned(ip));
                   wp++; ip += sizeof(float))
            n -= stride;
            while (n > 0)
            {
                REPEAT(
                    stride,
                    wp[0] =
                        (uint16_t)(((int32_t)CLAMP(
                                        PixarLogLoadFloatNativeUnaligned(ip)) -
                                    (int32_t)CLAMP(
                                        PixarLogLoadFloatNativeUnaligned(
                                            ip -
                                            (tmsize_t)stride *
                                                (tmsize_t)sizeof(float)))) &
                                   mask);
                    wp++; ip += sizeof(float))
                n -= stride;
            }
        }
    }
}

/**
 * @brief Compand native unsigned sixteen-bit samples and difference eleven-bit
 * codes.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, disjoint
 * input/code storage and an initialised From14 table. Keeps first-pixel
 * codes then stores horizontal code differences modulo 2048. Sixteen-bit
 * input is reduced to fourteen significant lookup bits. Native memcpy load
 * helpers allow unaligned input; code output remains uint16_t aligned. Does
 * nothing when n is less than stride. No allocation, I/O, diagnostics,
 * retained pointers, ownership transfer or status result.
 *
 * @param[in] ip Borrowed n native-order uint16_t input samples; unaligned
 * allowed.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] wp Aligned n-entry uint16_t code output.
 * @param[in] From14 Borrowed initialised 16384-entry high-fourteen-bit
 * input table.
 */
static void horizontalDifference16(const uint8_t *ip, tmsize_t n, int stride,
                                   unsigned short *wp, uint16_t *From14)
{
    int r1, g1, b1, a1, r2, g2, b2, a2, mask;

/* assumption is unsigned pixel values */
#undef CLAMP
#define CLAMP(v) From14[(v) >> 2]

    mask = CODE_MASK;
    if (n >= stride)
    {
        if (stride == 3)
        {
            r2 = wp[0] = CLAMP(PixarLogLoad16NativeUnaligned(ip));
            g2 = wp[1] =
                CLAMP(PixarLogLoad16NativeUnaligned(ip + sizeof(uint16_t)));
            b2 = wp[2] =
                CLAMP(PixarLogLoad16NativeUnaligned(ip + 2 * sizeof(uint16_t)));
            n -= 3;
            while (n > 0)
            {
                n -= 3;
                wp += 3;
                ip += 3 * sizeof(uint16_t);
                r1 = CLAMP(PixarLogLoad16NativeUnaligned(ip));
                wp[0] = (uint16_t)((r1 - r2) & mask);
                r2 = r1;
                g1 =
                    CLAMP(PixarLogLoad16NativeUnaligned(ip + sizeof(uint16_t)));
                wp[1] = (uint16_t)((g1 - g2) & mask);
                g2 = g1;
                b1 = CLAMP(
                    PixarLogLoad16NativeUnaligned(ip + 2 * sizeof(uint16_t)));
                wp[2] = (uint16_t)((b1 - b2) & mask);
                b2 = b1;
            }
        }
        else if (stride == 4)
        {
            r2 = wp[0] = CLAMP(PixarLogLoad16NativeUnaligned(ip));
            g2 = wp[1] =
                CLAMP(PixarLogLoad16NativeUnaligned(ip + sizeof(uint16_t)));
            b2 = wp[2] =
                CLAMP(PixarLogLoad16NativeUnaligned(ip + 2 * sizeof(uint16_t)));
            a2 = wp[3] =
                CLAMP(PixarLogLoad16NativeUnaligned(ip + 3 * sizeof(uint16_t)));
            n -= 4;
            while (n > 0)
            {
                n -= 4;
                wp += 4;
                ip += 4 * sizeof(uint16_t);
                r1 = CLAMP(PixarLogLoad16NativeUnaligned(ip));
                wp[0] = (uint16_t)((r1 - r2) & mask);
                r2 = r1;
                g1 =
                    CLAMP(PixarLogLoad16NativeUnaligned(ip + sizeof(uint16_t)));
                wp[1] = (uint16_t)((g1 - g2) & mask);
                g2 = g1;
                b1 = CLAMP(
                    PixarLogLoad16NativeUnaligned(ip + 2 * sizeof(uint16_t)));
                wp[2] = (uint16_t)((b1 - b2) & mask);
                b2 = b1;
                a1 = CLAMP(
                    PixarLogLoad16NativeUnaligned(ip + 3 * sizeof(uint16_t)));
                wp[3] = (uint16_t)((a1 - a2) & mask);
                a2 = a1;
            }
        }
        else
        {
            REPEAT(stride, wp[0] = CLAMP(PixarLogLoad16NativeUnaligned(ip));
                   wp++; ip += sizeof(uint16_t))
            n -= stride;
            while (n > 0)
            {
                REPEAT(
                    stride,
                    wp[0] =
                        (uint16_t)((CLAMP(PixarLogLoad16NativeUnaligned(ip)) -
                                    CLAMP(PixarLogLoad16NativeUnaligned(
                                        ip - (tmsize_t)stride *
                                                 (tmsize_t)sizeof(uint16_t)))) &
                                   mask);
                    wp++; ip += sizeof(uint16_t))
                n -= stride;
            }
        }
    }
}

/**
 * @brief Compand unsigned eight-bit samples and difference eleven-bit codes.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires positive stride and n complete interleaved samples, disjoint
 * input/code storage and an initialised From8 table. Keeps first-pixel codes
 * then stores horizontal code differences modulo 2048. Uses all eight input
 * bits for lookup. Does nothing when n is less than stride. No allocation,
 * I/O, diagnostics, retained pointers, ownership transfer or status result.
 *
 * @param[in] ip Borrowed n input bytes.
 * @param[in] n Nonnegative sample count divisible by positive stride;
 * buffers must cover complete rows.
 * @param[in] stride Positive samples per interleaved pixel, or one for
 * separate data.
 * @param[out] wp Aligned n-entry uint16_t code output.
 * @param[in] From8 Borrowed initialised 256-entry input table.
 */
static void horizontalDifference8(unsigned char *ip, tmsize_t n, int stride,
                                  unsigned short *wp, uint16_t *From8)
{
    int r1, g1, b1, a1, r2, g2, b2, a2, mask;

#undef CLAMP
#define CLAMP(v) (From8[(v)])

    mask = CODE_MASK;
    if (n >= stride)
    {
        if (stride == 3)
        {
            r2 = wp[0] = CLAMP(ip[0]);
            g2 = wp[1] = CLAMP(ip[1]);
            b2 = wp[2] = CLAMP(ip[2]);
            n -= 3;
            while (n > 0)
            {
                n -= 3;
                r1 = CLAMP(ip[3]);
                wp[3] = (uint16_t)((r1 - r2) & mask);
                r2 = r1;
                g1 = CLAMP(ip[4]);
                wp[4] = (uint16_t)((g1 - g2) & mask);
                g2 = g1;
                b1 = CLAMP(ip[5]);
                wp[5] = (uint16_t)((b1 - b2) & mask);
                b2 = b1;
                wp += 3;
                ip += 3;
            }
        }
        else if (stride == 4)
        {
            r2 = wp[0] = CLAMP(ip[0]);
            g2 = wp[1] = CLAMP(ip[1]);
            b2 = wp[2] = CLAMP(ip[2]);
            a2 = wp[3] = CLAMP(ip[3]);
            n -= 4;
            while (n > 0)
            {
                n -= 4;
                r1 = CLAMP(ip[4]);
                wp[4] = (uint16_t)((r1 - r2) & mask);
                r2 = r1;
                g1 = CLAMP(ip[5]);
                wp[5] = (uint16_t)((g1 - g2) & mask);
                g2 = g1;
                b1 = CLAMP(ip[6]);
                wp[6] = (uint16_t)((b1 - b2) & mask);
                b2 = b1;
                a1 = CLAMP(ip[7]);
                wp[7] = (uint16_t)((a1 - a2) & mask);
                a2 = a1;
                wp += 4;
                ip += 4;
            }
        }
        else
        {
            REPEAT(stride, wp[0] = CLAMP(ip[0]); wp++; ip++)
            n -= stride;
            while (n > 0)
            {
                REPEAT(stride,
                       wp[0] = (uint16_t)((CLAMP(ip[0]) - CLAMP(ip[-stride])) &
                                          mask);
                       wp++; ip++)
                n -= stride;
            }
        }
    }
}

/*
 * Encode a chunk of pixels.
 */
/**
 * @brief Compand and difference complete input rows then deflate their codes.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires successful setup/preencode and representable sample counts. Rows
 * are TileWidth samples wide for a tiled image and ImageWidth otherwise,
 * times the stride. A partial final row, or more rows than TileLength or
 * RowsPerStrip, is diagnosed and rejected before any conversion, so the
 * converters never read past the input. Grows the owned tbuf as needed with
 * _TIFFCheckRealloc(); an allocation failure keeps the old buffer. Only float,
 * sixteen-bit unsigned and eight-bit conversion cases are implemented. An
 * unknown format is rejected immediately; PIXARLOGDATAFMT_8BITABGR, 11BITLOG
 * and 12BITPICIO are diagnosed and rejected when the input holds at least one
 * sample, while shorter input with them skips conversion and calls deflate with
 * no new input. Writes owned tbuf, swaps the code words to file byte order
 * when needed, feeds bounded zlib input and flushes full
 * raw buffers. Caller input remains unchanged; NaN float samples clamp to
 * zero during companding. Dependency/I/O failure can leave partial cache/file
 * state; no rollback or ownership transfer.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations. The float path reads the
 * process-global Fltsize/LogK coefficients written by table initialisation.
 * @param[in] bp Borrowed readable cc-byte user input, disjoint from codec
 * storage.
 * @param[in] cc Nonnegative complete-row input extent in the selected user
 * format.
 * @param[in] s Unused sample-plane argument.
 * @return One after input accepted, zero on detected
 * format/count/allocation/dependency/flush failure.
 */
static int PixarLogEncode(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    static const char module[] = "PixarLogEncode";
    TIFFDirectory *td = &tif->tif_dir;
    PixarLogState *sp = PixarLogEncoderState(tif);
    tmsize_t i;
    tmsize_t n;
    tmsize_t llen;
    unsigned short *up;

    (void)s;

    switch (sp->user_datafmt)
    {
        case PIXARLOGDATAFMT_FLOAT:
            n = (tmsize_t)((unsigned long)cc /
                           sizeof(float)); /* XXX float == 32 bits */
            break;
        case PIXARLOGDATAFMT_16BIT:
        case PIXARLOGDATAFMT_12BITPICIO:
        case PIXARLOGDATAFMT_11BITLOG:
            n = (tmsize_t)((unsigned long)cc /
                           sizeof(uint16_t)); /* XXX uint16_t == 16 bits */
            break;
        case PIXARLOGDATAFMT_8BIT:
        case PIXARLOGDATAFMT_8BITABGR:
            n = cc;
            break;
        default:
            TIFFErrorExtR(tif, module,
                          "%" PRIu16 " bit input not supported in PixarLog",
                          td->td_bitspersample);
            return 0;
    }

    /* stride (≤ td_samplesperpixel, max 65535) × width: fits tmsize_t */
    llen = (tmsize_t)sp->stride *
           (isTiled(tif) ? td->td_tilewidth : td->td_imagewidth);
    /* The loop below converts whole rows of llen samples from bp. */
    if (llen == 0 || n % llen != 0)
    {
        TIFFErrorExtR(tif, module, "Fractional scanline cannot be written");
        return 0;
    }
    if ((uint64_t)(n / llen) >
        (isTiled(tif) ? td->td_tilelength : td->td_rowsperstrip))
    {
        TIFFErrorExtR(tif, module, "Too many input bytes provided");
        return 0;
    }
    if (n > sp->tbuf_size / (tmsize_t)sizeof(uint16_t))
    {
        uint16_t *new_tbuf = (uint16_t *)_TIFFCheckRealloc(
            tif, sp->tbuf, n, sizeof(uint16_t), "PixarLog encoding");
        if (new_tbuf == NULL)
        {
            return 0;
        }
        sp->tbuf = new_tbuf;
        sp->tbuf_size = n * (tmsize_t)sizeof(uint16_t);
    }

    for (i = 0, up = sp->tbuf; i < n; i += llen, up += llen)
    {
        switch (sp->user_datafmt)
        {
            case PIXARLOGDATAFMT_FLOAT:
                horizontalDifferenceF(bp, llen, sp->stride, up, sp->FromLT2);
                bp += (unsigned long)llen * sizeof(float);
                break;
            case PIXARLOGDATAFMT_16BIT:
                horizontalDifference16(bp, llen, sp->stride, up, sp->From14);
                bp += (unsigned long)llen * sizeof(uint16_t);
                break;
            case PIXARLOGDATAFMT_8BIT:
                horizontalDifference8((unsigned char *)bp, llen, sp->stride, up,
                                      sp->From8);
                bp += (unsigned long)llen * sizeof(unsigned char);
                break;
            default:
                TIFFErrorExtR(tif, module,
                              "%" PRIu16 " bit input not supported in PixarLog",
                              td->td_bitspersample);
                return 0;
        }
    }

    /* The code words are stored in file byte order, as PixarLogDecode()
     * expects. */
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfShort(sp->tbuf, n);
    }

    sp->stream.next_in = (unsigned char *)sp->tbuf;
    assert(sizeof(sp->stream.avail_in) == 4); /* if this assert gets raised,
         we need to simplify this code to reflect a ZLib that is likely updated
         to deal with 8byte memory sizes, though this code will respond
         appropriately even before we simplify it */
    sp->stream.avail_in = (uInt)((unsigned long)n * sizeof(uint16_t));
    if ((sp->stream.avail_in / sizeof(uint16_t)) != (unsigned long)n)
    {
        TIFFErrorExtR(tif, module, "ZLib cannot deal with buffers this size");
        return (0);
    }

    do
    {
        if (deflate(&sp->stream, Z_NO_FLUSH) != Z_OK)
        {
            TIFFErrorExtR(tif, module, "Encoder error: %s",
                          sp->stream.msg ? sp->stream.msg : "(null)");
            return (0);
        }
        if (sp->stream.avail_out == 0)
        {
            tif->tif_rawcc = tif->tif_rawdatasize;
            if (!TIFFFlushData1(tif))
            {
                return 0;
            }
            sp->stream.next_out = tif->tif_rawdata;
            sp->stream.avail_out =
                (uInt)tif
                    ->tif_rawdatasize; /* this is a safe typecast, as check is
                                          made already in PixarLogPreEncode */
        }
    } while (sp->stream.avail_in > 0);
    return (1);
}

/**
 * @brief Encode one PixarLog scanline.
 * @ingroup libtiff_private_pixarlog
 *
 * TIFFWriteScanline() takes the size from the tags, so it is refused if they
 * do not match the data format; see PixarLogCheckSize(). The tags cannot change
 * within a strip, so nothing of the strip has been encoded then: no stream is
 * written for it, and a strip already in the file is kept. Otherwise as
 * PixarLogEncode().
 *
 * @param[in,out] tif Non-NULL live PixarLog handle after a successful
 * preencode; serialise handle operations.
 * @param[in] bp Borrowed readable row of samples.
 * @param[in] cc Scanline size in bytes.
 * @param[in] s Unused sample-plane argument.
 * @return One on success, zero on failure.
 */
static int PixarLogEncodeRow(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    if (!PixarLogCheckSize(tif, cc, 1))
    {
        tif->tif_flags &= ~TIFF_POSTENCODE;
        return (0);
    }
    return PixarLogEncode(tif, bp, cc, s);
}

/**
 * @brief Encode a PixarLog strip or tile.
 * @ingroup libtiff_private_pixarlog
 *
 * Refuses a size that was taken from tags which do not match the data format;
 * see PixarLogCheckSize(). Otherwise as PixarLogEncode().
 *
 * @param[in,out] tif Non-NULL live PixarLog handle after a successful
 * preencode; serialise handle operations.
 * @param[in] bp Borrowed readable samples.
 * @param[in] cc Size of the samples in bytes.
 * @param[in] s Unused sample-plane argument.
 * @return One on success, zero on failure.
 */
static int PixarLogEncodeStrile(TIFF *tif, uint8_t *bp, tmsize_t cc, uint16_t s)
{
    if (!PixarLogCheckSize(tif, cc, 0))
    {
        return (0);
    }
    return PixarLogEncode(tif, bp, cc, s);
}

/*
 * Finish off an encoded strip by flushing the last
 * string and tacking on an End Of Information code.
 */

/**
 * @brief Finish PixarLog deflation and flush encoded output.
 * @ingroup libtiff_private_pixarlog
 *
 * Requires successful preencode, valid raw output and code state. Runs
 * Z_FINISH until STREAM_END, flushing nonempty extents. Diagnostics report
 * dependency errors; output/file progress can remain on failure. Does not
 * persist IFD or promise durability; no ownership transfer.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 * @return One on stream completion, zero on dependency/flush failure.
 */
static int PixarLogPostEncode(TIFF *tif)
{
    static const char module[] = "PixarLogPostEncode";
    PixarLogState *sp = PixarLogEncoderState(tif);
    int state;

    sp->stream.avail_in = 0;

    do
    {
        state = deflate(&sp->stream, Z_FINISH);
        switch (state)
        {
            case Z_STREAM_END:
            case Z_OK:
                if ((tmsize_t)sp->stream.avail_out != tif->tif_rawdatasize)
                {
                    tif->tif_rawcc =
                        tif->tif_rawdatasize - sp->stream.avail_out;
                    if (!TIFFFlushData1(tif))
                    {
                        return 0;
                    }
                    sp->stream.next_out = tif->tif_rawdata;
                    sp->stream.avail_out =
                        (uInt)tif->tif_rawdatasize; /* this is a safe typecast,
                                                       as check is made already
                                                       in PixarLogPreEncode */
                }
                break;
            default:
                TIFFErrorExtR(tif, module, "ZLib error: %s",
                              sp->stream.msg ? sp->stream.msg : "(null)");
                return (0);
        }
    } while (state != Z_STREAM_END);
    return (1);
}

/**
 * @brief Present initialised PixarLog directory metadata as unsigned eight-bit
 * samples.
 * @ingroup libtiff_private_pixarlog
 *
 * When PLSTATE_INIT is set, directly changes BitsPerSample to eight and
 * SampleFormat to unsigned before lifecycle directory writing. If
 * BitsPerSample was not already eight, first releases and clears ColorMap
 * and TransferFunction (sized by 1<<BitsPerSample) and SMinSampleValue and
 * SMaxSampleValue (no longer describing the stored samples), so they are not
 * written. This changes
 * the advertised format regardless of application input representation. If
 * the directory write then fails, its caller restores BitsPerSample and
 * SampleFormat, but not the cleared tags.
 * Does not free state, emit/flush payload, close the handle or return
 * status; no ownership transfer.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 */
static void PixarLogClose(TIFF *tif)
{
    PixarLogState *sp = (PixarLogState *)tif->tif_data;
    TIFFDirectory *td = &tif->tif_dir;

    assert(sp != 0);
    /* In a really sneaky (and really incorrect, and untruthful, and
     * troublesome, and error-prone) maneuver that completely goes against
     * the spirit of TIFF, and breaks TIFF, on close, we covertly
     * modify both bitspersample and sampleformat in the directory to
     * indicate 8-bit linear.  This way, the decode "just works" even for
     * readers that don't know about PixarLog, or how to set
     * the PIXARLOGDATFMT pseudo-tag.
     */

    if (sp->state & PLSTATE_INIT)
    {
        /* Invalidate BPS-dependent tags before changing BitsPerSample.
         * ColorMap and TransferFunction have 1<<BPS entries per plane;
         * increasing BPS to 8 causes an OOB read in the directory writer
         * (see bugzilla 2604).  SMin/SMaxSampleValue are double arrays
         * sized by SamplesPerPixel, not BPS, but are invalidated because
         * the codec also forces SampleFormat to UINT and stores 8-bit
         * data, so the old extrema no longer describe the samples.
         * We cannot use TIFFSetField() here because OkToChangeTag()
         * blocks BPS changes after TIFF_BEENWRITING.
         * See LogLuvClose for the same class of issue. */
        if (td->td_bitspersample != 8)
        {
            for (int i = 0; i < 3; i++)
            {
                _TIFFfreeExt(tif, td->td_colormap[i]);
                td->td_colormap[i] = NULL;
                _TIFFfreeExt(tif, td->td_transferfunction[i]);
                td->td_transferfunction[i] = NULL;
            }
            td->td_colormap_count = 0;
            td->td_colormap_alloc = 0;
            td->td_transferfunction_count = 0;
            TIFFClrFieldBit(tif, FIELD_COLORMAP);
            TIFFClrFieldBit(tif, FIELD_TRANSFERFUNCTION);
            _TIFFfreeExt(tif, td->td_sminsamplevalue);
            td->td_sminsamplevalue = NULL;
            TIFFClrFieldBit(tif, FIELD_SMINSAMPLEVALUE);
            _TIFFfreeExt(tif, td->td_smaxsamplevalue);
            td->td_smaxsamplevalue = NULL;
            TIFFClrFieldBit(tif, FIELD_SMAXSAMPLEVALUE);
        }
        td->td_bitspersample = 8;
        td->td_sampleformat = SAMPLEFORMAT_UINT;
    }
}

/**
 * @brief Restore PixarLog method chains and release companding storage.
 * @ingroup libtiff_private_pixarlog
 *
 * Restores predictor and saved tag hooks, frees all six tables, ends zlib
 * in the direction it was set up for, frees tbuf and outer Ext
 * state, clears tif_data and installs default methods. Invalidates all
 * codec-owned views. Does not finish/flush pending payload or close the
 * handle; no status result.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 */
static void PixarLogCleanup(TIFF *tif)
{
    PixarLogState *sp = (PixarLogState *)tif->tif_data;

    assert(sp != 0);

    (void)TIFFPredictorCleanup(tif);

    tif->tif_tagmethods.vgetfield = sp->vgetparent;
    tif->tif_tagmethods.vsetfield = sp->vsetparent;

    if (sp->FromLT2)
    {
        _TIFFfreeExt(tif, sp->FromLT2);
    }
    if (sp->From14)
    {
        _TIFFfreeExt(tif, sp->From14);
    }
    if (sp->From8)
    {
        _TIFFfreeExt(tif, sp->From8);
    }
    if (sp->ToLinearF)
    {
        _TIFFfreeExt(tif, sp->ToLinearF);
    }
    if (sp->ToLinear16)
    {
        _TIFFfreeExt(tif, sp->ToLinear16);
    }
    if (sp->ToLinear8)
    {
        _TIFFfreeExt(tif, sp->ToLinear8);
    }
    if (sp->state & PLSTATE_INIT_DECODE)
    {
        inflateEnd(&sp->stream);
    }
    else if (sp->state & PLSTATE_INIT_ENCODE)
    {
        deflateEnd(&sp->stream);
    }
    if (sp->tbuf)
    {
        _TIFFfreeExt(tif, sp->tbuf);
    }
    _TIFFfreeExt(tif, sp);
    tif->tif_data = NULL;

    _TIFFSetDefaultCompressionState(tif);
}

/**
 * @brief Forget a guessed data format after a tag it was guessed from changed.
 * @ingroup libtiff_private_pixarlog
 *
 * After a failed directory write the application can change BitsPerSample
 * and SampleFormat before the encoder is set up again. The next setup then
 * has to guess again. Does nothing if the application set the format itself,
 * while the codec is set up, or if the tag has the value the format was
 * guessed from.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle; serialise handle
 * operations.
 * @param[in] tag TIFFTAG_BITSPERSAMPLE or TIFFTAG_SAMPLEFORMAT, already set.
 */
static void PixarLogForgetGuess(TIFF *tif, uint32_t tag)
{
    PixarLogState *sp = (PixarLogState *)tif->tif_data;
    const TIFFDirectory *td = &tif->tif_dir;

    if (!sp->datafmt_guessed || (tif->tif_flags & TIFF_CODERSETUP))
    {
        return;
    }
    if (tag == TIFFTAG_BITSPERSAMPLE
            ? td->td_bitspersample != sp->guessed_bitspersample
            : td->td_sampleformat != sp->guessed_sampleformat)
    {
        sp->user_datafmt = PIXARLOGDATAFMT_UNKNOWN;
        sp->datafmt_guessed = 0;
    }
}

/**
 * @brief Set PixarLog quality or user data format and update directory sizes.
 * @ingroup libtiff_private_pixarlog
 *
 * Both pseudo-tags consume int and cache it without comprehensive
 * validation. QUALITY calls deflateParams on a stream set up for encoding;
 * failure diagnoses after storing the value. DATAFMT changes depth/sample
 * format through nested TIFFSetField calls whose statuses are ignored, then
 * recomputes tile/scanline sizes and returns success even for unrecognised
 * values. Changes apply beyond private state and can dirty tags/invoke
 * callbacks; no rollback or ownership transfer. Setting BitsPerSample or
 * SampleFormat can also drop a guessed data format, see
 * PixarLogForgetGuess(). Other tags follow parent variadic contracts.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 * @param[in] tag Pseudo-tag or delegated identifier.
 * @param[in,out] ap Live tag-specific va_list, consumed synchronously
 * without retention.
 * @return One for accepted pseudo-tag handling, zero on deflateParams
 * failure, or delegated setter status.
 */
static int PixarLogVSetField(TIFF *tif, uint32_t tag, va_list ap)
{
    static const char module[] = "PixarLogVSetField";
    PixarLogState *sp = (PixarLogState *)tif->tif_data;
    int result;

    switch (tag)
    {
        case TIFFTAG_PIXARLOGQUALITY:
            sp->quality = (int)va_arg(ap, int);
            if (sp->state & PLSTATE_INIT_ENCODE)
            {
                if (deflateParams(&sp->stream, sp->quality,
                                  Z_DEFAULT_STRATEGY) != Z_OK)
                {
                    TIFFErrorExtR(tif, module, "ZLib error: %s",
                                  sp->stream.msg ? sp->stream.msg : "(null)");
                    return (0);
                }
            }
            return (1);
        case TIFFTAG_PIXARLOGDATAFMT:
            sp->user_datafmt = (int)va_arg(ap, int);
            sp->datafmt_guessed = 0;
            /* Tweak the TIFF header so that the rest of libtiff knows what
             * size of data will be passed between app and library, and
             * assume that the app knows what it is doing and is not
             * confused by these header manipulations...
             */
            switch (sp->user_datafmt)
            {
                case PIXARLOGDATAFMT_8BIT:
                case PIXARLOGDATAFMT_8BITABGR:
                    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
                    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT);
                    break;
                case PIXARLOGDATAFMT_11BITLOG:
                    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
                    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT);
                    break;
                case PIXARLOGDATAFMT_12BITPICIO:
                    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
                    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_INT);
                    break;
                case PIXARLOGDATAFMT_16BIT:
                    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
                    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT);
                    break;
                case PIXARLOGDATAFMT_FLOAT:
                    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 32);
                    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT,
                                 SAMPLEFORMAT_IEEEFP);
                    break;
                default:
                    break;
            }
            /*
             * Must recalculate sizes should bits/sample change.
             */
            tif->tif_dir.td_tilesize =
                isTiled(tif) ? TIFFTileSize(tif) : (tmsize_t)(-1);
            tif->tif_dir.td_scanlinesize = TIFFScanlineSize(tif);
            result = 1; /* NB: pseudo tag */
            break;
        case TIFFTAG_BITSPERSAMPLE:
        case TIFFTAG_SAMPLEFORMAT:
            if (!(*sp->vsetparent)(tif, tag, ap))
            {
                return (0);
            }
            PixarLogForgetGuess(tif, tag);
            return (1);
        default:
            result = (*sp->vsetparent)(tif, tag, ap);
    }
    return (result);
}

/**
 * @brief Retrieve PixarLog quality or format or delegate another query.
 * @ingroup libtiff_private_pixarlog
 *
 * Pseudo-tags consume non-NULL int* outputs for cached values. Other tags
 * follow saved parent contracts. No output allocation or ownership transfer
 * for the scalar settings.
 *
 * @param[in,out] tif Non-NULL live PixarLog handle with valid
 * state/geometry; serialise handle operations.
 * @param[in] tag Pseudo-tag or delegated identifier.
 * @param[in,out] ap Live tag-specific va_list, consumed synchronously
 * without retention.
 * @return One for codec retrieval, otherwise parent getter status.
 */
static int PixarLogVGetField(TIFF *tif, uint32_t tag, va_list ap)
{
    PixarLogState *sp = (PixarLogState *)tif->tif_data;

    switch (tag)
    {
        case TIFFTAG_PIXARLOGQUALITY:
            *va_arg(ap, int *) = sp->quality;
            break;
        case TIFFTAG_PIXARLOGDATAFMT:
            *va_arg(ap, int *) = sp->user_datafmt;
            break;
        default:
            return (*sp->vgetparent)(tif, tag, ap);
    }
    return (1);
}

/**
 * @brief Define PixarLog format and quality pseudo-tags.
 * @ingroup libtiff_private_pixarlog
 *
 * Immutable library-lifetime metadata merged into a handle; no caller
 * ownership transfer.
 */
static const TIFFField pixarlogFields[] = {
    {TIFFTAG_PIXARLOGDATAFMT, 0, 0, TIFF_ANY, 0, TIFF_SETGET_INT, FIELD_PSEUDO,
     FALSE, FALSE, "", NULL},
    {TIFFTAG_PIXARLOGQUALITY, 0, 0, TIFF_ANY, 0, TIFF_SETGET_INT, FIELD_PSEUDO,
     FALSE, FALSE, "", NULL}};

/**
 * @brief Report a conservative PixarLog expansion allocation heuristic.
 * @ingroup libtiff_private_pixarlog
 *
 * Ignores the handle; no allocation, I/O, diagnostics, state or ownership
 * effects. Not a universal bound or successful-decode guarantee.
 *
 * @param[in] tif Unused PixarLog handle.
 * @return 4128, four times the Deflate ratio estimate.
 */
static uint64_t PixarLogGetMaxCompressionRatio(TIFF *tif)
{
    (void)tif;
    /* cf https://zlib.net/zlib_tech.html */
    const uint64_t MAX_DEFLATE_RATIO = 1032;

    /* security margin as I don't understand what this codec does */
    return MAX_DEFLATE_RATIO * (uint64_t)4;
}

int TIFFInitPixarLog(TIFF *tif, int scheme)
{
    static const char module[] = "TIFFInitPixarLog";

    PixarLogState *sp;

    (void)scheme;
    assert(scheme == COMPRESSION_PIXARLOG);

    /*
     * Merge codec-specific tag information.
     */
    if (!_TIFFMergeFields(tif, pixarlogFields, TIFFArrayCount(pixarlogFields)))
    {
        TIFFErrorExtR(tif, module,
                      "Merging PixarLog codec-specific tags failed");
        return 0;
    }

    /*
     * Allocate state block so tag methods have storage to record values.
     */
    tif->tif_data = _TIFFmallocExt(tif, sizeof(PixarLogState));
    if (tif->tif_data == NULL)
    {
        goto bad;
    }
    sp = (PixarLogState *)tif->tif_data;
    _TIFFmemset(sp, 0, sizeof(*sp));
    sp->stream.data_type = Z_BINARY;
    sp->user_datafmt = PIXARLOGDATAFMT_UNKNOWN;

    /*
     * Install codec methods.
     */
    tif->tif_fixuptags = PixarLogFixupTags;
    tif->tif_setupdecode = PixarLogSetupDecode;
    tif->tif_predecode = PixarLogPreDecode;
    tif->tif_decoderow = PixarLogDecodeRow;
    tif->tif_decodestrip = PixarLogDecodeStrile;
    tif->tif_decodetile = PixarLogDecodeStrile;
    tif->tif_setupencode = PixarLogSetupEncode;
    tif->tif_preencode = PixarLogPreEncode;
    tif->tif_postencode = PixarLogPostEncode;
    tif->tif_encoderow = PixarLogEncodeRow;
    tif->tif_encodestrip = PixarLogEncodeStrile;
    tif->tif_encodetile = PixarLogEncodeStrile;
    tif->tif_close = PixarLogClose;
    tif->tif_cleanup = PixarLogCleanup;
    tif->tif_getmaxcompressionratio = PixarLogGetMaxCompressionRatio;

    /* Override SetField so we can handle our private pseudo-tag */
    sp->vgetparent = tif->tif_tagmethods.vgetfield;
    tif->tif_tagmethods.vgetfield = PixarLogVGetField; /* hook for codec tags */
    sp->vsetparent = tif->tif_tagmethods.vsetfield;
    tif->tif_tagmethods.vsetfield = PixarLogVSetField; /* hook for codec tags */

    /* Default values for codec-specific fields */
    sp->quality = Z_DEFAULT_COMPRESSION; /* default comp. level */
    sp->state = 0;

    /* we don't wish to use the predictor,
     * the default is none, which predictor value 1
     */
    (void)TIFFPredictorInit(tif);

    /*
     * build the companding tables
     */
    if (!PixarLogMakeTables(tif, sp))
    {
        TIFFErrorExtR(tif, module,
                      "Failed to allocate memory for PixarLog tables");
        return (0);
    }

    return (1);
bad:
    TIFFErrorExtR(tif, module, "No space for PixarLog state block");
    return (0);
}
#endif /* PIXARLOG_SUPPORT */

/**
 * @def TSIZE
 * @brief Count the 2048 eleven-bit code values.
 * @ingroup libtiff_private_pixarlog
 *
 * Value 2048: the number of 11-bit code values. PixarLogMakeTables fills
 * ToLinearF for codes 0 to TSIZE - 1.
 */

/**
 * @def TSIZEP1
 * @brief Include one repeated endpoint in decode tables.
 * @ingroup libtiff_private_pixarlog
 *
 * Value 2049 (TSIZE plus one): the size of the ToLinearF, ToLinear16 and
 * ToLinear8 decode tables, which repeat the last entry so that index TSIZE
 * is valid.
 */

/**
 * @def ONE
 * @brief Select code 1250 for linear value one.
 * @ingroup libtiff_private_pixarlog
 *
 * Value 1250: the code that maps to linear 1.0. PixarLogMakeTables scales
 * the logarithmic region so that ToLinearF[ONE] is 1.0.
 */

/**
 * @def RATIO
 * @brief Choose the nominal log-region step ratio.
 * @ingroup libtiff_private_pixarlog
 *
 * Value 1.004. PixarLogMakeTables derives nlin = (int)(1 / log(RATIO))
 * linear codes, and the logarithmic region then steps by exp(1 / nlin),
 * approximately RATIO, per code.
 */

/**
 * @def CODE_MASK
 * @brief Mask accumulated codes to eleven bits.
 * @ingroup libtiff_private_pixarlog
 *
 * Value 0x7ff. The accumulators and differencers apply it so that horizontal
 * prediction wraps modulo 2048.
 */

/**
 * @def REPEAT(n, op)
 * @brief Repeat a statement n times, and at least once.
 * @ingroup libtiff_private_pixarlog
 *
 * Expands to a block that declares a local int i, evaluates n once into it,
 * and runs op in a do/while loop. op therefore executes max(n, 1) times,
 * even when n <= 0, and must not refer to an outer variable named i.
 *
 * @param[in] n Repeat count, evaluated once.
 * @param[in] op Statement executed max(n, 1) times.
 */

/**
 * @def SCALE12
 * @brief Scale PICIO output by 2048.
 * @ingroup libtiff_private_pixarlog
 *
 * Value 2048.0f: multiplies ToLinearF values into the
 * PIXARLOGDATAFMT_12BITPICIO range, where linear 1.0 maps to 2048.
 */

/**
 * @def CLAMP12(t)
 * @brief Cap positive PICIO output at 3071.
 * @ingroup libtiff_private_pixarlog
 *
 * Evaluates t twice. Values below 3071 are converted to int16_t through
 * uint16_t; larger values become 3071. Used only by horizontalAccumulate12.
 *
 * @param[in] t Scaled float sample value.
 */

/**
 * @def PLSTATE_INIT_DECODE
 * @brief Mark the zlib stream initialised for decoding.
 * @ingroup libtiff_private_pixarlog
 *
 * Bit 0x01 in PixarLogState::state, set by PixarLogSetupDecode() after
 * inflateInit. PixarLogSetupEncode() ends the stream and clears it. Checked
 * to avoid repeating setup, by PixarLogPreDecode() to set up decoding when
 * needed, and by cleanup to choose inflateEnd.
 */

/**
 * @def PLSTATE_INIT_ENCODE
 * @brief Mark the zlib stream initialised for encoding.
 * @ingroup libtiff_private_pixarlog
 *
 * Bit 0x02 in PixarLogState::state, set by PixarLogSetupEncode() after
 * deflateInit. PixarLogSetupDecode() ends the stream and clears it. Checked
 * to avoid repeating setup, by PixarLogPreEncode() to set up encoding when
 * needed, by cleanup to choose deflateEnd, and before applying quality
 * changes.
 */

/**
 * @def PLSTATE_INIT
 * @brief Mark the zlib stream initialised in either direction.
 * @ingroup libtiff_private_pixarlog
 *
 * Union of PLSTATE_INIT_DECODE and PLSTATE_INIT_ENCODE, at most one of which
 * is set. Checked before the close-time tag rewrite.
 */

/**
 * @def PixarLogDecoderState(tif)
 * @brief Borrow the handle-owned PixarLog decoder state.
 * @ingroup libtiff_private_pixarlog
 *
 * Expands to a cast of tif->tif_data to PixarLogState *, evaluating tif
 * once. The state is not checked; it is valid only after TIFFInitPixarLog.
 *
 * @param[in] tif TIFF handle whose codec state is borrowed.
 */

/**
 * @def PixarLogEncoderState(tif)
 * @brief Borrow the handle-owned PixarLog encoder state.
 * @ingroup libtiff_private_pixarlog
 *
 * Expands to a cast of tif->tif_data to PixarLogState *, evaluating tif
 * once. The state is not checked; it is valid only after TIFFInitPixarLog.
 *
 * @param[in] tif TIFF handle whose codec state is borrowed.
 */

/**
 * @def PIXARLOGDATAFMT_UNKNOWN
 * @brief Mark an application format not yet inferred or selected.
 * @ingroup libtiff_private_pixarlog
 *
 * Value -1 in PixarLogState::user_datafmt. Set by TIFFInitPixarLog and
 * returned by PixarLogGuessDataFmt; setup then guesses the format from the
 * directory and fails with a diagnostic if none matches.
 */

/**
 * @def CLAMP(v)
 * @brief Map one float sixteen-bit or byte input to a companded code in its
 * enclosing converter.
 * @ingroup libtiff_private_pixarlog
 *
 * Defined three times as a local helper. In horizontalDifferenceF it clamps
 * negatives and NaNs to 0, maps a float through FromLT2 below 2.0, returns
 * 2047 above 24.2, and otherwise
 * applies the LogK1/LogK2 logarithm; it evaluates v (unparenthesised) up to
 * four times. In horizontalDifference16 it indexes From14 with v >> 2, and
 * in horizontalDifference8 it indexes From8 with v; both evaluate v once.
 *
 * @param[in] v Input sample value.
 */
