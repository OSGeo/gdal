/*
 * Copyright (c) 1988-1997 Sam Leffler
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
 * Directory Tag Get & Set Routines.
 * (and also some miscellaneous stuff)
 */
/**
 * @file tif_dir.c
 * @brief Implement directory operations and shared owned-array copy helpers.
 */

#include "tiffiop.h"
#include <float.h> /*--: for Rational2Double */
#include <limits.h>
#include <math.h>

/*
 * These are used in the backwards compatibility code...
 */
/**
 * @brief Identify legacy DataType untyped samples.
 * @ingroup libtiff_private_tag_access
 */
#define DATATYPE_VOID 0 /* !untyped data */
/**
 * @brief Identify legacy DataType signed integer samples.
 * @ingroup libtiff_private_tag_access
 */
#define DATATYPE_INT 1 /* !signed integer data */
/**
 * @brief Identify legacy DataType unsigned integer samples.
 * @ingroup libtiff_private_tag_access
 */
#define DATATYPE_UINT 2 /* !unsigned integer data */
/**
 * @brief Identify legacy DataType IEEE floating-point samples.
 * @ingroup libtiff_private_tag_access
 */
#define DATATYPE_IEEEFP 3 /* !IEEE floating point data */

/**
 * @brief Discard an old allocation and copy a replacement byte product.
 * @ingroup libtiff_private_memory
 *
 * Frees the old allocation only after the copy, so the source may alias it.
 * With a non-NULL source, checks the product silently through
 * _TIFFMultiplySSize(NULL, ..., NULL) and allocates only a positive valid
 * result. Failure returns NULL and does not preserve old contents. An
 * allocator limit may report a diagnostic, but other size/allocation failures
 * have no direct diagnostic. The replacement uses the matching _TIFFfreeExt()
 * context.
 *
 * The old and new pointers are passed by value, not through a void **, so
 * that callers holding a typed pointer (uint16_t *, float *, ...) do not
 * store a void * through an lvalue of another pointer type.
 *
 * @param[in,out] tif Matching live accounting handle, or NULL.
 * @param[in] old Compatible allocation to free, or NULL.
 * @param[in] vp Readable source, or NULL to clear; may point into the old
 * allocation.
 * @param[in] nmemb Count representable by tmsize_t for the checked product.
 * @param[in] elem_size Element byte size representable by tmsize_t.
 * @return The new allocation, or NULL if vp is NULL, the size is zero or
 * invalid, or allocation failed.
 */
static void *setByteArray(TIFF *tif, void *old, const void *vp, size_t nmemb,
                          size_t elem_size)
{
    void *new_array = NULL;
    if (vp)
    {
        tmsize_t bytes = _TIFFMultiplySSize(NULL, (tmsize_t)nmemb,
                                            (tmsize_t)elem_size, NULL);
        if (bytes)
        {
            new_array = _TIFFmallocExt(tif, bytes);
        }
        if (new_array)
        {
            _TIFFmemcpy(new_array, vp, bytes);
        }
    }
    if (old)
    {
        _TIFFfreeExt(tif, old);
    }
    return new_array;
}
void _TIFFsetByteArray(void **vpp, const void *vp, uint32_t n)
{
    *vpp = setByteArray(NULL, *vpp, vp, n, 1);
}
void _TIFFsetByteArrayExt(TIFF *tif, void **vpp, const void *vp, uint32_t n)
{
    *vpp = setByteArray(tif, *vpp, vp, n, 1);
}

/**
 * @brief Replace an owned string byte sequence with a copy.
 * @ingroup libtiff_private_memory
 *
 * Delegates to setByteArray() with its destructive replacement, checked-
 * product, ownership, and diagnostic rules. Allocation failure loses the old
 * allocation and leaves a NULL result slot. Returns no status.
 *
 * @param[in,out] tif Matching live accounting handle, or NULL.
 * @param[in,out] cpp Non-NULL owned-allocation slot; replaced after copying.
 * @param[in] cp Readable source, or NULL to clear; may point into the old
 * allocation.
 * @param[in] n Number of bytes; no terminator is added.
 */
static void _TIFFsetNString(TIFF *tif, char **cpp, const char *cp, uint32_t n)
{
    *cpp = (char *)setByteArray(tif, *cpp, cp, n, 1);
}

void _TIFFsetShortArray(uint16_t **wpp, const uint16_t *wp, uint32_t n)
{
    *wpp = (uint16_t *)setByteArray(NULL, *wpp, wp, n, sizeof(uint16_t));
}
void _TIFFsetShortArrayExt(TIFF *tif, uint16_t **wpp, const uint16_t *wp,
                           uint32_t n)
{
    *wpp = (uint16_t *)setByteArray(tif, *wpp, wp, n, sizeof(uint16_t));
}

void _TIFFsetLongArray(uint32_t **lpp, const uint32_t *lp, uint32_t n)
{
    *lpp = (uint32_t *)setByteArray(NULL, *lpp, lp, n, sizeof(uint32_t));
}
void _TIFFsetLongArrayExt(TIFF *tif, uint32_t **lpp, const uint32_t *lp,
                          uint32_t n)
{
    *lpp = (uint32_t *)setByteArray(tif, *lpp, lp, n, sizeof(uint32_t));
}

/**
 * @brief Replace an owned 64-bit integer array with a copy.
 * @ingroup libtiff_private_memory
 *
 * Delegates to setByteArray() with its destructive replacement, checked-
 * product, ownership, and diagnostic rules. Allocation failure loses the old
 * allocation and leaves a NULL result slot. Returns no status.
 *
 * @param[in,out] tif Matching live accounting handle, or NULL.
 * @param[in,out] lpp Non-NULL owned-allocation slot; replaced after copying.
 * @param[in] lp Readable source, or NULL to clear; may point into the old
 * allocation.
 * @param[in] n Number of uint64_t elements.
 */
static void _TIFFsetLong8Array(TIFF *tif, uint64_t **lpp, const uint64_t *lp,
                               uint32_t n)
{
    *lpp = (uint64_t *)setByteArray(tif, *lpp, lp, n, sizeof(uint64_t));
}

void _TIFFsetFloatArray(float **fpp, const float *fp, uint32_t n)
{
    *fpp = (float *)setByteArray(NULL, *fpp, fp, n, sizeof(float));
}
void _TIFFsetFloatArrayExt(TIFF *tif, float **fpp, const float *fp, uint32_t n)
{
    *fpp = (float *)setByteArray(tif, *fpp, fp, n, sizeof(float));
}

void _TIFFsetDoubleArray(double **dpp, const double *dp, uint32_t n)
{
    *dpp = (double *)setByteArray(NULL, *dpp, dp, n, sizeof(double));
}
void _TIFFsetDoubleArrayExt(TIFF *tif, double **dpp, const double *dp,
                            uint32_t n)
{
    *dpp = (double *)setByteArray(tif, *dpp, dp, n, sizeof(double));
}

/**
 * @brief Replace an owned double array with one repeated value.
 * @ingroup libtiff_private_memory
 *
 * Frees the previous allocation before attempting the new one. The size
 * multiplication is not overflow-checked here: callers must satisfy the
 * representability precondition. Zero count or allocation failure leaves
 * *vpp NULL and discards old data. Returns no status; only allocator policy
 * diagnostics may be emitted. Release the replacement with the matching
 * _TIFFfreeExt() context.
 *
 * @param[in,out] tif Matching live accounting handle, or NULL.
 * @param[in,out] vpp Non-NULL owner slot for a matching double array or
 * NULL.
 * @param[in] value Value to assign to every new element.
 * @param[in] nmemb Element count; its conversion and byte product must fit
 * tmsize_t.
 */
static void setDoubleArrayOneValue(TIFF *tif, double **vpp, double value,
                                   size_t nmemb)
{
    tmsize_t bytes;

    if (*vpp)
    {
        _TIFFfreeExt(tif, *vpp);
    }
    /* Size the allocation in the same checked way as setByteArray(). */
    bytes = _TIFFMultiplySSize(NULL, (tmsize_t)nmemb, (tmsize_t)sizeof(double),
                               NULL);
    *vpp = bytes ? (double *)_TIFFmallocExt(tif, bytes) : NULL;
    if (*vpp)
    {
        while (nmemb > 0)
        {
            nmemb--;
            (*vpp)[nmemb] = value;
        }
    }
}

/**
 * @brief Install a short array together with the number of elements it holds.
 * @ingroup libtiff_private_memory
 *
 * The count is the only record the library keeps of the length of the array,
 * so it is written here and nowhere else, and is cleared whenever the array
 * is not installed.
 *
 * @param[in,out] tif Directory handle owning the allocation.
 * @param[in,out] wpp Owner slot for the array.
 * @param[out] countp Recorded length that belongs to @p wpp.
 * @param[in] wp Readable source of @p n entries.
 * @param[in] n Number of entries to copy.
 * @return Nonzero on success, zero if the array could not be allocated.
 */
static int setShortArrayWithCount(TIFF *tif, uint16_t **wpp, uint32_t *countp,
                                  const uint16_t *wp, uint32_t n)
{
    _TIFFsetShortArrayExt(tif, wpp, wp, n);
    if (*wpp == NULL)
    {
        *countp = 0;
        return 0;
    }
    *countp = n;
    return 1;
}

/**
 * @brief Drop a ColorMap that no longer describes the directory it belongs
 * to.
 * @ingroup libtiff_private_tag_access
 *
 * Releases every plane, clears the recorded length and capacity with them,
 * and unsets FIELD_COLORMAP.  Safe to call when nothing is installed.
 *
 * @param[in,out] tif Directory handle owning the planes.
 */
static void cancelColorMap(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;
    int i;

    for (i = 0; i < 3; i++)
    {
        if (td->td_colormap[i] != NULL)
        {
            _TIFFfreeExt(tif, td->td_colormap[i]);
            td->td_colormap[i] = NULL;
        }
    }
    td->td_colormap_count = 0;
    td->td_colormap_alloc = 0;
    TIFFClrFieldBit(tif, FIELD_COLORMAP);
}

/**
 * @brief Drop a TransferFunction that no longer describes the directory it
 * belongs to.
 * @ingroup libtiff_private_tag_access
 *
 * Releases every curve, clears the recorded length with them, and unsets
 * FIELD_TRANSFERFUNCTION.  Safe to call when nothing is installed.
 *
 * @param[in,out] tif Directory handle owning the curves.
 */
static void cancelTransferFunction(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;
    int i;

    for (i = 0; i < 3; i++)
    {
        if (td->td_transferfunction[i] != NULL)
        {
            _TIFFfreeExt(tif, td->td_transferfunction[i]);
            td->td_transferfunction[i] = NULL;
        }
    }
    td->td_transferfunction_count = 0;
    TIFFClrFieldBit(tif, FIELD_TRANSFERFUNCTION);
}

/**
 * @brief Install the ColorMap arrays.
 * @ingroup libtiff_private_tag_access
 *
 * All three planes hold @p count entries and are installed as a unit, so
 * that the length of the ColorMap never has to be derived from BitsPerSample
 * again.  A missing plane is rejected here rather than left as a NULL
 * pointer for TIFFWriteDirectory() to dereference.  @p count is recorded as
 * both the length and the capacity of the planes.
 *
 * @param[in,out] tif Directory handle receiving the ColorMap.
 * @param[in] ap Argument list positioned at three uint16_t arrays.
 * @param[in] count Number of entries in each plane.
 * @return Nonzero on success, zero if a plane is missing or cannot be
 * allocated.
 */
static int setColorMap(TIFF *tif, va_list ap, uint32_t count)
{
    TIFFDirectory *td = &tif->tif_dir;
    static const char module[] = "setColorMap";
    uint16_t *cm[3];
    int i;

    for (i = 0; i < 3; i++)
    {
        cm[i] = va_arg(ap, uint16_t *);
        if (cm[i] == NULL) /* typically missing param */
        {
            TIFFErrorExtR(tif, module,
                          "%s: ColorMap requires three arrays of %" PRIu32
                          " values each",
                          tif->tif_name, count);
            return 0; /* nothing installed yet, leave the old value alone */
        }
    }
    for (i = 0; i < 3; i++)
    {
        if (!setShortArrayWithCount(tif, &td->td_colormap[i],
                                    &td->td_colormap_count, cm[i], count))
        {
            cancelColorMap(tif);
            return 0;
        }
    }
    td->td_colormap_alloc = count;
    return 1;
}

/**
 * @brief Install the TransferFunction curves.
 * @ingroup libtiff_private_tag_access
 *
 * Depending on SamplesPerPixel and ExtraSamples either one or three curves
 * of @p count entries are expected.  As for the ColorMap, the curves and the
 * count they were allocated for are installed as a unit, and a missing curve
 * is rejected before any of them is installed.
 *
 * @param[in,out] tif Directory handle receiving the curves.
 * @param[in] ap Argument list positioned at one or three uint16_t arrays.
 * @param[in] count Number of entries in each curve.
 * @return Nonzero on success, zero if a curve is missing or cannot be
 * allocated.
 */
static int setTransferFunction(TIFF *tif, va_list ap, uint32_t count)
{
    TIFFDirectory *td = &tif->tif_dir;
    static const char module[] = "setTransferFunction";
    uint16_t *tf[3];
    uint32_t i;
    uint32_t v;

    v = (td->td_samplesperpixel - td->td_extrasamples) > 1 ? 3 : 1;
    for (i = 0; i < v; i++)
    {
        tf[i] = va_arg(ap, uint16_t *);
        if (tf[i] == NULL) /* typically missing param */
        {
            TIFFErrorExtR(tif, module,
                          "%s: TransferFunction requires %" PRIu32
                          " curves of %" PRIu32 " values each",
                          tif->tif_name, v, count);
            return 0; /* nothing installed yet, leave the old value alone */
        }
    }
    for (i = 0; i < v; i++)
    {
        if (!setShortArrayWithCount(tif, &td->td_transferfunction[i],
                                    &td->td_transferfunction_count, tf[i],
                                    count))
        {
            cancelTransferFunction(tif);
            return 0;
        }
    }
    return 1;
}

/*
 * Install extra samples information.
 */
/**
 * @def EXTRASAMPLE_COREL_UNASSALPHA
 * @brief Recognise Corel's nonstandard unassociated-alpha code.
 * @ingroup libtiff_private_tag_access
 *
 * setExtraSamples() repairs this value in the caller's array before copying
 * it.
 */

/**
 * @brief Validate and install extra-sample interpretations.
 * @ingroup libtiff_private_tag_access
 *
 * Reads promoted count and a mutable uint16_t array. Converts Corel value
 * 999 to unassociated alpha in caller storage, even before a later element
 * might fail. If the change makes a previously single-channel
 * TransferFunction require three channels, warns and cancels it: every
 * curve is freed, the recorded length is cleared, and FIELD_TRANSFERFUNCTION
 * is unset. Replaces the owned
 * sample-info copy destructively; if the copy cannot be allocated, the old
 * value is already freed, so the count is reset to zero and
 * FIELD_EXTRASAMPLES is cleared (#1206).
 *
 * @param[in,out] tif Non-NULL live TIFF handle; accessed without internal
 * locking.
 * @param[in,out] ap Borrowed list containing promoted count and mutable
 * array pointer.
 * @param[out] v Non-NULL slot receiving the truncated uint16_t count for
 * the caller diagnostic.
 * @return One after accepted values are installed; zero for excessive
 * count, missing nonempty array, or invalid interpretation; -1 if the copy
 * could not be allocated, already diagnosed. Earlier repairs are retained.
 */
static int setExtraSamples(TIFF *tif, va_list ap, uint32_t *v)
{
/* XXX: Unassociated alpha data == 999 is a known Corel Draw bug, see below */
#define EXTRASAMPLE_COREL_UNASSALPHA 999

    uint16_t *va;
    uint32_t i;
    TIFFDirectory *td = &tif->tif_dir;
    static const char module[] = "setExtraSamples";

    *v = (uint16_t)va_arg(ap, uint16_vap);
    if ((uint16_t)*v > td->td_samplesperpixel)
    {
        return 0;
    }
    va = va_arg(ap, uint16_t *);
    if (*v > 0 && va == NULL) /* typically missing param */
    {
        return 0;
    }
    for (i = 0; i < *v; i++)
    {
        if (va[i] > EXTRASAMPLE_UNASSALPHA)
        {
            /*
             * XXX: Corel Draw is known to produce incorrect
             * ExtraSamples tags which must be patched here if we
             * want to be able to open some of the damaged TIFF
             * files:
             */
            if (va[i] == EXTRASAMPLE_COREL_UNASSALPHA)
            {
                va[i] = EXTRASAMPLE_UNASSALPHA;
            }
            else
            {
                return 0;
            }
        }
    }

    if (td->td_transferfunction[0] != NULL &&
        (td->td_samplesperpixel - *v > 1) &&
        !(td->td_samplesperpixel - td->td_extrasamples > 1))
    {
        TIFFWarningExtR(tif, module,
                        "ExtraSamples tag value is changing, "
                        "but TransferFunction was read with a different value. "
                        "Canceling it");
        cancelTransferFunction(tif);
    }

    td->td_extrasamples = (uint16_t)*v;
    _TIFFsetShortArrayExt(tif, &td->td_sampleinfo, va, td->td_extrasamples);
    if (td->td_extrasamples > 0 && td->td_sampleinfo == NULL)
    {
        /* Allocation failure: the old value is already freed, and a count
         * without values must not be left for the getter (#1206). */
        td->td_extrasamples = 0;
        TIFFClrFieldBit(tif, FIELD_EXTRASAMPLES);
        return -1;
    }
    return 1;

#undef EXTRASAMPLE_COREL_UNASSALPHA
}

/*
 * Count ink names separated by \0.  Returns
 * zero if the ink names are not as expected.
 */
/**
 * @brief Count terminated ink names within a byte extent.
 * @ingroup libtiff_private_tag_access
 *
 * Scans without copying or taking ownership. Every component must end
 * within the extent. Uses a uint16_t counter, so callers must keep the
 * number of names representable.
 *
 * @param[in] tif Non-NULL handle; used only for its name and to dispatch
 * the diagnostic.
 * @param[in] slen Byte extent of s; zero is reported as invalid.
 * @param[in] s Readable borrowed sequence of null-terminated names spanning
 * slen bytes; NULL is reported as invalid.
 * @return Number of names, or zero with a diagnostic for zero length, a NULL
 * sequence or an unterminated final name.
 */
static uint16_t countInkNamesString(TIFF *tif, uint32_t slen, const char *s)
{
    uint16_t i = 0;

    if (slen > 0 && s == NULL)
    {
        TIFFErrorExtR(tif, "TIFFSetField",
                      "%s: Invalid InkNames value; NULL string of %" PRIu32
                      " bytes",
                      tif->tif_name, slen);
        return (0);
    }
    if (slen > 0)
    {
        const char *ep = s + slen;
        const char *cp = s;
        do
        {
            for (; cp < ep && *cp != '\0'; cp++)
            {
            }
            if (cp >= ep)
            {
                goto bad;
            }
            cp++; /* skip \0 */
            i++;
        } while (cp < ep);
        return (i);
    }
bad:
    TIFFErrorExtR(tif, "TIFFSetField",
                  "%s: Invalid InkNames value; no null at given buffer end "
                  "location %" PRIu32 ", after %" PRIu16 " ink",
                  tif->tif_name, slen, i);
    return (0);
}

/**
 * @brief Remove a custom tag entry whose value could not be set.
 * @ingroup libtiff_private_tag_access
 *
 * Keeping such an entry would leave a non-zero count with a NULL value,
 * which the getters and the directory writer treat as a valid field.
 * Shifts later entries down by one and decrements the entry count, without
 * shrinking the array. Does not free the entry's value, which the caller
 * must already have released or detached, and does not change field bits.
 *
 * @param[in,out] td Directory whose custom-value array holds entry i.
 * @param[in] i Index of the entry to remove, from zero to
 * td_customValueCount - 1.
 */
static void removeCustomValue(TIFFDirectory *td, int i)
{
    for (; i < td->td_customValueCount - 1; i++)
    {
        td->td_customValues[i] = td->td_customValues[i + 1];
    }
    td->td_customValueCount--;
}

/**
 * @brief Undo a custom tag set that failed.
 * @ingroup libtiff_private_tag_access
 *
 * Frees the value the failed set installed, if any. If the tag was set
 * before the call, its previous value and count are put back, so that a
 * rejected set leaves the tag as it was, as for the built-in tags (#1162);
 * otherwise the entry the call added is removed. Whether the tag was set is
 * passed separately, since a set tag can have a count of zero and no value.
 * Does not change field bits.
 *
 * @param[in,out] tif Handle owning the allocations.
 * @param[in,out] td Directory whose custom-value array holds entry i.
 * @param[in] i Index of the entry being set.
 * @param[in,out] old_value The detached previous value, possibly NULL; set
 * to NULL when ownership returns to the entry.
 * @param[in] old_count Count of the previous value.
 * @param[in] existed Nonzero if the entry existed before the call.
 */
static void restoreCustomValue(TIFF *tif, TIFFDirectory *td, int i,
                               void **old_value, int old_count, int existed)
{
    TIFFTagValue *tv = &td->td_customValues[i];
    if (tv->value != NULL)
    {
        _TIFFfreeExt(tif, tv->value);
        tv->value = NULL;
    }
    if (existed)
    {
        tv->value = *old_value;
        tv->count = old_count;
        *old_value = NULL;
    }
    else
    {
        removeCustomValue(td, i);
    }
}

/**
 * @brief Tell whether a custom tag's field type can be stored and written.
 * @ingroup libtiff_private_tag_access
 *
 * The directory writer handles every TIFF data type except TIFF_NOTYPE and
 * the numbers that are not assigned to a type, so a value of those types is
 * refused when it is set rather than when the directory is written.
 *
 * @param[in] type Field type of the custom tag's definition.
 * @return One for a supported type, zero otherwise.
 */
static int isSupportedCustomType(TIFFDataType type)
{
    switch (type)
    {
        case TIFF_BYTE:
        case TIFF_ASCII:
        case TIFF_SHORT:
        case TIFF_LONG:
        case TIFF_RATIONAL:
        case TIFF_SBYTE:
        case TIFF_UNDEFINED:
        case TIFF_SSHORT:
        case TIFF_SLONG:
        case TIFF_SRATIONAL:
        case TIFF_FLOAT:
        case TIFF_DOUBLE:
        case TIFF_IFD:
        case TIFF_LONG8:
        case TIFF_SLONG8:
        case TIFF_IFD8:
            return 1;
        case TIFF_NOTYPE:
        default:
            return 0;
    }
}

/**
 * @brief Release the state of the current compression scheme.
 * @ingroup libtiff_private_tag_access
 *
 * Calls the codec's cleanup method, which frees its private state and
 * restores the tag methods it overrode, and clears TIFF_CODERSETUP so that
 * the next codec is set up afresh. The previous codec's private tags went
 * with its state, so their field bits are cleared too: the next codec may
 * use the same bits for different tags. The current strip and tile are
 * invalidated, so that the next read starts its strip or tile again with
 * whichever codec is then installed, rather than decode on with one that
 * was never set up for it. Leaves td_compression and the Compression field
 * bit unchanged; the caller must install a new scheme with
 * TIFFSetCompressionScheme() before the codec is used again.
 *
 * @param[in,out] tif Non-NULL live TIFF handle with a compression scheme
 * set up; accessed without internal locking.
 */
static void ReleaseCompressionScheme(TIFF *tif)
{
    (*tif->tif_cleanup)(tif);
    tif->tif_flags &= ~TIFF_CODERSETUP;
    tif->tif_dir.td_curstrip = NOSTRIP;
    tif->tif_dir.td_curtile = NOTILE;
    for (int bit = FIELD_CODEC; bit <= FIELD_LAST; bit++)
    {
        TIFFClrFieldBit(tif, bit);
    }
}

/** @brief The tif_flags bits that belong to the installed codec. */
#define CODEC_FLAGS                                                            \
    (TIFF_CODERSETUP | TIFF_NOBITREV | TIFF_NOREADRAW | TIFF_UPSAMPLED |       \
     TIFF_RESUMABLEENCODE | TIFF_NULLDECODEOK | TIFF_PREDICTORSTATE)

/**
 * @brief The parts of a handle that make up its installed codec.
 * @ingroup libtiff_private_tag_access
 *
 * A codec's init and cleanup change only these: its private state, its
 * methods, the tag methods it chains, its flags and its field bits (from
 * FIELD_CODEC). Moving them aside and back keeps a codec intact, with its
 * tag and pseudo-tag values, what its fixup found in the file (such as
 * JPEG's bit order) and its decoding position, while another codec is set
 * up in their place.
 */
typedef struct
{
    /** @brief Private state (tif_data). */
    void *data;
    /** @brief tif_decodestatus. */
    int decodestatus;
    /** @brief tif_encodestatus. */
    int encodestatus;
    /** @brief tif_fixuptags. */
    TIFFBoolMethod fixuptags;
    /** @brief tif_setupdecode. */
    TIFFBoolMethod setupdecode;
    /** @brief tif_predecode. */
    TIFFPreMethod predecode;
    /** @brief tif_setupencode. */
    TIFFBoolMethod setupencode;
    /** @brief tif_preencode. */
    TIFFPreMethod preencode;
    /** @brief tif_postencode. */
    TIFFBoolMethod postencode;
    /** @brief tif_decoderow. */
    TIFFCodeMethod decoderow;
    /** @brief tif_encoderow. */
    TIFFCodeMethod encoderow;
    /** @brief tif_decodestrip. */
    TIFFCodeMethod decodestrip;
    /** @brief tif_encodestrip. */
    TIFFCodeMethod encodestrip;
    /** @brief tif_decodetile. */
    TIFFCodeMethod decodetile;
    /** @brief tif_encodetile. */
    TIFFCodeMethod encodetile;
    /** @brief tif_close. */
    TIFFVoidMethod close;
    /** @brief tif_seek. */
    TIFFSeekMethod seek;
    /** @brief tif_cleanup. */
    TIFFVoidMethod cleanup;
    /** @brief tif_defstripsize. */
    TIFFStripMethod defstripsize;
    /** @brief tif_deftilesize. */
    TIFFTileMethod deftilesize;
    /** @brief tif_getmaxcompressionratio. */
    TIFFGetMaxCompressionRatioMethod getmaxcompressionratio;
    /** @brief tif_postdecode. */
    TIFFPostMethod postdecode;
    /** @brief tif_tagmethods. */
    TIFFTagMethods tagmethods;
    /** @brief tif_basetagmethods. */
    TIFFTagMethods basetagmethods;
    /** @brief tif_codectagmethods. */
    unsigned int codectagmethods;
    /** @brief The CODEC_FLAGS bits of tif_flags. */
    uint32_t flags;
    /** @brief The field bits from FIELD_CODEC. */
    uint32_t fieldsset[FIELDSET_ITEMS];
} CodecSlot;

/**
 * @brief Copy a handle's installed codec into a slot.
 * @ingroup libtiff_private_tag_access
 *
 * @param[in] tif Non-NULL live TIFF handle.
 * @param[out] slot Receives the codec; the handle keeps it too.
 */
static void SaveCodecSlot(const TIFF *tif, CodecSlot *slot)
{
    slot->data = tif->tif_data;
    slot->decodestatus = tif->tif_decodestatus;
    slot->encodestatus = tif->tif_encodestatus;
    slot->fixuptags = tif->tif_fixuptags;
    slot->setupdecode = tif->tif_setupdecode;
    slot->predecode = tif->tif_predecode;
    slot->setupencode = tif->tif_setupencode;
    slot->preencode = tif->tif_preencode;
    slot->postencode = tif->tif_postencode;
    slot->decoderow = tif->tif_decoderow;
    slot->encoderow = tif->tif_encoderow;
    slot->decodestrip = tif->tif_decodestrip;
    slot->encodestrip = tif->tif_encodestrip;
    slot->decodetile = tif->tif_decodetile;
    slot->encodetile = tif->tif_encodetile;
    slot->close = tif->tif_close;
    slot->seek = tif->tif_seek;
    slot->cleanup = tif->tif_cleanup;
    slot->defstripsize = tif->tif_defstripsize;
    slot->deftilesize = tif->tif_deftilesize;
    slot->getmaxcompressionratio = tif->tif_getmaxcompressionratio;
    slot->postdecode = tif->tif_postdecode;
    slot->tagmethods = tif->tif_tagmethods;
    slot->basetagmethods = tif->tif_basetagmethods;
    slot->codectagmethods = tif->tif_codectagmethods;
    slot->flags = tif->tif_flags & CODEC_FLAGS;
    for (int i = 0; i < FIELDSET_ITEMS; i++)
    {
        slot->fieldsset[i] = 0;
    }
    for (int bit = FIELD_CODEC; bit <= FIELD_LAST; bit++)
    {
        if (TIFFFieldSet(tif, bit))
        {
            slot->fieldsset[bit / 32] |= BITn(bit);
        }
    }
}

/**
 * @brief Install a codec from a slot, replacing the handle's.
 * @ingroup libtiff_private_tag_access
 *
 * The handle's own codec is overwritten, not cleaned up: it must have been
 * saved or released first.
 *
 * @param[in,out] tif Non-NULL live TIFF handle.
 * @param[in] slot Codec from SaveCodecSlot().
 */
static void LoadCodecSlot(TIFF *tif, const CodecSlot *slot)
{
    tif->tif_data = slot->data;
    tif->tif_decodestatus = slot->decodestatus;
    tif->tif_encodestatus = slot->encodestatus;
    tif->tif_fixuptags = slot->fixuptags;
    tif->tif_setupdecode = slot->setupdecode;
    tif->tif_predecode = slot->predecode;
    tif->tif_setupencode = slot->setupencode;
    tif->tif_preencode = slot->preencode;
    tif->tif_postencode = slot->postencode;
    tif->tif_decoderow = slot->decoderow;
    tif->tif_encoderow = slot->encoderow;
    tif->tif_decodestrip = slot->decodestrip;
    tif->tif_encodestrip = slot->encodestrip;
    tif->tif_decodetile = slot->decodetile;
    tif->tif_encodetile = slot->encodetile;
    tif->tif_close = slot->close;
    tif->tif_seek = slot->seek;
    tif->tif_cleanup = slot->cleanup;
    tif->tif_defstripsize = slot->defstripsize;
    tif->tif_deftilesize = slot->deftilesize;
    tif->tif_getmaxcompressionratio = slot->getmaxcompressionratio;
    tif->tif_postdecode = slot->postdecode;
    tif->tif_tagmethods = slot->tagmethods;
    tif->tif_basetagmethods = slot->basetagmethods;
    tif->tif_codectagmethods = slot->codectagmethods;
    tif->tif_flags = (tif->tif_flags & ~CODEC_FLAGS) | slot->flags;
    for (int bit = FIELD_CODEC; bit <= FIELD_LAST; bit++)
    {
        if (slot->fieldsset[bit / 32] & BITn(bit))
        {
            TIFFSetFieldBit(tif, bit);
        }
        else
        {
            TIFFClrFieldBit(tif, bit);
        }
    }
}

/**
 * @brief Change the compression scheme, keeping the previous codec if the
 * new one cannot be set up.
 * @ingroup libtiff_private_tag_access
 *
 * The previous codec is moved aside intact (SaveCodecSlot()) and the new
 * one is set up in a clean slot: no private state, no field bits from
 * FIELD_CODEC, and the tag methods as the previous codec's cleanup would
 * leave them (those it replaced restored, as tif_codectagmethods records,
 * and the others as they are). If
 * that succeeds, the previous codec is put back just long enough to be
 * released as before, and the new one is installed. If it fails, what the
 * failed init left is released through its cleanup method, if it installed
 * one, and the previous codec is put back as it was: with its tag and
 * pseudo-tag values, what its fixup found in the file and its decoding
 * position, so that Compression still describes the image data. The
 * directory's dirty flag, the raw data buffer and the file mapping state
 * are then as they were before the call; directory tags the failed init
 * set, or an init it delegated to, are not restored.
 *
 * When the Compression field is not set, as after TIFFUnsetField(), the
 * installed codec is the built-in no-compression codec, which owns no
 * state; it is not released, as before.
 *
 * @param[in,out] tif Non-NULL live TIFF handle; accessed without internal
 * locking.
 * @param[in] scheme New compression scheme.
 * @return One if the new codec was set up, zero otherwise.
 */
static int ChangeCompressionScheme(TIFF *tif, uint16_t scheme)
{
    const int release = TIFFFieldSet(tif, FIELD_COMPRESSION) != 0;
    const uint32_t dirty = tif->tif_flags & TIFF_DIRTYDIRECT;
    /* The raw data buffer and file mapping, which an init can also change,
     * as JBIG's clears TIFF_MAPPED and drops a buffer that points into the
     * mapping: restored if it fails. An init must not free the buffer. */
    const uint32_t bufferflags =
        tif->tif_flags & (TIFF_MAPPED | TIFF_BUFFERMMAP | TIFF_MYBUFFER);
    uint8_t *const rawdata = tif->tif_rawdata;
    const tmsize_t rawdatasize = tif->tif_rawdatasize;
    const tmsize_t rawdataoff = tif->tif_rawdataoff;
    const tmsize_t rawdataloaded = tif->tif_rawdataloaded;
    uint8_t *const rawcp = tif->tif_rawcp;
    const tmsize_t rawcc = tif->tif_rawcc;
    CodecSlot previous;
    CodecSlot next;

    SaveCodecSlot(tif, &previous);
    /* A clean slot: TIFFSetCompressionScheme() resets the methods, cleanup
     * included, and the tag methods are as the previous codec's cleanup
     * would leave them. */
    tif->tif_data = NULL;
    if (release)
    {
        /* As the previous codec's cleanup would leave them: the methods it
         * replaced restored, and any the application has replaced since in
         * the others kept. */
        if (tif->tif_codectagmethods & TIFF_CODEC_VSETFIELD)
        {
            tif->tif_tagmethods.vsetfield = tif->tif_basetagmethods.vsetfield;
        }
        if (tif->tif_codectagmethods & TIFF_CODEC_VGETFIELD)
        {
            tif->tif_tagmethods.vgetfield = tif->tif_basetagmethods.vgetfield;
        }
        if (tif->tif_codectagmethods & TIFF_CODEC_PRINTDIR)
        {
            tif->tif_tagmethods.printdir = tif->tif_basetagmethods.printdir;
        }
    }
    tif->tif_flags &= ~CODEC_FLAGS;
    for (int bit = FIELD_CODEC; bit <= FIELD_LAST; bit++)
    {
        TIFFClrFieldBit(tif, bit);
    }

    if (!TIFFSetCompressionScheme(tif, (int)scheme))
    {
        (*tif->tif_cleanup)(tif);
        LoadCodecSlot(tif, &previous);
        tif->tif_flags = (tif->tif_flags & ~(TIFF_DIRTYDIRECT | TIFF_MAPPED |
                                             TIFF_BUFFERMMAP | TIFF_MYBUFFER)) |
                         dirty | bufferflags;
        tif->tif_rawdata = rawdata;
        tif->tif_rawdatasize = rawdatasize;
        tif->tif_rawdataoff = rawdataoff;
        tif->tif_rawdataloaded = rawdataloaded;
        tif->tif_rawcp = rawcp;
        tif->tif_rawcc = rawcc;
        return 0;
    }
    if (release)
    {
        SaveCodecSlot(tif, &next);
        LoadCodecSlot(tif, &previous);
        ReleaseCompressionScheme(tif);
        LoadCodecSlot(tif, &next);
    }
    return 1;
}

/**
 * @brief Implement core and generic custom-tag storage.
 * @ingroup libtiff_private_tag_access
 *
 * See @ref tag_arguments for exact promoted values, counts, array lengths,
 * and exceptions. Changes update memory and dirty/field bits; file-
 * directory persistence requires a later write/flush. An unregistered tag
 * returns zero silently; registration and mutability
 * are diagnosed by OkToChangeTag() in TIFFVSetField(), not here. Codec
 * selection may clean up and
 * reinitialise codec state; if the new codec's init fails, the previous
 * codec stays in effect. Core setters copy arrays/strings without taking
 * ownership, but ExtraSamples may repair a caller element in place. An
 * uncounted custom ASCII value is one terminated string, unless it is the
 * value recorded in tif_readascii, which is stored with its full count.
 * Replacement copies the new value before releasing the old one, so input
 * may alias the stored value it replaces. Failure can discard old values or
 * alter codec/related tags; there is no rollback. A changed BitsPerSample
 * sets the recorded length of a set ColorMap when the new length fits the
 * allocated planes (so narrowing and widening again restores the entries),
 * and otherwise cancels it with a warning; it always cancels a set
 * TransferFunction with a warning. ColorMap and TransferFunction reject a
 * NULL array before replacing anything, and report a copy failure after
 * discarding the whole table. ReferenceBlackWhite, InkNames and per-sample
 * SMinSampleValue and SMaxSampleValue also reject a NULL array, and on a copy
 * failure, after the old value is freed, fail and clear the field bit. A
 * custom tag whose new value is rejected or cannot be stored keeps the value
 * it held before the call, or is removed again if it had none, rather than
 * left as an entry without a value. Some void array-copy helpers lose data on
 * allocation failure of a core tag without changing the setter's success
 * result. Diagnostics and
 * errno alone do not establish success. The caller must already have passed
 * OkToChangeTag(); codec overrides normally delegate here.
 *
 * @param[in,out] tif Non-NULL live TIFF handle; accessed without internal
 * locking.
 * @param[in] tag Registered core/custom tag number.
 * @param[in,out] ap Borrowed promoted value list; see @ref tag_arguments.
 * The helper traverses the supplied list but never calls va_end(ap): the
 * caller that started or copied the list ends it (#1161). Pass a dedicated
 * copy when retaining another traversal.
 * @return One when accepted, zero on detected failure; unchecked copy
 * failures may still return one.
 */
static int _TIFFVSetField(TIFF *tif, uint32_t tag, va_list ap)
{
    static const char module[] = "_TIFFVSetField";

    TIFFDirectory *td = &tif->tif_dir;
    int status = 1;
    uint32_t v32, v;
    double dblval;
    char *s;
    void *old_custom_value = NULL;
    int old_custom_count = 0;
    int had_custom_entry = 0;
    const TIFFField *fip = TIFFFindField(tif, tag, TIFF_ANY);
    uint32_t standard_tag = tag;
    if (fip == NULL) /* cannot happen since OkToChangeTag() already checks it */
    {
        return 0;
    }
    /*
     * We want to force the custom code to be used for custom
     * fields even if the tag happens to match a well known
     * one - important for reinterpreted handling of standard
     * tag values in custom directories (i.e. EXIF)
     */
    if (fip->field_bit == FIELD_CUSTOM)
    {
        standard_tag = 0;
    }

    switch (standard_tag)
    {
        case TIFFTAG_SUBFILETYPE:
            td->td_subfiletype = (uint32_t)va_arg(ap, uint32_t);
            break;
        case TIFFTAG_IMAGEWIDTH:
            td->td_imagewidth = (uint32_t)va_arg(ap, uint32_t);
            break;
        case TIFFTAG_IMAGELENGTH:
            td->td_imagelength = (uint32_t)va_arg(ap, uint32_t);
            break;
        case TIFFTAG_BITSPERSAMPLE:
            v = (uint16_t)va_arg(ap, uint16_vap);
            /*
             * ColorMap and TransferFunction were allocated with
             * 2**BitsPerSample entries per plane, for the BitsPerSample in
             * effect when they were set.  A ColorMap keeps those planes for
             * any BitsPerSample they are still long enough for, as below;
             * beyond that capacity, and for the TransferFunction on any
             * change, the tag would be the wrong length for the directory
             * it describes, so cancel it, as SamplesPerPixel already does
             * for SMinSampleValue and SMaxSampleValue (see
             * http://bugzilla.maptools.org/show_bug.cgi?id=2500), and as
             * SamplesPerPixel and ExtraSamples already do for the number of
             * TransferFunction curves (see
             * http://bugzilla.maptools.org/show_bug.cgi?id=2820).
             *
             * Only a tag the caller actually set is cancelled: the default
             * TransferFunction built by TIFFGetFieldDefaulted() does not set
             * FIELD_TRANSFERFUNCTION and is not the caller's to lose.
             */
            if (v != td->td_bitspersample)
            {
                if (TIFFFieldSet(tif, FIELD_COLORMAP))
                {
                    /*
                     * A BitsPerSample that needs no more entries than are
                     * allocated leaves planes that still describe the
                     * directory, so only the recorded length has to follow.
                     * The capacity is kept, so narrowing and then widening
                     * again restores the original entries.  Discarding the
                     * planes would write a Palette image with no ColorMap,
                     * which cannot be read back.
                     */
                    uint64_t newcount = v < 32 ? (uint64_t)1 << v : 0;

                    if (newcount != 0 && newcount <= td->td_colormap_alloc)
                    {
                        td->td_colormap_count = (uint32_t)newcount;
                    }
                    else
                    {
                        TIFFWarningExtR(tif, module,
                                        "BitsPerSample tag value is changing, "
                                        "but ColorMap was read with a "
                                        "different value. Canceling it");
                        cancelColorMap(tif);
                    }
                }
                if (TIFFFieldSet(tif, FIELD_TRANSFERFUNCTION))
                {
                    TIFFWarningExtR(tif, module,
                                    "BitsPerSample tag value is changing, "
                                    "but TransferFunction was read with a "
                                    "different value. Canceling it");
                    cancelTransferFunction(tif);
                }
            }
            td->td_bitspersample = (uint16_t)v;
            /*
             * If the data require post-decoding processing to byte-swap
             * samples, set it up here.  Note that since tags are required
             * to be ordered, compression code can override this behavior
             * in the setup method if it wants to roll the post decoding
             * work in with its normal work.
             */
            if (tif->tif_flags & TIFF_SWAB)
            {
                if (td->td_bitspersample == 8)
                {
                    tif->tif_postdecode = _TIFFNoPostDecode;
                }
                else if (td->td_bitspersample == 16)
                {
                    tif->tif_postdecode = _TIFFSwab16BitData;
                }
                else if (td->td_bitspersample == 24)
                {
                    tif->tif_postdecode = _TIFFSwab24BitData;
                }
                else if (td->td_bitspersample == 32)
                {
                    tif->tif_postdecode = _TIFFSwab32BitData;
                }
                else if (td->td_bitspersample == 64 ||
                         td->td_bitspersample == 128) /* two 64's */
                {
                    tif->tif_postdecode = _TIFFSwab64BitData;
                }
            }
            break;
        case TIFFTAG_COMPRESSION:
            v = (uint16_t)va_arg(ap, uint16_vap);
            /*
             * If we're changing the compression scheme, notify the
             * previous module so that it can cleanup any state it's
             * setup.
             */
            if (TIFFFieldSet(tif, FIELD_COMPRESSION) &&
                (uint32_t)td->td_compression == v)
            {
                break;
            }
            /*
             * Set up the new codec, releasing the previous one, or keep the
             * previous one if the new one cannot be set up.
             */
            status = ChangeCompressionScheme(tif, (uint16_t)v);
            if (status != 0)
            {
                td->td_compression = (uint16_t)v;
            }
            break;
        case TIFFTAG_PHOTOMETRIC:
            td->td_photometric = (uint16_t)va_arg(ap, uint16_vap);
            break;
        case TIFFTAG_THRESHHOLDING:
            td->td_threshholding = (uint16_t)va_arg(ap, uint16_vap);
            break;
        case TIFFTAG_FILLORDER:
            v = (uint16_t)va_arg(ap, uint16_vap);
            if (v != FILLORDER_LSB2MSB && v != FILLORDER_MSB2LSB)
            {
                goto badvalue;
            }
            td->td_fillorder = (uint16_t)v;
            break;
        case TIFFTAG_ORIENTATION:
            v = (uint16_t)va_arg(ap, uint16_vap);
            if (v < ORIENTATION_TOPLEFT || ORIENTATION_LEFTBOT < v)
            {
                goto badvalue;
            }
            else
            {
                td->td_orientation = (uint16_t)v;
            }
            break;
        case TIFFTAG_SAMPLESPERPIXEL:
            v = (uint16_t)va_arg(ap, uint16_vap);
            if (v == 0)
            {
                goto badvalue;
            }
            if (v != td->td_samplesperpixel)
            {
                /* See http://bugzilla.maptools.org/show_bug.cgi?id=2500 */
                if (td->td_sminsamplevalue != NULL)
                {
                    TIFFWarningExtR(tif, module,
                                    "SamplesPerPixel tag value is changing, "
                                    "but SMinSampleValue tag was read with a "
                                    "different value. Canceling it");
                    TIFFClrFieldBit(tif, FIELD_SMINSAMPLEVALUE);
                    _TIFFfreeExt(tif, td->td_sminsamplevalue);
                    td->td_sminsamplevalue = NULL;
                }
                if (td->td_smaxsamplevalue != NULL)
                {
                    TIFFWarningExtR(tif, module,
                                    "SamplesPerPixel tag value is changing, "
                                    "but SMaxSampleValue tag was read with a "
                                    "different value. Canceling it");
                    TIFFClrFieldBit(tif, FIELD_SMAXSAMPLEVALUE);
                    _TIFFfreeExt(tif, td->td_smaxsamplevalue);
                    td->td_smaxsamplevalue = NULL;
                }
                /* Test if 3 transfer functions instead of just one are now
                   needed See http://bugzilla.maptools.org/show_bug.cgi?id=2820
                 */
                if (td->td_transferfunction[0] != NULL &&
                    (v - td->td_extrasamples > 1) &&
                    !(td->td_samplesperpixel - td->td_extrasamples > 1))
                {
                    TIFFWarningExtR(tif, module,
                                    "SamplesPerPixel tag value is changing, "
                                    "but TransferFunction was read with a "
                                    "different value. Canceling it");
                    cancelTransferFunction(tif);
                }
            }
            td->td_samplesperpixel = (uint16_t)v;
            break;
        case TIFFTAG_ROWSPERSTRIP:
            v32 = (uint32_t)va_arg(ap, uint32_t);
            if (v32 == 0)
            {
                goto badvalue32;
            }
            td->td_rowsperstrip = v32;
            if (!TIFFFieldSet(tif, FIELD_TILEDIMENSIONS))
            {
                td->td_tilelength = v32;
                td->td_tilewidth = td->td_imagewidth;
            }
            break;
        case TIFFTAG_MINSAMPLEVALUE:
            td->td_minsamplevalue = (uint16_t)va_arg(ap, uint16_vap);
            break;
        case TIFFTAG_MAXSAMPLEVALUE:
            td->td_maxsamplevalue = (uint16_t)va_arg(ap, uint16_vap);
            break;
        case TIFFTAG_SMINSAMPLEVALUE:
            if (tif->tif_flags & TIFF_PERSAMPLE)
            {
                const double *values = va_arg(ap, double *);
                if (values == NULL)
                {
                    TIFFErrorExtR(tif, module, "%s: NULL value for \"%s\" tag",
                                  tif->tif_name, fip->field_name);
                    status = 0;
                    break;
                }
                _TIFFsetDoubleArrayExt(tif, &td->td_sminsamplevalue, values,
                                       td->td_samplesperpixel);
            }
            else
            {
                setDoubleArrayOneValue(tif, &td->td_sminsamplevalue,
                                       va_arg(ap, double),
                                       td->td_samplesperpixel);
            }
            if (td->td_sminsamplevalue == NULL)
            {
                /* Allocation failure: the old value is already freed, and
                 * the getter must not see the field as set (#895). */
                TIFFClrFieldBit(tif, fip->field_bit);
                status = 0;
            }
            break;
        case TIFFTAG_SMAXSAMPLEVALUE:
            if (tif->tif_flags & TIFF_PERSAMPLE)
            {
                const double *values = va_arg(ap, double *);
                if (values == NULL)
                {
                    TIFFErrorExtR(tif, module, "%s: NULL value for \"%s\" tag",
                                  tif->tif_name, fip->field_name);
                    status = 0;
                    break;
                }
                _TIFFsetDoubleArrayExt(tif, &td->td_smaxsamplevalue, values,
                                       td->td_samplesperpixel);
            }
            else
            {
                setDoubleArrayOneValue(tif, &td->td_smaxsamplevalue,
                                       va_arg(ap, double),
                                       td->td_samplesperpixel);
            }
            if (td->td_smaxsamplevalue == NULL)
            {
                /* Allocation failure: the old value is already freed, and
                 * the getter must not see the field as set (#895). */
                TIFFClrFieldBit(tif, fip->field_bit);
                status = 0;
            }
            break;
        case TIFFTAG_XRESOLUTION:
            dblval = va_arg(ap, double);
            if (isnan(dblval) || dblval < 0)
            {
                goto badvaluedouble;
            }
            td->td_xresolution = _TIFFClampDoubleToFloat(dblval);
            break;
        case TIFFTAG_YRESOLUTION:
            dblval = va_arg(ap, double);
            if (isnan(dblval) || dblval < 0)
            {
                goto badvaluedouble;
            }
            td->td_yresolution = _TIFFClampDoubleToFloat(dblval);
            break;
        case TIFFTAG_PLANARCONFIG:
            v = (uint16_t)va_arg(ap, uint16_vap);
            if (v != PLANARCONFIG_CONTIG && v != PLANARCONFIG_SEPARATE)
            {
                goto badvalue;
            }
            td->td_planarconfig = (uint16_t)v;
            break;
        case TIFFTAG_XPOSITION:
            td->td_xposition = _TIFFClampDoubleToFloat(va_arg(ap, double));
            break;
        case TIFFTAG_YPOSITION:
            td->td_yposition = _TIFFClampDoubleToFloat(va_arg(ap, double));
            break;
        case TIFFTAG_RESOLUTIONUNIT:
            v = (uint16_t)va_arg(ap, uint16_vap);
            if (v < RESUNIT_NONE || RESUNIT_CENTIMETER < v)
            {
                goto badvalue;
            }
            td->td_resolutionunit = (uint16_t)v;
            break;
        case TIFFTAG_PAGENUMBER:
            td->td_pagenumber[0] = (uint16_t)va_arg(ap, uint16_vap);
            td->td_pagenumber[1] = (uint16_t)va_arg(ap, uint16_vap);
            break;
        case TIFFTAG_HALFTONEHINTS:
            td->td_halftonehints[0] = (uint16_t)va_arg(ap, uint16_vap);
            td->td_halftonehints[1] = (uint16_t)va_arg(ap, uint16_vap);
            break;
        case TIFFTAG_COLORMAP:
            if (td->td_bitspersample >= 32)
            {
                v = td->td_bitspersample;
                goto badvalue;
            }
            v32 = 1U << td->td_bitspersample;
            if (!setColorMap(tif, ap, v32))
            {
                status = 0;
            }
            break;
        case TIFFTAG_EXTRASAMPLES:
        {
            const int r = setExtraSamples(tif, ap, &v);
            if (r == 0)
            {
                goto badvalue;
            }
            if (r < 0)
            {
                status = 0;
            }
            break;
        }
        case TIFFTAG_MATTEING:
            td->td_extrasamples = (((uint16_t)va_arg(ap, uint16_vap)) != 0);
            if (td->td_extrasamples)
            {
                uint16_t sv = EXTRASAMPLE_ASSOCALPHA;
                _TIFFsetShortArrayExt(tif, &td->td_sampleinfo, &sv, 1);
                if (td->td_sampleinfo == NULL)
                {
                    /* Allocation failure: as for ExtraSamples (#1206). */
                    td->td_extrasamples = 0;
                    TIFFClrFieldBit(tif, FIELD_EXTRASAMPLES);
                    status = 0;
                }
            }
            break;
        case TIFFTAG_TILEWIDTH:
            v32 = (uint32_t)va_arg(ap, uint32_t);
            if (v32 % 16)
            {
                if (tif->tif_mode != O_RDONLY)
                {
                    goto badvalue32;
                }
                TIFFWarningExtR(tif, module,
                                "%s: Nonstandard tile width %" PRIu32
                                ", convert file",
                                tif->tif_name, v32);
            }
            td->td_tilewidth = v32;
            tif->tif_flags |= TIFF_ISTILED;
            break;
        case TIFFTAG_TILELENGTH:
            v32 = (uint32_t)va_arg(ap, uint32_t);
            if (v32 % 16)
            {
                if (tif->tif_mode != O_RDONLY)
                {
                    goto badvalue32;
                }
                TIFFWarningExtR(tif, module,
                                "%s: Nonstandard tile length %" PRIu32
                                ", convert file",
                                tif->tif_name, v32);
            }
            td->td_tilelength = v32;
            tif->tif_flags |= TIFF_ISTILED;
            break;
        case TIFFTAG_TILEDEPTH:
            v32 = (uint32_t)va_arg(ap, uint32_t);
            if (v32 == 0)
            {
                goto badvalue32;
            }
            td->td_tiledepth = v32;
            break;
        case TIFFTAG_DATATYPE:
            v = (uint16_t)va_arg(ap, uint16_vap);
            switch (v)
            {
                case DATATYPE_VOID:
                    v = SAMPLEFORMAT_VOID;
                    break;
                case DATATYPE_INT:
                    v = SAMPLEFORMAT_INT;
                    break;
                case DATATYPE_UINT:
                    v = SAMPLEFORMAT_UINT;
                    break;
                case DATATYPE_IEEEFP:
                    v = SAMPLEFORMAT_IEEEFP;
                    break;
                default:
                    goto badvalue;
            }
            td->td_sampleformat = (uint16_t)v;
            break;
        case TIFFTAG_SAMPLEFORMAT:
            v = (uint16_t)va_arg(ap, uint16_vap);
            if (v < SAMPLEFORMAT_UINT || SAMPLEFORMAT_COMPLEXIEEEFP < v)
            {
                goto badvalue;
            }
            td->td_sampleformat = (uint16_t)v;

            /*  Try to fix up the SWAB function for complex data. */
            if (td->td_sampleformat == SAMPLEFORMAT_COMPLEXINT &&
                td->td_bitspersample == 32 &&
                tif->tif_postdecode == _TIFFSwab32BitData)
            {
                tif->tif_postdecode = _TIFFSwab16BitData;
            }
            else if ((td->td_sampleformat == SAMPLEFORMAT_COMPLEXINT ||
                      td->td_sampleformat == SAMPLEFORMAT_COMPLEXIEEEFP) &&
                     td->td_bitspersample == 64 &&
                     tif->tif_postdecode == _TIFFSwab64BitData)
            {
                tif->tif_postdecode = _TIFFSwab32BitData;
            }
            break;
        case TIFFTAG_IMAGEDEPTH:
            td->td_imagedepth = (uint32_t)va_arg(ap, uint32_t);
            break;
        case TIFFTAG_SUBIFD:
            if ((tif->tif_flags & TIFF_INSUBIFD) == 0)
            {
                const uint16_t n = (uint16_t)va_arg(ap, uint16_vap);
                const uint64_t *offsets = va_arg(ap, uint64_t *);
                if (n > 0 && offsets == NULL)
                {
                    TIFFErrorExtR(tif, module, "%s: NULL value for \"%s\" tag",
                                  tif->tif_name, fip->field_name);
                    status = 0;
                    break;
                }
                td->td_nsubifd = n;
                _TIFFsetLong8Array(tif, &td->td_subifd, offsets, n);
                if (n > 0 && td->td_subifd == NULL)
                {
                    /* Allocation failure: the old value is already freed,
                     * and a count without offsets must not be left for the
                     * getter or the directory writer (#1207). */
                    td->td_nsubifd = 0;
                    TIFFClrFieldBit(tif, FIELD_SUBIFD);
                    status = 0;
                }
            }
            else
            {
                TIFFErrorExtR(tif, module, "%s: Sorry, cannot nest SubIFDs",
                              tif->tif_name);
                status = 0;
            }
            break;
        case TIFFTAG_YCBCRPOSITIONING:
            td->td_ycbcrpositioning = (uint16_t)va_arg(ap, uint16_vap);
            break;
        case TIFFTAG_YCBCRSUBSAMPLING:
            td->td_ycbcrsubsampling[0] = (uint16_t)va_arg(ap, uint16_vap);
            td->td_ycbcrsubsampling[1] = (uint16_t)va_arg(ap, uint16_vap);
            break;
        case TIFFTAG_TRANSFERFUNCTION:
            if (td->td_bitspersample >= 32)
            {
                v = td->td_bitspersample;
                goto badvalue;
            }
            if (!setTransferFunction(tif, ap, 1U << td->td_bitspersample))
            {
                status = 0;
            }
            break;
        case TIFFTAG_REFERENCEBLACKWHITE:
        {
            const float *rbw = va_arg(ap, float *);
            if (rbw == NULL)
            {
                TIFFErrorExtR(tif, module, "%s: NULL value for \"%s\" tag",
                              tif->tif_name, fip->field_name);
                status = 0;
                break;
            }
            _TIFFsetFloatArrayExt(tif, &td->td_refblackwhite, rbw, 6);
            if (td->td_refblackwhite == NULL)
            {
                /* Allocation failure: the old value is already freed. */
                TIFFClrFieldBit(tif, FIELD_REFBLACKWHITE);
                status = 0;
            }
            break;
        }
        case TIFFTAG_INKNAMES:
        {
            v = (uint16_t)va_arg(ap, uint16_vap);
            s = va_arg(ap, char *);
            uint16_t ninksinstring;
            ninksinstring = countInkNamesString(tif, v, s);
            status = ninksinstring > 0;
            if (ninksinstring > 0)
            {
                _TIFFsetNString(tif, &td->td_inknames, s, v);
                if (td->td_inknames == NULL)
                {
                    /* Allocation failure: the old names are already freed. */
                    td->td_inknameslen = 0;
                    TIFFClrFieldBit(tif, FIELD_INKNAMES);
                    status = 0;
                    break;
                }
                td->td_inknameslen = (int)v;
                /* Set NumberOfInks to the value ninksinstring */
                if (TIFFFieldSet(tif, FIELD_NUMBEROFINKS))
                {
                    if (td->td_numberofinks != ninksinstring)
                    {
                        TIFFErrorExtR(
                            tif, module,
                            "Warning %s; Tag %s:\n  Value %" PRIu16
                            " of NumberOfInks is different from the number of "
                            "inks %" PRIu16
                            ".\n  -> NumberOfInks value adapted to %" PRIu16 "",
                            tif->tif_name, fip->field_name, td->td_numberofinks,
                            ninksinstring, ninksinstring);
                        td->td_numberofinks = ninksinstring;
                    }
                }
                else
                {
                    td->td_numberofinks = ninksinstring;
                    TIFFSetFieldBit(tif, FIELD_NUMBEROFINKS);
                }
                if (TIFFFieldSet(tif, FIELD_SAMPLESPERPIXEL))
                {
                    if (td->td_numberofinks != td->td_samplesperpixel)
                    {
                        TIFFErrorExtR(tif, module,
                                      "Warning %s; Tag %s:\n  Value %" PRIu16
                                      " of NumberOfInks is different from the "
                                      "SamplesPerPixel value %" PRIu16 "",
                                      tif->tif_name, fip->field_name,
                                      td->td_numberofinks,
                                      td->td_samplesperpixel);
                    }
                }
            }
        }
        break;
        case TIFFTAG_NUMBEROFINKS:
            v = (uint16_t)va_arg(ap, uint16_vap);
            /* If InkNames already set also NumberOfInks is set accordingly and
             * should be equal */
            if (TIFFFieldSet(tif, FIELD_INKNAMES))
            {
                if (v != td->td_numberofinks)
                {
                    TIFFErrorExtR(
                        tif, module,
                        "Error %s; Tag %s:\n  It is not possible to set the "
                        "value %" PRIu32
                        " for NumberOfInks\n  which is different from the "
                        "number of inks in the InkNames tag (%" PRIu16 ")",
                        tif->tif_name, fip->field_name, v, td->td_numberofinks);
                    /* Do not set / overwrite number of inks already set by
                     * InkNames case accordingly. */
                    status = 0;
                }
            }
            else
            {
                td->td_numberofinks = (uint16_t)v;
                if (TIFFFieldSet(tif, FIELD_SAMPLESPERPIXEL))
                {
                    if (td->td_numberofinks != td->td_samplesperpixel)
                    {
                        TIFFErrorExtR(tif, module,
                                      "Warning %s; Tag %s:\n  Value %" PRIu32
                                      " of NumberOfInks is different from the "
                                      "SamplesPerPixel value %" PRIu16 "",
                                      tif->tif_name, fip->field_name, v,
                                      td->td_samplesperpixel);
                    }
                }
            }
            break;
        case TIFFTAG_PERSAMPLE:
            v = (uint16_t)va_arg(ap, uint16_vap);
            if (v == PERSAMPLE_MULTI)
            {
                tif->tif_flags |= TIFF_PERSAMPLE;
            }
            else
            {
                tif->tif_flags &= ~TIFF_PERSAMPLE;
            }
            break;
        default:
        {
            TIFFTagValue *tv;
            int tv_size, iCustom;

            /*
             * This can happen if multiple images are open with different
             * codecs which have private tags.  The global tag information
             * table may then have tags that are valid for one file but not
             * the other. If the client tries to set a tag that is not valid
             * for the image's codec then we'll arrive here.  This
             * happens, for example, when tiffcp is used to convert between
             * compression schemes and codec-specific tags are blindly copied.
             *
             * This also happens when a FIELD_IGNORE tag is written.
             */
            if (fip->field_bit == FIELD_IGNORE)
            {
                TIFFErrorExtR(
                    tif, module,
                    "%s: Ignored %stag \"%s\" (not supported by libtiff)",
                    tif->tif_name, isPseudoTag(tag) ? "pseudo-" : "",
                    fip->field_name);
                status = 0;
                break;
            }
            if (fip->field_bit != FIELD_CUSTOM)
            {
                TIFFErrorExtR(
                    tif, module,
                    "%s: Invalid %stag \"%s\" (not supported by codec)",
                    tif->tif_name, isPseudoTag(tag) ? "pseudo-" : "",
                    fip->field_name);
                status = 0;
                break;
            }

            /* Refuse a type the directory writer cannot write before
             * touching the stored value, for single values and arrays. */
            if (!isSupportedCustomType(fip->field_type))
            {
                TIFFErrorExtR(tif, module,
                              "%s: Unsupported field type %u for \"%s\"",
                              tif->tif_name, fip->field_type, fip->field_name);
                status = 0;
                break;
            }

            /*
             * Find the existing entry for this custom value.
             */
            tv = NULL;
            for (iCustom = 0; iCustom < td->td_customValueCount; iCustom++)
            {
                if (td->td_customValues[iCustom].info->field_tag == tag)
                {
                    tv = td->td_customValues + iCustom;
                    old_custom_value = tv->value;
                    old_custom_count = tv->count;
                    had_custom_entry = 1;
                    tv->value = NULL;
                    break;
                }
            }

            /*
             * Grow the custom list if the entry was not found.
             */
            if (tv == NULL)
            {
                TIFFTagValue *new_customValues;

                const tmsize_t new_custom_count =
                    (tmsize_t)td->td_customValueCount + 1;
                const tmsize_t custom_values_size =
                    _TIFFMultiplySSize(tif, (tmsize_t)sizeof(TIFFTagValue),
                                       new_custom_count, module);
                if (custom_values_size == 0)
                {
                    status = 0;
                    goto end;
                }
                new_customValues = (TIFFTagValue *)_TIFFreallocExt(
                    tif, td->td_customValues, custom_values_size);
                if (!new_customValues)
                {
                    TIFFErrorExtR(tif, module,
                                  "%s: Failed to allocate space for list of "
                                  "custom values",
                                  tif->tif_name);
                    status = 0;
                    goto end;
                }

                td->td_customValueCount++;
                td->td_customValues = new_customValues;

                tv = td->td_customValues + (td->td_customValueCount - 1);
                tv->info = fip;
                tv->value = NULL;
                tv->count = 0;
            }

            /*
             * Set custom value ... save a copy of the custom tag value.
             */
            /*--: Rational2Double: For Rationals evaluate "set_get_field_type"
             * to determine internal storage size. */
            tv_size = TIFFFieldSetGetSize(fip);
            /* Fields with no set/get type are stored at field type width. */
            if (fip->set_get_field_type == TIFF_SETGET_UNDEFINED &&
                fip->field_type != TIFF_RATIONAL &&
                fip->field_type != TIFF_SRATIONAL &&
                TIFFDataWidth(fip->field_type) > tv_size)
            {
                tv_size = TIFFDataWidth(fip->field_type);
            }
            if (tv_size == 0)
            {
                status = 0;
                TIFFErrorExtR(tif, module, "%s: Bad field type %u for \"%s\"",
                              tif->tif_name, fip->field_type, fip->field_name);
                restoreCustomValue(tif, td, iCustom, &old_custom_value,
                                   old_custom_count, had_custom_entry);
                goto end;
            }

            if (fip->field_type == TIFF_ASCII)
            {
                uint32_t ma;
                const char *mb;
                if (fip->field_passcount)
                {
                    if (fip->field_writecount == TIFF_VARIABLE2)
                    {
                        ma = (uint32_t)va_arg(ap, uint32_t);
                    }
                    else
                    {
                        ma = (uint16_t)va_arg(ap, uint16_vap);
                    }
                    mb = (const char *)va_arg(ap, const char *);
                    if (ma >= 0x80000000U)
                    {
                        status = 0;
                        TIFFErrorExtR(tif, module,
                                      "%s: Too long string value for \"%s\". "
                                      "Maximum supported is 2147483647 bytes",
                                      tif->tif_name, fip->field_name);
                        restoreCustomValue(tif, td, iCustom, &old_custom_value,
                                           old_custom_count, had_custom_entry);
                        goto end;
                    }
                    if (ma > 0 && mb == NULL)
                    {
                        status = 0;
                        TIFFErrorExtR(tif, module,
                                      "%s: NULL value for \"%s\" tag",
                                      tif->tif_name, fip->field_name);
                        restoreCustomValue(tif, td, iCustom, &old_custom_value,
                                           old_custom_count, had_custom_entry);
                        goto end;
                    }
                }
                else
                {
                    mb = (const char *)va_arg(ap, const char *);
                    if (mb == NULL)
                    {
                        status = 0;
                        TIFFErrorExtR(tif, module,
                                      "%s: NULL value for \"%s\" tag",
                                      tif->tif_name, fip->field_name);
                        restoreCustomValue(tif, td, iCustom, &old_custom_value,
                                           old_custom_count, had_custom_entry);
                        goto end;
                    }
                    /* The directory reader gives the count of a value that
                     * holds several strings. An overriding setter that
                     * passes another string stores just that string. */
                    size_t len =
                        mb == tif->tif_readascii && tag == tif->tif_readasciitag
                            ? tif->tif_readasciicount
                            : strlen(mb) + 1;
                    if (len >= 0x80000000U)
                    {
                        status = 0;
                        TIFFErrorExtR(tif, module,
                                      "%s: Too long string value for \"%s\". "
                                      "Maximum supported is 2147483647 bytes",
                                      tif->tif_name, fip->field_name);
                        restoreCustomValue(tif, td, iCustom, &old_custom_value,
                                           old_custom_count, had_custom_entry);
                        goto end;
                    }
                    ma = (uint32_t)len;
                }
                tv->count = (int)ma;
                tv->value = setByteArray(tif, tv->value, mb, ma, 1);
                if (!tv->value && ma != 0)
                {
                    TIFFErrorExtR(tif, module,
                                  "%s: Failed to allocate space for the value "
                                  "of \"%s\"",
                                  tif->tif_name, fip->field_name);
                    restoreCustomValue(tif, td, iCustom, &old_custom_value,
                                       old_custom_count, had_custom_entry);
                    status = 0;
                    goto end;
                }
            }
            else
            {
                if (fip->field_passcount)
                {
                    if (fip->field_writecount == TIFF_VARIABLE2)
                    {
                        tv->count = (int)va_arg(ap, uint32_t);
                    }
                    else
                    {
                        tv->count = va_arg(ap, int);
                    }
                }
                else if (fip->field_writecount == TIFF_VARIABLE ||
                         fip->field_writecount == TIFF_VARIABLE2)
                {
                    tv->count = 1;
                }
                else if (fip->field_writecount == TIFF_SPP)
                {
                    tv->count = td->td_samplesperpixel;
                }
                else
                {
                    tv->count = fip->field_writecount;
                }

                if (tv->count == 0)
                {
                    TIFFWarningExtR(tif, module,
                                    "%s: Null count for \"%s\" (type "
                                    "%u, writecount %d, passcount %d)",
                                    tif->tif_name, fip->field_name,
                                    fip->field_type, fip->field_writecount,
                                    fip->field_passcount);
                    if (tag == TIFFTAG_STRIPROWCOUNTS)
                    {
                        _TIFFRecordStripRowCounts(td, NULL, 0);
                    }
                    break;
                }

                tv->value = _TIFFCheckMalloc(tif, tv->count, tv_size,
                                             "custom tag binary object");
                if (!tv->value)
                {
                    restoreCustomValue(tif, td, iCustom, &old_custom_value,
                                       old_custom_count, had_custom_entry);
                    status = 0;
                    goto end;
                }

                if (fip->field_tag == TIFFTAG_DOTRANGE &&
                    strcmp(fip->field_name, "DotRange") == 0)
                {
                    /* TODO: This is an evil exception and should not have been
                       handled this way ... likely best if we move it into
                       the directory structure with an explicit field in
                       libtiff 4.1 and assign it a FIELD_ value */
                    uint16_t v2[2];
                    v2[0] = (uint16_t)va_arg(ap, int);
                    v2[1] = (uint16_t)va_arg(ap, int);
                    _TIFFmemcpy(tv->value, &v2, 4);
                }

                else if (fip->field_passcount ||
                         fip->field_writecount == TIFF_VARIABLE ||
                         fip->field_writecount == TIFF_VARIABLE2 ||
                         fip->field_writecount == TIFF_SPP || tv->count > 1)
                {
                    /*--: Rational2Double: For Rationals tv_size is set above to
                     * 4 or 8 according to fip->set_get_field_type! */
                    /* The size must be computed in tmsize_t: tv->count and
                     * tv_size are int, and their int product can overflow
                     * (and wrap to a bogus memcpy size) for counts that
                     * _TIFFCheckMalloc() above accepted, since it allows
                     * sizes up to TIFF_TMSIZE_T_MAX. */
                    _TIFFmemcpy(tv->value, va_arg(ap, void *),
                                (tmsize_t)tv->count * (tmsize_t)tv_size);
                    /* Test here for too big values for LONG8, IFD8, SLONG8 in
                     * ClassicTIFF and delete custom field from custom list */
                    if (!(tif->tif_flags & TIFF_BIGTIFF))
                    {
                        /* TIFF_IFD fields have 64-bit storage, like TIFF_IFD8,
                         * when their set_field_type is IFD8. */
                        if (tv->info->field_type == TIFF_LONG8 ||
                            tv->info->field_type == TIFF_IFD8 ||
                            (tv->info->field_type == TIFF_IFD && tv_size == 8))
                        {
                            uint64_t *pui64 = (uint64_t *)tv->value;
                            for (int i = 0; i < tv->count; i++)
                            {
                                if (pui64[i] > 0xffffffffu)
                                {
                                    TIFFErrorExtR(
                                        tif, module,
                                        "%s: Bad %s value %" PRIu64
                                        " at %d. array position for \"%s\" tag "
                                        "%u in ClassicTIFF. Tag won't be "
                                        "written to file",
                                        tif->tif_name,
                                        (tv->info->field_type == TIFF_LONG8
                                             ? "LONG8"
                                         : tv->info->field_type == TIFF_IFD8
                                             ? "IFD8"
                                             : "IFD"),
                                        pui64[i], i, fip->field_name, tag);
                                    goto badvalueifd8long8;
                                }
                            }
                        }
                        else if (tv->info->field_type == TIFF_SLONG8)
                        {
                            int64_t *pi64 = (int64_t *)tv->value;
                            for (int i = 0; i < tv->count; i++)
                            {
                                if (pi64[i] > 2147483647 ||
                                    pi64[i] < (-2147483647 - 1))
                                {
                                    TIFFErrorExtR(
                                        tif, module,
                                        "%s: Bad SLONG8 value %" PRIi64
                                        " at %d. array position for \"%s\" tag "
                                        "%u in ClassicTIFF. Tag won't be "
                                        "written to file",
                                        tif->tif_name, pi64[i], i,
                                        fip->field_name, tag);
                                    goto badvalueifd8long8;
                                }
                            }
                        }
                    }
                }
                else
                {
                    char *val = (char *)tv->value;
                    assert(tv->count == 1);

                    switch (fip->field_type)
                    {
                        case TIFF_BYTE:
                        case TIFF_UNDEFINED:
                        {
                            uint8_t v2 = (uint8_t)va_arg(ap, int);
                            _TIFFmemcpy(val, &v2, tv_size);
                        }
                        break;
                        case TIFF_SBYTE:
                        {
                            int8_t v2 = (int8_t)va_arg(ap, int);
                            _TIFFmemcpy(val, &v2, tv_size);
                        }
                        break;
                        case TIFF_SHORT:
                        {
                            uint16_t v2 = (uint16_t)va_arg(ap, int);
                            _TIFFmemcpy(val, &v2, tv_size);
                        }
                        break;
                        case TIFF_SSHORT:
                        {
                            int16_t v2 = (int16_t)va_arg(ap, int);
                            _TIFFmemcpy(val, &v2, tv_size);
                        }
                        break;
                        case TIFF_LONG:
                        {
                            uint32_t v2 = va_arg(ap, uint32_t);
                            _TIFFmemcpy(val, &v2, tv_size);
                        }
                        break;
                        case TIFF_IFD:
                            /* The argument has the storage type given by
                             * set_field_type: uint64_t for TIFF_SETGET_IFD8,
                             * which TIFFMergeFieldInfo() and anonymous fields
                             * use, and uint32_t otherwise. */
                            if (tv_size == 8)
                            {
                                uint64_t v2 = va_arg(ap, uint64_t);
                                if (!(tif->tif_flags & TIFF_BIGTIFF) &&
                                    (v2 > 0xffffffffu))
                                {
                                    TIFFErrorExtR(
                                        tif, module,
                                        "%s: Bad IFD value %" PRIu64
                                        " for \"%s\" tag %u in ClassicTIFF. "
                                        "Tag won't be written to file",
                                        tif->tif_name, v2, fip->field_name,
                                        tag);
                                    goto badvalueifd8long8;
                                }
                                _TIFFmemcpy(val, &v2, tv_size);
                            }
                            else
                            {
                                uint32_t v2 = va_arg(ap, uint32_t);
                                _TIFFmemcpy(val, &v2, tv_size);
                            }
                            break;
                        case TIFF_SLONG:
                        {
                            int32_t v2 = va_arg(ap, int32_t);
                            _TIFFmemcpy(val, &v2, tv_size);
                        }
                        break;
                        case TIFF_LONG8:
                        case TIFF_IFD8:
                        {
                            uint64_t v2 = va_arg(ap, uint64_t);
                            _TIFFmemcpy(val, &v2, tv_size);
                            /* Test here for too big values for ClassicTIFF and
                             * delete custom field from custom list */
                            if (!(tif->tif_flags & TIFF_BIGTIFF) &&
                                (v2 > 0xffffffffu))
                            {
                                TIFFErrorExtR(
                                    tif, module,
                                    "%s: Bad LONG8 or IFD8 value %" PRIu64
                                    " for \"%s\" tag %u in ClassicTIFF. Tag "
                                    "won't be written to file",
                                    tif->tif_name, v2, fip->field_name, tag);
                                goto badvalueifd8long8;
                            }
                        }
                        break;
                        case TIFF_SLONG8:
                        {
                            int64_t v2 = va_arg(ap, int64_t);
                            _TIFFmemcpy(val, &v2, tv_size);
                            /* Test here for too big values for ClassicTIFF and
                             * delete custom field from custom list */
                            if (!(tif->tif_flags & TIFF_BIGTIFF) &&
                                ((v2 > 2147483647) || (v2 < (-2147483647 - 1))))
                            {
                                TIFFErrorExtR(
                                    tif, module,
                                    "%s: Bad SLONG8 value %" PRIi64
                                    " for \"%s\" tag %u in ClassicTIFF. Tag "
                                    "won't be written to file",
                                    tif->tif_name, v2, fip->field_name, tag);
                                goto badvalueifd8long8;
                            }
                        }
                        break;
                        case TIFF_RATIONAL:
                        case TIFF_SRATIONAL:
                            /*-- Rational2Double: For Rationals tv_size is set
                             * above to 4 or 8 according to
                             * fip->set_get_field_type!
                             */
                            {
                                if (tv_size == 8)
                                {
                                    double v2 = va_arg(ap, double);
                                    _TIFFmemcpy(val, &v2, tv_size);
                                }
                                else
                                {
                                    /*-- default should be tv_size == 4 */
                                    float v3 = (float)va_arg(ap, double);
                                    _TIFFmemcpy(val, &v3, tv_size);
                                    /*-- ToDo: After Testing, this should be
                                     * removed and tv_size==4 should be set as
                                     * default. */
                                    if (tv_size != 4)
                                    {
                                        TIFFErrorExtR(tif, module,
                                                      "Rational2Double: "
                                                      ".set_get_field_type "
                                                      "in not 4 but %d",
                                                      tv_size);
                                    }
                                }
                            }
                            break;
                        case TIFF_FLOAT:
                        {
                            float v2 =
                                _TIFFClampDoubleToFloat(va_arg(ap, double));
                            _TIFFmemcpy(val, &v2, tv_size);
                        }
                        break;
                        case TIFF_DOUBLE:
                        {
                            double v2 = va_arg(ap, double);
                            _TIFFmemcpy(val, &v2, tv_size);
                        }
                        break;
                        case TIFF_NOTYPE:
                        case TIFF_ASCII:
                        default:
                            /* No value of this type can be stored: undo the
                             * set rather than keep an entry the directory
                             * writer cannot write. */
                            TIFFErrorExtR(tif, module,
                                          "%s: Unsupported field type %u for "
                                          "\"%s\"",
                                          tif->tif_name, fip->field_type,
                                          fip->field_name);
                            restoreCustomValue(
                                tif, td, iCustom, &old_custom_value,
                                old_custom_count, had_custom_entry);
                            status = 0;
                            goto end;
                    }
                }
            }
            if (old_custom_value)
            {
                _TIFFfreeExt(tif, old_custom_value);
                old_custom_value = NULL;
            }
            /* Only here, as a set that fails keeps the previous value. */
            if (tag == TIFFTAG_STRIPROWCOUNTS && status &&
                fip->set_get_field_type == TIFF_SETGET_C16_UINT32)
            {
                _TIFFRecordStripRowCounts(td, (const uint32_t *)tv->value,
                                          tv->value ? (uint32_t)tv->count : 0U);
            }
        }
    }
    if (status)
    {
        const TIFFField *fip2 = TIFFFieldWithTag(tif, tag);
        if (fip2)
        {
            TIFFSetFieldBit(tif, fip2->field_bit);
        }
        tif->tif_flags |= TIFF_DIRTYDIRECT;
    }

end:
    if (old_custom_value)
    {
        _TIFFfreeExt(tif, old_custom_value);
    }
    return (status);
badvalue:
{
    const TIFFField *fip2 = TIFFFieldWithTag(tif, tag);
    TIFFErrorExtR(tif, module, "%s: Bad value %" PRIu32 " for \"%s\" tag",
                  tif->tif_name, v, fip2 ? fip2->field_name : "Unknown");
}
    return (0);
badvalue32:
{
    const TIFFField *fip2 = TIFFFieldWithTag(tif, tag);
    TIFFErrorExtR(tif, module, "%s: Bad value %" PRIu32 " for \"%s\" tag",
                  tif->tif_name, v32, fip2 ? fip2->field_name : "Unknown");
}
    return (0);
badvaluedouble:
{
    const TIFFField *fip2 = TIFFFieldWithTag(tif, tag);
    TIFFErrorExtR(tif, module, "%s: Bad value %f for \"%s\" tag", tif->tif_name,
                  dblval, fip2 ? fip2->field_name : "Unknown");
}
    return (0);
badvalueifd8long8:
{
    /* Error message issued already above. */
    int iCustom2;
    /* Find the entry for this custom value. */
    for (iCustom2 = 0; iCustom2 < td->td_customValueCount; iCustom2++)
    {
        if (td->td_customValues[iCustom2].info->field_tag == tag)
        {
            /* Drop the rejected value and put back the one the tag held
             * before the call, or remove the entry if it had none. */
            restoreCustomValue(tif, td, iCustom2, &old_custom_value,
                               old_custom_count, had_custom_entry);
            break;
        }
    }
    if (old_custom_value)
    {
        _TIFFfreeExt(tif, old_custom_value);
    }
}
    return (0);
} /*-- _TIFFVSetField() --*/

/*
 * Return 1/0 according to whether or not
 * it is permissible to set the tag's value.
 * Note that we allow ImageLength to be changed
 * so that we can append and extend to images.
 * Any other tag may not be altered once writing
 * has commenced, unless its value has no effect
 * on the format of the data that is written.
 */
/**
 * @brief Check registration and tag mutability during writing.
 * @ingroup libtiff_private_tag_access
 *
 * Looks up the descriptor and its ok-to-change flag, allowing ImageLength
 * after writing begins. Unknown or immutable tags dispatch an error. No
 * values are consumed, no ownership changes, and only the lookup cache
 * changes.
 *
 * @param[in,out] tif Non-NULL live TIFF handle; accessed without internal
 * locking.
 * @param[in] tag Requested tag number.
 * @return One if permitted, zero if unknown or immutable.
 */
static int OkToChangeTag(TIFF *tif, uint32_t tag)
{
    const TIFFField *fip = TIFFFindField(tif, tag, TIFF_ANY);
    if (!fip)
    { /* unknown tag */
        TIFFErrorExtR(tif, "TIFFSetField", "%s: Unknown %stag %" PRIu32,
                      tif->tif_name, isPseudoTag(tag) ? "pseudo-" : "", tag);
        return (0);
    }
    if (tag != TIFFTAG_IMAGELENGTH && (tif->tif_flags & TIFF_BEENWRITING) &&
        !fip->field_oktochange)
    {
        /*
         * Consult info table to see if tag can be changed
         * after we've started writing.  We only allow changes
         * to those tags that don't/shouldn't affect the
         * compression and/or format of the data.
         */
        TIFFErrorExtR(tif, "TIFFSetField",
                      "%s: Cannot modify tag \"%s\" while writing",
                      tif->tif_name, fip->field_name);
        return (0);
    }
    return (1);
}

/*
 * Record the value of a field in the
 * internal directory structure.  The
 * field will be written to the file
 * when/if the directory structure is
 * updated.
 */
int TIFFSetField(TIFF *tif, uint32_t tag, ...)
{
    va_list ap;
    int status;

    va_start(ap, tag);
    status = TIFFVSetField(tif, tag, ap);
    va_end(ap);
    return (status);
}

/*
 * Clear the contents of the field in the internal structure.
 */
int TIFFUnsetField(TIFF *tif, uint32_t tag)
{
    const TIFFField *fip = TIFFFieldWithTag(tif, tag);
    TIFFDirectory *td = &tif->tif_dir;

    if (!fip)
    {
        return 0;
    }

    if (tag == TIFFTAG_COMPRESSION && TIFFFieldSet(tif, FIELD_COMPRESSION))
    {
        /*
         * Release the codec, as changing Compression with TIFFSetField()
         * does, and fall back to no compression, the TIFF default. Leaving
         * the codec in place would let a later TIFFSetField() of
         * Compression install a new codec on top of its tag methods.
         *
         * The fallback is the built-in codec, not whatever the registry
         * holds for COMPRESSION_NONE: with the field bit cleared, a later
         * TIFFSetField() does not release the installed codec, so it must
         * own no state and leave the tag methods alone.
         */
        if (!OkToChangeTag(tif, tag))
        {
            return 0;
        }
        ReleaseCompressionScheme(tif);
        _TIFFSetNoCompressionScheme(tif);
        td->td_compression = COMPRESSION_NONE;
    }

    if (fip->field_bit != FIELD_CUSTOM)
    {
        TIFFClrFieldBit(tif, fip->field_bit);
    }
    else
    {
        if (tag == TIFFTAG_STRIPROWCOUNTS)
        {
            _TIFFRecordStripRowCounts(td, NULL, 0);
        }
        for (int i = 0; i < td->td_customValueCount; i++)
        {
            TIFFTagValue *tv = td->td_customValues + i;
            if (tv->info->field_tag == tag)
            {
                _TIFFfreeExt(tif, tv->value);
                for (; i < td->td_customValueCount - 1; i++)
                {
                    td->td_customValues[i] = td->td_customValues[i + 1];
                }
                td->td_customValueCount--;
                break;
            }
        }
    }

    tif->tif_flags |= TIFF_DIRTYDIRECT;

    return (1);
}

/*
 * Like TIFFSetField, but taking a varargs
 * parameter list.  This routine is useful
 * for building higher-level interfaces on
 * top of the library.
 */
int TIFFVSetField(TIFF *tif, uint32_t tag, va_list ap)
{
    return OkToChangeTag(tif, tag)
               ? (*tif->tif_tagmethods.vsetfield)(tif, tag, ap)
               : 0;
}

int _TIFFSampleFormatToDataType(uint16_t sampleformat, uint16_t *datatype)
{
    switch (sampleformat)
    {
        case SAMPLEFORMAT_UINT:
            *datatype = DATATYPE_UINT;
            return 1;
        case SAMPLEFORMAT_INT:
            *datatype = DATATYPE_INT;
            return 1;
        case SAMPLEFORMAT_IEEEFP:
            *datatype = DATATYPE_IEEEFP;
            return 1;
        case SAMPLEFORMAT_VOID:
            *datatype = DATATYPE_VOID;
            return 1;
        default:
            return 0;
    }
}

/**
 * @brief Implement core and generic custom-tag queries.
 * @ingroup libtiff_private_tag_access
 *
 * See @ref tag_arguments for exact pointer types, counts, exceptions, and
 * lifetimes. Values are read from the current in-memory directory, not
 * reread wholesale from disk. Registered pseudo-tags bypass the presence-
 * bit test and may have codec effects. Array/string results are borrowed
 * and must not be freed or modified; replacement, unsetting, directory
 * change, codec cleanup, or handle cleanup can invalidate them. Deferred
 * strip/tile arrays may allocate and perform I/O. Missing fields normally
 * return zero silently; codec, I/O, and allocation failures can dispatch
 * diagnostics. Outputs are usable only on success, and failure need not
 * preserve them. A custom tag without a stored value is reported as absent
 * unless its count is passed back. No errno contract is provided. The
 * dispatcher normally checks registration and presence first. The ordinary
 * TransferFunction case consumes three output pointers even for one channel,
 * unlike the one-pointer default fallback.
 *
 * @param[in,out] tif Non-NULL live TIFF handle; accessed without internal
 * locking.
 * @param[in] tag Registered core/custom tag number.
 * @param[in,out] ap Borrowed output argument list; traversal and pointed-to
 * outputs may change.
 * @return One if supplied, zero if unsupported or failed; use outputs only
 * on success.
 */
static int _TIFFVGetField(TIFF *tif, uint32_t tag, va_list ap)
{
    TIFFDirectory *td = &tif->tif_dir;
    int ret_val = 1;
    uint32_t standard_tag = tag;
    const TIFFField *fip = TIFFFindField(tif, tag, TIFF_ANY);
    if (fip == NULL) /* cannot happen since TIFFGetField() already checks it */
    {
        return 0;
    }

    /*
     * We want to force the custom code to be used for custom
     * fields even if the tag happens to match a well known
     * one - important for reinterpreted handling of standard
     * tag values in custom directories (i.e. EXIF)
     */
    if (fip->field_bit == FIELD_CUSTOM)
    {
        standard_tag = 0;
    }

    switch (standard_tag)
    {
        case TIFFTAG_SUBFILETYPE:
            *va_arg(ap, uint32_t *) = td->td_subfiletype;
            break;
        case TIFFTAG_IMAGEWIDTH:
            *va_arg(ap, uint32_t *) = td->td_imagewidth;
            break;
        case TIFFTAG_IMAGELENGTH:
            *va_arg(ap, uint32_t *) = td->td_imagelength;
            break;
        case TIFFTAG_BITSPERSAMPLE:
            *va_arg(ap, uint16_t *) = td->td_bitspersample;
            break;
        case TIFFTAG_COMPRESSION:
            *va_arg(ap, uint16_t *) = td->td_compression;
            break;
        case TIFFTAG_PHOTOMETRIC:
            *va_arg(ap, uint16_t *) = td->td_photometric;
            break;
        case TIFFTAG_THRESHHOLDING:
            *va_arg(ap, uint16_t *) = td->td_threshholding;
            break;
        case TIFFTAG_FILLORDER:
            *va_arg(ap, uint16_t *) = td->td_fillorder;
            break;
        case TIFFTAG_ORIENTATION:
            *va_arg(ap, uint16_t *) = td->td_orientation;
            break;
        case TIFFTAG_SAMPLESPERPIXEL:
            *va_arg(ap, uint16_t *) = td->td_samplesperpixel;
            break;
        case TIFFTAG_ROWSPERSTRIP:
            *va_arg(ap, uint32_t *) = td->td_rowsperstrip;
            break;
        case TIFFTAG_MINSAMPLEVALUE:
            *va_arg(ap, uint16_t *) = td->td_minsamplevalue;
            break;
        case TIFFTAG_MAXSAMPLEVALUE:
            *va_arg(ap, uint16_t *) = td->td_maxsamplevalue;
            break;
        case TIFFTAG_SMINSAMPLEVALUE:
            if (tif->tif_flags & TIFF_PERSAMPLE)
            {
                *va_arg(ap, double **) = td->td_sminsamplevalue;
            }
            else
            {
                /* libtiff historically treats this as a single value. */
                uint16_t i;
                double v = td->td_sminsamplevalue[0];
                for (i = 1; i < td->td_samplesperpixel; ++i)
                {
                    if (td->td_sminsamplevalue[i] < v)
                    {
                        v = td->td_sminsamplevalue[i];
                    }
                }
                *va_arg(ap, double *) = v;
            }
            break;
        case TIFFTAG_SMAXSAMPLEVALUE:
            if (tif->tif_flags & TIFF_PERSAMPLE)
            {
                *va_arg(ap, double **) = td->td_smaxsamplevalue;
            }
            else
            {
                /* libtiff historically treats this as a single value. */
                uint16_t i;
                double v = td->td_smaxsamplevalue[0];
                for (i = 1; i < td->td_samplesperpixel; ++i)
                {
                    if (td->td_smaxsamplevalue[i] > v)
                    {
                        v = td->td_smaxsamplevalue[i];
                    }
                }
                *va_arg(ap, double *) = v;
            }
            break;
        case TIFFTAG_XRESOLUTION:
            *va_arg(ap, float *) = td->td_xresolution;
            break;
        case TIFFTAG_YRESOLUTION:
            *va_arg(ap, float *) = td->td_yresolution;
            break;
        case TIFFTAG_PLANARCONFIG:
            *va_arg(ap, uint16_t *) = td->td_planarconfig;
            break;
        case TIFFTAG_XPOSITION:
            *va_arg(ap, float *) = td->td_xposition;
            break;
        case TIFFTAG_YPOSITION:
            *va_arg(ap, float *) = td->td_yposition;
            break;
        case TIFFTAG_RESOLUTIONUNIT:
            *va_arg(ap, uint16_t *) = td->td_resolutionunit;
            break;
        case TIFFTAG_PAGENUMBER:
            *va_arg(ap, uint16_t *) = td->td_pagenumber[0];
            *va_arg(ap, uint16_t *) = td->td_pagenumber[1];
            break;
        case TIFFTAG_HALFTONEHINTS:
            *va_arg(ap, uint16_t *) = td->td_halftonehints[0];
            *va_arg(ap, uint16_t *) = td->td_halftonehints[1];
            break;
        case TIFFTAG_COLORMAP:
            *va_arg(ap, const uint16_t **) = td->td_colormap[0];
            *va_arg(ap, const uint16_t **) = td->td_colormap[1];
            *va_arg(ap, const uint16_t **) = td->td_colormap[2];
            break;
        case TIFFTAG_STRIPOFFSETS:
        case TIFFTAG_TILEOFFSETS:
            _TIFFFillStriles(tif);
            *va_arg(ap, const uint64_t **) = td->td_stripoffset_p;
            if (td->td_stripoffset_p == NULL)
            {
                ret_val = 0;
            }
            break;
        case TIFFTAG_STRIPBYTECOUNTS:
        case TIFFTAG_TILEBYTECOUNTS:
            _TIFFFillStriles(tif);
            *va_arg(ap, const uint64_t **) = td->td_stripbytecount_p;
            if (td->td_stripbytecount_p == NULL)
            {
                ret_val = 0;
            }
            break;
        case TIFFTAG_MATTEING:
            *va_arg(ap, uint16_t *) =
                (td->td_extrasamples == 1 && td->td_sampleinfo &&
                 td->td_sampleinfo[0] == EXTRASAMPLE_ASSOCALPHA);
            break;
        case TIFFTAG_EXTRASAMPLES:
            *va_arg(ap, uint16_t *) = td->td_extrasamples;
            *va_arg(ap, const uint16_t **) = td->td_sampleinfo;
            break;
        case TIFFTAG_TILEWIDTH:
            *va_arg(ap, uint32_t *) = td->td_tilewidth;
            break;
        case TIFFTAG_TILELENGTH:
            *va_arg(ap, uint32_t *) = td->td_tilelength;
            break;
        case TIFFTAG_TILEDEPTH:
            *va_arg(ap, uint32_t *) = td->td_tiledepth;
            break;
        case TIFFTAG_DATATYPE:
        {
            uint16_t datatype;
            /* The complex sample formats have no DataType value: fail
             * rather than succeed without writing the output (#1152). */
            if (!_TIFFSampleFormatToDataType(td->td_sampleformat, &datatype))
            {
                ret_val = 0;
                break;
            }
            *va_arg(ap, uint16_t *) = datatype;
            break;
        }
        case TIFFTAG_SAMPLEFORMAT:
            *va_arg(ap, uint16_t *) = td->td_sampleformat;
            break;
        case TIFFTAG_IMAGEDEPTH:
            *va_arg(ap, uint32_t *) = td->td_imagedepth;
            break;
        case TIFFTAG_SUBIFD:
            *va_arg(ap, uint16_t *) = td->td_nsubifd;
            *va_arg(ap, const uint64_t **) = td->td_subifd;
            break;
        case TIFFTAG_YCBCRPOSITIONING:
            *va_arg(ap, uint16_t *) = td->td_ycbcrpositioning;
            break;
        case TIFFTAG_YCBCRSUBSAMPLING:
            *va_arg(ap, uint16_t *) = td->td_ycbcrsubsampling[0];
            *va_arg(ap, uint16_t *) = td->td_ycbcrsubsampling[1];
            break;
        case TIFFTAG_TRANSFERFUNCTION:
            *va_arg(ap, const uint16_t **) = td->td_transferfunction[0];
            if (td->td_samplesperpixel - td->td_extrasamples > 1)
            {
                *va_arg(ap, const uint16_t **) = td->td_transferfunction[1];
                *va_arg(ap, const uint16_t **) = td->td_transferfunction[2];
            }
            else
            {
                *va_arg(ap, const uint16_t **) = NULL;
                *va_arg(ap, const uint16_t **) = NULL;
            }
            break;
        case TIFFTAG_REFERENCEBLACKWHITE:
            *va_arg(ap, const float **) = td->td_refblackwhite;
            break;
        case TIFFTAG_INKNAMES:
            *va_arg(ap, const char **) = td->td_inknames;
            break;
        case TIFFTAG_NUMBEROFINKS:
            *va_arg(ap, uint16_t *) = td->td_numberofinks;
            break;
        default:
        {
            int i;

            /*
             * This can happen if multiple images are open
             * with different codecs which have private
             * tags.  The global tag information table may
             * then have tags that are valid for one file
             * but not the other. If the client tries to
             * get a tag that is not valid for the image's
             * codec then we'll arrive here.
             */
            if (fip->field_bit != FIELD_CUSTOM)
            {
                TIFFErrorExtR(tif, "_TIFFVGetField",
                              "%s: Invalid %stag \"%s\" "
                              "(not supported by codec)",
                              tif->tif_name, isPseudoTag(tag) ? "pseudo-" : "",
                              fip->field_name);
                ret_val = 0;
                break;
            }

            /*
             * Do we have a custom value?
             */
            ret_val = 0;
            for (i = 0; i < td->td_customValueCount; i++)
            {
                TIFFTagValue *tv = td->td_customValues + i;

                if (tv->info->field_tag != tag)
                {
                    continue;
                }

                /* Without a count, the caller cannot tell that there is no
                 * value. */
                if (tv->value == NULL && !fip->field_passcount)
                {
                    break;
                }

                if (fip->field_passcount)
                {
                    if (fip->field_readcount == TIFF_VARIABLE2)
                    {
                        *va_arg(ap, uint32_t *) = (uint32_t)tv->count;
                    }
                    else /* Assume TIFF_VARIABLE */
                    {
                        *va_arg(ap, uint16_t *) = (uint16_t)tv->count;
                    }
                    *va_arg(ap, const void **) = tv->value;
                    ret_val = 1;
                }
                else if (fip->field_tag == TIFFTAG_DOTRANGE &&
                         strcmp(fip->field_name, "DotRange") == 0)
                {
                    /* TODO: This is an evil exception and should not have been
                       handled this way ... likely best if we move it into
                       the directory structure with an explicit field in
                       libtiff 4.1 and assign it a FIELD_ value */
                    *va_arg(ap, uint16_t *) = ((uint16_t *)tv->value)[0];
                    *va_arg(ap, uint16_t *) = ((uint16_t *)tv->value)[1];
                    ret_val = 1;
                }
                else
                {
                    if (fip->field_type == TIFF_ASCII ||
                        fip->field_readcount == TIFF_VARIABLE ||
                        fip->field_readcount == TIFF_VARIABLE2 ||
                        fip->field_readcount == TIFF_SPP || tv->count > 1)
                    {
                        *va_arg(ap, void **) = tv->value;
                        ret_val = 1;
                    }
                    else
                    {
                        const void *val = tv->value;
                        assert(tv->count == 1);
                        switch (fip->field_type)
                        {
                            case TIFF_BYTE:
                            case TIFF_UNDEFINED:
                                *va_arg(ap, uint8_t *) = *(const uint8_t *)val;
                                ret_val = 1;
                                break;
                            case TIFF_SBYTE:
                                *va_arg(ap, int8_t *) = *(const int8_t *)val;
                                ret_val = 1;
                                break;
                            case TIFF_SHORT:
                                *va_arg(ap, uint16_t *) =
                                    *(const uint16_t *)val;
                                ret_val = 1;
                                break;
                            case TIFF_SSHORT:
                                *va_arg(ap, int16_t *) = *(const int16_t *)val;
                                ret_val = 1;
                                break;
                            case TIFF_LONG:
                                *va_arg(ap, uint32_t *) =
                                    *(const uint32_t *)val;
                                ret_val = 1;
                                break;
                            case TIFF_IFD:
                                /* As in the setter, the storage size follows
                                 * set_field_type. */
                                if (TIFFFieldSetGetSize(fip) == 8)
                                {
                                    *va_arg(ap, uint64_t *) =
                                        *(const uint64_t *)val;
                                }
                                else
                                {
                                    *va_arg(ap, uint32_t *) =
                                        *(const uint32_t *)val;
                                }
                                ret_val = 1;
                                break;
                            case TIFF_SLONG:
                                *va_arg(ap, int32_t *) = *(const int32_t *)val;
                                ret_val = 1;
                                break;
                            case TIFF_LONG8:
                            case TIFF_IFD8:
                                *va_arg(ap, uint64_t *) =
                                    *(const uint64_t *)val;
                                ret_val = 1;
                                break;
                            case TIFF_SLONG8:
                                *va_arg(ap, int64_t *) = *(const int64_t *)val;
                                ret_val = 1;
                                break;
                            case TIFF_RATIONAL:
                            case TIFF_SRATIONAL:
                            {
                                /*-- Rational2Double: For Rationals evaluate
                                 * "set_get_field_type" to determine internal
                                 * storage size and return value size. */
                                int tv_size = TIFFFieldSetGetSize(fip);
                                if (tv_size == 8)
                                {
                                    *va_arg(ap, double *) =
                                        *(const double *)val;
                                    ret_val = 1;
                                }
                                else
                                {
                                    /*-- default should be tv_size == 4  */
                                    *va_arg(ap, float *) = *(const float *)val;
                                    ret_val = 1;
                                    /*-- ToDo: After Testing, this should be
                                     * removed and tv_size==4 should be set as
                                     * default. */
                                    if (tv_size != 4)
                                    {
                                        TIFFErrorExtR(tif, "_TIFFVGetField",
                                                      "Rational2Double: "
                                                      ".set_get_field_type "
                                                      "in not 4 but %d",
                                                      tv_size);
                                    }
                                }
                            }
                            break;
                            case TIFF_FLOAT:
                                *va_arg(ap, float *) = *(const float *)val;
                                ret_val = 1;
                                break;
                            case TIFF_DOUBLE:
                                *va_arg(ap, double *) = *(const double *)val;
                                ret_val = 1;
                                break;
                            case TIFF_NOTYPE:
                            case TIFF_ASCII:
                            default:
                                ret_val = 0;
                                break;
                        }
                    }
                }
                break;
            }
        }
    }
    return (ret_val);
}

/*
 * Return the value of a field in the
 * internal directory structure.
 */
int TIFFGetField(TIFF *tif, uint32_t tag, ...)
{
    int status;
    va_list ap;

    va_start(ap, tag);
    status = TIFFVGetField(tif, tag, ap);
    va_end(ap);
    return (status);
}

/*
 * Like TIFFGetField, but taking a varargs
 * parameter list.  This routine is useful
 * for building higher-level interfaces on
 * top of the library.
 */
int TIFFVGetField(TIFF *tif, uint32_t tag, va_list ap)
{
    const TIFFField *fip = TIFFFindField(tif, tag, TIFF_ANY);
    if (fip == NULL || !(isPseudoTag(tag) || TIFFFieldSet(tif, fip->field_bit)))
    {
        return 0;
    }
    /*
     * The field definitions of a codec selected earlier stay registered, and
     * codecs share the field bits from FIELD_CODEC on, so the bit of another
     * codec's tag can be set: such a tag is not set for the current codec.
     */
    if (fip->field_bit >= FIELD_CODEC &&
        !_TIFFCheckFieldIsValidForCodec(tif, tag))
    {
        return 0;
    }
    return (*tif->tif_tagmethods.vgetfield)(tif, tag, ap);
}

/**
 * @brief Release and clear one directory-owned allocation.
 * @ingroup libtiff_private_directory_navigation
 *
 * Source-local statement macro, expanding to a single do { } while (0)
 * statement, that captures live tif and td variables. A NULL
 * member is ignored; otherwise uses _TIFFfreeExt() with tif and clears the
 * slot. The member selector is substituted three times; supply no side
 * effects and only a compatible owned pointer. Does not alter scalar
 * counts/flags or report a status. Borrowed views into released storage
 * become invalid.
 *
 * @param[in,out] member Pointer-member selector relative to td, e.g.
 * td_colormap[0].
 */
#define CleanupField(member)                                                   \
    do                                                                         \
    {                                                                          \
        if (td->member)                                                        \
        {                                                                      \
            _TIFFfreeExt(tif, td->member);                                     \
            td->member = 0;                                                    \
        }                                                                      \
    } while (0)

/*
 * Reset tif->tif_dir structure to zero and
 * initialize some IFD strile counter and index parameters.
 */
void _TIFFResetTifDirAndInitStrileCounters(TIFFDirectory *td)
{
    _TIFFmemset(td, 0, sizeof(*td));
    td->td_curstrip = NOSTRIP;      /* invalid strip = NOSTRIP */
    td->td_scanlinestrip = NOSTRIP; /* no strip written by scanline */
    td->td_row = (uint32_t)-1;      /* read/write pre-increment */
    td->td_col = (uint32_t)-1;      /* read/write pre-increment */
    td->td_scanlinesize = 0;        /* initialize to zero */
    td->td_curtile = NOTILE;        /* invalid tile = NOTILE */
    td->td_tilesize = (tmsize_t)-1; /* invalidate tilezize */
}

void _TIFFRecordStripRowCounts(TIFFDirectory *td, const uint32_t *rows,
                               uint32_t count)
{
    TIFFStripRowCounts *recorded = &td->td_striprowcounts;

    _TIFFmemset(recorded, 0, sizeof(*recorded));
    if (rows == NULL || count == 0)
    {
        return;
    }
    recorded->count = count;
    recorded->rows = rows[0];
    recorded->lastrows = rows[count - 1];
    recorded->uniform = 1;
    for (uint32_t i = 1; i < count - 1; i++)
    {
        if (rows[i] != rows[0])
        {
            recorded->uniform = 0;
            break;
        }
    }
}

void _TIFFSetStrileArrayCapacity(TIFFDirectory *td, const uint64_t *other,
                                 uint32_t n)
{
    if (other == NULL || td->td_stripoffsetbyteallocsize > n)
    {
        td->td_stripoffsetbyteallocsize = n;
    }
}

/*
 * Release storage associated with a directory.
 */
void TIFFFreeDirectory(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;
    int i;

    (*tif->tif_cleanup)(tif);
    /* The codec's state is gone, so it must be set up again. */
    tif->tif_flags &= ~TIFF_CODERSETUP;
    _TIFFmemset(td->td_fieldsset, 0, sizeof(td->td_fieldsset));
    CleanupField(td_sminsamplevalue);
    CleanupField(td_smaxsamplevalue);
    CleanupField(td_colormap[0]);
    CleanupField(td_colormap[1]);
    CleanupField(td_colormap[2]);
    td->td_colormap_count = 0;
    td->td_colormap_alloc = 0;
    CleanupField(td_sampleinfo);
    CleanupField(td_subifd);
    CleanupField(td_inknames);
    CleanupField(td_refblackwhite);
    CleanupField(td_transferfunction[0]);
    CleanupField(td_transferfunction[1]);
    CleanupField(td_transferfunction[2]);
    td->td_transferfunction_count = 0;
    CleanupField(td_stripoffset_p);
    CleanupField(td_stripbytecount_p);
    td->td_stripoffsetbyteallocsize = 0;
    TIFFClrFieldBit(tif, FIELD_YCBCRSUBSAMPLING);
    TIFFClrFieldBit(tif, FIELD_YCBCRPOSITIONING);

    /* Cleanup custom tag values */
    for (i = 0; i < td->td_customValueCount; i++)
    {
        if (td->td_customValues[i].value)
        {
            _TIFFfreeExt(tif, td->td_customValues[i].value);
        }
    }

    td->td_customValueCount = 0;
    CleanupField(td_customValues);

    _TIFFmemset(&(td->td_stripoffset_entry), 0, sizeof(TIFFDirEntry));
    _TIFFmemset(&(td->td_stripbytecount_entry), 0, sizeof(TIFFDirEntry));

    /* Reset some internal parameters for IFD data size checking. */
    tif->tif_dir.td_dirdatasize_read = 0;
    tif->tif_dir.td_dirdatasize_write = 0;
    if (tif->tif_dir.td_dirdatasize_offsets != NULL)
    {
        _TIFFfreeExt(tif, tif->tif_dir.td_dirdatasize_offsets);
        tif->tif_dir.td_dirdatasize_offsets = NULL;
        tif->tif_dir.td_dirdatasize_Noffsets = 0;
        tif->tif_dir.td_dirdatasize_Nalloc = 0;
    }
    tif->tif_dir.td_iswrittentofile = FALSE;
    /* Note: tif->tif_dir structure is set to zero in TIFFDefaultDirectory() */
}
#undef CleanupField

/*
 * Client Tag extension support (from Niles Ritter).
 */
/**
 * @brief Store the process-wide borrowed directory-extension callback.
 * @ingroup libtiff_private_fields
 *
 * Replaced by TIFFSetTagExtender(); initialisation invokes it synchronously
 * without locking. NULL disables extension.
 */
static TIFFExtendProc _TIFFextender = (TIFFExtendProc)NULL;

TIFFExtendProc TIFFSetTagExtender(TIFFExtendProc extender)
{
    TIFFExtendProc prev = _TIFFextender;
    _TIFFextender = extender;
    return (prev);
}

/**
 * @brief Discard pending image data and the state of writing it.
 * @ingroup libtiff_private_directory_navigation
 *
 * Used when the current directory is given up without being written. Frees the
 * raw data buffer if the library owns it, and otherwise empties it. Clears the
 * flags that say that an image is being written, so that the tags of the next
 * one can be set, and that strile offsets have still to be written. Ends the
 * writing of SubIFDs if none is still to be written. Bytes already written to
 * the file stay there, unused. No I/O or diagnostics.
 *
 * @param[in,out] tif Non-NULL live handle; caller must serialise access.
 */
static void TIFFDiscardImageData(TIFF *tif)
{
    if ((tif->tif_flags & TIFF_MYBUFFER) && tif->tif_rawdata)
    {
        _TIFFfreeExt(tif, tif->tif_rawdata);
        tif->tif_rawdata = NULL;
        tif->tif_rawdatasize = 0;
    }
    tif->tif_rawcc = 0;
    tif->tif_rawcp = tif->tif_rawdata;
    tif->tif_rawdataoff = 0;
    tif->tif_rawdataloaded = 0;
    tif->tif_flags &= ~(TIFF_BEENWRITING | TIFF_BUFFERSETUP | TIFF_POSTENCODE |
                        TIFF_BUF4WRITE | TIFF_SCANLINESTRIP | TIFF_STRIPREAD |
                        TIFF_DIRTYSTRIP);
    /* The last SubIFD may have been written already, by
     * TIFFCheckpointDirectory(). */
    if (tif->tif_nsubifd == 0)
    {
        tif->tif_flags &= ~TIFF_INSUBIFD;
    }
}

/*
 * Setup for a new directory.  Should we automatically call
 * TIFFWriteDirectory() if the current one is dirty?
 *
 * The newly created directory will not exist on the file till
 * TIFFWriteDirectory(), TIFFFlush() or TIFFClose() is called.
 */
int TIFFCreateDirectory(TIFF *tif)
{
    /* The current image is abandoned, if it has not been written. */
    TIFFDiscardImageData(tif);
    /* Free previously allocated memory and setup default values. */
    TIFFFreeDirectory(tif);
    TIFFDefaultDirectory(tif);
    tif->tif_diroff = 0;
    tif->tif_nextdiroff = 0;
    tif->tif_curoff = 0;
    tif->tif_dir.td_iswrittentofile = FALSE;
    return 0;
}

int TIFFCreateCustomDirectory(TIFF *tif, const TIFFFieldArray *infoarray)
{
    int retcode = 0;

    /* Free previously allocated memory and setup default values. */
    TIFFFreeDirectory(tif);
    TIFFDefaultDirectory(tif);

    /*
     * Reset the field definitions to match the application provided list.
     * Hopefully TIFFDefaultDirectory() won't have done anything irreversible
     * based on it's assumption this is an image directory.
     *
     * Check for valid infoarray and return default directory on error.
     */
    if (infoarray)
    {
        _TIFFSetupFields(tif, infoarray);
    }
    else
    {
        TIFFErrorExtR(tif, "TIFFCreateCustomDirectory",
                      "Invalid TIFFFieldArray provided (NULL pointer)");
        retcode = 1;
    }

    tif->tif_diroff = 0;
    tif->tif_nextdiroff = 0;
    tif->tif_curoff = 0;
    /* invalidate directory index */
    tif->tif_curdir = TIFF_NON_EXISTENT_DIR_NUMBER;
    /* invalidate IFD loop lists */
    _TIFFCleanupIFDOffsetAndNumberMaps(tif);
    /* To be able to return from SubIFD or custom-IFD to main-IFD */
    tif->tif_setdirectory_force_absolute = TRUE;
    return retcode;
}

int TIFFCreateEXIFDirectory(TIFF *tif)
{
    const TIFFFieldArray *exifFieldArray;
    exifFieldArray = _TIFFGetExifFields();
    return TIFFCreateCustomDirectory(tif, exifFieldArray);
}

/*
 * Creates the EXIF GPS custom directory
 */
int TIFFCreateGPSDirectory(TIFF *tif)
{
    const TIFFFieldArray *gpsFieldArray;
    gpsFieldArray = _TIFFGetGpsFields();
    return TIFFCreateCustomDirectory(tif, gpsFieldArray);
}

/*
 * Setup a default directory structure.
 */
int TIFFDefaultDirectory(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;
    const TIFFFieldArray *tiffFieldArray;

    tiffFieldArray = _TIFFGetFields();
    _TIFFSetupFields(tif, tiffFieldArray);
    /* Reset tif->tif_dir structure to zero and
     * initialize some IFD strile counter and index parameters. */
    _TIFFResetTifDirAndInitStrileCounters(td);
    td->td_fillorder = FILLORDER_MSB2LSB;
    td->td_bitspersample = 1;
    td->td_threshholding = THRESHHOLD_BILEVEL;
    td->td_orientation = ORIENTATION_TOPLEFT;
    td->td_samplesperpixel = 1;
    td->td_rowsperstrip = (uint32_t)-1;
    td->td_tilewidth = 0;
    td->td_tilelength = 0;
    td->td_tiledepth = 1;
#ifdef STRIPBYTECOUNTSORTED_UNUSED
    td->td_stripbytecountsorted = 1; /* Our own arrays always sorted. */
#endif
    td->td_resolutionunit = RESUNIT_INCH;
    td->td_sampleformat = SAMPLEFORMAT_UINT;
    td->td_imagedepth = 1;
    td->td_ycbcrsubsampling[0] = 2;
    td->td_ycbcrsubsampling[1] = 2;
    td->td_ycbcrpositioning = YCBCRPOSITION_CENTERED;
    tif->tif_postdecode = _TIFFNoPostDecode;
    tif->tif_foundfield = NULL;
    tif->tif_tagmethods.vsetfield = _TIFFVSetField;
    tif->tif_tagmethods.vgetfield = _TIFFVGetField;
    tif->tif_tagmethods.printdir = NULL;
    /* additional default values */
    td->td_planarconfig = PLANARCONFIG_CONTIG;
    td->td_compression = COMPRESSION_NONE;
    td->td_subfiletype = 0;
    td->td_minsamplevalue = 0;
    /* td_bitspersample=1 is always set in TIFFDefaultDirectory().
     * Therefore, td_maxsamplevalue has to be re-calculated in
     * TIFFGetFieldDefaulted(). */
    td->td_maxsamplevalue = 1; /* Default for td_bitspersample=1 */
    td->td_extrasamples = 0;
    td->td_sampleinfo = NULL;

    /*
     *  Give client code a chance to install their own
     *  tag extensions & methods, prior to compression overloads,
     *  but do some prior cleanup first.
     * (http://trac.osgeo.org/gdal/ticket/5054)
     */
    /* Freed even without entries: TIFFMergeFieldInfo() can leave spare,
     * reserved capacity. */
    if (tif->tif_fieldscompat != NULL)
    {
        uint32_t i;

        for (i = 0; i < tif->tif_nfieldscompat; i++)
        {
            if (tif->tif_fieldscompat[i].allocated_size)
            {
                _TIFFfreeExt(tif, TIFF_CONST_CAST(
                                      void *, tif->tif_fieldscompat[i].fields));
            }
        }
        _TIFFfreeExt(tif, tif->tif_fieldscompat);
        tif->tif_nfieldscompat = 0;
        tif->tif_fieldscompat = NULL;
    }
    if (_TIFFextender)
    {
        (*_TIFFextender)(tif);
    }
    (void)TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
    /*
     * NB: The directory is marked dirty as a result of setting
     * up the default compression scheme.  However, this really
     * isn't correct -- we want TIFF_DIRTYDIRECT to be set only
     * if the user does something.  We could just do the setup
     * by hand, but it seems better to use the normal mechanism
     * (i.e. TIFFSetField).
     */
    tif->tif_flags &= ~TIFF_DIRTYDIRECT;

    /*
     * As per http://bugzilla.remotesensing.org/show_bug.cgi?id=19
     * we clear the ISTILED flag when setting up a new directory.
     * Should we also be clearing stuff like INSUBIFD?
     */
    tif->tif_flags &= ~TIFF_ISTILED;

    return (1);
}

/**
 * @brief Read one chain link and update traversal/map bookkeeping.
 * @ingroup libtiff_private_directory_navigation
 *
 * Reads a mapped IFD or uses client seek/read callbacks without loading tag
 * values. Validates/registers the starting pair and, for a nonzero next
 * link, the following pair. A loop at the next link warns, clears that
 * link, backs up its index, and still succeeds; a rejected starting pair
 * errors, clears offset/index, and fails. Count/range/read failures
 * dispatch diagnostics but leave outputs and map/I/O state partially
 * changed; off may already be assigned. BigTIFF counts are limited to
 * 65535. Some seek results and map-allocation errors are not propagated. No
 * rollback, ownership transfer, or dirty-value flushing occurs.
 *
 * @param[in,out] tif Non-NULL live handle; caller must serialise access.
 * @param[in,out] nextdiroff Non-NULL current nonzero IFD offset on entry;
 * following offset (zero at chain end) on success. Not generally preserved
 * on failure.
 * @param[out] off Optional byte-offset output locating the current IFD's
 * next-link field; valid only after success.
 * @param[in,out] nextdirnum Non-NULL chain index associated with the input
 * offset; incremented only for an accepted nonzero next link.
 * @return One after reading a link, including next-link loop truncation;
 * zero on rejected starting pair or detected count/link read failure.
 */
static int TIFFAdvanceDirectory(TIFF *tif, uint64_t *nextdiroff, uint64_t *off,
                                tdir_t *nextdirnum)
{
    static const char module[] = "TIFFAdvanceDirectory";

    /* Add this directory to the directory list, if not already in. */
    if (!_TIFFCheckDirNumberAndOffset(tif, *nextdirnum, *nextdiroff))
    {
        TIFFErrorExtR(tif, module,
                      "Starting directory %u at offset 0x%" PRIx64 " (%" PRIu64
                      ") might cause an IFD loop",
                      *nextdirnum, *nextdiroff, *nextdiroff);
        *nextdiroff = 0;
        *nextdirnum = 0;
        return (0);
    }

    if (isMapped(tif))
    {
        uint64_t poff = *nextdiroff;
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            tmsize_t poffa, poffb, poffc, poffd;
            uint16_t dircount;
            uint32_t nextdir32;
            /* Compare sums, not tif_size - 2, which wraps for a mapping
             * shorter than the count. */
            if (poff > (uint64_t)TIFF_TMSIZE_T_MAX - sizeof(uint16_t) ||
                poff + sizeof(uint16_t) > (uint64_t)tif->tif_size)
            {
                TIFFErrorExtR(tif, module,
                              "%s:%d: %s: Error fetching directory count",
                              __FILE__, __LINE__, tif->tif_name);
                *nextdiroff = 0;
                return (0);
            }
            poffa = (tmsize_t)poff;
            poffb = poffa + (tmsize_t)sizeof(uint16_t);
            _TIFFmemcpy(&dircount, tif->tif_base + poffa, sizeof(uint16_t));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&dircount);
            }
            if (poffb > TIFF_TMSIZE_T_MAX - (tmsize_t)dircount * 12 -
                            (tmsize_t)sizeof(uint32_t))
            {
                TIFFErrorExtR(tif, module, "Error fetching directory link");
                return (0);
            }
            poffc = poffb + (tmsize_t)dircount * 12;
            poffd = poffc + (tmsize_t)sizeof(uint32_t);
            if (poffd > tif->tif_size)
            {
                TIFFErrorExtR(tif, module, "Error fetching directory link");
                return (0);
            }
            if (off != NULL)
            {
                *off = (uint64_t)poffc;
            }
            _TIFFmemcpy(&nextdir32, tif->tif_base + poffc, sizeof(uint32_t));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&nextdir32);
            }
            *nextdiroff = nextdir32;
        }
        else
        {
            tmsize_t poffa, poffb, poffc, poffd;
            uint64_t dircount64;
            if (poff > (uint64_t)TIFF_TMSIZE_T_MAX - sizeof(uint64_t))
            {
                TIFFErrorExtR(tif, module,
                              "%s:%d: %s: Error fetching directory count",
                              __FILE__, __LINE__, tif->tif_name);
                return (0);
            }
            poffa = (tmsize_t)poff;
            poffb = poffa + (tmsize_t)sizeof(uint64_t);
            if (poffb > tif->tif_size)
            {
                TIFFErrorExtR(tif, module,
                              "%s:%d: %s: Error fetching directory count",
                              __FILE__, __LINE__, tif->tif_name);
                return (0);
            }
            _TIFFmemcpy(&dircount64, tif->tif_base + poffa, sizeof(uint64_t));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&dircount64);
            }
            if (dircount64 > 0xFFFF)
            {
                TIFFErrorExtR(tif, module,
                              "Sanity check on directory count failed");
                return (0);
            }
            if (poffb > TIFF_TMSIZE_T_MAX - (tmsize_t)(dircount64 * 20) -
                            (tmsize_t)sizeof(uint64_t))
            {
                TIFFErrorExtR(tif, module, "Error fetching directory link");
                return (0);
            }
            poffc = poffb + (tmsize_t)(dircount64 * 20);
            poffd = poffc + (tmsize_t)sizeof(uint64_t);
            if (poffd > tif->tif_size)
            {
                TIFFErrorExtR(tif, module, "Error fetching directory link");
                return (0);
            }
            if (off != NULL)
            {
                *off = (uint64_t)poffc;
            }
            _TIFFmemcpy(nextdiroff, tif->tif_base + poffc, sizeof(uint64_t));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(nextdiroff);
            }
        }
    }
    else
    {
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            uint16_t dircount;
            uint32_t nextdir32;
            if (!SeekOK(tif, *nextdiroff) ||
                !ReadOK(tif, &dircount, sizeof(uint16_t)))
            {
                TIFFErrorExtR(tif, module,
                              "%s:%d: %s: Error fetching directory count",
                              __FILE__, __LINE__, tif->tif_name);
                return (0);
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&dircount);
            }
            if (off != NULL)
            {
                *off = TIFFSeekFile(tif, (uint64_t)dircount * 12U, SEEK_CUR);
            }
            else
            {
                (void)TIFFSeekFile(tif, (uint64_t)dircount * 12U, SEEK_CUR);
            }
            if (!ReadOK(tif, &nextdir32, sizeof(uint32_t)))
            {
                TIFFErrorExtR(tif, module, "%s: Error fetching directory link",
                              tif->tif_name);
                return (0);
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&nextdir32);
            }
            *nextdiroff = nextdir32;
        }
        else
        {
            uint64_t dircount64;
            if (!SeekOK(tif, *nextdiroff) ||
                !ReadOK(tif, &dircount64, sizeof(uint64_t)))
            {
                TIFFErrorExtR(tif, module,
                              "%s:%d: %s: Error fetching directory count",
                              __FILE__, __LINE__, tif->tif_name);
                return (0);
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&dircount64);
            }
            if (dircount64 > 0xFFFF)
            {
                TIFFErrorExtR(tif, module,
                              "%s:%d: %s: Error fetching directory count",
                              __FILE__, __LINE__, tif->tif_name);
                return (0);
            }
            if (off != NULL)
            {
                *off = TIFFSeekFile(tif, dircount64 * 20, SEEK_CUR);
            }
            else
            {
                (void)TIFFSeekFile(tif, dircount64 * 20, SEEK_CUR);
            }
            if (!ReadOK(tif, nextdiroff, sizeof(uint64_t)))
            {
                TIFFErrorExtR(tif, module, "%s: Error fetching directory link",
                              tif->tif_name);
                return (0);
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(nextdiroff);
            }
        }
    }
    if (*nextdiroff != 0)
    {
        (*nextdirnum)++;
        /* Check next directory for IFD looping and if so, set it as last
         * directory. */
        if (!_TIFFCheckDirNumberAndOffset(tif, *nextdirnum, *nextdiroff))
        {
            TIFFWarningExtR(
                tif, module,
                "the next directory %u at offset 0x%" PRIx64 " (%" PRIu64
                ") might be an IFD loop. Treating directory %d as "
                "last directory",
                *nextdirnum, *nextdiroff, *nextdiroff, (int)(*nextdirnum) - 1);
            *nextdiroff = 0;
            (*nextdirnum)--;
        }
    }
    return (1);
}

/*
 * Count the number of directories in a file.
 */
tdir_t TIFFNumberOfDirectories(TIFF *tif)
{
    uint64_t nextdiroff;
    tdir_t nextdirnum;
    tdir_t n;
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        nextdiroff = tif->tif_header.classic.tiff_diroff;
    }
    else
    {
        nextdiroff = tif->tif_header.big.tiff_diroff;
    }
    nextdirnum = 0;
    n = 0;
    while (nextdiroff != 0 &&
           TIFFAdvanceDirectory(tif, &nextdiroff, NULL, &nextdirnum))
    {
        ++n;
    }
    /* Update number of main-IFDs in file. */
    tif->tif_curdircount = n;
    return (n);
}

/*
 * Set the n-th directory as the current directory.
 * NB: Directories are numbered starting at 0.
 */
int TIFFSetDirectory(TIFF *tif, tdir_t dirn)
{
    uint64_t nextdiroff;
    tdir_t nextdirnum = 0;
    tdir_t n;

    if (tif->tif_setdirectory_force_absolute)
    {
        /* tif_setdirectory_force_absolute=1 will force parsing the main IFD
         * chain from the beginning, thus IFD directory list needs to be cleared
         * from possible SubIFD offsets.
         */
        _TIFFCleanupIFDOffsetAndNumberMaps(tif); /* invalidate IFD loop lists */
    }

    /* Even faster path, if offset is available within IFD loop hash list. */
    if (!tif->tif_setdirectory_force_absolute &&
        _TIFFGetOffsetFromDirNumber(tif, dirn, &nextdiroff))
    {
        /* Set parameters for following TIFFReadDirectory() below. */
        tif->tif_nextdiroff = nextdiroff;
        tif->tif_curdir = dirn;
        /* Reset to relative stepping */
        tif->tif_setdirectory_force_absolute = FALSE;
    }
    else
    {

        /* Fast path when we just advance relative to the current directory:
         * start at the current dir offset and continue to seek from there.
         * Check special cases when relative is not allowed:
         * - jump back from SubIFD or custom directory
         * - right after TIFFWriteDirectory() jump back to that directory
         *   using TIFFSetDirectory() */
        const int relative = (dirn >= tif->tif_curdir) &&
                             (tif->tif_diroff != 0) &&
                             !tif->tif_setdirectory_force_absolute;

        if (relative)
        {
            nextdiroff = tif->tif_diroff;
            dirn -= tif->tif_curdir;
            nextdirnum = tif->tif_curdir;
        }
        else if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            nextdiroff = tif->tif_header.classic.tiff_diroff;
        }
        else
        {
            nextdiroff = tif->tif_header.big.tiff_diroff;
        }

        /* Reset to relative stepping */
        tif->tif_setdirectory_force_absolute = FALSE;

        for (n = dirn; n > 0 && nextdiroff != 0; n--)
        {
            if (!TIFFAdvanceDirectory(tif, &nextdiroff, NULL, &nextdirnum))
            {
                return (0);
            }
        }
        /* If the n-th directory could not be reached (does not exist),
         * return here without touching anything further. */
        if (nextdiroff == 0 || n > 0)
        {
            return (0);
        }

        tif->tif_nextdiroff = nextdiroff;

        /* Set curdir to the actual directory index. */
        if (relative)
        {
            tif->tif_curdir += dirn - n;
        }
        else
        {
            tif->tif_curdir = dirn - n;
        }
    }

    /* The -1 decrement is because TIFFReadDirectory will increment
     * tif_curdir after successfully reading the directory. */
    if (tif->tif_curdir == 0)
    {
        tif->tif_curdir = TIFF_NON_EXISTENT_DIR_NUMBER;
    }
    else
    {
        tif->tif_curdir--;
    }

    tdir_t curdir = tif->tif_curdir;

    int retval = TIFFReadDirectory(tif);

    if (!retval && tif->tif_curdir == curdir)
    {
        /* If tif_curdir has not be incremented, TIFFFetchDirectory() in
         * TIFFReadDirectory() has failed and tif_curdir shall be set
         * specifically. */
        tif->tif_curdir = TIFF_NON_EXISTENT_DIR_NUMBER;
    }
    return (retval);
}

/*
 * Set the current directory to be the directory
 * located at the specified file offset.  This interface
 * is used mainly to access directories linked with
 * the SubIFD tag (e.g. thumbnail images).
 */
int TIFFSetSubDirectory(TIFF *tif, uint64_t diroff)
{
    /* Match nextdiroff and curdir for consistent IFD-loop checking.
     * Only with TIFFSetSubDirectory() the IFD list can be corrupted with
     * invalid offsets within the main IFD tree. In the case of several subIFDs
     * of a main image, there are two possibilities that are not even mutually
     * exclusive. a.) The subIFD tag contains an array with all offsets of the
     * subIFDs. b.) The SubIFDs are concatenated with their NextIFD parameters.
     * (refer to
     * https://www.awaresystems.be/imaging/tiff/specification/TIFFPM6.pdf.)
     */
    int retval;
    uint32_t curdir = 0;
    int8_t probablySubIFD = 0;
    if (diroff == 0)
    {
        /* Special case to set tif_diroff=0, which is done in
         * TIFFReadDirectory() below to indicate that the currently read IFD is
         * treated as a new, fresh IFD. */
        tif->tif_curdir = TIFF_NON_EXISTENT_DIR_NUMBER;
        tif->tif_dir.td_iswrittentofile = FALSE;
    }
    else
    {
        if (!_TIFFGetDirNumberFromOffset(tif, diroff, &curdir))
        {
            /* Non-existing offsets might point to a SubIFD or invalid IFD.*/
            probablySubIFD = 1;
        }
        /* -1 because TIFFReadDirectory() will increment tif_curdir. */
        if (curdir >= 1)
        {
            tif->tif_curdir = curdir - 1;
        }
        else
        {
            tif->tif_curdir = TIFF_NON_EXISTENT_DIR_NUMBER;
        }
    }
    curdir = tif->tif_curdir;

    tif->tif_nextdiroff = diroff;
    retval = TIFFReadDirectory(tif);

    /* tif_curdir is incremented in TIFFReadDirectory(), but if it has not been
     * incremented, TIFFFetchDirectory() has failed there and tif_curdir shall
     * be set specifically. */
    if (!retval && diroff != 0 && tif->tif_curdir == curdir)
    {
        tif->tif_curdir = TIFF_NON_EXISTENT_DIR_NUMBER;
    }

    if (probablySubIFD)
    {
        if (retval)
        {
            /* Reset IFD list to start new one for SubIFD chain and also start
             * SubIFD chain with tif_curdir=0 for IFD loop checking. */
            /* invalidate IFD loop lists */
            _TIFFCleanupIFDOffsetAndNumberMaps(tif);
            tif->tif_curdir = 0; /* first directory of new chain */
            /* add this offset to new IFD list */
            retval = _TIFFCheckDirNumberAndOffset(tif, tif->tif_curdir, diroff);
        }
        /* To be able to return from SubIFD or custom-IFD to main-IFD */
        tif->tif_setdirectory_force_absolute = TRUE;
    }

    return (retval);
}

/*
 * Return file offset of the current directory.
 */
uint64_t TIFFCurrentDirOffset(TIFF *tif) { return (tif->tif_diroff); }

/*
 * Return an indication of whether or not we are
 * at the last directory in the file.
 */
int TIFFLastDirectory(TIFF *tif) { return (tif->tif_nextdiroff == 0); }

/*
 * Unlink the specified directory from the directory chain.
 * Note: First directory starts with number dirn=1.
 * This is different to TIFFSetDirectory() where the first directory starts with
 * zero.
 */
int TIFFUnlinkDirectory(TIFF *tif, tdir_t dirn)
{
    static const char module[] = "TIFFUnlinkDirectory";
    uint64_t nextdir;
    tdir_t nextdirnum;
    uint64_t off;
    tdir_t n;

    if (tif->tif_mode == O_RDONLY)
    {
        TIFFErrorExtR(tif, module,
                      "Can not unlink directory in read-only file");
        return (0);
    }
    if (dirn == 0)
    {
        TIFFErrorExtR(tif, module,
                      "For TIFFUnlinkDirectory() first directory starts with "
                      "number 1 and not 0");
        return (0);
    }
    /*
     * Go to the directory before the one we want
     * to unlink and nab the offset of the link
     * field we'll need to patch.
     */
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        nextdir = tif->tif_header.classic.tiff_diroff;
        off = 4;
    }
    else
    {
        nextdir = tif->tif_header.big.tiff_diroff;
        off = 8;
    }
    nextdirnum = 0; /* First directory is dirn=0 */

    for (n = dirn - 1; n > 0; n--)
    {
        if (nextdir == 0)
        {
            TIFFErrorExtR(tif, module, "Directory %u does not exist", dirn);
            return (0);
        }
        if (!TIFFAdvanceDirectory(tif, &nextdir, &off, &nextdirnum))
        {
            return (0);
        }
    }
    /*
     * Advance to the directory to be unlinked and fetch
     * the offset of the directory that follows.
     */
    if (!TIFFAdvanceDirectory(tif, &nextdir, NULL, &nextdirnum))
    {
        return (0);
    }
    /*
     * Go back and patch the link field of the preceding
     * directory to point to the offset of the directory
     * that follows.
     */
    (void)TIFFSeekFile(tif, off, SEEK_SET);
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        uint32_t nextdir32;
        nextdir32 = (uint32_t)nextdir;
        assert((uint64_t)nextdir32 == nextdir);
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&nextdir32);
        }
        if (!WriteOK(tif, &nextdir32, sizeof(uint32_t)))
        {
            TIFFErrorExtR(tif, module, "Error writing directory link");
            return (0);
        }
    }
    else
    {
        /* Need local swap because nextdir has to be used unswapped below. */
        uint64_t nextdir64 = nextdir;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&nextdir64);
        }
        if (!WriteOK(tif, &nextdir64, sizeof(uint64_t)))
        {
            TIFFErrorExtR(tif, module, "Error writing directory link");
            return (0);
        }
    }

    /* For dirn=1 (first directory) also update the libtiff internal
     * base offset variables. */
    if (dirn == 1)
    {
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            tif->tif_header.classic.tiff_diroff = (uint32_t)nextdir;
        }
        else
        {
            tif->tif_header.big.tiff_diroff = nextdir;
        }
    }

    /*
     * Leave directory state setup safely.  We don't have
     * facilities for doing inserting and removing directories,
     * so it's safest to just invalidate everything.  This
     * means that the caller can only append to the directory
     * chain.
     */
    TIFFDiscardImageData(tif);
    TIFFFreeDirectory(tif);
    TIFFDefaultDirectory(tif);
    tif->tif_diroff = 0;     /* force link on next write */
    tif->tif_nextdiroff = 0; /* next write must be at end */
    tif->tif_lastdiroff = 0; /* will be updated on next link */
    tif->tif_curoff = 0;
    tif->tif_curdir = TIFF_NON_EXISTENT_DIR_NUMBER;
    if (tif->tif_curdircount > 0)
    {
        tif->tif_curdircount--;
    }
    else
    {
        tif->tif_curdircount = TIFF_NON_EXISTENT_DIR_NUMBER;
    }
    _TIFFCleanupIFDOffsetAndNumberMaps(tif); /* invalidate IFD loop lists */
    return (1);
}
