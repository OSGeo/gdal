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
 * Directory Read Support Routines.
 */

/* Suggested pending improvements:
 * - add a field 'field_info' to the TIFFDirEntry structure, and set that with
 *   the pointer to the appropriate TIFFField structure early on in
 *   TIFFReadDirectory, so as to eliminate current possibly repetitive lookup.
 */

/**
 * @file tif_dirread.c
 * @brief Read directory entries and manage directory-chain maps.
 */

#include "tiffconf.h"

#include "tiffiop.h"
#include <float.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief Represent a missing field-table index with UINT32_MAX.
 * @ingroup libtiff_private_ifd_reading
 */
#define FAILED_FII ((uint32_t)-1)

#ifdef HAVE_IEEEFP
/**
 * @brief Recognise already compatible float storage without conversion.
 * @ingroup libtiff_private_ifd_reading
 *
 * With HAVE_IEEEFP defined this is a no-op macro: arguments are not
 * evaluated and no state, ownership, I/O, diagnostics, or storage changes
 * occur. Non-IEEE ports instead require the external platform hook with
 * this name.
 *
 * @param[in] tif Ignored handle expression.
 * @param[in] n Ignored element-count expression.
 * @param[in,out] fp Ignored data-pointer expression; storage is unchanged.
 */
#define TIFFCvtIEEEFloatToNative(tif, n, fp)
/**
 * @brief Recognise already compatible double storage without conversion.
 * @ingroup libtiff_private_ifd_reading
 *
 * With HAVE_IEEEFP defined this is a no-op macro: arguments are not
 * evaluated and no state, ownership, I/O, diagnostics, or storage changes
 * occur. Non-IEEE ports instead require the external platform hook with
 * this name.
 *
 * @param[in] tif Ignored handle expression.
 * @param[in] n Ignored element-count expression.
 * @param[in,out] dp Ignored data-pointer expression; storage is unchanged.
 */
#define TIFFCvtIEEEDoubleToNative(tif, n, dp)
#else
/* If your machine does not support IEEE floating point then you will need to
 * add support to tif_machdep.c to convert between the native format and
 * IEEE format. */
/**
 * @brief Convert float elements through a non-IEEE platform hook.
 * @ingroup libtiff_private_ifd_reading
 *
 * Only declared when HAVE_IEEEFP is absent; this source supplies no
 * implementation. The port must convert the requested elements in place,
 * keep storage borrowed, and provide any diagnostic/failure policy because
 * the hook has no status result.
 *
 * @param[in,out] tif Borrowed live handle/context supplied by the caller.
 * @param[in] n Number of readable/writable elements.
 * @param[in,out] fp Borrowed array of n elements to convert in place.
 */
extern void TIFFCvtIEEEFloatToNative(TIFF *tif, uint32_t n, float *fp);
/**
 * @brief Convert double elements through a non-IEEE platform hook.
 * @ingroup libtiff_private_ifd_reading
 *
 * Only declared when HAVE_IEEEFP is absent; this source supplies no
 * implementation. The port must convert the requested elements in place,
 * keep storage borrowed, and provide any diagnostic/failure policy because
 * the hook has no status result.
 *
 * @param[in,out] tif Borrowed live handle/context supplied by the caller.
 * @param[in] n Number of readable/writable elements.
 * @param[in,out] dp Borrowed array of n elements to convert in place.
 */
extern void TIFFCvtIEEEDoubleToNative(TIFF *tif, uint32_t n, double *dp);
#endif

static enum TIFFReadDirEntryErr
TIFFReadDirEntryByte(TIFF *tif, TIFFDirEntry *direntry, uint8_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySbyte(TIFF *tif, TIFFDirEntry *direntry, int8_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryShort(TIFF *tif, TIFFDirEntry *direntry, uint16_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySshort(TIFF *tif, TIFFDirEntry *direntry, int16_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLong(TIFF *tif, TIFFDirEntry *direntry, uint32_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySlong(TIFF *tif, TIFFDirEntry *direntry, int32_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLong8(TIFF *tif, TIFFDirEntry *direntry, uint64_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySlong8(TIFF *tif, TIFFDirEntry *direntry, int64_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryFloat(TIFF *tif, TIFFDirEntry *direntry, float *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryDouble(TIFF *tif, TIFFDirEntry *direntry, double *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryIfd8(TIFF *tif, TIFFDirEntry *direntry, uint64_t *value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryArray(TIFF *tif, TIFFDirEntry *direntry, uint32_t *count,
                      uint32_t desttypesize, void **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryByteArray(TIFF *tif, TIFFDirEntry *direntry, uint8_t **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySbyteArray(TIFF *tif, TIFFDirEntry *direntry, int8_t **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryShortArray(TIFF *tif, TIFFDirEntry *direntry, uint16_t **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySshortArray(TIFF *tif, TIFFDirEntry *direntry, int16_t **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLongArray(TIFF *tif, TIFFDirEntry *direntry, uint32_t **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySlongArray(TIFF *tif, TIFFDirEntry *direntry, int32_t **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLong8Array(TIFF *tif, TIFFDirEntry *direntry, uint64_t **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySlong8Array(TIFF *tif, TIFFDirEntry *direntry, int64_t **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryFloatArray(TIFF *tif, TIFFDirEntry *direntry, float **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryDoubleArray(TIFF *tif, TIFFDirEntry *direntry, double **value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryIfd8Array(TIFF *tif, TIFFDirEntry *direntry, uint64_t **value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryPersampleShort(TIFF *tif, TIFFDirEntry *direntry,
                               uint16_t *value);

static void TIFFReadDirEntryCheckedByte(TIFF *tif, TIFFDirEntry *direntry,
                                        uint8_t *value);
static void TIFFReadDirEntryCheckedSbyte(TIFF *tif, TIFFDirEntry *direntry,
                                         int8_t *value);
static void TIFFReadDirEntryCheckedShort(TIFF *tif, TIFFDirEntry *direntry,
                                         uint16_t *value);
static void TIFFReadDirEntryCheckedSshort(TIFF *tif, TIFFDirEntry *direntry,
                                          int16_t *value);
static void TIFFReadDirEntryCheckedLong(TIFF *tif, TIFFDirEntry *direntry,
                                        uint32_t *value);
static void TIFFReadDirEntryCheckedSlong(TIFF *tif, TIFFDirEntry *direntry,
                                         int32_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedLong8(TIFF *tif, TIFFDirEntry *direntry,
                             uint64_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedSlong8(TIFF *tif, TIFFDirEntry *direntry,
                              int64_t *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedSrational(TIFF *tif, TIFFDirEntry *direntry,
                                 double *value);
static void TIFFReadDirEntryCheckedFloat(TIFF *tif, TIFFDirEntry *direntry,
                                         float *value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedDouble(TIFF *tif, TIFFDirEntry *direntry, double *value);
/* Only used for TIFFTAG_EP_BATTERYLEVEL, disabled until #633. */
/* NOLINTNEXTLINE(readability-avoid-unconditional-preprocessor-if) */
#if 0
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedRationalDirect(TIFF *tif, TIFFDirEntry *direntry,
                                      TIFFRational *value);
#endif
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteSbyte(int8_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteShort(uint16_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteSshort(int16_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteLong(uint32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteSlong(int32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteLong8(uint64_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteSlong8(int64_t value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteByte(uint8_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteShort(uint16_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteSshort(int16_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteLong(uint32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteSlong(int32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteLong8(uint64_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteSlong8(int64_t value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortSbyte(int8_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortSshort(int16_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortLong(uint32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortSlong(int32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortLong8(uint64_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortSlong8(int64_t value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortShort(uint16_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortLong(uint32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortSlong(int32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortLong8(uint64_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortSlong8(int64_t value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongSbyte(int8_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongSshort(int16_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongSlong(int32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongLong8(uint64_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongSlong8(int64_t value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSlongLong(uint32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSlongLong8(uint64_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSlongSlong8(int64_t value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLong8Sbyte(int8_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLong8Sshort(int16_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLong8Slong(int32_t value);
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLong8Slong8(int64_t value);

static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSlong8Long8(uint64_t value);

static enum TIFFReadDirEntryErr TIFFReadDirEntryData(TIFF *tif, uint64_t offset,
                                                     tmsize_t size, void *dest);
static void TIFFReadDirEntryOutputErr(TIFF *tif, enum TIFFReadDirEntryErr err,
                                      const char *module, const char *tagname,
                                      int recover);

static void TIFFReadDirectoryCheckOrder(TIFF *tif, TIFFDirEntry *dir,
                                        uint16_t dircount);
static TIFFDirEntry *TIFFReadDirectoryFindEntry(TIFF *tif, TIFFDirEntry *dir,
                                                uint16_t dircount,
                                                uint16_t tagid);
static void TIFFReadDirectoryFindFieldInfo(TIFF *tif, uint16_t tagid,
                                           uint32_t *fii);

static int EstimateStripByteCounts(TIFF *tif, TIFFDirEntry *dir,
                                   uint16_t dircount);
static void MissingRequired(TIFF *, const char *);
static int CheckDirCount(TIFF *, TIFFDirEntry *, uint32_t);
static uint16_t TIFFFetchDirectory(TIFF *tif, uint64_t diroff,
                                   TIFFDirEntry **pdir, uint64_t *nextdiroff);
static int TIFFFetchNormalTag(TIFF *, TIFFDirEntry *, int recover,
                              int countEnforced);
static int TIFFFetchStripThing(TIFF *tif, TIFFDirEntry *dir, uint32_t nstrips,
                               uint64_t **lpp);
static int TIFFFetchSubjectDistance(TIFF *, TIFFDirEntry *);
static void ChopUpSingleUncompressedStrip(TIFF *);
static void TryChopUpUncompressedBigTiff(TIFF *);
static uint64_t TIFFReadUInt64(const uint8_t *value);
static int _TIFFGetMaxColorChannels(uint16_t photometric);

static int _TIFFFillStrilesInternal(TIFF *tif, int loadStripByteCount);

/**
 * @brief Provide aligned scalar and byte views of eight raw bytes.
 * @ingroup libtiff_private_ifd_reading
 *
 * Used for unaligned-safe copies and rational/component interpretation.
 * Owns no separate storage; file-byte swapping is performed explicitly by
 * each consumer.
 */
/* C has no namespaces; reported when a test compiles this file as C++. */
/* NOLINTNEXTLINE(misc-use-internal-linkage) */
typedef union _UInt64Aligned_t
{
    /** @brief Native double view. */
    double d;
    /** @brief Native uint64_t view. */
    uint64_t l;
    /** @brief Two native 32-bit component views. */
    uint32_t i[2];
    /** @brief Four native 16-bit component views. */
    uint16_t s[4];
    /** @brief Eight raw octets in copied order. */
    uint8_t c[8];
} UInt64Aligned_t;

/*
  Unaligned safe copy of a uint64_t value from an octet array.
*/
/**
 * @brief Copy eight unaligned bytes into a native uint64_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Does not swap file byte order, allocate, validate the buffer extent, or
 * transfer ownership; no handle state or diagnostics.
 *
 * @param[in] value Borrowed readable buffer of at least eight bytes; no
 * alignment required.
 * @return Native-order interpretation of the copied eight bytes.
 */
static uint64_t TIFFReadUInt64(const uint8_t *value)
{
    UInt64Aligned_t result;

    result.c[0] = value[0];
    result.c[1] = value[1];
    result.c[2] = value[2];
    result.c[3] = value[3];
    result.c[4] = value[4];
    result.c[5] = value[5];
    result.c[6] = value[6];
    result.c[7] = value[7];

    return result.l;
}

/**
 * @brief Convert one directory value to uint8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_UNDEFINED, TIFF_SBYTE,
 * TIFF_SHORT, TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8.
 * TIFF_BYTE and TIFF_UNDEFINED are copied; every other type is rejected with
 * TIFFReadDirEntryErrRange unless the value is in 0..UINT8_MAX. TIFF_LONG8 and
 * TIFF_SLONG8 values are read from the file at the entry offset in classic TIFF
 * (seeking unless memory-mapped) and from the inline entry bytes in BigTIFF;
 * all other accepted types are inline. Performs no allocation and emits no
 * diagnostics itself; errors are returned for the caller to report. *value is
 * written only on success, except that an I/O failure can leave it partially
 * written when it is the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryByte(TIFF *tif, TIFFDirEntry *direntry, uint8_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_UNDEFINED: /* Support to read TIFF_UNDEFINED with
                                field_readcount==1 */
            TIFFReadDirEntryCheckedByte(tif, direntry, value);
            return (TIFFReadDirEntryErrOk);
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeByteSbyte(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeByteShort(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeByteSshort(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeByteLong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeByteSlong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeByteLong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeByteSlong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            return (TIFFReadDirEntryErrType);
    }
}

/**
 * @brief Convert one directory value to int8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_UNDEFINED, TIFF_SBYTE,
 * TIFF_SHORT, TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8.
 * TIFF_SBYTE is copied; every other type is rejected with
 * TIFFReadDirEntryErrRange unless the value is in INT8_MIN..INT8_MAX.
 * TIFF_LONG8 and TIFF_SLONG8 values are read from the file at the entry offset
 * in classic TIFF (seeking unless memory-mapped) and from the inline entry
 * bytes in BigTIFF; all other accepted types are inline. Performs no allocation
 * and emits no diagnostics itself; errors are returned for the caller to
 * report. *value is written only on success, except that an I/O failure can
 * leave it partially written when it is the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySbyte(TIFF *tif, TIFFDirEntry *direntry, int8_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_UNDEFINED: /* Support to read TIFF_UNDEFINED with
                                field_readcount==1 */
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSbyteByte(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            TIFFReadDirEntryCheckedSbyte(tif, direntry, value);
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSbyteShort(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSbyteSshort(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSbyteLong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSbyteSlong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeSbyteLong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeSbyteSlong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int8_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            return (TIFFReadDirEntryErrType);
    }
} /*-- TIFFReadDirEntrySbyte() --*/

/**
 * @brief Convert one directory value to uint16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. TIFF_SHORT is
 * copied and TIFF_BYTE widened; the other types are rejected with
 * TIFFReadDirEntryErrRange unless the value is in 0..UINT16_MAX. TIFF_LONG8 and
 * TIFF_SLONG8 values are read from the file at the entry offset in classic TIFF
 * (seeking unless memory-mapped) and from the inline entry bytes in BigTIFF;
 * all other accepted types are inline. Performs no allocation and emits no
 * diagnostics itself; errors are returned for the caller to report. *value is
 * written only on success, except that an I/O failure can leave it partially
 * written when it is the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryShort(TIFF *tif, TIFFDirEntry *direntry, uint16_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            *value = (uint16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeShortSbyte(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
            *value = (uint16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
            TIFFReadDirEntryCheckedShort(tif, direntry, value);
            return (TIFFReadDirEntryErrOk);
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeShortSshort(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeShortLong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeShortSlong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeShortLong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeShortSlong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            return (TIFFReadDirEntryErrType);
    }
} /*-- TIFFReadDirEntryShort() --*/

/**
 * @brief Convert one directory value to int16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. TIFF_SSHORT is
 * copied and TIFF_BYTE/TIFF_SBYTE widened; the other types are rejected with
 * TIFFReadDirEntryErrRange unless the value is in INT16_MIN..INT16_MAX.
 * TIFF_LONG8 and TIFF_SLONG8 values are read from the file at the entry offset
 * in classic TIFF (seeking unless memory-mapped) and from the inline entry
 * bytes in BigTIFF; all other accepted types are inline. Performs no allocation
 * and emits no diagnostics itself; errors are returned for the caller to
 * report. *value is written only on success, except that an I/O failure can
 * leave it partially written when it is the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySshort(TIFF *tif, TIFFDirEntry *direntry, int16_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            *value = (int16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
            *value = (int16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSshortShort(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
            TIFFReadDirEntryCheckedSshort(tif, direntry, value);
            return (TIFFReadDirEntryErrOk);
        case TIFF_LONG:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSshortLong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSshortSlong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeSshortLong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeSshortSlong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int16_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            return (TIFFReadDirEntryErrType);
    }
} /*-- TIFFReadDirEntrySshort() --*/

/**
 * @brief Convert one directory value to uint32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_IFD, TIFF_SLONG, TIFF_LONG8, TIFF_IFD8,
 * TIFF_SLONG8. TIFF_LONG/TIFF_IFD are copied and TIFF_BYTE/TIFF_SHORT widened;
 * the other types are rejected with TIFFReadDirEntryErrRange unless the value
 * is in 0..UINT32_MAX. TIFF_LONG8, TIFF_IFD8 and TIFF_SLONG8 values are read
 * from the file at the entry offset in classic TIFF (seeking unless
 * memory-mapped) and from the inline entry bytes in BigTIFF; all other accepted
 * types are inline. Performs no allocation and emits no diagnostics itself;
 * errors are returned for the caller to report. *value is written only on
 * success, except that an I/O failure can leave it partially written when it is
 * the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLong(TIFF *tif, TIFFDirEntry *direntry, uint32_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            *value = (uint32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeLongSbyte(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
            *value = (uint32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            *value = (uint32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeLongSshort(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        case TIFF_IFD:
            TIFFReadDirEntryCheckedLong(tif, direntry, value);
            return (TIFFReadDirEntryErrOk);
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeLongSlong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        case TIFF_IFD8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeLongLong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeLongSlong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            return (TIFFReadDirEntryErrType);
    }
} /*-- TIFFReadDirEntryLong() --*/

/**
 * @brief Convert one directory value to int32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. TIFF_SLONG is
 * copied and the 8- and 16-bit types widened; TIFF_LONG, TIFF_LONG8 and
 * TIFF_SLONG8 are rejected with TIFFReadDirEntryErrRange unless the value is in
 * INT32_MIN..INT32_MAX. TIFF_LONG8 and TIFF_SLONG8 values are read from the
 * file at the entry offset in classic TIFF (seeking unless memory-mapped) and
 * from the inline entry bytes in BigTIFF; all other accepted types are inline.
 * Performs no allocation and emits no diagnostics itself; errors are returned
 * for the caller to report. *value is written only on success, except that an
 * I/O failure can leave it partially written when it is the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySlong(TIFF *tif, TIFFDirEntry *direntry, int32_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            *value = (int32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
            *value = (int32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            *value = (int32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            *value = (int32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeSlongLong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
            TIFFReadDirEntryCheckedSlong(tif, direntry, value);
            return (TIFFReadDirEntryErrOk);
        case TIFF_LONG8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeSlongLong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeSlongSlong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int32_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            return (TIFFReadDirEntryErrType);
    }
} /*-- TIFFReadDirEntrySlong() --*/

/**
 * @brief Convert one directory value to uint64_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_IFD, TIFF_SLONG, TIFF_LONG8, TIFF_IFD8,
 * TIFF_SLONG8. TIFF_LONG8/TIFF_IFD8 are copied and the unsigned types widened;
 * negative TIFF_SBYTE, TIFF_SSHORT, TIFF_SLONG and TIFF_SLONG8 values are
 * rejected with TIFFReadDirEntryErrRange. TIFF_LONG8, TIFF_IFD8 and TIFF_SLONG8
 * values are read from the file at the entry offset in classic TIFF (seeking
 * unless memory-mapped) and from the inline entry bytes in BigTIFF; all other
 * accepted types are inline. Performs no allocation and emits no diagnostics
 * itself; errors are returned for the caller to report. *value is written only
 * on success, except that an I/O failure can leave it partially written when it
 * is the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLong8(TIFF *tif, TIFFDirEntry *direntry, uint64_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            *value = (uint64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeLong8Sbyte(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
            *value = (uint64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            *value = (uint64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeLong8Sshort(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        case TIFF_IFD:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            *value = (uint64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            err = TIFFReadDirEntryCheckRangeLong8Slong(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        case TIFF_IFD8:
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, value);
            return (err);
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeLong8Slong8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (uint64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            return (TIFFReadDirEntryErrType);
    }
} /*-- TIFFReadDirEntryLong8() --*/

/**
 * @brief Convert one directory value to int64_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. TIFF_SLONG8 is
 * copied and the 8- to 32-bit types widened; TIFF_LONG8 values above INT64_MAX
 * are rejected with TIFFReadDirEntryErrRange. TIFF_LONG8 and TIFF_SLONG8 values
 * are read from the file at the entry offset in classic TIFF (seeking unless
 * memory-mapped) and from the inline entry bytes in BigTIFF; all other accepted
 * types are inline. Performs no allocation and emits no diagnostics itself;
 * errors are returned for the caller to report. *value is written only on
 * success, except that an I/O failure can leave it partially written when it is
 * the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySlong8(TIFF *tif, TIFFDirEntry *direntry, int64_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            *value = (int64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
            *value = (int64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            *value = (int64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            *value = (int64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            *value = (int64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            *value = (int64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            err = TIFFReadDirEntryCheckRangeSlong8Long8(m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (int64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, value);
            return (err);
        default:
            return (TIFFReadDirEntryErrType);
    }
} /*-- TIFFReadDirEntrySlong8() --*/

/**
 * @brief Convert one directory value to float.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8, TIFF_RATIONAL,
 * TIFF_SRATIONAL, TIFF_FLOAT, TIFF_DOUBLE. TIFF_FLOAT is copied. Integer
 * sources are converted with a C cast and may lose precision. Rationals are
 * divided in double precision and then cast; a zero denominator gives zero, and
 * SRATIONAL uses a signed numerator over an unsigned denominator. A TIFF_DOUBLE
 * outside +/-FLT_MAX returns TIFFReadDirEntryErrRange; NaN and in-range values
 * are cast. TIFF_LONG8, TIFF_SLONG8, TIFF_RATIONAL, TIFF_SRATIONAL and
 * TIFF_DOUBLE values are read from the file at the entry offset in classic TIFF
 * (seeking unless memory-mapped) and from the inline entry bytes in BigTIFF;
 * all other accepted types are inline. Performs no allocation and emits no
 * diagnostics itself; errors are returned for the caller to report. *value is
 * written only on success, except that an I/O failure can leave it partially
 * written when it is the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/range/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryFloat(TIFF *tif, TIFFDirEntry *direntry, float *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_RATIONAL:
        {
            double m;
            err = _TIFFReadDirEntryCheckedRational(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SRATIONAL:
        {
            double m;
            err = TIFFReadDirEntryCheckedSrational(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_FLOAT:
            TIFFReadDirEntryCheckedFloat(tif, direntry, value);
            return (TIFFReadDirEntryErrOk);
        case TIFF_DOUBLE:
        {
            double m;
            err = TIFFReadDirEntryCheckedDouble(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            if ((m > (double)FLT_MAX) || (m < -(double)FLT_MAX))
            {
                return (TIFFReadDirEntryErrRange);
            }
            *value = (float)m;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            return (TIFFReadDirEntryErrType);
    }
}

/**
 * @brief Convert one directory value to double.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8, TIFF_RATIONAL,
 * TIFF_SRATIONAL, TIFF_FLOAT, TIFF_DOUBLE. TIFF_DOUBLE is copied and TIFF_FLOAT
 * and the 8- to 32-bit integer types convert exactly; TIFF_LONG8/TIFF_SLONG8
 * magnitudes above 2^53 may lose precision. Rationals are divided in double
 * precision; a zero denominator gives zero, and SRATIONAL uses a signed
 * numerator over an unsigned denominator. No range errors are returned.
 * TIFF_LONG8, TIFF_SLONG8, TIFF_RATIONAL, TIFF_SRATIONAL and TIFF_DOUBLE values
 * are read from the file at the entry offset in classic TIFF (seeking unless
 * memory-mapped) and from the inline entry bytes in BigTIFF; all other accepted
 * types are inline. Performs no allocation and emits no diagnostics itself;
 * errors are returned for the caller to report. *value is written only on
 * success, except that an I/O failure can leave it partially written when it is
 * the read destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryDouble(TIFF *tif, TIFFDirEntry *direntry, double *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t m;
            TIFFReadDirEntryCheckedByte(tif, direntry, &m);
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
        {
            int8_t m;
            TIFFReadDirEntryCheckedSbyte(tif, direntry, &m);
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SHORT:
        {
            uint16_t m;
            TIFFReadDirEntryCheckedShort(tif, direntry, &m);
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
        {
            int16_t m;
            TIFFReadDirEntryCheckedSshort(tif, direntry, &m);
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
        {
            int32_t m;
            TIFFReadDirEntryCheckedSlong(tif, direntry, &m);
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        {
            uint64_t m;
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
        {
            int64_t m;
            err = TIFFReadDirEntryCheckedSlong8(tif, direntry, &m);
            if (err != TIFFReadDirEntryErrOk)
            {
                return (err);
            }
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_RATIONAL:
            err = _TIFFReadDirEntryCheckedRational(tif, direntry, value);
            return (err);
        case TIFF_SRATIONAL:
            err = TIFFReadDirEntryCheckedSrational(tif, direntry, value);
            return (err);
        case TIFF_FLOAT:
        {
            float m;
            TIFFReadDirEntryCheckedFloat(tif, direntry, &m);
            *value = (double)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_DOUBLE:
            err = TIFFReadDirEntryCheckedDouble(tif, direntry, value);
            return (err);
        default:
            return (TIFFReadDirEntryErrType);
    }
}

/**
 * @brief Convert one directory value to uint64_t directory offset.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires count exactly one. Accepts TIFF_LONG, TIFF_IFD, TIFF_LONG8,
 * TIFF_IFD8. TIFF_LONG/TIFF_IFD values are widened and TIFF_LONG8/TIFF_IFD8 are
 * copied; no range checks apply. TIFF_LONG8 and TIFF_IFD8 values are read from
 * the file at the entry offset in classic TIFF (seeking unless memory-mapped)
 * and from the inline entry bytes in BigTIFF; all other accepted types are
 * inline. Performs no allocation and emits no diagnostics itself; errors are
 * returned for the caller to report. *value is written only on success, except
 * that an I/O failure can leave it partially written when it is the read
 * destination.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned scalar slot; valid only on
 * TIFFReadDirEntryErrOk.
 * @return TIFFReadDirEntryErrOk on conversion, or the specific
 * count/type/I/O error; no owned output.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryIfd8(TIFF *tif, TIFFDirEntry *direntry, uint64_t *value)
{
    enum TIFFReadDirEntryErr err;
    if (direntry->tdir_count != 1)
    {
        return (TIFFReadDirEntryErrCount);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_LONG:
        case TIFF_IFD:
        {
            uint32_t m;
            TIFFReadDirEntryCheckedLong(tif, direntry, &m);
            *value = (uint64_t)m;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_LONG8:
        case TIFF_IFD8:
            err = TIFFReadDirEntryCheckedLong8(tif, direntry, value);
            return (err);
        default:
            return (TIFFReadDirEntryErrType);
    }
}

#if SIZEOF_SIZE_T == 8
/**
 * @brief Start progressive external-tag reads at one MiB on 64-bit hosts.
 * @ingroup libtiff_private_ifd_reading
 */
#define INITIAL_THRESHOLD (1024 * 1024)
/**
 * @brief Grow progressive read requests by a factor of ten.
 * @ingroup libtiff_private_ifd_reading
 */
#define THRESHOLD_MULTIPLIER 10
/**
 * @brief Set the progressive read threshold cutoff to 1000 MiB.
 * @ingroup libtiff_private_ifd_reading
 *
 * Later reads can request the entire remaining value; this is not a
 * maximum request size.
 */
#define MAX_THRESHOLD                                                          \
    (THRESHOLD_MULTIPLIER * THRESHOLD_MULTIPLIER * THRESHOLD_MULTIPLIER *      \
     INITIAL_THRESHOLD)
#endif

/**
 * @brief Grow an owned buffer while reading an external value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires non-mapped I/O and a NULL or matching Ext allocation slot. Seeks
 * to offset, then reallocates and reads progressively (1 MiB, factor ten
 * growth on 64-bit hosts); 32-bit hosts request the full size. Updates
 * *pdest after each successful realloc. On allocation/read failure retains
 * the latest allocation and partial contents for the caller to release with
 * _TIFFfreeExt(); old addresses can already be invalidated. Does not
 * restore file position. Rejects a non-positive size before seeking or
 * reallocating. Allocation failure is diagnosed; seek/read errors
 * return codes without a direct helper diagnostic.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] offset Start offset in file bytes.
 * @param[in] size Requested byte count; non-positive values are rejected.
 * @param[in,out] pdest Non-NULL owner slot; caller retains responsibility
 * for the latest pointer on all exits.
 * @return TIFFReadDirEntryErrOk when all bytes read, ErrSizesan for a
 * non-positive size, ErrAlloc or ErrIo otherwise; no rollback.
 */
static enum TIFFReadDirEntryErr TIFFReadDirEntryDataAndRealloc(TIFF *tif,
                                                               uint64_t offset,
                                                               tmsize_t size,
                                                               void **pdest)
{
    static const char module[] = "TIFFReadDirEntryDataAndRealloc";
#if SIZEOF_SIZE_T == 8
    tmsize_t threshold = INITIAL_THRESHOLD;
#endif
    tmsize_t already_read = 0;

    assert(!isMapped(tif));
    if (size <= 0)
    {
        return (TIFFReadDirEntryErrSizesan);
    }

    if (!SeekOK(tif, offset))
    {
        return (TIFFReadDirEntryErrIo);
    }

    /* On 64 bit processes, read first a maximum of 1 MB, then 10 MB, etc */
    /* so as to avoid allocating too much memory in case the file is too */
    /* short. We could ask for the file size, but this might be */
    /* expensive with some I/O layers (think of reading a gzipped file) */
    /* Restrict to 64 bit processes, so as to avoid reallocs() */
    /* on 32 bit processes where virtual memory is scarce.  */
    while (already_read < size)
    {
        void *new_dest;
        tmsize_t bytes_read;
        tmsize_t to_read = size - already_read;
#if SIZEOF_SIZE_T == 8
        if (to_read >= threshold && threshold < MAX_THRESHOLD)
        {
            to_read = threshold;
            threshold *= THRESHOLD_MULTIPLIER;
        }
#endif

        new_dest =
            (uint8_t *)_TIFFreallocExt(tif, *pdest, already_read + to_read);
        if (new_dest == NULL)
        {
            TIFFErrorExtR(tif, module,
                          "%s: Failed to allocate memory for %s "
                          "(%" TIFF_SSIZE_FORMAT
                          " elements of %" TIFF_SSIZE_FORMAT " bytes each)",
                          tif->tif_name, "TIFFReadDirEntryArrayWithLimit",
                          (tmsize_t)1, already_read + to_read);
            return TIFFReadDirEntryErrAlloc;
        }
        *pdest = new_dest;

        bytes_read = TIFFReadFile(tif, (char *)*pdest + already_read, to_read);
        if (bytes_read < 0)
        {
            return TIFFReadDirEntryErrIo;
        }
        already_read += bytes_read;
        if (bytes_read != to_read)
        {
            return TIFFReadDirEntryErrIo;
        }
    }
    return TIFFReadDirEntryErrOk;
}

/* Caution: if raising that value, make sure int32 / uint32 overflows can't
 * occur elsewhere */
/**
 * @brief Limit source and converted tag arrays to INT32_MAX bytes.
 * @ingroup libtiff_private_ifd_reading
 */
#define MAX_SIZE_TAG_DATA 2147483647U

/**
 * @brief Fetch raw directory array bytes with checked size limits.
 * @ingroup libtiff_private_ifd_reading
 *
 * Copies bytes without element swapping/conversion, preserving the original
 * entry. Applies the MAX_SIZE_TAG_DATA ceiling to source and destination
 * element products and large-request/file-size checks. Uses inline bytes or
 * external I/O; may allocate progressively. Empty/unknown-width data succeeds
 * with *value NULL without setting count. Successful nonempty storage belongs
 * to the caller and must be freed with _TIFFfreeExt(tif,...); supply no prior
 * owned allocation. Temporary data is freed on detected read failure. May seek
 * and read when not memory-mapped. The oversized-request check warns and
 * allocation failures are diagnosed; other errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] count Non-NULL element-count slot; assigned before some later
 * failures, and not assigned on the zero/unknown-width success path.
 * @param[in] desttypesize Positive intended output element width used for
 * the size ceiling, not conversion.
 * @param[out] value Non-NULL empty owner slot; success supplies a new
 * matching Ext allocation or NULL; errors do not uniformly initialise it.
 * @param[in] maxcount Maximum elements to fetch; original count still
 * determines inline/external placement.
 * @return TIFFReadDirEntryErrOk for fetched or empty/unknown-width data,
 * otherwise a size/allocation/I/O code; output count is valid only for
 * nonempty success.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryArrayWithLimit(TIFF *tif, TIFFDirEntry *direntry,
                               uint32_t *count, uint32_t desttypesize,
                               void **value, uint64_t maxcount)
{
    int typesize;
    uint32_t datasize;
    void *data;
    uint64_t target_count64;
    int original_datasize_clamped;
    typesize = TIFFDataWidth((TIFFDataType)direntry->tdir_type);

    target_count64 =
        (direntry->tdir_count > maxcount) ? maxcount : direntry->tdir_count;

    if ((target_count64 == 0) || (typesize == 0))
    {
        *value = 0;
        return (TIFFReadDirEntryErrOk);
    }
    (void)desttypesize;

    /* We just want to know if the original tag size is more than 4 bytes
     * (classic TIFF) or 8 bytes (BigTIFF)
     */
    original_datasize_clamped =
        ((direntry->tdir_count > 10) ? 10 : (int)direntry->tdir_count) *
        typesize;

    /*
     * As a sanity check, make sure we have no more than a 2GB tag array
     * in either the current data type or the dest data type.  This also
     * avoids problems with overflow of tmsize_t on 32bit systems.
     */
    if ((uint64_t)(MAX_SIZE_TAG_DATA / (unsigned int)typesize) < target_count64)
    {
        return (TIFFReadDirEntryErrSizesan);
    }
    if ((uint64_t)(MAX_SIZE_TAG_DATA / desttypesize) < target_count64)
    {
        return (TIFFReadDirEntryErrSizesan);
    }

    *count = (uint32_t)target_count64;
    datasize = (*count) * (unsigned int)typesize;
    assert((tmsize_t)datasize > 0);

    if (datasize > 100 * 1024 * 1024)
    {
        /* Before allocating a huge amount of memory for corrupted files, check
         * if size of requested memory is not greater than file size.
         */
        const uint64_t filesize = TIFFGetFileSize(tif);
        if (datasize > filesize)
        {
            TIFFWarningExtR(tif, "TIFFReadDirEntryArrayWithLimit",
                            "Requested memory size for tag %d (0x%x) %" PRIu32
                            " is greater than filesize %" PRIu64
                            ". Memory not allocated, tag not read",
                            direntry->tdir_tag, direntry->tdir_tag, datasize,
                            filesize);
            return (TIFFReadDirEntryErrAlloc);
        }
    }

    if (isMapped(tif) && datasize > (uint64_t)tif->tif_size)
    {
        return TIFFReadDirEntryErrIo;
    }

    if (!isMapped(tif) && (((tif->tif_flags & TIFF_BIGTIFF) && datasize > 8) ||
                           (!(tif->tif_flags & TIFF_BIGTIFF) && datasize > 4)))
    {
        data = NULL;
    }
    else
    {
        data = _TIFFCheckMalloc(tif, *count, typesize, "ReadDirEntryArray");
        if (data == 0)
        {
            return (TIFFReadDirEntryErrAlloc);
        }
    }
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        /* Only the condition on original_datasize_clamped. The second
         * one is implied, but Coverity Scan cannot see it. */
        if (original_datasize_clamped <= 4 && datasize <= 4)
        {
            _TIFFmemcpy(data, &direntry->tdir_offset, datasize);
        }
        else
        {
            enum TIFFReadDirEntryErr err;
            uint32_t offset = direntry->tdir_offset.toff_long;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&offset);
            }
            if (isMapped(tif))
            {
                err = TIFFReadDirEntryData(tif, (uint64_t)offset,
                                           (tmsize_t)datasize, data);
            }
            else
            {
                err = TIFFReadDirEntryDataAndRealloc(tif, (uint64_t)offset,
                                                     (tmsize_t)datasize, &data);
            }
            if (err != TIFFReadDirEntryErrOk)
            {
                _TIFFfreeExt(tif, data);
                return (err);
            }
        }
    }
    else
    {
        /* See above comment for the Classic TIFF case */
        if (original_datasize_clamped <= 8 && datasize <= 8)
        {
            _TIFFmemcpy(data, &direntry->tdir_offset, datasize);
        }
        else
        {
            enum TIFFReadDirEntryErr err;
            uint64_t offset = direntry->tdir_offset.toff_long8;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&offset);
            }
            if (isMapped(tif))
            {
                err =
                    TIFFReadDirEntryData(tif, offset, (tmsize_t)datasize, data);
            }
            else
            {
                err = TIFFReadDirEntryDataAndRealloc(tif, offset,
                                                     (tmsize_t)datasize, &data);
            }
            if (err != TIFFReadDirEntryErrOk)
            {
                _TIFFfreeExt(tif, data);
                return (err);
            }
        }
    }
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Fetch raw directory array bytes with checked size limits.
 * @ingroup libtiff_private_ifd_reading
 *
 * Copies bytes without element swapping/conversion, preserving the original
 * entry. Applies the MAX_SIZE_TAG_DATA ceiling to source and destination
 * element products and large-request/file-size checks. Uses inline bytes or
 * external I/O; may allocate progressively. Empty/unknown-width data succeeds
 * with *value NULL without setting count. Successful nonempty storage belongs
 * to the caller and must be freed with _TIFFfreeExt(tif,...); supply no prior
 * owned allocation. Temporary data is freed on detected read failure. Delegates
 * to the limited variant with UINT64_MAX maximum. May seek and read when not
 * memory-mapped. The oversized-request check warns and allocation failures are
 * diagnosed; other errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] count Non-NULL element-count slot; assigned before some later
 * failures, and not assigned on the zero/unknown-width success path.
 * @param[in] desttypesize Positive intended output element width used for
 * the size ceiling, not conversion.
 * @param[out] value Non-NULL empty owner slot; success supplies a new
 * matching Ext allocation or NULL; errors do not uniformly initialise it.
 * @return TIFFReadDirEntryErrOk for fetched or empty/unknown-width data,
 * otherwise a size/allocation/I/O code; output count is valid only for
 * nonempty success.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryArray(TIFF *tif, TIFFDirEntry *direntry, uint32_t *count,
                      uint32_t desttypesize, void **value)
{
    return TIFFReadDirEntryArrayWithLimit(tif, direntry, count, desttypesize,
                                          value, ~((uint64_t)0));
}

/**
 * @brief Read a directory array as uint8_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_ASCII, TIFF_UNDEFINED, TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT,
 * TIFF_SSHORT, TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. Fetches the raw
 * elements with TIFFReadDirEntryArray() (inline bytes, or file data that may be
 * sought and read when not memory-mapped) and swaps them to host order.
 * TIFF_ASCII, TIFF_UNDEFINED and TIFF_BYTE are returned as fetched; TIFF_SBYTE
 * is range-checked in place. Wider types are converted into a new array. Any
 * element outside 0..UINT8_MAX fails with TIFFReadDirEntryErrRange. On success
 * *value receives a new allocation owned by the caller and released with
 * _TIFFfreeExt(); a zero count succeeds with *value NULL. An existing
 * allocation in *value is not freed. *value is set to NULL when the raw fetch
 * fails; type, allocation and range errors leave it unchanged. Temporary
 * buffers are freed on every error path. The oversized-request check and
 * allocation failures emit diagnostics; other errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryByteArray(TIFF *tif, TIFFDirEntry *direntry, uint8_t **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    uint8_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_ASCII:
        case TIFF_UNDEFINED:
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 1, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_ASCII:
        case TIFF_UNDEFINED:
        case TIFF_BYTE:
            *value = (uint8_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        case TIFF_SBYTE:
        {
            int8_t *m;
            uint32_t n;
            m = (int8_t *)origdata;
            for (n = 0; n < count; n++)
            {
                err = TIFFReadDirEntryCheckRangeByteSbyte(*m);
                if (err != TIFFReadDirEntryErrOk)
                {
                    _TIFFfreeExt(tif, origdata);
                    return (err);
                }
                m++;
            }
            *value = (uint8_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            break;
    }
    data = (uint8_t *)_TIFFmallocExt(tif, count);
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_SHORT:
        {
            uint16_t *ma;
            uint8_t *mb;
            uint32_t n;
            ma = (uint16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(ma);
                }
                err = TIFFReadDirEntryCheckRangeByteShort(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint8_t)(*ma++);
            }
        }
        break;
        case TIFF_SSHORT:
        {
            int16_t *ma;
            uint8_t *mb;
            uint32_t n;
            ma = (int16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeByteSshort(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint8_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG:
        {
            uint32_t *ma;
            uint8_t *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                err = TIFFReadDirEntryCheckRangeByteLong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint8_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG:
        {
            int32_t *ma;
            uint8_t *mb;
            uint32_t n;
            ma = (int32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeByteSlong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint8_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG8:
        {
            uint64_t *ma;
            uint8_t *mb;
            uint32_t n;
            ma = (uint64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(ma);
                }
                err = TIFFReadDirEntryCheckRangeByteLong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint8_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t *ma;
            uint8_t *mb;
            uint32_t n;
            ma = (int64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeByteSlong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint8_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    if (err != TIFFReadDirEntryErrOk)
    {
        _TIFFfreeExt(tif, data);
        return (err);
    }
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as int8_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_UNDEFINED, TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT,
 * TIFF_LONG, TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. Fetches the raw elements with
 * TIFFReadDirEntryArray() (inline bytes, or file data that may be sought and
 * read when not memory-mapped) and swaps them to host order. TIFF_SBYTE is
 * returned as fetched; TIFF_UNDEFINED and TIFF_BYTE are range-checked in place.
 * Wider types are converted into a new array. Any element outside
 * INT8_MIN..INT8_MAX fails with TIFFReadDirEntryErrRange. On success *value
 * receives a new allocation owned by the caller and released with
 * _TIFFfreeExt(); a zero count succeeds with *value NULL. An existing
 * allocation in *value is not freed. *value is set to NULL when the raw fetch
 * fails; type, allocation and range errors leave it unchanged. Temporary
 * buffers are freed on every error path. The oversized-request check and
 * allocation failures emit diagnostics; other errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySbyteArray(TIFF *tif, TIFFDirEntry *direntry, int8_t **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    int8_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_UNDEFINED:
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 1, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_UNDEFINED:
        case TIFF_BYTE:
        {
            uint8_t *m;
            uint32_t n;
            m = (uint8_t *)origdata;
            for (n = 0; n < count; n++)
            {
                err = TIFFReadDirEntryCheckRangeSbyteByte(*m);
                if (err != TIFFReadDirEntryErrOk)
                {
                    _TIFFfreeExt(tif, origdata);
                    return (err);
                }
                m++;
            }
            *value = (int8_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SBYTE:
            *value = (int8_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        default:
            break;
    }
    data = (int8_t *)_TIFFmallocExt(tif, count);
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_SHORT:
        {
            uint16_t *ma;
            int8_t *mb;
            uint32_t n;
            ma = (uint16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(ma);
                }
                err = TIFFReadDirEntryCheckRangeSbyteShort(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int8_t)(*ma++);
            }
        }
        break;
        case TIFF_SSHORT:
        {
            int16_t *ma;
            int8_t *mb;
            uint32_t n;
            ma = (int16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeSbyteSshort(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int8_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG:
        {
            uint32_t *ma;
            int8_t *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                err = TIFFReadDirEntryCheckRangeSbyteLong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int8_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG:
        {
            int32_t *ma;
            int8_t *mb;
            uint32_t n;
            ma = (int32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeSbyteSlong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int8_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG8:
        {
            uint64_t *ma;
            int8_t *mb;
            uint32_t n;
            ma = (uint64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(ma);
                }
                err = TIFFReadDirEntryCheckRangeSbyteLong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int8_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t *ma;
            int8_t *mb;
            uint32_t n;
            ma = (int64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeSbyteSlong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int8_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    if (err != TIFFReadDirEntryErrOk)
    {
        _TIFFfreeExt(tif, data);
        return (err);
    }
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as uint16_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT, TIFF_LONG,
 * TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. Fetches the raw elements with
 * TIFFReadDirEntryArray() (inline bytes, or file data that may be sought and
 * read when not memory-mapped) and swaps them to host order. TIFF_SHORT is
 * returned as fetched; TIFF_SSHORT is range-checked in place. Other types are
 * converted into a new array: TIFF_BYTE is widened, and any other element
 * outside 0..UINT16_MAX fails with TIFFReadDirEntryErrRange. On success *value
 * receives a new allocation owned by the caller and released with
 * _TIFFfreeExt(); a zero count succeeds with *value NULL. An existing
 * allocation in *value is not freed. *value is set to NULL when the raw fetch
 * fails; type, allocation and range errors leave it unchanged. Temporary
 * buffers are freed on every error path. The oversized-request check and
 * allocation failures emit diagnostics; other errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryShortArray(TIFF *tif, TIFFDirEntry *direntry, uint16_t **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    uint16_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 2, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_SHORT:
            *value = (uint16_t *)origdata;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfShort(*value, count);
            }
            return (TIFFReadDirEntryErrOk);
        case TIFF_SSHORT:
        {
            int16_t *m;
            uint32_t n;
            m = (int16_t *)origdata;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)m);
                }
                err = TIFFReadDirEntryCheckRangeShortSshort(*m);
                if (err != TIFFReadDirEntryErrOk)
                {
                    _TIFFfreeExt(tif, origdata);
                    return (err);
                }
                m++;
            }
            *value = (uint16_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            break;
    }
    data = (uint16_t *)_TIFFCheckMalloc(tif, count, sizeof(uint16_t),
                                        "TIFFReadDirEntryShortArray");
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t *ma;
            uint16_t *mb;
            uint32_t n;
            ma = (uint8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (uint16_t)(*ma++);
            }
        }
        break;
        case TIFF_SBYTE:
        {
            int8_t *ma;
            uint16_t *mb;
            uint32_t n;
            ma = (int8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                err = TIFFReadDirEntryCheckRangeShortSbyte(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
                *mb++ = (uint16_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG:
        {
            uint32_t *ma;
            uint16_t *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                err = TIFFReadDirEntryCheckRangeShortLong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint16_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG:
        {
            int32_t *ma;
            uint16_t *mb;
            uint32_t n;
            ma = (int32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeShortSlong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint16_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG8:
        {
            uint64_t *ma;
            uint16_t *mb;
            uint32_t n;
            ma = (uint64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(ma);
                }
                err = TIFFReadDirEntryCheckRangeShortLong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint16_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t *ma;
            uint16_t *mb;
            uint32_t n;
            ma = (int64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeShortSlong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint16_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    if (err != TIFFReadDirEntryErrOk)
    {
        _TIFFfreeExt(tif, data);
        return (err);
    }
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as int16_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT, TIFF_LONG,
 * TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. Fetches the raw elements with
 * TIFFReadDirEntryArray() (inline bytes, or file data that may be sought and
 * read when not memory-mapped) and swaps them to host order. TIFF_SSHORT is
 * returned as fetched; TIFF_SHORT is range-checked in place. Other types are
 * converted into a new array: TIFF_BYTE and TIFF_SBYTE are widened, and any
 * other element outside INT16_MIN..INT16_MAX fails with
 * TIFFReadDirEntryErrRange. On success *value receives a new allocation owned
 * by the caller and released with _TIFFfreeExt(); a zero count succeeds with
 * *value NULL. An existing allocation in *value is not freed. *value is set to
 * NULL when the raw fetch fails; type, allocation and range errors leave it
 * unchanged. Temporary buffers are freed on every error path. The
 * oversized-request check and allocation failures emit diagnostics; other
 * errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySshortArray(TIFF *tif, TIFFDirEntry *direntry, int16_t **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    int16_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 2, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_SHORT:
        {
            uint16_t *m;
            uint32_t n;
            m = (uint16_t *)origdata;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(m);
                }
                err = TIFFReadDirEntryCheckRangeSshortShort(*m);
                if (err != TIFFReadDirEntryErrOk)
                {
                    _TIFFfreeExt(tif, origdata);
                    return (err);
                }
                m++;
            }
            *value = (int16_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SSHORT:
            *value = (int16_t *)origdata;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfShort((uint16_t *)(*value), count);
            }
            return (TIFFReadDirEntryErrOk);
        default:
            break;
    }
    data = (int16_t *)_TIFFCheckMalloc(tif, count, sizeof(int16_t),
                                       "TIFFReadDirEntrySshortArray");
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t *ma;
            int16_t *mb;
            uint32_t n;
            ma = (uint8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (int16_t)(*ma++);
            }
        }
        break;
        case TIFF_SBYTE:
        {
            int8_t *ma;
            int16_t *mb;
            uint32_t n;
            ma = (int8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
                *mb++ = (int16_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG:
        {
            uint32_t *ma;
            int16_t *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                err = TIFFReadDirEntryCheckRangeSshortLong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int16_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG:
        {
            int32_t *ma;
            int16_t *mb;
            uint32_t n;
            ma = (int32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeSshortSlong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int16_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG8:
        {
            uint64_t *ma;
            int16_t *mb;
            uint32_t n;
            ma = (uint64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(ma);
                }
                err = TIFFReadDirEntryCheckRangeSshortLong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int16_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t *ma;
            int16_t *mb;
            uint32_t n;
            ma = (int64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeSshortSlong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int16_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    if (err != TIFFReadDirEntryErrOk)
    {
        _TIFFfreeExt(tif, data);
        return (err);
    }
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as uint32_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT, TIFF_LONG,
 * TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8, TIFF_IFD, TIFF_IFD8. Fetches the raw
 * elements with TIFFReadDirEntryArray() (inline bytes, or file data that may be
 * sought and read when not memory-mapped) and swaps them to host order.
 * TIFF_LONG and TIFF_IFD are returned as fetched; TIFF_SLONG is range-checked
 * in place. Other types are converted into a new array: TIFF_BYTE and
 * TIFF_SHORT are widened, and any other element outside 0..UINT32_MAX fails
 * with TIFFReadDirEntryErrRange. On success *value receives a new allocation
 * owned by the caller and released with _TIFFfreeExt(); a zero count succeeds
 * with *value NULL. An existing allocation in *value is not freed. *value is
 * set to NULL when the raw fetch fails; type, allocation and range errors leave
 * it unchanged. Temporary buffers are freed on every error path. The
 * oversized-request check and allocation failures emit diagnostics; other
 * errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLongArray(TIFF *tif, TIFFDirEntry *direntry, uint32_t **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    uint32_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
        case TIFF_IFD:
        case TIFF_IFD8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 4, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_LONG:
        case TIFF_IFD:
            *value = (uint32_t *)origdata;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong(*value, count);
            }
            return (TIFFReadDirEntryErrOk);
        case TIFF_SLONG:
        {
            int32_t *m;
            uint32_t n;
            m = (int32_t *)origdata;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)m);
                }
                err = TIFFReadDirEntryCheckRangeLongSlong(*m);
                if (err != TIFFReadDirEntryErrOk)
                {
                    _TIFFfreeExt(tif, origdata);
                    return (err);
                }
                m++;
            }
            *value = (uint32_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            break;
    }
    data = (uint32_t *)_TIFFCheckMalloc(tif, count, sizeof(uint32_t),
                                        "TIFFReadDirEntryLongArray");
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t *ma;
            uint32_t *mb;
            uint32_t n;
            ma = (uint8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (uint32_t)(*ma++);
            }
        }
        break;
        case TIFF_SBYTE:
        {
            int8_t *ma;
            uint32_t *mb;
            uint32_t n;
            ma = (int8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                err = TIFFReadDirEntryCheckRangeLongSbyte(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
                *mb++ = (uint32_t)(*ma++);
            }
        }
        break;
        case TIFF_SHORT:
        {
            uint16_t *ma;
            uint32_t *mb;
            uint32_t n;
            ma = (uint16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(ma);
                }
                *mb++ = (uint32_t)(*ma++);
            }
        }
        break;
        case TIFF_SSHORT:
        {
            int16_t *ma;
            uint32_t *mb;
            uint32_t n;
            ma = (int16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeLongSshort(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint32_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG8:
        case TIFF_IFD8:
        {
            uint64_t *ma;
            uint32_t *mb;
            uint32_t n;
            ma = (uint64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(ma);
                }
                err = TIFFReadDirEntryCheckRangeLongLong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint32_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t *ma;
            uint32_t *mb;
            uint32_t n;
            ma = (int64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeLongSlong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint32_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    if (err != TIFFReadDirEntryErrOk)
    {
        _TIFFfreeExt(tif, data);
        return (err);
    }
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as int32_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT, TIFF_LONG,
 * TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. Fetches the raw elements with
 * TIFFReadDirEntryArray() (inline bytes, or file data that may be sought and
 * read when not memory-mapped) and swaps them to host order. TIFF_SLONG is
 * returned as fetched; TIFF_LONG is range-checked in place. Other types are
 * converted into a new array: the 8- and 16-bit types are widened, and
 * TIFF_LONG8/TIFF_SLONG8 elements outside INT32_MIN..INT32_MAX fail with
 * TIFFReadDirEntryErrRange. On success *value receives a new allocation owned
 * by the caller and released with _TIFFfreeExt(); a zero count succeeds with
 * *value NULL. An existing allocation in *value is not freed. *value is set to
 * NULL when the raw fetch fails; type, allocation and range errors leave it
 * unchanged. Temporary buffers are freed on every error path. The
 * oversized-request check and allocation failures emit diagnostics; other
 * errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySlongArray(TIFF *tif, TIFFDirEntry *direntry, int32_t **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    int32_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 4, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_LONG:
        {
            uint32_t *m;
            uint32_t n;
            m = (uint32_t *)origdata;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(m);
                }
                err = TIFFReadDirEntryCheckRangeSlongLong(*m);
                if (err != TIFFReadDirEntryErrOk)
                {
                    _TIFFfreeExt(tif, origdata);
                    return (err);
                }
                m++;
            }
            *value = (int32_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG:
            *value = (int32_t *)origdata;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong((uint32_t *)(*value), count);
            }
            return (TIFFReadDirEntryErrOk);
        default:
            break;
    }
    data = (int32_t *)_TIFFCheckMalloc(tif, count, sizeof(int32_t),
                                       "TIFFReadDirEntrySlongArray");
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t *ma;
            int32_t *mb;
            uint32_t n;
            ma = (uint8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (int32_t)(*ma++);
            }
        }
        break;
        case TIFF_SBYTE:
        {
            int8_t *ma;
            int32_t *mb;
            uint32_t n;
            ma = (int8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
                *mb++ = (int32_t)(*ma++);
            }
        }
        break;
        case TIFF_SHORT:
        {
            uint16_t *ma;
            int32_t *mb;
            uint32_t n;
            ma = (uint16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(ma);
                }
                *mb++ = (int32_t)(*ma++);
            }
        }
        break;
        case TIFF_SSHORT:
        {
            int16_t *ma;
            int32_t *mb;
            uint32_t n;
            ma = (int16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)ma);
                }
                *mb++ = (int32_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG8:
        {
            uint64_t *ma;
            int32_t *mb;
            uint32_t n;
            ma = (uint64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(ma);
                }
                err = TIFFReadDirEntryCheckRangeSlongLong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int32_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t *ma;
            int32_t *mb;
            uint32_t n;
            ma = (int64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeSlongSlong8(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (int32_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    if (err != TIFFReadDirEntryErrOk)
    {
        _TIFFfreeExt(tif, data);
        return (err);
    }
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as uint64_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT, TIFF_LONG,
 * TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8, TIFF_IFD, TIFF_IFD8. Reads at most
 * maxcount elements. Fetches the raw elements with
 * TIFFReadDirEntryArrayWithLimit() (inline bytes, or file data that may be
 * sought and read when not memory-mapped) and swaps them to host order.
 * TIFF_LONG8 and TIFF_IFD8 are returned as fetched; TIFF_SLONG8 is
 * range-checked in place. Other types are converted into a new array: the
 * unsigned types are widened, and a negative signed element fails with
 * TIFFReadDirEntryErrRange. On success *value receives a new allocation owned
 * by the caller and released with _TIFFfreeExt(); a zero count succeeds with
 * *value NULL. An existing allocation in *value is not freed. *value is set to
 * NULL when the raw fetch fails; type, allocation and range errors leave it
 * unchanged. Temporary buffers are freed on every error path. The
 * oversized-request check and allocation failures emit diagnostics; other
 * errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @param[in] maxcount Maximum elements to read/convert; preserves
 * inline-versus-external placement from the original count.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLong8ArrayWithLimit(TIFF *tif, TIFFDirEntry *direntry,
                                    uint64_t **value, uint64_t maxcount)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    uint64_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
        case TIFF_IFD:
        case TIFF_IFD8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArrayWithLimit(tif, direntry, &count, 8, &origdata,
                                         maxcount);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_LONG8:
        case TIFF_IFD8:
            *value = (uint64_t *)origdata;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong8(*value, count);
            }
            return (TIFFReadDirEntryErrOk);
        case TIFF_SLONG8:
        {
            int64_t *m;
            uint32_t n;
            m = (int64_t *)origdata;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)m);
                }
                err = TIFFReadDirEntryCheckRangeLong8Slong8(*m);
                if (err != TIFFReadDirEntryErrOk)
                {
                    _TIFFfreeExt(tif, origdata);
                    return (err);
                }
                m++;
            }
            *value = (uint64_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        }
        default:
            break;
    }
    data = (uint64_t *)_TIFFCheckMalloc(tif, count, sizeof(uint64_t),
                                        "TIFFReadDirEntryLong8ArrayWithLimit");
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t *ma;
            uint64_t *mb;
            uint32_t n;
            ma = (uint8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (uint64_t)(*ma++);
            }
        }
        break;
        case TIFF_SBYTE:
        {
            int8_t *ma;
            uint64_t *mb;
            uint32_t n;
            ma = (int8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                err = TIFFReadDirEntryCheckRangeLong8Sbyte(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
                *mb++ = (uint64_t)(*ma++);
            }
        }
        break;
        case TIFF_SHORT:
        {
            uint16_t *ma;
            uint64_t *mb;
            uint32_t n;
            ma = (uint16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(ma);
                }
                *mb++ = (uint64_t)(*ma++);
            }
        }
        break;
        case TIFF_SSHORT:
        {
            int16_t *ma;
            uint64_t *mb;
            uint32_t n;
            ma = (int16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeLong8Sshort(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint64_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG:
        case TIFF_IFD:
        {
            uint32_t *ma;
            uint64_t *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                *mb++ = (uint64_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG:
        {
            int32_t *ma;
            uint64_t *mb;
            uint32_t n;
            ma = (int32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)ma);
                }
                err = TIFFReadDirEntryCheckRangeLong8Slong(*ma);
                if (err != TIFFReadDirEntryErrOk)
                {
                    break;
                }
                *mb++ = (uint64_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    if (err != TIFFReadDirEntryErrOk)
    {
        _TIFFfreeExt(tif, data);
        return (err);
    }
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as uint64_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Calls TIFFReadDirEntryLong8ArrayWithLimit() with no element limit; see that
 * function for the accepted types, conversions, range errors and error-path
 * state of *value. On success *value receives a new allocation owned by the
 * caller and released with _TIFFfreeExt(); a zero count succeeds with *value
 * NULL.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryLong8Array(TIFF *tif, TIFFDirEntry *direntry, uint64_t **value)
{
    return TIFFReadDirEntryLong8ArrayWithLimit(tif, direntry, value,
                                               ~((uint64_t)0));
}

/**
 * @brief Read a directory array as int64_t elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT, TIFF_LONG,
 * TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8. Fetches the raw elements with
 * TIFFReadDirEntryArray() (inline bytes, or file data that may be sought and
 * read when not memory-mapped) and swaps them to host order. TIFF_SLONG8 is
 * returned as fetched; TIFF_LONG8 is range-checked in place and an element
 * above INT64_MAX fails with TIFFReadDirEntryErrRange. The 8- to 32-bit types
 * are widened into a new array without checks. On success *value receives a new
 * allocation owned by the caller and released with _TIFFfreeExt(); a zero count
 * succeeds with *value NULL. An existing allocation in *value is not freed.
 * *value is set to NULL when the raw fetch fails; type, allocation and range
 * errors leave it unchanged. Temporary buffers are freed on every error path.
 * The oversized-request check and allocation failures emit diagnostics; other
 * errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * range, size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntrySlong8Array(TIFF *tif, TIFFDirEntry *direntry, int64_t **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    int64_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 8, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_LONG8:
        {
            uint64_t *m;
            uint32_t n;
            m = (uint64_t *)origdata;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(m);
                }
                err = TIFFReadDirEntryCheckRangeSlong8Long8(*m);
                if (err != TIFFReadDirEntryErrOk)
                {
                    _TIFFfreeExt(tif, origdata);
                    return (err);
                }
                m++;
            }
            *value = (int64_t *)origdata;
            return (TIFFReadDirEntryErrOk);
        }
        case TIFF_SLONG8:
            *value = (int64_t *)origdata;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong8((uint64_t *)(*value), count);
            }
            return (TIFFReadDirEntryErrOk);
        default:
            break;
    }
    data = (int64_t *)_TIFFCheckMalloc(tif, count, sizeof(int64_t),
                                       "TIFFReadDirEntrySlong8Array");
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t *ma;
            int64_t *mb;
            uint32_t n;
            ma = (uint8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (int64_t)(*ma++);
            }
        }
        break;
        case TIFF_SBYTE:
        {
            int8_t *ma;
            int64_t *mb;
            uint32_t n;
            ma = (int8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                /* NOLINTNEXTLINE(bugprone-signed-char-misuse): SBYTE value */
                *mb++ = (int64_t)(*ma++);
            }
        }
        break;
        case TIFF_SHORT:
        {
            uint16_t *ma;
            int64_t *mb;
            uint32_t n;
            ma = (uint16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(ma);
                }
                *mb++ = (int64_t)(*ma++);
            }
        }
        break;
        case TIFF_SSHORT:
        {
            int16_t *ma;
            int64_t *mb;
            uint32_t n;
            ma = (int16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)ma);
                }
                *mb++ = (int64_t)(*ma++);
            }
        }
        break;
        case TIFF_LONG:
        {
            uint32_t *ma;
            int64_t *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                *mb++ = (int64_t)(*ma++);
            }
        }
        break;
        case TIFF_SLONG:
        {
            int32_t *ma;
            int64_t *mb;
            uint32_t n;
            ma = (int32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)ma);
                }
                *mb++ = (int64_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as float elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT, TIFF_LONG,
 * TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8, TIFF_RATIONAL, TIFF_SRATIONAL,
 * TIFF_FLOAT, TIFF_DOUBLE. Fetches the raw elements with
 * TIFFReadDirEntryArray() (inline bytes, or file data that may be sought and
 * read when not memory-mapped) and swaps them to host order. TIFF_FLOAT is
 * returned as fetched. Other types are converted into a new array with C casts,
 * which may lose precision. Rationals are divided in float precision; a zero
 * denominator gives zero, and SRATIONAL uses a signed numerator over an
 * unsigned denominator. No range errors are returned. On success *value
 * receives a new allocation owned by the caller and released with
 * _TIFFfreeExt(); a zero count succeeds with *value NULL. An existing
 * allocation in *value is not freed. *value is set to NULL when the raw fetch
 * fails; type and allocation errors leave it unchanged. Temporary
 * buffers are freed on every error path. The oversized-request check and
 * allocation failures emit diagnostics; other errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * size, allocation, or I/O error; only success transfers ownership.
 * @note DOUBLE array input is clamped to +/-FLT_MAX before conversion (NaN
 * passes through). The scalar float reader TIFFReadDirEntryFloat() instead
 * rejects out-of-range DOUBLE values with TIFFReadDirEntryErrRange.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryFloatArray(TIFF *tif, TIFFDirEntry *direntry, float **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    float *data;
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
        case TIFF_RATIONAL:
        case TIFF_SRATIONAL:
        case TIFF_FLOAT:
        case TIFF_DOUBLE:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 4, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_FLOAT:
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong((uint32_t *)origdata, count);
            }
            TIFFCvtIEEEFloatToNative(tif, count, (float *)origdata);
            *value = (float *)origdata;
            return (TIFFReadDirEntryErrOk);
        default:
            break;
    }
    data = (float *)_TIFFCheckMalloc(tif, count, sizeof(float),
                                     "TIFFReadDirEntryFloatArray");
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t *ma;
            float *mb;
            uint32_t n;
            ma = (uint8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (float)(*ma++);
            }
        }
        break;
        case TIFF_SBYTE:
        {
            int8_t *ma;
            float *mb;
            uint32_t n;
            ma = (int8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (float)(*ma++);
            }
        }
        break;
        case TIFF_SHORT:
        {
            uint16_t *ma;
            float *mb;
            uint32_t n;
            ma = (uint16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(ma);
                }
                *mb++ = (float)(*ma++);
            }
        }
        break;
        case TIFF_SSHORT:
        {
            int16_t *ma;
            float *mb;
            uint32_t n;
            ma = (int16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)ma);
                }
                *mb++ = (float)(*ma++);
            }
        }
        break;
        case TIFF_LONG:
        {
            uint32_t *ma;
            float *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                *mb++ = (float)(*ma++);
            }
        }
        break;
        case TIFF_SLONG:
        {
            int32_t *ma;
            float *mb;
            uint32_t n;
            ma = (int32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)ma);
                }
                *mb++ = (float)(*ma++);
            }
        }
        break;
        case TIFF_LONG8:
        {
            uint64_t *ma;
            float *mb;
            uint32_t n;
            ma = (uint64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(ma);
                }
                *mb++ = (float)(*ma++);
            }
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t *ma;
            float *mb;
            uint32_t n;
            ma = (int64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)ma);
                }
                *mb++ = (float)(*ma++);
            }
        }
        break;
        case TIFF_RATIONAL:
        {
            uint32_t *ma;
            uint32_t maa;
            uint32_t mab;
            float *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                maa = *ma++;
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                mab = *ma++;
                if (mab == 0)
                {
                    *mb++ = 0.0f;
                }
                else
                {
                    *mb++ = (float)maa / (float)mab;
                }
            }
        }
        break;
        case TIFF_SRATIONAL:
        {
            uint32_t *ma;
            int32_t maa;
            int32_t mab;
            float *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                maa = *(int32_t *)ma;
                ma++;
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                mab = *(int32_t *)ma;
                ma++;
                if (mab == 0)
                {
                    *mb++ = 0.0f;
                }
                else
                {
                    *mb++ = (float)maa / (float)mab;
                }
            }
        }
        break;
        case TIFF_DOUBLE:
        {
            double *ma;
            float *mb;
            uint32_t n;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong8((uint64_t *)origdata, count);
            }
            TIFFCvtIEEEDoubleToNative(tif, count, (double *)origdata);
            ma = (double *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                double val = *ma++;
                if (val > (double)FLT_MAX)
                {
                    val = (double)FLT_MAX;
                }
                else if (val < -(double)FLT_MAX)
                {
                    val = -(double)FLT_MAX;
                }
                *mb++ = (float)val;
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as double elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_BYTE, TIFF_SBYTE, TIFF_SHORT, TIFF_SSHORT, TIFF_LONG,
 * TIFF_SLONG, TIFF_LONG8, TIFF_SLONG8, TIFF_RATIONAL, TIFF_SRATIONAL,
 * TIFF_FLOAT, TIFF_DOUBLE. Fetches the raw elements with
 * TIFFReadDirEntryArray() (inline bytes, or file data that may be sought and
 * read when not memory-mapped) and swaps them to host order. TIFF_DOUBLE is
 * returned as fetched. Other types are converted into a new array with C casts;
 * only TIFF_LONG8/TIFF_SLONG8 magnitudes above 2^53 can lose precision.
 * Rationals are divided in double precision; a zero denominator gives zero, and
 * SRATIONAL uses a signed numerator over an unsigned denominator. No range
 * errors are returned. On success *value receives a new allocation owned by the
 * caller and released with _TIFFfreeExt(); a zero count succeeds with *value
 * NULL. An existing allocation in *value is not freed. *value is set to NULL
 * when the raw fetch fails; type and allocation errors leave it
 * unchanged. Temporary buffers are freed on every error path. The
 * oversized-request check and allocation failures emit diagnostics; other
 * errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryDoubleArray(TIFF *tif, TIFFDirEntry *direntry, double **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    double *data;
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        case TIFF_SBYTE:
        case TIFF_SHORT:
        case TIFF_SSHORT:
        case TIFF_LONG:
        case TIFF_SLONG:
        case TIFF_LONG8:
        case TIFF_SLONG8:
        case TIFF_RATIONAL:
        case TIFF_SRATIONAL:
        case TIFF_FLOAT:
        case TIFF_DOUBLE:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 8, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_DOUBLE:
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong8((uint64_t *)origdata, count);
            }
            TIFFCvtIEEEDoubleToNative(tif, count, (double *)origdata);
            *value = (double *)origdata;
            return (TIFFReadDirEntryErrOk);
        default:
            break;
    }
    data = (double *)_TIFFmallocExt(tif,
                                    (tmsize_t)count * (tmsize_t)sizeof(double));
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_BYTE:
        {
            uint8_t *ma;
            double *mb;
            uint32_t n;
            ma = (uint8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (double)(*ma++);
            }
        }
        break;
        case TIFF_SBYTE:
        {
            int8_t *ma;
            double *mb;
            uint32_t n;
            ma = (int8_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (double)(*ma++);
            }
        }
        break;
        case TIFF_SHORT:
        {
            uint16_t *ma;
            double *mb;
            uint32_t n;
            ma = (uint16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(ma);
                }
                *mb++ = (double)(*ma++);
            }
        }
        break;
        case TIFF_SSHORT:
        {
            int16_t *ma;
            double *mb;
            uint32_t n;
            ma = (int16_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort((uint16_t *)ma);
                }
                *mb++ = (double)(*ma++);
            }
        }
        break;
        case TIFF_LONG:
        {
            uint32_t *ma;
            double *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                *mb++ = (double)(*ma++);
            }
        }
        break;
        case TIFF_SLONG:
        {
            int32_t *ma;
            double *mb;
            uint32_t n;
            ma = (int32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong((uint32_t *)ma);
                }
                *mb++ = (double)(*ma++);
            }
        }
        break;
        case TIFF_LONG8:
        {
            uint64_t *ma;
            double *mb;
            uint32_t n;
            ma = (uint64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(ma);
                }
                *mb++ = (double)(*ma++);
            }
        }
        break;
        case TIFF_SLONG8:
        {
            int64_t *ma;
            double *mb;
            uint32_t n;
            ma = (int64_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8((uint64_t *)ma);
                }
                *mb++ = (double)(*ma++);
            }
        }
        break;
        case TIFF_RATIONAL:
        {
            uint32_t *ma;
            uint32_t maa;
            uint32_t mab;
            double *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                maa = *ma++;
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                mab = *ma++;
                if (mab == 0)
                {
                    *mb++ = 0.0;
                }
                else
                {
                    *mb++ = (double)maa / (double)mab;
                }
            }
        }
        break;
        case TIFF_SRATIONAL:
        {
            uint32_t *ma;
            int32_t maa;
            int32_t mab;
            double *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                maa = *(int32_t *)ma;
                ma++;
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                mab = *(int32_t *)ma;
                ma++;
                if (mab == 0)
                {
                    *mb++ = 0.0;
                }
                else
                {
                    *mb++ = (double)maa / (double)mab;
                }
            }
        }
        break;
        case TIFF_FLOAT:
        {
            float *ma;
            double *mb;
            uint32_t n;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong((uint32_t *)origdata, count);
            }
            TIFFCvtIEEEFloatToNative(tif, count, (float *)origdata);
            ma = (float *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                *mb++ = (double)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a directory array as uint64_t directory offset elements.
 * @ingroup libtiff_private_ifd_reading
 *
 * Accepts TIFF_LONG, TIFF_LONG8, TIFF_IFD, TIFF_IFD8. Fetches the raw elements
 * with TIFFReadDirEntryArray() (inline bytes, or file data that may be sought
 * and read when not memory-mapped) and swaps them to host order. TIFF_LONG8 and
 * TIFF_IFD8 are returned as fetched; TIFF_LONG and TIFF_IFD are widened into a
 * new array. No range checks apply. On success *value receives a new allocation
 * owned by the caller and released with _TIFFfreeExt(); a zero count succeeds
 * with *value NULL. An existing allocation in *value is not freed. *value is
 * set to NULL when the raw fetch fails; type and allocation errors leave it
 * unchanged. Temporary buffers are freed on every error path. The
 * oversized-request check and allocation failures emit diagnostics; other
 * errors are only returned.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL empty owner slot for the new element array;
 * valid only on success.
 * @return TIFFReadDirEntryErrOk for a converted/empty array, or a type,
 * size, allocation, or I/O error; only success transfers ownership.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryIfd8Array(TIFF *tif, TIFFDirEntry *direntry, uint64_t **value)
{
    enum TIFFReadDirEntryErr err;
    uint32_t count;
    void *origdata;
    uint64_t *data;
    switch (direntry->tdir_type)
    {
        case TIFF_LONG:
        case TIFF_LONG8:
        case TIFF_IFD:
        case TIFF_IFD8:
            break;
        default:
            return (TIFFReadDirEntryErrType);
    }
    err = TIFFReadDirEntryArray(tif, direntry, &count, 8, &origdata);
    if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
    {
        *value = 0;
        return (err);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_LONG8:
        case TIFF_IFD8:
            *value = (uint64_t *)origdata;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabArrayOfLong8(*value, count);
            }
            return (TIFFReadDirEntryErrOk);
        default:
            break;
    }
    data = (uint64_t *)_TIFFCheckMalloc(tif, count, sizeof(uint64_t),
                                        "TIFFReadDirEntryIfd8Array");
    if (data == 0)
    {
        _TIFFfreeExt(tif, origdata);
        return (TIFFReadDirEntryErrAlloc);
    }
    switch (direntry->tdir_type)
    {
        case TIFF_LONG:
        case TIFF_IFD:
        {
            uint32_t *ma;
            uint64_t *mb;
            uint32_t n;
            ma = (uint32_t *)origdata;
            mb = data;
            for (n = 0; n < count; n++)
            {
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(ma);
                }
                *mb++ = (uint64_t)(*ma++);
            }
        }
        break;
        default:
            break;
    }
    _TIFFfreeExt(tif, origdata);
    *value = data;
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Reduce equal per-sample short values to one scalar.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires positive SamplesPerPixel. Converts an allocated short array,
 * compares the expected present values, and frees it. Zero count fails;
 * short nonzero count warns and assumes missing values equal the first;
 * extra count warns and is ignored after conversion. Writes the first value
 * before discovering later differences, so failure need not preserve
 * output. May read external data and change client I/O position;
 * allocations/limits or callbacks can emit diagnostics, but conversion
 * failures normally return an error code for the caller to report. No input
 * ownership transfers. Use outputs only on the documented success path;
 * failure does not generally preserve them.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL scalar slot; valid only after successful
 * nonempty conversion/equality check.
 * @return TIFFReadDirEntryErrOk on accepted uniform values, ErrPsdif for
 * differing samples, or a count/conversion/load error.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryPersampleShort(TIFF *tif, TIFFDirEntry *direntry,
                               uint16_t *value)
{
    enum TIFFReadDirEntryErr err;
    uint16_t *m;
    uint16_t *na;
    uint16_t nb;
    if (direntry->tdir_count != (uint64_t)tif->tif_dir.td_samplesperpixel)
    {
        const TIFFField *fip = TIFFFieldWithTag(tif, direntry->tdir_tag);
        if (direntry->tdir_count == 0)
        {
            return TIFFReadDirEntryErrCount;
        }
        else if (direntry->tdir_count <
                 (uint64_t)tif->tif_dir.td_samplesperpixel)
        {
            TIFFWarningExtR(
                tif, "TIFFReadDirEntryPersampleShort",
                "Tag %s entry count is %" PRIu64
                " , whereas it should be SamplesPerPixel=%d. Assuming that "
                "missing entries are all at the value of the first one",
                fip ? fip->field_name : "unknown tagname", direntry->tdir_count,
                tif->tif_dir.td_samplesperpixel);
        }
        else
        {
            TIFFWarningExtR(tif, "TIFFReadDirEntryPersampleShort",
                            "Tag %s entry count is %" PRIu64
                            " , whereas it should be SamplesPerPixel=%d. "
                            "Ignoring extra entries",
                            fip ? fip->field_name : "unknown tagname",
                            direntry->tdir_count,
                            tif->tif_dir.td_samplesperpixel);
        }
    }
    err = TIFFReadDirEntryShortArray(tif, direntry, &m);
    if (err != TIFFReadDirEntryErrOk || m == NULL)
    {
        return (err);
    }
    na = m;
    nb = tif->tif_dir.td_samplesperpixel;
    if (direntry->tdir_count < nb)
    {
        nb = (uint16_t)direntry->tdir_count;
    }
    *value = *na++;
    nb--;
    while (nb > 0)
    {
        if (*na++ != *value)
        {
            err = TIFFReadDirEntryErrPsdif;
            break;
        }
        nb--;
    }
    _TIFFfreeExt(tif, m);
    return (err);
}

/**
 * @brief Read a prevalidated uint8_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count/type and inline
 * storage. Copies the first inline entry byte; no byte swapping applies.
 * Performs no allocation, I/O, diagnostics, range validation, or ownership
 * transfer. The Checked name denotes caller-established preconditions.
 *
 * @param[in] tif Unused.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 */
static void TIFFReadDirEntryCheckedByte(TIFF *tif, TIFFDirEntry *direntry,
                                        uint8_t *value)
{
    (void)tif;
    *value = *(uint8_t *)(&direntry->tdir_offset);
}

/**
 * @brief Read a prevalidated int8_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count/type and inline
 * storage. Copies the first inline entry byte; no byte swapping applies.
 * Performs no allocation, I/O, diagnostics, range validation, or ownership
 * transfer. The Checked name denotes caller-established preconditions.
 *
 * @param[in] tif Unused.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 */
static void TIFFReadDirEntryCheckedSbyte(TIFF *tif, TIFFDirEntry *direntry,
                                         int8_t *value)
{
    (void)tif;
    *value = *(int8_t *)(&direntry->tdir_offset);
}

/**
 * @brief Read a prevalidated uint16_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count/type and inline
 * storage. Copies the leading inline entry bytes and byte-swaps the result
 * when TIFF_SWAB is set. Performs no allocation, I/O, diagnostics, range
 * validation, or ownership transfer. The Checked name denotes
 * caller-established preconditions.
 *
 * @param[in] tif Non-NULL handle; only TIFF_SWAB in tif_flags is read.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 */
static void TIFFReadDirEntryCheckedShort(TIFF *tif, TIFFDirEntry *direntry,
                                         uint16_t *value)
{
    *value = direntry->tdir_offset.toff_short;
    /* *value=*(uint16_t*)(&direntry->tdir_offset); */
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabShort(value);
    }
}

/**
 * @brief Read a prevalidated int16_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count/type and inline
 * storage. Copies the leading inline entry bytes and byte-swaps the result
 * when TIFF_SWAB is set. Performs no allocation, I/O, diagnostics, range
 * validation, or ownership transfer. The Checked name denotes
 * caller-established preconditions.
 *
 * @param[in] tif Non-NULL handle; only TIFF_SWAB in tif_flags is read.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 */
static void TIFFReadDirEntryCheckedSshort(TIFF *tif, TIFFDirEntry *direntry,
                                          int16_t *value)
{
    memcpy(value, &direntry->tdir_offset, sizeof(*value));
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabShort((uint16_t *)value);
    }
}

/**
 * @brief Read a prevalidated uint32_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count/type and inline
 * storage. Copies the leading inline entry bytes and byte-swaps the result
 * when TIFF_SWAB is set. Performs no allocation, I/O, diagnostics, range
 * validation, or ownership transfer. The Checked name denotes
 * caller-established preconditions.
 *
 * @param[in] tif Non-NULL handle; only TIFF_SWAB in tif_flags is read.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 */
static void TIFFReadDirEntryCheckedLong(TIFF *tif, TIFFDirEntry *direntry,
                                        uint32_t *value)
{
    memcpy(value, &direntry->tdir_offset, sizeof(*value));
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabLong(value);
    }
}

/**
 * @brief Read a prevalidated int32_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count/type and inline
 * storage. Copies the leading inline entry bytes and byte-swaps the result
 * when TIFF_SWAB is set. Performs no allocation, I/O, diagnostics, range
 * validation, or ownership transfer. The Checked name denotes
 * caller-established preconditions.
 *
 * @param[in] tif Non-NULL handle; only TIFF_SWAB in tif_flags is read.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 */
static void TIFFReadDirEntryCheckedSlong(TIFF *tif, TIFFDirEntry *direntry,
                                         int32_t *value)
{
    memcpy(value, &direntry->tdir_offset, sizeof(*value));
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabLong((uint32_t *)value);
    }
}

/**
 * @brief Read a prevalidated uint64_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count and type. In BigTIFF
 * copies the eight inline entry bytes; in classic TIFF reads eight bytes from
 * the file at the entry offset with TIFFReadDirEntryData() (seeking unless
 * memory-mapped). Byte-swaps when TIFF_SWAB is set. Performs no allocation,
 * range validation, diagnostics, or ownership transfer. A classic TIFF read
 * failure can leave the output partially written; use it only on success.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 * @return TIFFReadDirEntryErrOk on success, otherwise an I/O error; use
 * output only on success.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedLong8(TIFF *tif, TIFFDirEntry *direntry, uint64_t *value)
{
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        enum TIFFReadDirEntryErr err;
        uint32_t offset = direntry->tdir_offset.toff_long;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&offset);
        }
        err = TIFFReadDirEntryData(tif, offset, 8, value);
        if (err != TIFFReadDirEntryErrOk)
        {
            return (err);
        }
    }
    else
    {
        *value = direntry->tdir_offset.toff_long8;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabLong8(value);
    }
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a prevalidated int64_t value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count and type. In BigTIFF
 * copies the eight inline entry bytes; in classic TIFF reads eight bytes from
 * the file at the entry offset with TIFFReadDirEntryData() (seeking unless
 * memory-mapped). Byte-swaps when TIFF_SWAB is set. Performs no allocation,
 * range validation, diagnostics, or ownership transfer. A classic TIFF read
 * failure can leave the output partially written; use it only on success.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 * @return TIFFReadDirEntryErrOk on success, otherwise an I/O error; use
 * output only on success.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedSlong8(TIFF *tif, TIFFDirEntry *direntry, int64_t *value)
{
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        enum TIFFReadDirEntryErr err;
        uint32_t offset = direntry->tdir_offset.toff_long;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&offset);
        }
        err = TIFFReadDirEntryData(tif, offset, 8, value);
        if (err != TIFFReadDirEntryErrOk)
        {
            return (err);
        }
    }
    else
    {
        memcpy(value, &direntry->tdir_offset, sizeof(*value));
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabLong8((uint64_t *)value);
    }
    return (TIFFReadDirEntryErrOk);
}

enum TIFFReadDirEntryErr
_TIFFReadDirEntryCheckedRational(TIFF *tif, TIFFDirEntry *direntry,
                                 double *value)
{
    UInt64Aligned_t m;

    assert(sizeof(double) == 8);
    assert(sizeof(uint64_t) == 8);
    assert(sizeof(uint32_t) == 4);
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        enum TIFFReadDirEntryErr err;
        uint32_t offset = direntry->tdir_offset.toff_long;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&offset);
        }
        err = TIFFReadDirEntryData(tif, offset, 8, m.i);
        if (err != TIFFReadDirEntryErrOk)
        {
            return (err);
        }
    }
    else
    {
        m.l = direntry->tdir_offset.toff_long8;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong(m.i, 2);
    }
    /* Not completely sure what we should do when m.i[1]==0, but some */
    /* sanitizers do not like division by 0.0: */
    /* http://bugzilla.maptools.org/show_bug.cgi?id=2644 */
    if (m.i[0] == 0 || m.i[1] == 0)
    {
        *value = 0.0;
    }
    else
    {
        *value = (double)m.i[0] / (double)m.i[1];
    }
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Read a prevalidated srational value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count and type. In BigTIFF
 * copies the eight inline entry bytes; in classic TIFF reads eight bytes from
 * the file at the entry offset with TIFFReadDirEntryData() (seeking unless
 * memory-mapped). Byte-swaps when TIFF_SWAB is set. Performs no allocation,
 * range validation, diagnostics, or ownership transfer. Divides the signed
 * 32-bit numerator by the unsigned denominator in double precision; a zero
 * numerator or denominator gives zero. The output is written only on success.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 * @return TIFFReadDirEntryErrOk on success, otherwise an I/O error; use
 * output only on success.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedSrational(TIFF *tif, TIFFDirEntry *direntry,
                                 double *value)
{
    UInt64Aligned_t m;
    assert(sizeof(double) == 8);
    assert(sizeof(uint64_t) == 8);
    assert(sizeof(int32_t) == 4);
    assert(sizeof(uint32_t) == 4);
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        enum TIFFReadDirEntryErr err;
        uint32_t offset = direntry->tdir_offset.toff_long;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&offset);
        }
        err = TIFFReadDirEntryData(tif, offset, 8, m.i);
        if (err != TIFFReadDirEntryErrOk)
        {
            return (err);
        }
    }
    else
    {
        m.l = direntry->tdir_offset.toff_long8;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong(m.i, 2);
    }
    /* Not completely sure what we should do when m.i[1]==0, but some */
    /* sanitizers do not like division by 0.0: */
    /* http://bugzilla.maptools.org/show_bug.cgi?id=2644 */
    if ((int32_t)m.i[0] == 0 || m.i[1] == 0)
    {
        *value = 0.0;
    }
    else
    {
        *value = (double)((int32_t)m.i[0]) / (double)((int32_t)m.i[1]);
    }
    return (TIFFReadDirEntryErrOk);
}

/* Only used for TIFFTAG_EP_BATTERYLEVEL, disabled until #633. */
/* NOLINTNEXTLINE(readability-avoid-unconditional-preprocessor-if) */
#if 0
/**
 * @brief Read raw rational components.
 * @ingroup libtiff_private_ifd_reading
 *
 * Disabled experimental implementation under literal `#if 0`; not compiled or
 * extracted by the normal reference. Checks count one and rational type,
 * then copies raw numerator/denominator bits without division, including
 * zero denominators and signed encodings. Classic TIFF reads external data;
 * BigTIFF uses inline bytes. No allocation/ownership transfer; I/O can
 * change position. Outputs are valid only on success.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 * @return TIFFReadDirEntryErrOk on success, otherwise an I/O error, count
 * error, or type error.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedRationalDirect(TIFF *tif, TIFFDirEntry *direntry,
                                      TIFFRational *value)
{ /*--: SetGetRATIONAL_directly:_CustomTag: Read rational (and signed rationals)
     directly --*/
    UInt64Aligned_t m;

    assert(sizeof(double) == 8);
    assert(sizeof(uint64_t) == 8);
    assert(sizeof(uint32_t) == 4);

    if (direntry->tdir_count != 1)
        return (TIFFReadDirEntryErrCount);

    if (direntry->tdir_type != TIFF_RATIONAL &&
        direntry->tdir_type != TIFF_SRATIONAL)
        return (TIFFReadDirEntryErrType);

    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        enum TIFFReadDirEntryErr err;
        uint32_t offset = direntry->tdir_offset.toff_long;
        if (tif->tif_flags & TIFF_SWAB)
            TIFFSwabLong(&offset);
        err = TIFFReadDirEntryData(tif, offset, 8, m.i);
        if (err != TIFFReadDirEntryErrOk)
            return (err);
    }
    else
    {
        m.l = direntry->tdir_offset.toff_long8;
    }

    if (tif->tif_flags & TIFF_SWAB)
        TIFFSwabArrayOfLong(m.i, 2);

    value->numerator = m.i[0];
    value->denominator = m.i[1];
    return (TIFFReadDirEntryErrOk);
} /*-- TIFFReadDirEntryCheckedRationalDirect() --*/
#endif

/**
 * @brief Read a prevalidated float value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count/type and inline
 * storage. Copies the leading inline entry bytes and byte-swaps the result
 * when TIFF_SWAB is set. Performs no allocation, I/O, diagnostics, range
 * validation, or ownership transfer. The Checked name denotes
 * caller-established preconditions.
 *
 * @param[in] tif Non-NULL handle; only TIFF_SWAB in tif_flags is read.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 */
static void TIFFReadDirEntryCheckedFloat(TIFF *tif, TIFFDirEntry *direntry,
                                         float *value)
{
    assert(sizeof(float) == 4);
    memcpy(value, &direntry->tdir_offset, sizeof(*value));
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabFloat(value);
    }
}

/**
 * @brief Read a prevalidated double value.
 * @ingroup libtiff_private_ifd_reading
 *
 * Caller must already validate single-element count and type. In BigTIFF
 * copies the eight inline entry bytes; in classic TIFF reads eight bytes from
 * the file at the entry offset with TIFFReadDirEntryData() (seeking unless
 * memory-mapped). Byte-swaps when TIFF_SWAB is set. Performs no allocation,
 * range validation, diagnostics, or ownership transfer. A classic TIFF read
 * failure can leave the output partially written; use it only on success.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] direntry Non-NULL parsed entry with host-order tag/type/count
 * and raw offset/inline bytes; borrowed only for this call.
 * @param[out] value Non-NULL caller-owned output slot of the matching
 * representation.
 * @return TIFFReadDirEntryErrOk on success, otherwise an I/O error; use
 * output only on success.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckedDouble(TIFF *tif, TIFFDirEntry *direntry, double *value)
{
    assert(sizeof(double) == 8);
    assert(sizeof(uint64_t) == 8);
    assert(sizeof(UInt64Aligned_t) == 8);
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        enum TIFFReadDirEntryErr err;
        uint32_t offset = direntry->tdir_offset.toff_long;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&offset);
        }
        err = TIFFReadDirEntryData(tif, offset, 8, value);
        if (err != TIFFReadDirEntryErrOk)
        {
            return (err);
        }
    }
    else
    {
        UInt64Aligned_t uint64_union;
        uint64_union.l = direntry->tdir_offset.toff_long8;
        *value = uint64_union.d;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabDouble(value);
    }
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Check whether int8_t fits uint8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteSbyte(int8_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint16_t fits uint8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0xFF`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteShort(uint16_t value)
{
    if (value > 0xFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int16_t fits uint8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < 0) || (value > 0xFF)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteSshort(int16_t value)
{
    if ((value < 0) || (value > 0xFF))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint32_t fits uint8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0xFF`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteLong(uint32_t value)
{
    if (value > 0xFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int32_t fits uint8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < 0) || (value > 0xFF)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteSlong(int32_t value)
{
    if ((value < 0) || (value > 0xFF))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint64_t fits uint8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0xFF`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteLong8(uint64_t value)
{
    if (value > 0xFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int64_t fits uint8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < 0) || (value > 0xFF)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeByteSlong8(int64_t value)
{
    if ((value < 0) || (value > 0xFF))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint8_t fits int8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7F`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteByte(uint8_t value)
{
    if (value > 0x7F)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint16_t fits int8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7F`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteShort(uint16_t value)
{
    if (value > 0x7F)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int16_t fits int8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < -0x80) || (value > 0x7F)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteSshort(int16_t value)
{
    if ((value < -0x80) || (value > 0x7F))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint32_t fits int8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7F`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteLong(uint32_t value)
{
    if (value > 0x7F)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int32_t fits int8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < -0x80) || (value > 0x7F)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteSlong(int32_t value)
{
    if ((value < -0x80) || (value > 0x7F))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint64_t fits int8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7F`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteLong8(uint64_t value)
{
    if (value > 0x7F)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int64_t fits int8_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < -0x80) || (value > 0x7F)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSbyteSlong8(int64_t value)
{
    if ((value < -0x80) || (value > 0x7F))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int8_t fits uint16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortSbyte(int8_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int16_t fits uint16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortSshort(int16_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint32_t fits uint16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0xFFFF`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortLong(uint32_t value)
{
    if (value > 0xFFFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int32_t fits uint16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < 0) || (value > 0xFFFF)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortSlong(int32_t value)
{
    if ((value < 0) || (value > 0xFFFF))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint64_t fits uint16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0xFFFF`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortLong8(uint64_t value)
{
    if (value > 0xFFFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int64_t fits uint16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < 0) || (value > 0xFFFF)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeShortSlong8(int64_t value)
{
    if ((value < 0) || (value > 0xFFFF))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint16_t fits int16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7FFF`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortShort(uint16_t value)
{
    if (value > 0x7FFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint32_t fits int16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7FFF`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortLong(uint32_t value)
{
    if (value > 0x7FFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int32_t fits int16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < -0x8000) || (value > 0x7FFF)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortSlong(int32_t value)
{
    if ((value < -0x8000) || (value > 0x7FFF))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint64_t fits int16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7FFF`. Performs no cast, allocation, diagnostic,
 * state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortLong8(uint64_t value)
{
    if (value > 0x7FFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int64_t fits int16_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < -0x8000) || (value > 0x7FFF)`. Performs no cast,
 * allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSshortSlong8(int64_t value)
{
    if ((value < -0x8000) || (value > 0x7FFF))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int8_t fits uint32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongSbyte(int8_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int16_t fits uint32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongSshort(int16_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int32_t fits uint32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongSlong(int32_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint64_t fits uint32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > UINT32_MAX`. Performs no cast, allocation,
 * diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongLong8(uint64_t value)
{
    if (value > UINT32_MAX)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int64_t fits uint32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < 0) || (value > (int64_t)UINT32_MAX)`. Performs no
 * cast, allocation, diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLongSlong8(int64_t value)
{
    if ((value < 0) || (value > (int64_t)UINT32_MAX))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint32_t fits int32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7FFFFFFFUL`. Performs no cast, allocation,
 * diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSlongLong(uint32_t value)
{
    if (value > 0x7FFFFFFFUL)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/* Check that the 8-byte unsigned value can fit in a 4-byte unsigned range */
/**
 * @brief Check whether uint64_t fits int32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > 0x7FFFFFFF`. Performs no cast, allocation,
 * diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSlongLong8(uint64_t value)
{
    if (value > 0x7FFFFFFF)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/* Check that the 8-byte signed value can fit in a 4-byte signed range */
/**
 * @brief Check whether int64_t fits int32_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `(value < 0 - ((int64_t)0x7FFFFFFF + 1)) || (value >
 * 0x7FFFFFFF)`. Performs no cast, allocation, diagnostic, state change, or
 * ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSlongSlong8(int64_t value)
{
    if ((value < 0 - ((int64_t)0x7FFFFFFF + 1)) || (value > 0x7FFFFFFF))
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int8_t fits uint64_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLong8Sbyte(int8_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int16_t fits uint64_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLong8Sshort(int16_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int32_t fits uint64_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLong8Slong(int32_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether int64_t fits uint64_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value < 0`. Performs no cast, allocation, diagnostic, state
 * change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeLong8Slong8(int64_t value)
{
    if (value < 0)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Check whether uint64_t fits int64_t.
 * @ingroup libtiff_private_ifd_reading
 *
 * Rejects when `value > INT64_MAX`. Performs no cast, allocation,
 * diagnostic, state change, or ownership transfer.
 *
 * @param[in] value Source scalar whose representable target range is
 * checked.
 * @return TIFFReadDirEntryErrRange on rejection, TIFFReadDirEntryErrOk
 * otherwise.
 */
static enum TIFFReadDirEntryErr
TIFFReadDirEntryCheckRangeSlong8Long8(uint64_t value)
{
    if (value > INT64_MAX)
    {
        return (TIFFReadDirEntryErrRange);
    }
    else
    {
        return (TIFFReadDirEntryErrOk);
    }
}

/**
 * @brief Copy a raw external byte range into caller storage.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires adequate non-overlapping destination. Rejects a non-positive
 * size before accessing the destination or performing I/O. Copies
 * mapped bytes after extent checks, or seeks/reads client I/O. Does not
 * swap/convert, allocate, transfer ownership, or issue a direct diagnostic.
 * A short read can partially overwrite the output and move I/O position.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] offset Byte offset of source data.
 * @param[in] size Requested byte count; non-positive values are rejected.
 * @param[out] dest Writable caller-owned buffer of size bytes for positive
 * size.
 * @return TIFFReadDirEntryErrOk on complete copy, ErrSizesan for a
 * non-positive size, ErrIo on range/seek/read failure; no rollback.
 */
static enum TIFFReadDirEntryErr TIFFReadDirEntryData(TIFF *tif, uint64_t offset,
                                                     tmsize_t size, void *dest)
{
    if (size <= 0)
    {
        return (TIFFReadDirEntryErrSizesan);
    }
    if (!isMapped(tif))
    {
        if (!SeekOK(tif, offset))
        {
            return (TIFFReadDirEntryErrIo);
        }
        if (!ReadOK(tif, dest, size))
        {
            return (TIFFReadDirEntryErrIo);
        }
    }
    else
    {
        size_t ma, mb;
        ma = (size_t)offset;
        if ((uint64_t)ma != offset || ma > (~(size_t)0) - (size_t)size)
        {
            return TIFFReadDirEntryErrIo;
        }
        mb = (uint64_t)ma + (uint64_t)size;
        if (mb > (uint64_t)tif->tif_size)
        {
            return (TIFFReadDirEntryErrIo);
        }
        _TIFFmemcpy(dest, tif->tif_base + ma, size);
    }
    return (TIFFReadDirEntryErrOk);
}

/**
 * @brief Report a directory-entry conversion error at the requested severity.
 * @ingroup libtiff_private_ifd_reading
 *
 * Dispatches a synchronous per-handle/global diagnostic using borrowed
 * context strings. recover changes error to warning and appends the
 * ignored-tag message; it does not itself ignore, undo, or free a value.
 * Passing Ok or an unknown code is a programmer error asserted in debug
 * builds. No ownership transfers.
 *
 * @param[in] tif Non-NULL handle; used only to dispatch diagnostics.
 * @param[in] err Known non-Ok TIFFReadDirEntryErr value.
 * @param[in] module Borrowed diagnostic context string, or NULL as
 * permitted by diagnostics.
 * @param[in] tagname Non-NULL readable terminated tag name.
 * @param[in] recover Nonzero for a recoverable warning, zero for an error.
 */
static void TIFFReadDirEntryOutputErr(TIFF *tif, enum TIFFReadDirEntryErr err,
                                      const char *module, const char *tagname,
                                      int recover)
{
    if (!recover)
    {
        switch (err)
        {
            case TIFFReadDirEntryErrCount:
                TIFFErrorExtR(tif, module, "Incorrect count for \"%s\"",
                              tagname);
                break;
            case TIFFReadDirEntryErrType:
                TIFFErrorExtR(tif, module, "Incompatible type for \"%s\"",
                              tagname);
                break;
            case TIFFReadDirEntryErrIo:
                TIFFErrorExtR(tif, module, "IO error during reading of \"%s\"",
                              tagname);
                break;
            case TIFFReadDirEntryErrRange:
                TIFFErrorExtR(tif, module, "Incorrect value for \"%s\"",
                              tagname);
                break;
            case TIFFReadDirEntryErrPsdif:
                TIFFErrorExtR(
                    tif, module,
                    "Cannot handle different values per sample for \"%s\"",
                    tagname);
                break;
            case TIFFReadDirEntryErrSizesan:
                TIFFErrorExtR(tif, module,
                              "Sanity check on size of \"%s\" value failed",
                              tagname);
                break;
            case TIFFReadDirEntryErrAlloc:
                TIFFErrorExtR(tif, module, "Out of memory reading of \"%s\"",
                              tagname);
                break;
            case TIFFReadDirEntryErrOk:
            default:
                assert(0); /* we should never get here */
                break;
        }
    }
    else
    {
        switch (err)
        {
            case TIFFReadDirEntryErrCount:
                TIFFWarningExtR(tif, module,
                                "Incorrect count for \"%s\"; tag ignored",
                                tagname);
                break;
            case TIFFReadDirEntryErrType:
                TIFFWarningExtR(tif, module,
                                "Incompatible type for \"%s\"; tag ignored",
                                tagname);
                break;
            case TIFFReadDirEntryErrIo:
                TIFFWarningExtR(
                    tif, module,
                    "IO error during reading of \"%s\"; tag ignored", tagname);
                break;
            case TIFFReadDirEntryErrRange:
                TIFFWarningExtR(tif, module,
                                "Incorrect value for \"%s\"; tag ignored",
                                tagname);
                break;
            case TIFFReadDirEntryErrPsdif:
                TIFFWarningExtR(tif, module,
                                "Cannot handle different values per sample for "
                                "\"%s\"; tag ignored",
                                tagname);
                break;
            case TIFFReadDirEntryErrSizesan:
                TIFFWarningExtR(
                    tif, module,
                    "Sanity check on size of \"%s\" value failed; tag ignored",
                    tagname);
                break;
            case TIFFReadDirEntryErrAlloc:
                TIFFWarningExtR(tif, module,
                                "Out of memory reading of \"%s\"; tag ignored",
                                tagname);
                break;
            case TIFFReadDirEntryErrOk:
            default:
                assert(0); /* we should never get here */
                break;
        }
    }
}

/*
 * Return the maximum number of color channels specified for a given photometric
 * type. 0 is returned if photometric type isn't supported or no default value
 * is defined by the specification.
 */
/**
 * @brief Classify the expected maximum colour-channel count.
 * @ingroup libtiff_private_ifd_reading
 *
 * Pure photometric classification, not validation of a complete image. No
 * allocation, diagnostics, state, or ownership effects.
 *
 * @param[in] photometric PHOTOMETRIC_* value.
 * @return One for palette/min-is-white/min-is-black, three for
 * RGB/YCbCr/Lab/LogLuv families, four for separated/mask, zero for
 * unclassified values.
 */
static int _TIFFGetMaxColorChannels(uint16_t photometric)
{
    switch (photometric)
    {
        case PHOTOMETRIC_PALETTE:
        case PHOTOMETRIC_MINISWHITE:
        case PHOTOMETRIC_MINISBLACK:
            return 1;
        case PHOTOMETRIC_YCBCR:
        case PHOTOMETRIC_RGB:
        case PHOTOMETRIC_CIELAB:
        case PHOTOMETRIC_LOGLUV:
        case PHOTOMETRIC_ITULAB:
        case PHOTOMETRIC_ICCLAB:
            return 3;
        case PHOTOMETRIC_SEPARATED:
        case PHOTOMETRIC_MASK:
            return 4;
        case PHOTOMETRIC_LOGL:
        case PHOTOMETRIC_CFA:
        default:
            return 0;
    }
}

/**
 * @brief Test whether a TIFF-FX layer is given by its ImageBaseColor alone.
 * @ingroup libtiff_private_ifd_reading
 *
 * A TIFF-FX mixed raster content layer with an ImageBaseColor may store no
 * image data: its one strip then has a byte count of zero, which the
 * reader's single-strip heuristic would otherwise replace with an estimate,
 * reading unrelated file bytes as pixels (#1236).
 *
 * @param[in,out] tif Non-NULL live handle whose directory is being read.
 * @return One if ImageBaseColor is set and the first strip is empty.
 */
static int IsEmptyImageBaseColorLayer(TIFF *tif)
{
    uint16_t count = 0;
    uint16_t *values = NULL;

    return TIFFGetField(tif, TIFFTAG_IMAGEBASECOLOR, &count, &values) == 1 &&
           count > 0 && TIFFGetStrileByteCount(tif, 0) == 0;
}

/**
 * @brief Test whether the first strip byte count needs recovery.
 * @ingroup libtiff_private_ifd_reading
 *
 * Used for the reader's single-strip heuristic. Loads offset/count if
 * deferred and may allocate or perform I/O. A zero offset is treated as
 * inconclusive, not bad. Nonzero-offset zero count is bad; uncompressed
 * counts are checked against file remainder and, in read-only mode,
 * full-image row size with overflow detection. Does not repair values or
 * transfer ownership.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @return One for a suspected bad count, zero otherwise; not a full
 * metadata/range validation.
 */
static int ByteCountLooksBad(TIFF *tif)
{
    /*
     * Assume we have wrong StripByteCount value (in case
     * of single strip) in following cases:
     *   - it is equal to zero along with StripOffset;
     *   - it is larger than file itself (in case of uncompressed
     *     image);
     *   - it is smaller than the size of the bytes per row
     *     multiplied on the number of rows.  The last case should
     *     not be checked in the case of writing new image,
     *     because we may do not know the exact strip size
     *     until the whole image will be written and directory
     *     dumped out.
     */
    uint64_t bytecount = TIFFGetStrileByteCount(tif, 0);
    uint64_t offset = TIFFGetStrileOffset(tif, 0);
    uint64_t filesize;

    if (offset == 0)
    {
        return 0;
    }
    if (bytecount == 0)
    {
        return 1;
    }
    if (tif->tif_dir.td_compression != COMPRESSION_NONE)
    {
        return 0;
    }
    filesize = TIFFGetFileSize(tif);
    if (offset <= filesize && bytecount > filesize - offset)
    {
        return 1;
    }
    if (tif->tif_mode == O_RDONLY)
    {
        uint64_t scanlinesize = TIFFScanlineSize64(tif);
        if (tif->tif_dir.td_imagelength > 0 &&
            scanlinesize > UINT64_MAX / tif->tif_dir.td_imagelength)
        {
            return 1;
        }
        if (bytecount < scanlinesize * tif->tif_dir.td_imagelength)
        {
            return 1;
        }
    }
    return 0;
}

/*
 * To evaluate the IFD data size when reading, save the offset and data size of
 * all data that does not fit into the IFD entries themselves.
 */
/**
 * @brief Record the external byte range of one IFD entry.
 * @ingroup libtiff_private_ifd_reading
 *
 * Checks multiplication and accumulation overflow, and that
 * td_dirdatasize_offsets has room for another range, and diagnoses
 * rejection. Records only data exceeding inline width; normalises its raw
 * offset and advances range/count bookkeeping. Does not allocate/read the
 * payload or change the input entry. Failure has no general rollback of
 * existing bookkeeping.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] dp Non-NULL parsed borrowed entry.
 * @return True after accounting or no external payload, false on size
 * overflow or a full range array.
 */
static bool EvaluateIFDdatasizeReading(TIFF *tif, TIFFDirEntry *dp)
{
    const uint64_t data_width =
        (uint64_t)TIFFDataWidth((TIFFDataType)dp->tdir_type);
    if (data_width != 0 && dp->tdir_count > UINT64_MAX / data_width)
    {
        TIFFErrorExtR(tif, "EvaluateIFDdatasizeReading",
                      "Too large IFD data size");
        return false;
    }
    const uint64_t datalength = dp->tdir_count * data_width;
    if (datalength > ((tif->tif_flags & TIFF_BIGTIFF) ? 0x8U : 0x4U))
    {
        if (tif->tif_dir.td_dirdatasize_read > UINT64_MAX - datalength)
        {
            TIFFErrorExtR(tif, "EvaluateIFDdatasizeReading",
                          "Too large IFD data size");
            return false;
        }
        uint64_t offset;
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            /* The offset of TIFFDirEntry are not swapped when read in. That has
             * to be done when used. */
            uint32_t offset32 = dp->tdir_offset.toff_long;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&offset32);
            }
            offset = offset32;
        }
        else
        {
            offset = dp->tdir_offset.toff_long8;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&offset);
            }
        }
        if (tif->tif_dir.td_dirdatasize_Noffsets >=
            tif->tif_dir.td_dirdatasize_Nalloc)
        {
            TIFFErrorExtR(tif, "EvaluateIFDdatasizeReading",
                          "Too many IFD entries with external data");
            return false;
        }
        tif->tif_dir.td_dirdatasize_read += datalength;
        tif->tif_dir
            .td_dirdatasize_offsets[tif->tif_dir.td_dirdatasize_Noffsets]
            .offset = offset;
        tif->tif_dir
            .td_dirdatasize_offsets[tif->tif_dir.td_dirdatasize_Noffsets]
            .length = datalength;
        tif->tif_dir.td_dirdatasize_Noffsets++;
    }
    return true;
}

/*
 * Compare function for qsort() sorting TIFFEntryOffsetAndLength array entries.
 */
/**
 * @brief Order external IFD ranges by starting byte offset.
 * @ingroup libtiff_private_ifd_reading
 *
 * qsort comparator; borrows two live ranges without allocation, mutation,
 * diagnostics, or ownership transfer. Equal offsets compare equal
 * regardless of lengths.
 *
 * @param[in] a Non-NULL left TIFFEntryOffsetAndLength pointer.
 * @param[in] b Non-NULL right TIFFEntryOffsetAndLength pointer.
 * @return Minus one, zero, or one for ascending offset order.
 */
static int cmpTIFFEntryOffsetAndLength(const void *a, const void *b)
{
    const TIFFEntryOffsetAndLength *ta = (const TIFFEntryOffsetAndLength *)a;
    const TIFFEntryOffsetAndLength *tb = (const TIFFEntryOffsetAndLength *)b;
    /* Compare offsets */
    if (ta->offset > tb->offset)
    {
        return 1;
    }
    else if (ta->offset < tb->offset)
    {
        return -1;
    }
    else
    {
        return 0;
    }
}

/*
 * Determine the IFD data size after reading an IFD from the file that can be
 * overwritten and saving it in tif_dir.td_dirdatasize_read. This data size
 * includes the IFD entries themselves as well as the data that does not fit
 * directly into the IFD entries but is located directly after the IFD entries
 * in the file.
 */
/**
 * @brief Estimate the reusable contiguous span of the loaded IFD.
 * @ingroup libtiff_private_ifd_reading
 *
 * No-op for read-only mode. Otherwise sorts collected range bookkeeping and
 * counts data contiguous after entry space, allowing selected one-byte
 * padding gaps. May seek to EOF; exact end-of-file adjacency records
 * UINT64_MAX to permit extension. Updates td_dirdatasize_read without
 * allocating or transferring ownership. This is a placement heuristic, not
 * general file-layout validation; seek failure has no separate status.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] dircount Fetched number of entries used to compute
 * classic/BigTIFF entry space.
 */
static void CalcFinalIFDdatasizeReading(TIFF *tif, uint16_t dircount)
{
    /* IFD data size is only needed if file-writing is enabled.
     * This also avoids the seek() to EOF to determine the file size, which
     * causes the stdin-streaming-friendly mode of libtiff for GDAL to fail. */
    if (tif->tif_mode == O_RDONLY)
    {
        return;
    }

    /* Sort TIFFEntryOffsetAndLength array in ascending order. */
    qsort(tif->tif_dir.td_dirdatasize_offsets,
          tif->tif_dir.td_dirdatasize_Noffsets,
          sizeof(TIFFEntryOffsetAndLength), cmpTIFFEntryOffsetAndLength);

    /* Get offset of end of IFD entry space. */
    uint64_t IFDendoffset;
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        IFDendoffset = tif->tif_diroff + 2 + (uint64_t)dircount * 12 + 4;
    }
    else
    {
        IFDendoffset = tif->tif_diroff + 8 + (uint64_t)dircount * 20 + 8;
    }

    /* Check which offsets are right behind IFD entries. However, LibTIFF
     * increments the writing address for every external data to an even offset.
     * Thus gaps of 1 byte can occur. */
    uint64_t size = 0;
    uint64_t offset;
    uint32_t i;
    for (i = 0; i < tif->tif_dir.td_dirdatasize_Noffsets; i++)
    {
        offset = tif->tif_dir.td_dirdatasize_offsets[i].offset;
        if (offset == IFDendoffset)
        {
            size += tif->tif_dir.td_dirdatasize_offsets[i].length;
            IFDendoffset += tif->tif_dir.td_dirdatasize_offsets[i].length;
        }
        else if (offset == IFDendoffset + 1)
        {
            /* Add gap byte after previous IFD data set. */
            size += tif->tif_dir.td_dirdatasize_offsets[i].length + 1;
            IFDendoffset += tif->tif_dir.td_dirdatasize_offsets[i].length;
        }
        else
        {
            /* Further data is no more continuously after IFD */
            break;
        }
    }
    /* Check for gap byte of some easy cases. This should cover 90% of cases.
     * Otherwise, IFD will be re-written even it might be safely overwritten. */
    if (tif->tif_nextdiroff != 0)
    {
        if (tif->tif_nextdiroff == IFDendoffset + 1)
        {
            size++;
        }
    }
    else
    {
        /* Check for IFD data ends at EOF. Then IFD can always be safely
         * overwritten. */
        offset = TIFFSeekFile(tif, 0, SEEK_END);
        if (offset == IFDendoffset)
        {
            tif->tif_dir.td_dirdatasize_read = UINT64_MAX;
            return;
        }
    }

    /* Finally, add the size of the IFD tag entries themselves. */
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        tif->tif_dir.td_dirdatasize_read = 2U + dircount * 12U + 4U + size;
    }
    else
    {
        tif->tif_dir.td_dirdatasize_read = 8U + dircount * 20U + 8U + size;
    }
} /*-- CalcFinalIFDdatasizeReading() --*/

/*
 * Read the next TIFF directory from a file and convert it to the internal
 * format. We read directories sequentially.
 */
int TIFFReadDirectory(TIFF *tif)
{
    static const char module[] = "TIFFReadDirectory";
    TIFFDirEntry *dir;
    uint16_t dircount;
    TIFFDirEntry *dp;
    uint16_t di;
    const TIFFField *fip;
    uint32_t fii = FAILED_FII;
    toff_t nextdiroff;
    int bitspersample_read = FALSE;
    int color_channels;

    if (tif->tif_nextdiroff == 0)
    {
        /* In this special case, tif_diroff needs also to be set to 0.
         * This is behind the last IFD, thus no checking or reading necessary.
         */
        tif->tif_diroff = tif->tif_nextdiroff;
        return 0;
    }

    nextdiroff = tif->tif_nextdiroff;
    /* tif_curdir++ and tif_nextdiroff should only be updated after SUCCESSFUL
     * reading of the directory. Otherwise, invalid IFD offsets could corrupt
     * the IFD list. */
    if (!_TIFFCheckDirNumberAndOffset(tif,
                                      tif->tif_curdir ==
                                              TIFF_NON_EXISTENT_DIR_NUMBER
                                          ? 0
                                          : tif->tif_curdir + 1,
                                      nextdiroff))
    {
        return 0; /* bad offset (IFD looping or more than TIFF_MAX_DIR_COUNT
                     IFDs) */
    }
    dircount = TIFFFetchDirectory(tif, nextdiroff, &dir, &tif->tif_nextdiroff);
    if (!dircount)
    {
        TIFFErrorExtR(tif, module,
                      "Failed to read directory at offset %" PRIu64,
                      nextdiroff);
        return 0;
    }
    /* Set global values after a valid directory has been fetched.
     * tif_diroff is already set to nextdiroff in TIFFFetchDirectory() in the
     * beginning. */
    if (tif->tif_curdir == TIFF_NON_EXISTENT_DIR_NUMBER)
    {
        tif->tif_curdir = 0;
    }
    else
    {
        tif->tif_curdir++;
    }

    TIFFReadDirectoryCheckOrder(tif, dir, dircount);

    /*
     * Mark duplicates of any tag to be ignored (bugzilla 1994)
     * to avoid certain pathological problems.
     */
    {
        TIFFDirEntry *ma;
        uint16_t mb;
        for (ma = dir, mb = 0; mb < dircount; ma++, mb++)
        {
            TIFFDirEntry *na;
            uint16_t nb;
            for (na = ma + 1, nb = (uint16_t)(mb + 1); nb < dircount;
                 na++, nb++)
            {
                if (ma->tdir_tag == na->tdir_tag)
                {
                    na->tdir_ignore = TRUE;
                }
            }
        }
    }

    tif->tif_flags &= ~TIFF_BEENWRITING; /* reset before new dir */
    tif->tif_flags &= ~TIFF_BUF4WRITE;   /* reset before new dir */
    tif->tif_flags &= ~TIFF_POSTENCODE;  /* reset before new dir */
    tif->tif_flags &= ~TIFF_CHOPPEDUPARRAYS;

    /* When changing directory, in deferred strile loading mode, we must also
     * unset the TIFF_LAZYSTRILELOAD_DONE bit if it was initially set,
     * to make sure the strile offset/bytecount are read again (when they fit
     * in the tag data area).
     */
    tif->tif_flags &= ~TIFF_LAZYSTRILELOAD_DONE;

    /* Free any old stuff and reinit i/o and other parameters within
     * TIFFDefaultDirectory() since we are starting on a new directory. */
    TIFFFreeDirectory(tif);
    TIFFDefaultDirectory(tif);

    /* After setup a fresh directory indicate that now active IFD is also
     * present on file, even if its entries could not be read successfully
     * below.  */
    tif->tif_dir.td_iswrittentofile = TRUE;

    /* Allocate arrays for offset values outside IFD entry for IFD data size
     * checking. Note: Counter are reset within TIFFFreeDirectory(). */
    tif->tif_dir.td_dirdatasize_offsets =
        (TIFFEntryOffsetAndLength *)_TIFFmallocExt(
            tif,
            (tmsize_t)dircount * (tmsize_t)sizeof(TIFFEntryOffsetAndLength));
    tif->tif_dir.td_dirdatasize_Nalloc =
        tif->tif_dir.td_dirdatasize_offsets != NULL ? dircount : 0;
    if (tif->tif_dir.td_dirdatasize_offsets == NULL)
    {
        TIFFErrorExtR(
            tif, module,
            "Failed to allocate memory for counting IFD data size at reading");
        goto bad;
    }
    /*
     * Electronic Arts writes gray-scale TIFF files
     * without a PlanarConfiguration directory entry.
     * Thus we setup a default value here, even though
     * the TIFF spec says there is no default value.
     * After PlanarConfiguration is preset in TIFFDefaultDirectory()
     * the following setting is not needed, but does not harm either.
     */
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    /*
     * Setup default value and then make a pass over
     * the fields to check type and tag information,
     * and to extract info required to size data
     * structures.  A second pass is made afterwards
     * to read in everything not taken in the first pass.
     * But we must process the Compression tag first
     * in order to merge in codec-private tag definitions (otherwise
     * we may get complaints about unknown tags).  However, the
     * Compression tag may be dependent on the SamplesPerPixel
     * tag value because older TIFF specs permitted Compression
     * to be written as a SamplesPerPixel-count tag entry.
     * Thus if we don't first figure out the correct SamplesPerPixel
     * tag value then we may end up ignoring the Compression tag
     * value because it has an incorrect count value (if the
     * true value of SamplesPerPixel is not 1).
     */
    dp =
        TIFFReadDirectoryFindEntry(tif, dir, dircount, TIFFTAG_SAMPLESPERPIXEL);
    if (dp)
    {
        if (!TIFFFetchNormalTag(tif, dp, 0, FALSE))
        {
            goto bad;
        }
        dp->tdir_ignore = TRUE;
    }
    dp = TIFFReadDirectoryFindEntry(tif, dir, dircount, TIFFTAG_COMPRESSION);
    if (dp)
    {
        /*
         * The 5.0 spec says the Compression tag has one value, while
         * earlier specs say it has one value per sample.  Because of
         * this, we accept the tag if one value is supplied with either
         * count.
         */
        uint16_t value;
        enum TIFFReadDirEntryErr err;
        err = TIFFReadDirEntryShort(tif, dp, &value);
        if (err == TIFFReadDirEntryErrCount)
        {
            err = TIFFReadDirEntryPersampleShort(tif, dp, &value);
        }
        if (err != TIFFReadDirEntryErrOk)
        {
            TIFFReadDirEntryOutputErr(tif, err, module, "Compression", 0);
            goto bad;
        }
        if (!TIFFSetField(tif, TIFFTAG_COMPRESSION, value))
        {
            goto bad;
        }
        dp->tdir_ignore = TRUE;
    }
    else
    {
        if (!TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE))
        {
            goto bad;
        }
    }
    /*
     * First real pass over the directory.
     */
    for (di = 0, dp = dir; di < dircount; di++, dp++)
    {
        if (!dp->tdir_ignore)
        {
            TIFFReadDirectoryFindFieldInfo(tif, dp->tdir_tag, &fii);
            if (fii == FAILED_FII)
            {
                if (tif->tif_warn_about_unknown_tags)
                {
                    TIFFWarningExtR(tif, module,
                                    "Unknown field with tag %" PRIu16
                                    " (0x%" PRIx16 ") encountered",
                                    dp->tdir_tag, dp->tdir_tag);
                }
                TIFFField *fld = _TIFFCreateAnonField(
                    tif, dp->tdir_tag, (TIFFDataType)dp->tdir_type);
                if (fld == NULL || !_TIFFMergeFields(tif, fld, 1))
                {
                    /* Not registered, so still owned here. */
                    _TIFFFreeAnonField(tif, fld);
                    TIFFWarningExtR(
                        tif, module,
                        "Registering anonymous field with tag %" PRIu16
                        " (0x%" PRIx16 ") failed",
                        dp->tdir_tag, dp->tdir_tag);
                    dp->tdir_ignore = TRUE;
                }
                else
                {
                    TIFFReadDirectoryFindFieldInfo(tif, dp->tdir_tag, &fii);
                    assert(fii != FAILED_FII);
                }
            }
        }
        if (!dp->tdir_ignore)
        {
            fip = tif->tif_fields[fii];
            if (fip->field_bit == FIELD_IGNORE)
            {
                dp->tdir_ignore = TRUE;
            }
            else
            {
                switch (dp->tdir_tag)
                {
                    case TIFFTAG_STRIPOFFSETS:
                    case TIFFTAG_STRIPBYTECOUNTS:
                    case TIFFTAG_TILEOFFSETS:
                    case TIFFTAG_TILEBYTECOUNTS:
                        TIFFSetFieldBit(tif, fip->field_bit);
                        break;
                    case TIFFTAG_IMAGEWIDTH:
                    case TIFFTAG_IMAGELENGTH:
                    case TIFFTAG_IMAGEDEPTH:
                    case TIFFTAG_TILELENGTH:
                    case TIFFTAG_TILEWIDTH:
                    case TIFFTAG_TILEDEPTH:
                    case TIFFTAG_PLANARCONFIG:
                    case TIFFTAG_ROWSPERSTRIP:
                    case TIFFTAG_EXTRASAMPLES:
                        if (!TIFFFetchNormalTag(tif, dp, 0, FALSE))
                        {
                            goto bad;
                        }
                        dp->tdir_ignore = TRUE;
                        break;
                    default:
                        if (!_TIFFCheckFieldIsValidForCodec(tif, dp->tdir_tag))
                        {
                            dp->tdir_ignore = TRUE;
                        }
                        break;
                }
            }
        }
    }
    /*
     * XXX: OJPEG hack.
     * If a) compression is OJPEG, b) planarconfig tag says it's separate,
     * c) strip offsets/bytecounts tag are both present and
     * d) both contain exactly one value, then we consistently find
     * that the buggy implementation of the buggy compression scheme
     * matches contig planarconfig best. So we 'fix-up' the tag here
     */
    if ((tif->tif_dir.td_compression == COMPRESSION_OJPEG) &&
        (tif->tif_dir.td_planarconfig == PLANARCONFIG_SEPARATE))
    {
        if (!_TIFFFillStriles(tif))
        {
            goto bad;
        }
        dp = TIFFReadDirectoryFindEntry(tif, dir, dircount,
                                        TIFFTAG_STRIPOFFSETS);
        if ((dp != 0) && (dp->tdir_count == 1))
        {
            dp = TIFFReadDirectoryFindEntry(tif, dir, dircount,
                                            TIFFTAG_STRIPBYTECOUNTS);
            if ((dp != 0) && (dp->tdir_count == 1))
            {
                tif->tif_dir.td_planarconfig = PLANARCONFIG_CONTIG;
                TIFFWarningExtR(tif, module,
                                "Planarconfig tag value assumed incorrect, "
                                "assuming data is contig instead of chunky");
            }
        }
    }
    /*
     * Allocate directory structure and setup defaults.
     */
    if (!TIFFFieldSet(tif, FIELD_IMAGEDIMENSIONS))
    {
        MissingRequired(tif, "ImageLength");
        goto bad;
    }

    /*
     * Second pass: extract other information.
     */
    for (di = 0, dp = dir; di < dircount; di++, dp++)
    {
        if (!dp->tdir_ignore)
        {
            switch (dp->tdir_tag)
            {
                case TIFFTAG_MINSAMPLEVALUE:
                case TIFFTAG_MAXSAMPLEVALUE:
                case TIFFTAG_BITSPERSAMPLE:
                case TIFFTAG_DATATYPE:
                case TIFFTAG_SAMPLEFORMAT:
                    /*
                     * The MinSampleValue, MaxSampleValue, BitsPerSample
                     * DataType and SampleFormat tags are supposed to be
                     * written as one value/sample, but some vendors
                     * incorrectly write one value only -- so we accept
                     * that as well (yuck). Other vendors write correct
                     * value for NumberOfSamples, but incorrect one for
                     * BitsPerSample and friends, and we will read this
                     * too.
                     */
                    {
                        uint16_t value;
                        enum TIFFReadDirEntryErr err;
                        err = TIFFReadDirEntryShort(tif, dp, &value);
                        if (!EvaluateIFDdatasizeReading(tif, dp))
                        {
                            goto bad;
                        }
                        if (err == TIFFReadDirEntryErrCount)
                        {
                            err =
                                TIFFReadDirEntryPersampleShort(tif, dp, &value);
                        }
                        if (err != TIFFReadDirEntryErrOk)
                        {
                            fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                            TIFFReadDirEntryOutputErr(
                                tif, err, module,
                                fip ? fip->field_name : "unknown tagname", 0);
                            goto bad;
                        }
                        if (!TIFFSetField(tif, dp->tdir_tag, value))
                        {
                            goto bad;
                        }
                        if (dp->tdir_tag == TIFFTAG_BITSPERSAMPLE)
                        {
                            bitspersample_read = TRUE;
                        }
                    }
                    break;
                case TIFFTAG_SMINSAMPLEVALUE:
                case TIFFTAG_SMAXSAMPLEVALUE:
                {

                    double *data = NULL;
                    enum TIFFReadDirEntryErr err;
                    uint32_t saved_flags;
                    int m;
                    if (dp->tdir_count !=
                        (uint64_t)tif->tif_dir.td_samplesperpixel)
                    {
                        err = TIFFReadDirEntryErrCount;
                    }
                    else
                    {
                        err = TIFFReadDirEntryDoubleArray(tif, dp, &data);
                    }
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        goto bad;
                    }
                    if (err != TIFFReadDirEntryErrOk)
                    {
                        fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                        TIFFReadDirEntryOutputErr(
                            tif, err, module,
                            fip ? fip->field_name : "unknown tagname", 0);
                        goto bad;
                    }
                    saved_flags = tif->tif_flags;
                    tif->tif_flags |= TIFF_PERSAMPLE;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    tif->tif_flags = saved_flags;
                    _TIFFfreeExt(tif, data);
                    if (!m)
                    {
                        goto bad;
                    }
                }
                break;
                case TIFFTAG_STRIPOFFSETS:
                case TIFFTAG_TILEOFFSETS:
                {
                    switch (dp->tdir_type)
                    {
                        case TIFF_SHORT:
                        case TIFF_LONG:
                        case TIFF_LONG8:
                            break;
                        default:
                            /* Warn except if directory typically created with
                             * TIFFDeferStrileArrayWriting() */
                            if (!(tif->tif_mode == O_RDWR &&
                                  dp->tdir_count == 0 && dp->tdir_type == 0 &&
                                  dp->tdir_offset.toff_long8 == 0))
                            {
                                fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                                TIFFWarningExtR(
                                    tif, module, "Invalid data type for tag %s",
                                    fip ? fip->field_name : "unknown tagname");
                            }
                            break;
                    }
                    _TIFFmemcpy(&(tif->tif_dir.td_stripoffset_entry), dp,
                                sizeof(TIFFDirEntry));
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        goto bad;
                    }
                }
                break;
                case TIFFTAG_STRIPBYTECOUNTS:
                case TIFFTAG_TILEBYTECOUNTS:
                {
                    switch (dp->tdir_type)
                    {
                        case TIFF_SHORT:
                        case TIFF_LONG:
                        case TIFF_LONG8:
                            break;
                        default:
                            /* Warn except if directory typically created with
                             * TIFFDeferStrileArrayWriting() */
                            if (!(tif->tif_mode == O_RDWR &&
                                  dp->tdir_count == 0 && dp->tdir_type == 0 &&
                                  dp->tdir_offset.toff_long8 == 0))
                            {
                                fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                                TIFFWarningExtR(
                                    tif, module, "Invalid data type for tag %s",
                                    fip ? fip->field_name : "unknown tagname");
                            }
                            break;
                    }
                    _TIFFmemcpy(&(tif->tif_dir.td_stripbytecount_entry), dp,
                                sizeof(TIFFDirEntry));
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        goto bad;
                    }
                }
                break;
                case TIFFTAG_COLORMAP:
                case TIFFTAG_TRANSFERFUNCTION:
                {
                    enum TIFFReadDirEntryErr err;
                    uint32_t countpersample;
                    uint32_t countrequired;
                    uint32_t incrementpersample;
                    uint16_t *value = NULL;
                    /* It would be dangerous to instantiate those tag values */
                    /* since if td_bitspersample has not yet been read (due to
                     */
                    /* unordered tags), it could be read afterwards with a */
                    /* values greater than the default one (1), which may cause
                     */
                    /* crashes in user code */
                    if (!bitspersample_read)
                    {
                        fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                        TIFFWarningExtR(
                            tif, module,
                            "Ignoring %s since BitsPerSample tag not found",
                            fip ? fip->field_name : "unknown tagname");
                        continue;
                    }
                    /* ColorMap or TransferFunction for high bit */
                    /* depths do not make much sense and could be */
                    /* used as a denial of service vector */
                    if (tif->tif_dir.td_bitspersample > 24)
                    {
                        fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                        TIFFWarningExtR(
                            tif, module,
                            "Ignoring %s because BitsPerSample=%" PRIu16 ">24",
                            fip ? fip->field_name : "unknown tagname",
                            tif->tif_dir.td_bitspersample);
                        continue;
                    }
                    countpersample = (1U << tif->tif_dir.td_bitspersample);
                    if ((dp->tdir_tag == TIFFTAG_TRANSFERFUNCTION) &&
                        (dp->tdir_count == (uint64_t)countpersample))
                    {
                        countrequired = countpersample;
                        incrementpersample = 0;
                    }
                    else
                    {
                        countrequired = 3 * countpersample;
                        incrementpersample = countpersample;
                    }
                    if (dp->tdir_count != (uint64_t)countrequired)
                    {
                        err = TIFFReadDirEntryErrCount;
                    }
                    else
                    {
                        err = TIFFReadDirEntryShortArray(tif, dp, &value);
                    }
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        goto bad;
                    }
                    if (err != TIFFReadDirEntryErrOk)
                    {
                        fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                        TIFFReadDirEntryOutputErr(
                            tif, err, module,
                            fip ? fip->field_name : "unknown tagname", 1);
                    }
                    else
                    {
                        TIFFSetField(tif, dp->tdir_tag, value,
                                     value + incrementpersample,
                                     value + 2 * (size_t)incrementpersample);
                        _TIFFfreeExt(tif, value);
                    }
                }
                break;
                    /* BEGIN REV 4.0 COMPATIBILITY */
                case TIFFTAG_OSUBFILETYPE:
                {
                    uint16_t valueo;
                    uint32_t value;
                    if (TIFFReadDirEntryShort(tif, dp, &valueo) ==
                        TIFFReadDirEntryErrOk)
                    {
                        switch (valueo)
                        {
                            case OFILETYPE_REDUCEDIMAGE:
                                value = FILETYPE_REDUCEDIMAGE;
                                break;
                            case OFILETYPE_PAGE:
                                value = FILETYPE_PAGE;
                                break;
                            default:
                                value = 0;
                                break;
                        }
                        if (value != 0)
                        {
                            TIFFSetField(tif, TIFFTAG_SUBFILETYPE, value);
                        }
                    }
                }
                break;
                /* END REV 4.0 COMPATIBILITY */
/* Disabled until #633: these tags can break compatibility (#575). */
/* NOLINTNEXTLINE(readability-avoid-unconditional-preprocessor-if) */
#if 0
                case TIFFTAG_EP_BATTERYLEVEL:
                    /* TIFFTAG_EP_BATTERYLEVEL can be RATIONAL or ASCII.
                     * LibTiff defines it as ASCII and converts RATIONAL to an
                     * ASCII string. */
                    switch (dp->tdir_type)
                    {
                        case TIFF_RATIONAL:
                        {
                            /* Read rational and convert to ASCII*/
                            enum TIFFReadDirEntryErr err;
                            TIFFRational rValue;
                            err = TIFFReadDirEntryCheckedRationalDirect(
                                tif, dp, &rValue);
                            if (err != TIFFReadDirEntryErrOk)
                            {
                                fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                                TIFFReadDirEntryOutputErr(
                                    tif, err, module,
                                    fip ? fip->field_name : "unknown tagname",
                                    1);
                            }
                            else
                            {
                                char szAux[32];
                                snprintf(szAux, sizeof(szAux) - 1,
                                         "%" PRIu32 "/%" PRIu32,
                                         rValue.numerator,
                                         rValue.denominator);
                                TIFFSetField(tif, dp->tdir_tag, szAux);
                            }
                        }
                        break;
                        case TIFF_ASCII:
                            (void)TIFFFetchNormalTag(tif, dp, TRUE, FALSE);
                            break;
                        default:
                            fip = TIFFFieldWithTag(tif, dp->tdir_tag);
                            TIFFWarningExtR(tif, module,
                                            "Invalid data type for tag %s. "
                                            "ASCII or RATIONAL expected",
                                            fip ? fip->field_name
                                                : "unknown tagname");
                            break;
                    }
                    break;
#endif
                default:
                    (void)TIFFFetchNormalTag(tif, dp, TRUE, FALSE);
                    break;
            } /* -- switch (dp->tdir_tag) -- */
        } /* -- if (!dp->tdir_ignore) */
    } /* -- for-loop -- */

    /* Evaluate final IFD data size. */
    CalcFinalIFDdatasizeReading(tif, dircount);

    /*
     * OJPEG hack:
     * - If a) compression is OJPEG, and b) photometric tag is missing,
     * then we consistently find that photometric should be YCbCr
     * - If a) compression is OJPEG, and b) photometric tag says it's RGB,
     * then we consistently find that the buggy implementation of the
     * buggy compression scheme matches photometric YCbCr instead.
     * - If a) compression is OJPEG, and b) bitspersample tag is missing,
     * then we consistently find bitspersample should be 8.
     * - If a) compression is OJPEG, b) samplesperpixel tag is missing,
     * and c) photometric is RGB or YCbCr, then we consistently find
     * samplesperpixel should be 3
     * - If a) compression is OJPEG, b) samplesperpixel tag is missing,
     * and c) photometric is MINISWHITE or MINISBLACK, then we consistently
     * find samplesperpixel should be 3
     */
    if (tif->tif_dir.td_compression == COMPRESSION_OJPEG)
    {
        if (!TIFFFieldSet(tif, FIELD_PHOTOMETRIC))
        {
            TIFFWarningExtR(
                tif, module,
                "Photometric tag is missing, assuming data is YCbCr");
            if (!TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR))
            {
                goto bad;
            }
        }
        else if (tif->tif_dir.td_photometric == PHOTOMETRIC_RGB)
        {
            tif->tif_dir.td_photometric = PHOTOMETRIC_YCBCR;
            TIFFWarningExtR(tif, module,
                            "Photometric tag value assumed incorrect, "
                            "assuming data is YCbCr instead of RGB");
        }
        if (!TIFFFieldSet(tif, FIELD_BITSPERSAMPLE))
        {
            TIFFWarningExtR(
                tif, module,
                "BitsPerSample tag is missing, assuming 8 bits per sample");
            if (!TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8))
            {
                goto bad;
            }
        }
        if (!TIFFFieldSet(tif, FIELD_SAMPLESPERPIXEL))
        {
            if (tif->tif_dir.td_photometric == PHOTOMETRIC_RGB)
            {
                TIFFWarningExtR(tif, module,
                                "SamplesPerPixel tag is missing, "
                                "assuming correct SamplesPerPixel value is 3");
                if (!TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3))
                {
                    goto bad;
                }
            }
            if (tif->tif_dir.td_photometric == PHOTOMETRIC_YCBCR)
            {
                TIFFWarningExtR(tif, module,
                                "SamplesPerPixel tag is missing, "
                                "applying correct SamplesPerPixel value of 3");
                if (!TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3))
                {
                    goto bad;
                }
            }
            /*
             * SamplesPerPixel tag is missing, but is not required
             * by spec.  Assume correct SamplesPerPixel value of 1.
             */
            else if (((tif->tif_dir.td_photometric == PHOTOMETRIC_MINISWHITE) ||
                      (tif->tif_dir.td_photometric ==
                       PHOTOMETRIC_MINISBLACK)) &&
                     !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1))
            {
                goto bad;
            }
        }
    }

    /*
     * Setup appropriate structures (by strip or by tile)
     * We do that only after the above OJPEG hack which alters SamplesPerPixel
     * and thus influences the number of strips in the separate planarconfig.
     */
    if (!TIFFFieldSet(tif, FIELD_TILEDIMENSIONS))
    {
        tif->tif_dir.td_nstrips = TIFFNumberOfStrips(tif);
        tif->tif_dir.td_tilewidth = tif->tif_dir.td_imagewidth;
        tif->tif_dir.td_tilelength = tif->tif_dir.td_rowsperstrip;
        tif->tif_dir.td_tiledepth = tif->tif_dir.td_imagedepth;
        tif->tif_flags &= ~TIFF_ISTILED;
    }
    else
    {
        tif->tif_dir.td_nstrips = TIFFNumberOfTiles(tif);
        tif->tif_flags |= TIFF_ISTILED;
    }
    if (!tif->tif_dir.td_nstrips)
    {
        TIFFErrorExtR(tif, module, "Cannot handle zero number of %s",
                      isTiled(tif) ? "tiles" : "strips");
        goto bad;
    }
    tif->tif_dir.td_stripsperimage = tif->tif_dir.td_nstrips;
    if (tif->tif_dir.td_planarconfig == PLANARCONFIG_SEPARATE)
    {
        tif->tif_dir.td_stripsperimage /= tif->tif_dir.td_samplesperpixel;
    }
    if (!TIFFFieldSet(tif, FIELD_STRIPOFFSETS))
    {
#ifdef OJPEG_SUPPORT
        if ((tif->tif_dir.td_compression == COMPRESSION_OJPEG) &&
            (isTiled(tif) == 0) && (tif->tif_dir.td_nstrips == 1))
        {
            /*
             * XXX: OJPEG hack.
             * If a) compression is OJPEG, b) it's not a tiled TIFF,
             * and c) the number of strips is 1,
             * then we tolerate the absence of stripoffsets tag,
             * because, presumably, all required data is in the
             * JpegInterchangeFormat stream.
             */
            TIFFSetFieldBit(tif, FIELD_STRIPOFFSETS);
        }
        else
#endif
        {
            MissingRequired(tif, isTiled(tif) ? "TileOffsets" : "StripOffsets");
            goto bad;
        }
    }

    if (tif->tif_mode == O_RDWR &&
        tif->tif_dir.td_stripoffset_entry.tdir_tag != 0 &&
        tif->tif_dir.td_stripoffset_entry.tdir_count == 0 &&
        tif->tif_dir.td_stripoffset_entry.tdir_type == 0 &&
        tif->tif_dir.td_stripoffset_entry.tdir_offset.toff_long8 == 0 &&
        tif->tif_dir.td_stripbytecount_entry.tdir_tag != 0 &&
        tif->tif_dir.td_stripbytecount_entry.tdir_count == 0 &&
        tif->tif_dir.td_stripbytecount_entry.tdir_type == 0 &&
        tif->tif_dir.td_stripbytecount_entry.tdir_offset.toff_long8 == 0)
    {
        /* Directory typically created with TIFFDeferStrileArrayWriting() */
        TIFFSetupStrips(tif);
    }
    else if (!(tif->tif_flags & TIFF_DEFERSTRILELOAD))
    {
        if (tif->tif_dir.td_stripoffset_entry.tdir_tag != 0)
        {
            if (!TIFFFetchStripThing(tif, &(tif->tif_dir.td_stripoffset_entry),
                                     tif->tif_dir.td_nstrips,
                                     &tif->tif_dir.td_stripoffset_p))
            {
                goto bad;
            }
            _TIFFSetStrileArrayCapacity(&tif->tif_dir,
                                        tif->tif_dir.td_stripbytecount_p,
                                        tif->tif_dir.td_nstrips);
        }
        if (tif->tif_dir.td_stripbytecount_entry.tdir_tag != 0)
        {
            if (!TIFFFetchStripThing(
                    tif, &(tif->tif_dir.td_stripbytecount_entry),
                    tif->tif_dir.td_nstrips, &tif->tif_dir.td_stripbytecount_p))
            {
                goto bad;
            }
            _TIFFSetStrileArrayCapacity(&tif->tif_dir,
                                        tif->tif_dir.td_stripoffset_p,
                                        tif->tif_dir.td_nstrips);
        }
    }

    /*
     * Verify Palette image has a Colormap.  This must come before the
     * ExtraSamples check below: the fallbacks change the photometric, and
     * with it the number of colour channels (issue #1050).
     */
    if (tif->tif_dir.td_photometric == PHOTOMETRIC_PALETTE &&
        !TIFFFieldSet(tif, FIELD_COLORMAP))
    {
        /* Keep the image readable, but say that the pixel data is being
         * reinterpreted: the palette indices are not colour values. */
        if (tif->tif_dir.td_bitspersample >= 8 &&
            tif->tif_dir.td_samplesperpixel == 3)
        {
            TIFFWarningExtR(tif, module,
                            "Photometric is Palette but the Colormap tag is "
                            "missing; treating the image as RGB");
            tif->tif_dir.td_photometric = PHOTOMETRIC_RGB;
        }
        else if (tif->tif_dir.td_bitspersample >= 8)
        {
            TIFFWarningExtR(tif, module,
                            "Photometric is Palette but the Colormap tag is "
                            "missing; treating the image as MinIsBlack");
            tif->tif_dir.td_photometric = PHOTOMETRIC_MINISBLACK;
        }
        else
        {
            MissingRequired(tif, "Colormap");
            goto bad;
        }
    }

    /*
     * Make sure all non-color channels are extrasamples.
     * If it's not the case, define them as such.
     */
    color_channels = _TIFFGetMaxColorChannels(tif->tif_dir.td_photometric);
    if (color_channels &&
        tif->tif_dir.td_samplesperpixel - tif->tif_dir.td_extrasamples >
            color_channels)
    {
        uint16_t old_extrasamples;
        uint16_t new_extrasamples;
        uint16_t *new_sampleinfo;

        TIFFWarningExtR(
            tif, module,
            "Sum of Photometric type-related "
            "color channels and ExtraSamples doesn't match SamplesPerPixel. "
            "Defining non-color channels as ExtraSamples.");

        old_extrasamples = tif->tif_dir.td_extrasamples;
        new_extrasamples =
            (uint16_t)(tif->tif_dir.td_samplesperpixel - color_channels);

        // sampleinfo should contain information relative to these new extra
        // samples.  The count is changed with the array, so that it never
        // exceeds the array's length.
        new_sampleinfo =
            (uint16_t *)_TIFFcallocExt(tif, new_extrasamples, sizeof(uint16_t));
        if (!new_sampleinfo)
        {
            TIFFErrorExtR(tif, module,
                          "Failed to allocate memory for new sampleinfo array "
                          "(%" PRIu16 " 16 bit elements)",
                          new_extrasamples);
            goto bad;
        }
        if (old_extrasamples > 0 && tif->tif_dir.td_sampleinfo)
        {
            memcpy(new_sampleinfo, tif->tif_dir.td_sampleinfo,
                   old_extrasamples * sizeof(uint16_t));
        }
        /* Fill additional extra sample info with allowed values
         * (EXTRASAMPLE_UNSPECIFIED=0). */
        memset(new_sampleinfo + old_extrasamples, 0,
               ((size_t)new_extrasamples - old_extrasamples) *
                   sizeof(uint16_t));
        if (tif->tif_dir.td_sampleinfo)
        {
            _TIFFfreeExt(tif, tif->tif_dir.td_sampleinfo);
        }
        tif->tif_dir.td_sampleinfo = new_sampleinfo;
        tif->tif_dir.td_extrasamples = new_extrasamples;
    }
    /*
     * OJPEG hack:
     * We do no further messing with strip/tile offsets/bytecounts in OJPEG
     * TIFFs
     */
    if (tif->tif_dir.td_compression != COMPRESSION_OJPEG)
    {
        /*
         * Attempt to deal with a missing StripByteCounts tag.
         */
        if (!TIFFFieldSet(tif, FIELD_STRIPBYTECOUNTS))
        {
            /*
             * Some manufacturers violate the spec by not giving
             * the size of the strips.  In this case, assume there
             * is one uncompressed strip of data.
             */
            if ((tif->tif_dir.td_planarconfig == PLANARCONFIG_CONTIG &&
                 tif->tif_dir.td_nstrips > 1) ||
                (tif->tif_dir.td_planarconfig == PLANARCONFIG_SEPARATE &&
                 tif->tif_dir.td_nstrips !=
                     (uint32_t)tif->tif_dir.td_samplesperpixel))
            {
                MissingRequired(tif, "StripByteCounts");
                goto bad;
            }
            TIFFWarningExtR(
                tif, module,
                "TIFF directory is missing required "
                "\"StripByteCounts\" field, calculating from imagelength");
            if (EstimateStripByteCounts(tif, dir, dircount) < 0)
            {
                goto bad;
            }
        }
        else if (tif->tif_dir.td_nstrips == 1 &&
                 !(tif->tif_flags & TIFF_ISTILED) &&
                 !IsEmptyImageBaseColorLayer(tif) && ByteCountLooksBad(tif))
        {
            /*
             * XXX: Plexus (and others) sometimes give a value of
             * zero for a tag when they don't know what the
             * correct value is!  Try and handle the simple case
             * of estimating the size of a one strip image.
             */
            TIFFWarningExtR(tif, module,
                            "Bogus \"StripByteCounts\" field, ignoring and "
                            "calculating from imagelength");
            if (EstimateStripByteCounts(tif, dir, dircount) < 0)
            {
                goto bad;
            }
        }
        else if (!(tif->tif_flags & TIFF_DEFERSTRILELOAD) &&
                 tif->tif_dir.td_planarconfig == PLANARCONFIG_CONTIG &&
                 tif->tif_dir.td_nstrips > 2 &&
                 tif->tif_dir.td_compression == COMPRESSION_NONE &&
                 TIFFGetStrileByteCount(tif, 0) !=
                     TIFFGetStrileByteCount(tif, 1) &&
                 TIFFGetStrileByteCount(tif, 0) != 0 &&
                 TIFFGetStrileByteCount(tif, 1) != 0)
        {
            /*
             * XXX: Some vendors fill StripByteCount array with
             * absolutely wrong values (it can be equal to
             * StripOffset array, for example). Catch this case
             * here.
             *
             * We avoid this check if deferring strile loading
             * as it would always force us to load the strip/tile
             * information.
             */
            TIFFWarningExtR(tif, module,
                            "Wrong \"StripByteCounts\" field, ignoring and "
                            "calculating from imagelength");
            if (EstimateStripByteCounts(tif, dir, dircount) < 0)
            {
                goto bad;
            }
        }
    }
    if (dir)
    {
        _TIFFfreeExt(tif, dir);
        dir = NULL;
    }
    if (!TIFFFieldSet(tif, FIELD_MAXSAMPLEVALUE))
    {
        if (tif->tif_dir.td_bitspersample >= 16)
        {
            tif->tif_dir.td_maxsamplevalue = 0xFFFF;
        }
        else
        {
            tif->tif_dir.td_maxsamplevalue =
                (uint16_t)((1 << tif->tif_dir.td_bitspersample) - 1);
        }
    }

#ifdef STRIPBYTECOUNTSORTED_UNUSED
    /*
     * XXX: We can optimize checking for the strip bounds using the sorted
     * bytecounts array. See also comments for TIFFAppendToStrip()
     * function in tif_write.c.
     */
    if (!(tif->tif_flags & TIFF_DEFERSTRILELOAD) && tif->tif_dir.td_nstrips > 1)
    {
        uint32_t strip;

        tif->tif_dir.td_stripbytecountsorted = 1;
        for (strip = 1; strip < tif->tif_dir.td_nstrips; strip++)
        {
            if (TIFFGetStrileOffset(tif, strip - 1) >
                TIFFGetStrileOffset(tif, strip))
            {
                tif->tif_dir.td_stripbytecountsorted = 0;
                break;
            }
        }
    }
#endif

    /*
     * An opportunity for compression mode dependent tag fixup
     */
    (*tif->tif_fixuptags)(tif);

    /*
     * Some manufacturers make life difficult by writing
     * large amounts of uncompressed data as a single strip.
     * This is contrary to the recommendations of the spec.
     * The following makes an attempt at breaking such images
     * into strips closer to the recommended 8k bytes.  A
     * side effect, however, is that the RowsPerStrip tag
     * value may be changed.
     */
    if ((tif->tif_dir.td_planarconfig == PLANARCONFIG_CONTIG) &&
        (tif->tif_dir.td_nstrips == 1) &&
        (tif->tif_dir.td_compression == COMPRESSION_NONE) &&
        ((tif->tif_flags & (TIFF_STRIPCHOP | TIFF_ISTILED)) == TIFF_STRIPCHOP))
    {
        ChopUpSingleUncompressedStrip(tif);
    }

    /* There are also uncompressed striped files with strips larger than */
    /* 2 GB, which make them unfriendly with a lot of code. If possible, */
    /* try to expose smaller "virtual" strips. */
    if (tif->tif_dir.td_planarconfig == PLANARCONFIG_CONTIG &&
        tif->tif_dir.td_compression == COMPRESSION_NONE &&
        (tif->tif_flags & (TIFF_STRIPCHOP | TIFF_ISTILED)) == TIFF_STRIPCHOP &&
        TIFFStripSize64(tif) > 0x7FFFFFFFUL)
    {
        TryChopUpUncompressedBigTiff(tif);
    }

    /*
     * Clear the dirty directory flag.
     */
    tif->tif_flags &= ~TIFF_DIRTYDIRECT;
    tif->tif_flags &= ~TIFF_DIRTYSTRIP;

    /*
     * Reinitialize some further i/o since we are starting on a new directory.
     */
    tif->tif_dir.td_scanlinesize = TIFFScanlineSize(tif);
    if (!tif->tif_dir.td_scanlinesize)
    {
        TIFFErrorExtR(tif, module, "Cannot handle zero scanline size");
        return (0);
    }

    if (isTiled(tif))
    {
        tif->tif_dir.td_tilesize = TIFFTileSize(tif);
        if (!tif->tif_dir.td_tilesize)
        {
            TIFFErrorExtR(tif, module, "Cannot handle zero tile size");
            return (0);
        }
    }
    else
    {
        if (!TIFFStripSize(tif))
        {
            TIFFErrorExtR(tif, module, "Cannot handle zero strip size");
            return (0);
        }
    }
    return (1);
bad:
    if (dir)
    {
        _TIFFfreeExt(tif, dir);
    }
    return (0);
} /*-- TIFFReadDirectory() --*/

/**
 * @brief Warn if directory tags are not strictly increasing.
 * @ingroup libtiff_private_ifd_reading
 *
 * Checks a borrowed array in place without sorting or marking duplicates.
 * Emits at most one order warning; equal adjacent tags also trigger it. No
 * allocation or ownership transfer.
 *
 * @param[in] tif Non-NULL handle; used only to dispatch diagnostics.
 * @param[in] dir Readable borrowed array of dircount parsed entries.
 * @param[in] dircount Number of entries.
 */
static void TIFFReadDirectoryCheckOrder(TIFF *tif, TIFFDirEntry *dir,
                                        uint16_t dircount)
{
    static const char module[] = "TIFFReadDirectoryCheckOrder";
    uint32_t m;
    uint16_t n;
    TIFFDirEntry *o;
    m = 0;
    for (n = 0, o = dir; n < dircount; n++, o++)
    {
        if (o->tdir_tag < m)
        {
            TIFFWarningExtR(tif, module,
                            "Invalid TIFF directory; tags are not sorted in "
                            "ascending order");
            break;
        }
        m = o->tdir_tag + 1U;
    }
}

/**
 * @brief Find the first parsed entry with a given tag.
 * @ingroup libtiff_private_ifd_reading
 *
 * Linear search without allocation, mutation, I/O, or diagnostics. The tif
 * argument is unused. Does not filter tdir_ignore or verify type/count.
 *
 * @param[in] tif Unused.
 * @param[in] dir Readable borrowed entry array.
 * @param[in] dircount Number of entries.
 * @param[in] tagid On-disk tag number.
 * @return Borrowed entry pointer into dir, or NULL if absent; lifetime
 * follows dir.
 */
static TIFFDirEntry *TIFFReadDirectoryFindEntry(TIFF *tif, TIFFDirEntry *dir,
                                                uint16_t dircount,
                                                uint16_t tagid)
{
    TIFFDirEntry *m;
    uint16_t n;
    (void)tif;
    for (m = dir, n = 0; n < dircount; m++, n++)
    {
        if (m->tdir_tag == tagid)
        {
            return (m);
        }
    }
    return (0);
}

/**
 * @brief Locate the first registered descriptor index for a tag.
 * @ingroup libtiff_private_ifd_reading
 *
 * Binary-searches a valid tag-sorted handle table, then backs up over equal
 * tag numbers. Does not validate the file type, allocate, issue
 * diagnostics, or transfer ownership. Caller must keep the table stable
 * during the search.
 *
 * @param[in] tif Non-NULL handle whose tif_fields table is searched; not
 * modified.
 * @param[in] tagid On-disk tag number.
 * @param[out] fii Non-NULL slot for the first descriptor index or
 * FAILED_FII.
 */
static void TIFFReadDirectoryFindFieldInfo(TIFF *tif, uint16_t tagid,
                                           uint32_t *fii)
{
    int32_t ma, mb, mc;
    ma = -1;
    mc = (int32_t)tif->tif_nfields;
    while (1)
    {
        if (ma + 1 == mc)
        {
            *fii = FAILED_FII;
            return;
        }
        mb = (ma + mc) / 2;
        if (tif->tif_fields[mb]->field_tag == (uint32_t)tagid)
        {
            break;
        }
        if (tif->tif_fields[mb]->field_tag < (uint32_t)tagid)
        {
            ma = mb;
        }
        else
        {
            mc = mb;
        }
    }
    while (1)
    {
        if (mb == 0)
        {
            break;
        }
        if (tif->tif_fields[mb - 1]->field_tag != (uint32_t)tagid)
        {
            break;
        }
        mb--;
    }
    *fii = (uint32_t)mb;
}

/*
 * Read custom directory from the arbitrary offset.
 * The code is very similar to TIFFReadDirectory().
 */
int TIFFReadCustomDirectory(TIFF *tif, toff_t diroff,
                            const TIFFFieldArray *infoarray)
{
    static const char module[] = "TIFFReadCustomDirectory";
    TIFFDirEntry *dir;
    uint16_t dircount;
    TIFFDirEntry *dp;
    uint16_t di;
    const TIFFField *fip;
    uint32_t fii;

    assert(infoarray != NULL);
    dircount = TIFFFetchDirectory(tif, diroff, &dir, NULL);
    /* To be able to return from SubIFD or custom-IFD to main-IFD.  Set it
     * whether or not the read succeeds, since TIFFFetchDirectory() has
     * already moved tif_diroff to the custom IFD (cf. #618 for SubIFDs). */
    tif->tif_setdirectory_force_absolute = TRUE;
    if (!dircount)
    {
        TIFFErrorExtR(tif, module,
                      "Failed to read custom directory at offset %" PRIu64,
                      diroff);
        return 0;
    }
    TIFFReadDirectoryCheckOrder(tif, dir, dircount);

    /*
     * Mark duplicates of any tag to be ignored (bugzilla 1994)
     * to avoid certain pathological problems.
     */
    {
        TIFFDirEntry *ma;
        uint16_t mb;
        for (ma = dir, mb = 0; mb < dircount; ma++, mb++)
        {
            TIFFDirEntry *na;
            uint16_t nb;
            for (na = ma + 1, nb = (uint16_t)(mb + 1); nb < dircount;
                 na++, nb++)
            {
                if (ma->tdir_tag == na->tdir_tag)
                {
                    na->tdir_ignore = TRUE;
                }
            }
        }
    }

    /* Free any old stuff and reinit. */
    TIFFFreeDirectory(tif);
    /* Even if custom directories do not need the default settings of a standard
     * IFD, the pointer to the TIFFSetField() and TIFFGetField() (i.e.
     * tif->tif_tagmethods.vsetfield and tif->tif_tagmethods.vgetfield) need to
     * be initialized, which is done in TIFFDefaultDirectory().
     * After that, the field array for the custom tags needs to be setup again.
     */
    TIFFDefaultDirectory(tif);
    _TIFFSetupFields(tif, infoarray);

    /* Allocate arrays for offset values outside IFD entry for IFD data size
     * checking. Note: Counter are reset within TIFFFreeDirectory(). */
    tif->tif_dir.td_dirdatasize_offsets =
        (TIFFEntryOffsetAndLength *)_TIFFmallocExt(
            tif,
            (tmsize_t)dircount * (tmsize_t)sizeof(TIFFEntryOffsetAndLength));
    tif->tif_dir.td_dirdatasize_Nalloc =
        tif->tif_dir.td_dirdatasize_offsets != NULL ? dircount : 0;
    if (tif->tif_dir.td_dirdatasize_offsets == NULL)
    {
        TIFFErrorExtR(
            tif, module,
            "Failed to allocate memory for counting IFD data size at reading");
        if (dir)
        {
            _TIFFfreeExt(tif, dir);
        }
        return 0;
    }

    for (di = 0, dp = dir; di < dircount; di++, dp++)
    {
        TIFFReadDirectoryFindFieldInfo(tif, dp->tdir_tag, &fii);
        if (fii == FAILED_FII)
        {
            /* Before creating an anonymous field, check whether this
             * tag is defined in the default TIFF field array.  Tags
             * like GPSIFD or EXIFIFD have known scalar types there
             * (e.g. TIFF_SETGET_UINT64 with passcount=FALSE) that
             * must be preserved; an anonymous field would change their
             * get/set convention to the passcount (count+pointer)
             * form, causing va_arg mismatches in callers that expect
             * the documented convention.
             *
             * Only FIELD_CUSTOM descriptors are usable here.  The
             * other descriptors rely on specialised handling in
             * TIFFReadDirectory() and _TIFFVSetField() that custom
             * directories do not provide: ColorMap and
             * TransferFunction (TIFF_SETGET_OTHER) would trigger an
             * assertion abort inside TIFFFetchNormalTag();
             * StripOffsets and StripByteCounts
             * (TIFF_SETGET_UNDEFINED) would report an error instead
             * of being read; TIFF_SETGET_UINT16_PAIR (TIFFTAG_DOTRANGE)
             * uses a two-pointer variadic TIFFGetField() signature that
             * breaks generic custom-directory tag readers; FIELD_IGNORE
             * entries would be silently discarded; and Compression would
             * call TIFFSetCompressionScheme() while reading a custom
             * directory.  Such tags keep using the anonymous path,
             * as before.
             *
             * Also verify that the on-disk type is compatible with
             * the definition.  EXIFIFD/GPSIFD are defined as
             * TIFF_LONG8 but appear as TIFF_LONG or TIFF_IFD in
             * ClassicTIFF files; the TIFFReadDirEntry*() functions
             * already promote within the LONG/IFD family, so those
             * types are accepted as mutually compatible. */
            const TIFFFieldArray *default_fields = _TIFFGetFields();
            const TIFFField *fld = NULL;
            TIFFField *anon = NULL;
            for (uint32_t k = 0; k < default_fields->count; k++)
            {
                const TIFFField *candidate = &default_fields->fields[k];
                if (candidate->field_tag != (uint32_t)dp->tdir_tag)
                {
                    continue;
                }
                if (candidate->field_bit != FIELD_CUSTOM)
                {
                    continue;
                }
                if (candidate->set_get_field_type == TIFF_SETGET_OTHER ||
                    candidate->set_get_field_type == TIFF_SETGET_UNDEFINED ||
                    candidate->set_get_field_type == TIFF_SETGET_UINT16_PAIR)
                {
                    continue;
                }
                /* Check type compatibility: TIFF_ANY matches
                 * everything; otherwise the on-disk type must match
                 * the definition, or both must be in the IFD/LONG
                 * family (LONG, IFD, LONG8, IFD8). */
                if (candidate->field_type != TIFF_ANY &&
                    candidate->field_type != dp->tdir_type)
                {
                    if ((candidate->field_type == TIFF_LONG ||
                         candidate->field_type == TIFF_IFD ||
                         candidate->field_type == TIFF_LONG8 ||
                         candidate->field_type == TIFF_IFD8) &&
                        (dp->tdir_type == TIFF_LONG ||
                         dp->tdir_type == TIFF_IFD ||
                         dp->tdir_type == TIFF_LONG8 ||
                         dp->tdir_type == TIFF_IFD8))
                    {
                        /* IFD-family types are compatible */
                    }
                    else
                    {
                        continue;
                    }
                }
                fld = candidate;
                break;
            }
            if (fld == NULL)
            {
                if (tif->tif_warn_about_unknown_tags)
                {
                    TIFFWarningExtR(tif, module,
                                    "Unknown field with tag %" PRIu16
                                    " (0x%" PRIx16 ") encountered",
                                    dp->tdir_tag, dp->tdir_tag);
                }
                anon = _TIFFCreateAnonField(tif, dp->tdir_tag,
                                            (TIFFDataType)dp->tdir_type);
                fld = anon;
            }
            if (fld == NULL || !_TIFFMergeFields(tif, fld, 1))
            {
                /* An anonymous field that was not registered is still
                 * owned here. */
                _TIFFFreeAnonField(tif, anon);
                if (tif->tif_warn_about_unknown_tags)
                {
                    TIFFWarningExtR(
                        tif, module,
                        "Registering anonymous field with tag %" PRIu16
                        " (0x%" PRIx16 ") failed",
                        dp->tdir_tag, dp->tdir_tag);
                }
                dp->tdir_ignore = TRUE;
            }
            else
            {
                TIFFReadDirectoryFindFieldInfo(tif, dp->tdir_tag, &fii);
                assert(fii != FAILED_FII);
            }
        }
        if (!dp->tdir_ignore)
        {
            fip = tif->tif_fields[fii];
            if (fip->field_bit == FIELD_IGNORE)
            {
                dp->tdir_ignore = TRUE;
            }
            else
            {
                /* check data type - IFD-family types (LONG, IFD,
                 * LONG8, IFD8) are mutually compatible because the
                 * TIFFReadDirEntry*() functions promote them. */
                while ((fip->field_type != TIFF_ANY) &&
                       (fip->field_type != dp->tdir_type) &&
                       !((fip->field_type == TIFF_LONG ||
                          fip->field_type == TIFF_IFD ||
                          fip->field_type == TIFF_LONG8 ||
                          fip->field_type == TIFF_IFD8) &&
                         (dp->tdir_type == TIFF_LONG ||
                          dp->tdir_type == TIFF_IFD ||
                          dp->tdir_type == TIFF_LONG8 ||
                          dp->tdir_type == TIFF_IFD8)))
                {
                    fii++;
                    if ((fii == tif->tif_nfields) ||
                        (tif->tif_fields[fii]->field_tag !=
                         (uint32_t)dp->tdir_tag))
                    {
                        fii = 0xFFFF;
                        break;
                    }
                    fip = tif->tif_fields[fii];
                }
                if (fii == 0xFFFF)
                {
                    TIFFWarningExtR(tif, module,
                                    "Wrong data type %" PRIu16
                                    " for \"%s\"; tag ignored",
                                    dp->tdir_type, fip->field_name);
                    dp->tdir_ignore = TRUE;
                }
                else
                {
                    /* check count if known in advance */
                    if ((fip->field_readcount != TIFF_VARIABLE) &&
                        (fip->field_readcount != TIFF_VARIABLE2))
                    {
                        uint32_t expected;
                        if (fip->field_readcount == TIFF_SPP)
                        {
                            expected =
                                (uint32_t)tif->tif_dir.td_samplesperpixel;
                        }
                        else
                        {
                            expected = (uint32_t)fip->field_readcount;
                        }
                        if (!CheckDirCount(tif, dp, expected))
                        {
                            dp->tdir_ignore = TRUE;
                        }
                    }
                }
            }
            if (!dp->tdir_ignore)
            {
                switch (dp->tdir_tag)
                {
                    case EXIFTAG_SUBJECTDISTANCE:
                        if (!TIFFFieldIsAnonymous(fip))
                        {
                            /* should only be called on a Exif directory */
                            /* when exifFields[] is active */
                            (void)TIFFFetchSubjectDistance(tif, dp);
                        }
                        else
                        {
                            (void)TIFFFetchNormalTag(tif, dp, TRUE, TRUE);
                        }
                        break;
                    default:
                        (void)TIFFFetchNormalTag(tif, dp, TRUE, TRUE);
                        break;
                }
            } /*-- if (!dp->tdir_ignore) */
        }
    }
    /* Evaluate final IFD data size. */
    CalcFinalIFDdatasizeReading(tif, dircount);

    if (dir)
    {
        _TIFFfreeExt(tif, dir);
    }
    return 1;
}

/*
 * EXIF is important special case of custom IFD, so we have a special
 * function to read it.
 */
int TIFFReadEXIFDirectory(TIFF *tif, toff_t diroff)
{
    return TIFFReadCustomDirectory(tif, diroff, _TIFFGetExifFields());
}

/*
 *--: EXIF-GPS custom directory reading as another special case of custom IFD.
 */
int TIFFReadGPSDirectory(TIFF *tif, toff_t diroff)
{
    return TIFFReadCustomDirectory(tif, diroff, _TIFFGetGpsFields());
}

/**
 * @brief Replace missing or suspect strile byte counts with estimates.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires established nonzero strile geometry and valid offset entries.
 * Loads offsets, possibly clears deferred entries, frees the previous count
 * array, and allocates a replacement. Estimates compressed extents from
 * file/IFD space, or uncompressed tile/row sizes, then marks byte-count
 * presence and may default RowsPerStrip. Estimates are heuristics and may
 * be partial on failure. Some overflow failures return silently;
 * allocator/unknown-type/file-size rejection can diagnose. New arrays
 * remain directory-owned; old borrowed views are invalidated.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] dir Borrowed raw entry array used to estimate indirect
 * metadata space.
 * @param[in] dircount Number of parsed entries.
 * @return One after estimates are installed, minus one on detected size,
 * allocation, or offset-load failure; zero is not the failure convention.
 */
static int EstimateStripByteCounts(TIFF *tif, TIFFDirEntry *dir,
                                   uint16_t dircount)
{
    static const char module[] = "EstimateStripByteCounts";

    TIFFDirEntry *dp;
    TIFFDirectory *td = &tif->tif_dir;
    uint32_t strip;

    /* Do not try to load stripbytecount as we will compute it */
    if (!_TIFFFillStrilesInternal(tif, 0))
    {
        return -1;
    }

    const uint64_t allocsize = (uint64_t)td->td_nstrips * sizeof(uint64_t);
    uint64_t filesize = 0;
    if (allocsize > 100 * 1024 * 1024)
    {
        /* Before allocating a huge amount of memory for corrupted files, check
         * if size of requested memory is not greater than file size. */
        filesize = TIFFGetFileSize(tif);
        if (allocsize > filesize)
        {
            TIFFWarningExtR(
                tif, module,
                "Requested memory size for StripByteCounts of %" PRIu64
                " is greater than filesize %" PRIu64 ". Memory not allocated",
                allocsize, filesize);
            return -1;
        }
    }

    if (td->td_stripbytecount_p)
    {
        _TIFFfreeExt(tif, td->td_stripbytecount_p);
    }
    td->td_stripbytecount_p = (uint64_t *)_TIFFCheckMalloc(
        tif, td->td_nstrips, sizeof(uint64_t), "for \"StripByteCounts\" array");
    if (td->td_stripbytecount_p == NULL)
    {
        return -1;
    }
    _TIFFSetStrileArrayCapacity(td, td->td_stripoffset_p, td->td_nstrips);

    if (td->td_compression != COMPRESSION_NONE)
    {
        uint64_t space;
        uint16_t n;
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            space = sizeof(TIFFHeaderClassic) + 2 +
                    (unsigned long)dircount * 12 + 4;
        }
        else
        {
            space =
                sizeof(TIFFHeaderBig) + 8 + (unsigned long)dircount * 20 + 8;
        }
        /* calculate amount of space used by indirect values */
        for (dp = dir, n = dircount; n > 0; n--, dp++)
        {
            uint32_t typewidth;
            uint64_t datasize;
            typewidth = (uint32_t)TIFFDataWidth((TIFFDataType)dp->tdir_type);
            if (typewidth == 0)
            {
                TIFFErrorExtR(
                    tif, module,
                    "Cannot determine size of unknown tag type %" PRIu16,
                    dp->tdir_type);
                return -1;
            }
            if (dp->tdir_count > UINT64_MAX / typewidth)
            {
                return -1;
            }
            datasize = (uint64_t)typewidth * dp->tdir_count;
            if (!(tif->tif_flags & TIFF_BIGTIFF))
            {
                if (datasize <= 4)
                {
                    datasize = 0;
                }
            }
            else
            {
                if (datasize <= 8)
                {
                    datasize = 0;
                }
            }
            if (space > UINT64_MAX - datasize)
            {
                return -1;
            }
            space += datasize;
        }
        if (filesize == 0)
        {
            filesize = TIFFGetFileSize(tif);
        }
        if (filesize < space)
        {
            /* we should perhaps return in error ? */
            space = filesize;
        }
        else
        {
            space = filesize - space;
        }
        if (td->td_planarconfig == PLANARCONFIG_SEPARATE)
        {
            space /= td->td_samplesperpixel;
        }
        for (strip = 0; strip < td->td_nstrips; strip++)
        {
            td->td_stripbytecount_p[strip] = space;
        }
        /*
         * This gross hack handles the case were the offset to
         * the last strip is past the place where we think the strip
         * should begin.  Since a strip of data must be contiguous,
         * it's safe to assume that we've overestimated the amount
         * of data in the strip and trim this number back accordingly.
         */
        strip--;
        if (td->td_stripoffset_p[strip] >
            UINT64_MAX - td->td_stripbytecount_p[strip])
        {
            return -1;
        }
        if (td->td_stripoffset_p[strip] + td->td_stripbytecount_p[strip] >
            filesize)
        {
            if (td->td_stripoffset_p[strip] >= filesize)
            {
                /* Not sure what we should in that case... */
                td->td_stripbytecount_p[strip] = 0;
            }
            else
            {
                td->td_stripbytecount_p[strip] =
                    filesize - td->td_stripoffset_p[strip];
            }
        }
    }
    else if (isTiled(tif))
    {
        uint64_t bytespertile = TIFFTileSize64(tif);

        for (strip = 0; strip < td->td_nstrips; strip++)
        {
            td->td_stripbytecount_p[strip] = bytespertile;
        }
    }
    else
    {
        uint64_t rowbytes = TIFFScanlineSize64(tif);
        uint32_t rowsperstrip = td->td_imagelength / td->td_stripsperimage;
        for (strip = 0; strip < td->td_nstrips; strip++)
        {
            if (rowbytes > 0 && rowsperstrip > UINT64_MAX / rowbytes)
            {
                return -1;
            }
            td->td_stripbytecount_p[strip] = rowbytes * rowsperstrip;
        }
    }
    TIFFSetFieldBit(tif, FIELD_STRIPBYTECOUNTS);
    if (!TIFFFieldSet(tif, FIELD_ROWSPERSTRIP))
    {
        td->td_rowsperstrip = td->td_imagelength;
    }
    return 1;
}

/**
 * @brief Report an absent required image tag.
 * @ingroup libtiff_private_ifd_reading
 *
 * Dispatches an error using a borrowed name. Does not supply a default,
 * alter state, terminate, or transfer ownership.
 *
 * @param[in] tif Non-NULL handle; used only to dispatch diagnostics.
 * @param[in] tagname Non-NULL null-terminated tag name.
 */
static void MissingRequired(TIFF *tif, const char *tagname)
{
    static const char module[] = "MissingRequired";

    TIFFErrorExtR(tif, module,
                  "TIFF directory is missing required \"%s\" field", tagname);
}

/**
 * @brief Hash a directory-map offset key.
 * @ingroup libtiff_private_directory_navigation
 *
 * Uses only the offset key; all records and key fields must remain
 * live/stable while stored. No allocation, diagnostics, mutation, or
 * ownership transfer occurs. XORs the upper and lower 32-bit offset halves.
 *
 * @param[in] elt Non-NULL borrowed TIFFOffsetAndDirNumber record.
 * @return Unsigned hash value; collisions are resolved by the matching
 * equality callback.
 */
static unsigned long hashFuncOffsetToNumber(const void *elt)
{
    const TIFFOffsetAndDirNumber *offsetAndDirNumber =
        (const TIFFOffsetAndDirNumber *)elt;
    const uint32_t hash = (uint32_t)(offsetAndDirNumber->offset >> 32) ^
                          ((uint32_t)offsetAndDirNumber->offset & 0xFFFFFFFFU);
    return hash;
}

/**
 * @brief Compare directory-map records by offset.
 * @ingroup libtiff_private_directory_navigation
 *
 * Uses only the offset key; all records and key fields must remain
 * live/stable while stored. No allocation, diagnostics, mutation, or
 * ownership transfer occurs.
 *
 * @param[in] elt1 Non-NULL borrowed left record.
 * @param[in] elt2 Non-NULL borrowed right record.
 * @return True for equal keys, false otherwise; ignores the other record
 * member.
 */
static bool equalFuncOffsetToNumber(const void *elt1, const void *elt2)
{
    const TIFFOffsetAndDirNumber *offsetAndDirNumber1 =
        (const TIFFOffsetAndDirNumber *)elt1;
    const TIFFOffsetAndDirNumber *offsetAndDirNumber2 =
        (const TIFFOffsetAndDirNumber *)elt2;
    return offsetAndDirNumber1->offset == offsetAndDirNumber2->offset;
}

/**
 * @brief Hash a directory-map directory index key.
 * @ingroup libtiff_private_directory_navigation
 *
 * Uses only the directory index key; all records and key fields must remain
 * live/stable while stored. No allocation, diagnostics, mutation, or
 * ownership transfer occurs. Returns the index as unsigned long.
 *
 * @param[in] elt Non-NULL borrowed TIFFOffsetAndDirNumber record.
 * @return Unsigned hash value; collisions are resolved by the matching
 * equality callback.
 */
static unsigned long hashFuncNumberToOffset(const void *elt)
{
    const TIFFOffsetAndDirNumber *offsetAndDirNumber =
        (const TIFFOffsetAndDirNumber *)elt;
    return offsetAndDirNumber->dirNumber;
}

/**
 * @brief Compare directory-map records by directory index.
 * @ingroup libtiff_private_directory_navigation
 *
 * Uses only the directory index key; all records and key fields must remain
 * live/stable while stored. No allocation, diagnostics, mutation, or
 * ownership transfer occurs.
 *
 * @param[in] elt1 Non-NULL borrowed left record.
 * @param[in] elt2 Non-NULL borrowed right record.
 * @return True for equal keys, false otherwise; ignores the other record
 * member.
 */
static bool equalFuncNumberToOffset(const void *elt1, const void *elt2)
{
    const TIFFOffsetAndDirNumber *offsetAndDirNumber1 =
        (const TIFFOffsetAndDirNumber *)elt1;
    const TIFFOffsetAndDirNumber *offsetAndDirNumber2 =
        (const TIFFOffsetAndDirNumber *)elt2;
    return offsetAndDirNumber1->dirNumber == offsetAndDirNumber2->dirNumber;
}

/**
 * @brief Add a directory-tracking record to both directory maps.
 * @ingroup libtiff_private_directory_navigation
 *
 * tif_map_dir_offset_to_number owns the record and releases it with
 * _TIFFfreeExt(); tif_map_dir_number_to_offset only borrows it. If the second
 * insertion fails, the record is removed from the first map again, so both
 * maps always hold the same records. Each failure is reported through
 * TIFFErrorExtR() under the _TIFFCheckDirNumberAndOffset module name.
 *
 * @param[in,out] tif Non-NULL handle whose two maps already exist.
 * @param[in] entryPtr Record allocated with _TIFFmallocExt() for @p tif.
 * Ownership passes to the maps in all cases: after a failure the record has
 * been released and the caller must neither use nor free it.
 * @return true if the record is in both maps, false otherwise.
 */
static bool insertOffsetAndDirNumber(TIFF *tif,
                                     TIFFOffsetAndDirNumber *entryPtr)
{
    if (!TIFFHashSetInsert(tif->tif_map_dir_offset_to_number, entryPtr))
    {
        TIFFErrorExtR(tif, "_TIFFCheckDirNumberAndOffset",
                      "Insertion in tif_map_dir_offset_to_number failed");
        return false;
    }
    if (!TIFFHashSetInsert(tif->tif_map_dir_number_to_offset, entryPtr))
    {
        TIFFErrorExtR(tif, "_TIFFCheckDirNumberAndOffset",
                      "Insertion in tif_map_dir_number_to_offset failed");
        if (!TIFFHashSetRemove(tif->tif_map_dir_offset_to_number, entryPtr))
        {
            TIFFErrorExtR(tif, "_TIFFCheckDirNumberAndOffset",
                          "Rollback of directory tracking entry failed");
        }
        return false;
    }
    return true;
}

int _TIFFCheckDirNumberAndOffset(TIFF *tif, tdir_t dirn, uint64_t diroff)
{
    if (diroff == 0) /* no more directories */
    {
        return 0;
    }

    if (tif->tif_map_dir_offset_to_number == NULL)
    {
        tif->tif_map_dir_offset_to_number = TIFFHashSetNew(
            tif, hashFuncOffsetToNumber, equalFuncOffsetToNumber, _TIFFfreeExt);
        if (tif->tif_map_dir_offset_to_number == NULL)
        {
            TIFFErrorExtR(tif, "_TIFFCheckDirNumberAndOffset",
                          "Not enough memory");
            return 0;
        }
    }

    if (tif->tif_map_dir_number_to_offset == NULL)
    {
        /* No free callback for this map, as it shares the same items as
         * tif->tif_map_dir_offset_to_number. */
        tif->tif_map_dir_number_to_offset = TIFFHashSetNew(
            tif, hashFuncNumberToOffset, equalFuncNumberToOffset, NULL);
        if (tif->tif_map_dir_number_to_offset == NULL)
        {
            TIFFErrorExtR(tif, "_TIFFCheckDirNumberAndOffset",
                          "Not enough memory");
            return 0;
        }
    }

    /* Check if offset is already in the list:
     * - yes: check, if offset is at the same IFD number - if not, it is an IFD
     * loop
     * -  no: add to list or update offset at that IFD number
     */
    TIFFOffsetAndDirNumber entry;
    entry.offset = diroff;
    entry.dirNumber = dirn;

    TIFFOffsetAndDirNumber *foundEntry =
        (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
            tif->tif_map_dir_offset_to_number, &entry);
    if (foundEntry)
    {
        if (foundEntry->dirNumber == dirn)
        {
            return 1;
        }
        else
        {
            TIFFWarningExtR(tif, "_TIFFCheckDirNumberAndOffset",
                            "TIFF directory %d has IFD looping to directory %u "
                            "at offset 0x%" PRIx64 " (%" PRIu64 ")",
                            (int)dirn - 1, foundEntry->dirNumber, diroff,
                            diroff);
            return 0;
        }
    }

    /* Check if offset of an IFD has been changed and update offset of that IFD
     * number. */
    foundEntry = (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
        tif->tif_map_dir_number_to_offset, &entry);
    if (foundEntry)
    {
        if (foundEntry->offset != diroff)
        {
            TIFFOffsetAndDirNumber entryOld;
            entryOld.offset = foundEntry->offset;
            entryOld.dirNumber = dirn;
            /* We must remove first from tif_map_dir_number_to_offset as the */
            /* entry is owned (and thus freed) by */
            /* tif_map_dir_offset_to_number */
            TIFFOffsetAndDirNumber *foundEntryOld =
                (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
                    tif->tif_map_dir_number_to_offset, &entryOld);
            if (foundEntryOld)
            {
                TIFFHashSetRemove(tif->tif_map_dir_number_to_offset,
                                  foundEntryOld);
            }
            foundEntryOld = (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
                tif->tif_map_dir_offset_to_number, &entryOld);
            if (foundEntryOld)
            {
                TIFFHashSetRemove(tif->tif_map_dir_offset_to_number,
                                  foundEntryOld);
            }

            TIFFOffsetAndDirNumber *entryPtr =
                (TIFFOffsetAndDirNumber *)_TIFFmallocExt(
                    tif, sizeof(TIFFOffsetAndDirNumber));
            if (entryPtr == NULL)
            {
                return 0;
            }

            /* Add IFD offset and dirn to IFD directory list */
            *entryPtr = entry;

            if (!insertOffsetAndDirNumber(tif, entryPtr))
            {
                return 0;
            }
        }
        return 1;
    }

    /* Arbitrary (hopefully big enough) limit */
    if (TIFFHashSetSize(tif->tif_map_dir_offset_to_number) >=
        TIFF_MAX_DIR_COUNT)
    {
        TIFFErrorExtR(tif, "_TIFFCheckDirNumberAndOffset",
                      "Cannot handle more than %u TIFF directories",
                      (unsigned)TIFF_MAX_DIR_COUNT);
        return 0;
    }

    TIFFOffsetAndDirNumber *entryPtr = (TIFFOffsetAndDirNumber *)_TIFFmallocExt(
        tif, sizeof(TIFFOffsetAndDirNumber));
    if (entryPtr == NULL)
    {
        TIFFErrorExtR(tif, "_TIFFCheckDirNumberAndOffset",
                      "Cannot allocate directory tracking entry");
        return 0;
    }

    /* Add IFD offset and dirn to IFD directory list */
    *entryPtr = entry;

    if (!insertOffsetAndDirNumber(tif, entryPtr))
    {
        return 0;
    }

    return 1;
} /* --- _TIFFCheckDirNumberAndOffset() ---*/

int _TIFFGetDirNumberFromOffset(TIFF *tif, uint64_t diroff, tdir_t *dirn)
{
    if (diroff == 0) /* no more directories */
    {
        return 0;
    }

    /* Check if offset is already in the list and return matching directory
     * number. Otherwise update IFD list using TIFFNumberOfDirectories() and
     * search again in IFD list.
     */
    if (tif->tif_map_dir_offset_to_number == NULL)
    {
        return 0;
    }
    TIFFOffsetAndDirNumber entry;
    entry.offset = diroff;
    entry.dirNumber = 0; /* not used */

    TIFFOffsetAndDirNumber *foundEntry =
        (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
            tif->tif_map_dir_offset_to_number, &entry);
    if (foundEntry)
    {
        *dirn = foundEntry->dirNumber;
        return 1;
    }

    /* This updates the directory list for all main-IFDs in the file. */
    TIFFNumberOfDirectories(tif);

    foundEntry = (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
        tif->tif_map_dir_offset_to_number, &entry);
    if (foundEntry)
    {
        *dirn = foundEntry->dirNumber;
        return 1;
    }

    return 0;
} /*--- _TIFFGetDirNumberFromOffset() ---*/

int _TIFFGetOffsetFromDirNumber(TIFF *tif, tdir_t dirn, uint64_t *diroff)
{

    if (tif->tif_map_dir_number_to_offset == NULL)
    {
        return 0;
    }
    TIFFOffsetAndDirNumber entry;
    entry.offset = 0; /* not used */
    entry.dirNumber = dirn;

    TIFFOffsetAndDirNumber *foundEntry =
        (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
            tif->tif_map_dir_number_to_offset, &entry);
    if (foundEntry)
    {
        *diroff = foundEntry->offset;
        return 1;
    }

    return 0;
} /*--- _TIFFGetOffsetFromDirNumber() ---*/

int _TIFFRemoveEntryFromDirectoryListByOffset(TIFF *tif, uint64_t diroff)
{
    if (tif->tif_map_dir_offset_to_number == NULL)
    {
        return 1;
    }

    TIFFOffsetAndDirNumber entryOld;
    entryOld.offset = diroff;
    entryOld.dirNumber = 0;
    /* We must remove first from tif_map_dir_number_to_offset as the
     * entry is owned (and thus freed) by tif_map_dir_offset_to_number.
     * However, we need firstly to find the directory number from offset. */

    TIFFOffsetAndDirNumber *foundEntryOldOff =
        (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
            tif->tif_map_dir_offset_to_number, &entryOld);
    if (foundEntryOldOff)
    {
        entryOld.dirNumber = foundEntryOldOff->dirNumber;
        if (tif->tif_map_dir_number_to_offset != NULL)
        {
            TIFFOffsetAndDirNumber *foundEntryOldDir =
                (TIFFOffsetAndDirNumber *)TIFFHashSetLookup(
                    tif->tif_map_dir_number_to_offset, &entryOld);
            if (foundEntryOldDir)
            {
                TIFFHashSetRemove(tif->tif_map_dir_number_to_offset,
                                  foundEntryOldDir);
                TIFFHashSetRemove(tif->tif_map_dir_offset_to_number,
                                  foundEntryOldOff);
                return 1;
            }
        }
        else
        {
            TIFFErrorExtR(tif, "_TIFFRemoveEntryFromDirectoryListByOffset",
                          "Unexpectedly tif_map_dir_number_to_offset is "
                          "missing but tif_map_dir_offset_to_number exists.");
            return 0;
        }
    }
    return 1;
} /*--- _TIFFRemoveEntryFromDirectoryListByOffset() ---*/

/*
 * Check the count field of a directory entry against a known value.  The
 * caller is expected to skip/ignore the tag if there is a mismatch.
 */
/**
 * @brief Validate or trim an entry to its expected count.
 * @ingroup libtiff_private_ifd_reading
 *
 * A short entry warns and fails without trimming. An excessive count warns,
 * is reduced in the parsed entry, and succeeds. Exact counts succeed
 * silently. The readers decide from the count whether the entry holds the
 * value or its offset. If only the trimmed value fits in the entry, its raw
 * bytes are therefore read from the file and replace the offset; a failure
 * to read them warns and fails. Does not allocate or transfer ownership.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in,out] dir Non-NULL parsed entry whose count may be reduced, and
 * whose offset may be replaced by the value.
 * @param[in] count Expected element count.
 * @return One for exact/trimmed counts, zero for insufficient count or
 * unreadable value.
 */
static int CheckDirCount(TIFF *tif, TIFFDirEntry *dir, uint32_t count)
{
    static const char module[] = "CheckDirCount";
    if ((uint64_t)count > dir->tdir_count)
    {
        const TIFFField *fip = TIFFFieldWithTag(tif, dir->tdir_tag);
        TIFFWarningExtR(tif, module,
                        "%s: incorrect count for field \"%s\" (%" PRIu64
                        ", expecting %" PRIu32 "); tag ignored",
                        tif->tif_name,
                        fip ? fip->field_name : "unknown tagname",
                        dir->tdir_count, count);
        return (0);
    }
    else if ((uint64_t)count < dir->tdir_count)
    {
        const TIFFField *fip = TIFFFieldWithTag(tif, dir->tdir_tag);
        TIFFWarningExtR(tif, module,
                        "%s: incorrect count for field \"%s\" (%" PRIu64
                        ", expecting %" PRIu32 "); tag trimmed",
                        tif->tif_name,
                        fip ? fip->field_name : "unknown tagname",
                        dir->tdir_count, count);
        const uint64_t slotsize = (tif->tif_flags & TIFF_BIGTIFF) ? 8U : 4U;
        const uint64_t width =
            (uint64_t)TIFFDataWidth((TIFFDataType)dir->tdir_type);
        if (count > 0 && width > 0 && dir->tdir_count > slotsize / width &&
            count <= slotsize / width)
        {
            /* The entry holds the offset of the value, but would be taken to
             * hold the trimmed value itself. Make it do so. */
            enum TIFFReadDirEntryErr err;
            UInt64Aligned_t value;
            uint64_t offset;
            if (tif->tif_flags & TIFF_BIGTIFF)
            {
                offset = dir->tdir_offset.toff_long8;
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(&offset);
                }
            }
            else
            {
                uint32_t offset32 = dir->tdir_offset.toff_long;
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(&offset32);
                }
                offset = offset32;
            }
            value.l = 0;
            err = TIFFReadDirEntryData(tif, offset, (tmsize_t)(count * width),
                                       value.c);
            if (err != TIFFReadDirEntryErrOk)
            {
                TIFFReadDirEntryOutputErr(
                    tif, err, module, fip ? fip->field_name : "unknown tagname",
                    TRUE);
                return (0);
            }
            dir->tdir_offset.toff_long8 = value.l;
        }
        dir->tdir_count = count;
        return (1);
    }
    return (1);
}

/*
 * Read IFD structure from the specified offset. If the pointer to
 * nextdiroff variable has been specified, read it too. Function returns a
 * number of fields in the directory or 0 if failed.
 */
/**
 * @brief Fetch and normalise raw classic TIFF or BigTIFF entries.
 * @ingroup libtiff_private_ifd_reading
 *
 * Sets the current offset immediately and optional next-link output to zero
 * before fetching. Rejects counts above 4096, empty directories, invalid
 * extents, and allocation/I/O failures; diagnostics vary by path.
 * Missing/truncated trailing next-link bytes are accepted as zero. Uses
 * mapped storage or client seek/read, allocates temporary raw bytes and
 * final entries, and normalises tag/type/count while leaving offset/inline
 * bytes raw for consumers. Frees temporary storage on detected failure,
 * does not install tag values, and does not roll back handle/next-link
 * state. Only success transfers the final Ext allocation; caller frees it
 * with _TIFFfreeExt(tif,...).
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] diroff IFD offset in file bytes.
 * @param[out] pdir Non-NULL empty owner slot; assigned only when entries
 * are successfully fetched.
 * @param[out] nextdiroff Optional next-link output; initially zero and may
 * change even if later work fails.
 * @return Fetched positive entry count, or zero for empty/rejected/failed
 * fetch; zero does not preserve handle state.
 */
static uint16_t TIFFFetchDirectory(TIFF *tif, uint64_t diroff,
                                   TIFFDirEntry **pdir, uint64_t *nextdiroff)
{
    static const char module[] = "TIFFFetchDirectory";

    void *origdir;
    uint16_t dircount16;
    uint32_t dirsize;
    TIFFDirEntry *dir;
    uint8_t *ma;
    TIFFDirEntry *mb;
    uint16_t n;

    assert(pdir);

    tif->tif_diroff = diroff;
    if (nextdiroff)
    {
        *nextdiroff = 0;
    }
    if (!isMapped(tif))
    {
        if (!SeekOK(tif, tif->tif_diroff))
        {
            TIFFErrorExtR(tif, module,
                          "%s: Seek error accessing TIFF directory",
                          tif->tif_name);
            return 0;
        }
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            if (!ReadOK(tif, &dircount16, sizeof(uint16_t)))
            {
                TIFFErrorExtR(tif, module,
                              "%s: Can not read TIFF directory count",
                              tif->tif_name);
                return 0;
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&dircount16);
            }
            if (dircount16 > 4096)
            {
                TIFFErrorExtR(tif, module,
                              "Sanity check on directory count failed, this is "
                              "probably not a valid IFD offset");
                return 0;
            }
            dirsize = 12;
        }
        else
        {
            uint64_t dircount64;
            if (!ReadOK(tif, &dircount64, sizeof(uint64_t)))
            {
                TIFFErrorExtR(tif, module,
                              "%s: Can not read TIFF directory count",
                              tif->tif_name);
                return 0;
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&dircount64);
            }
            if (dircount64 > 4096)
            {
                TIFFErrorExtR(tif, module,
                              "Sanity check on directory count failed, this is "
                              "probably not a valid IFD offset");
                return 0;
            }
            dircount16 = (uint16_t)dircount64;
            dirsize = 20;
        }
        origdir = _TIFFCheckMalloc(tif, dircount16, dirsize,
                                   "to read TIFF directory");
        if (origdir == NULL)
        {
            return 0;
        }
        if (!ReadOK(tif, origdir, (tmsize_t)dircount16 * dirsize))
        {
            TIFFErrorExtR(tif, module, "%.100s: Can not read TIFF directory",
                          tif->tif_name);
            _TIFFfreeExt(tif, origdir);
            return 0;
        }
        /*
         * Read offset to next directory for sequential scans if
         * needed.
         */
        if (nextdiroff)
        {
            if (!(tif->tif_flags & TIFF_BIGTIFF))
            {
                uint32_t nextdiroff32;
                if (!ReadOK(tif, &nextdiroff32, sizeof(uint32_t)))
                {
                    nextdiroff32 = 0;
                }
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(&nextdiroff32);
                }
                *nextdiroff = nextdiroff32;
            }
            else
            {
                if (!ReadOK(tif, nextdiroff, sizeof(uint64_t)))
                {
                    *nextdiroff = 0;
                }
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(nextdiroff);
                }
            }
        }
    }
    else
    {
        tmsize_t m;
        tmsize_t off;
        /* The mapping size fits in tmsize_t, so this check also keeps the
         * cast below from truncating a 64-bit offset where tmsize_t is
         * 32 bits wide. */
        if (tif->tif_diroff > (uint64_t)tif->tif_size)
        {
            TIFFErrorExtR(tif, module, "Can not read TIFF directory count");
            return (0);
        }
        off = (tmsize_t)tif->tif_diroff;

        /*
         * Check for integer overflow when validating the dir_off,
         * otherwise a very high offset may cause an OOB read and
         * crash the client. Make two comparisons instead of
         *
         *  off + sizeof(uint16_t) > tif->tif_size
         *
         * to avoid overflow.
         */
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            m = (tmsize_t)((uint64_t)off + sizeof(uint16_t));
            if ((m < off) || ((uint64_t)m < sizeof(uint16_t)) ||
                ((uint64_t)m > (uint64_t)tif->tif_size))
            {
                TIFFErrorExtR(tif, module, "Can not read TIFF directory count");
                return 0;
            }
            else
            {
                _TIFFmemcpy(&dircount16, tif->tif_base + off, sizeof(uint16_t));
            }
            off = (tmsize_t)((uint64_t)off + sizeof(uint16_t));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&dircount16);
            }
            if (dircount16 > 4096)
            {
                TIFFErrorExtR(tif, module,
                              "Sanity check on directory count failed, this is "
                              "probably not a valid IFD offset");
                return 0;
            }
            dirsize = 12;
        }
        else
        {
            uint64_t dircount64;
            m = (tmsize_t)((uint64_t)off + sizeof(uint64_t));
            if ((m < off) || ((uint64_t)m < sizeof(uint64_t)) ||
                ((uint64_t)m > (uint64_t)tif->tif_size))
            {
                TIFFErrorExtR(tif, module, "Can not read TIFF directory count");
                return 0;
            }
            else
            {
                _TIFFmemcpy(&dircount64, tif->tif_base + off, sizeof(uint64_t));
            }
            off = (tmsize_t)((uint64_t)off + sizeof(uint64_t));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&dircount64);
            }
            if (dircount64 > 4096)
            {
                TIFFErrorExtR(tif, module,
                              "Sanity check on directory count failed, this is "
                              "probably not a valid IFD offset");
                return 0;
            }
            dircount16 = (uint16_t)dircount64;
            dirsize = 20;
        }
        if (dircount16 == 0)
        {
            TIFFErrorExtR(tif, module,
                          "Sanity check on directory count failed, zero tag "
                          "directories not supported");
            return 0;
        }
        /* Before allocating a huge amount of memory for corrupted files, check
         * if size of requested memory is not greater than file size. */
        uint64_t filesize = TIFFGetFileSize(tif);
        uint64_t allocsize = (uint64_t)dircount16 * dirsize;
        if (allocsize > filesize)
        {
            TIFFWarningExtR(
                tif, module,
                "Requested memory size for TIFF directory of %" PRIu64
                " is greater than filesize %" PRIu64
                ". Memory not allocated, TIFF directory not read",
                allocsize, filesize);
            return 0;
        }
        origdir = _TIFFCheckMalloc(tif, dircount16, dirsize,
                                   "to read TIFF directory");
        if (origdir == NULL)
        {
            return 0;
        }
        /* Add in uint64_t, as for the count above: a signed overflow here
         * would be undefined, and the compiler could drop the m < off test.
         */
        m = (tmsize_t)((uint64_t)off + (uint64_t)dircount16 * dirsize);
        if ((m < off) || (m < (tmsize_t)dircount16 * (tmsize_t)dirsize) ||
            (m > tif->tif_size))
        {
            TIFFErrorExtR(tif, module, "Can not read TIFF directory");
            _TIFFfreeExt(tif, origdir);
            return 0;
        }
        else
        {
            _TIFFmemcpy(origdir, tif->tif_base + off,
                        (tmsize_t)dircount16 * dirsize);
        }
        if (nextdiroff)
        {
            off += (tmsize_t)dircount16 * dirsize;
            if (!(tif->tif_flags & TIFF_BIGTIFF))
            {
                uint32_t nextdiroff32;
                m = (tmsize_t)((uint64_t)off + sizeof(uint32_t));
                if ((m < off) || ((uint64_t)m < sizeof(uint32_t)) ||
                    ((uint64_t)m > (uint64_t)tif->tif_size))
                {
                    nextdiroff32 = 0;
                }
                else
                {
                    _TIFFmemcpy(&nextdiroff32, tif->tif_base + off,
                                sizeof(uint32_t));
                }
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(&nextdiroff32);
                }
                *nextdiroff = nextdiroff32;
            }
            else
            {
                m = (tmsize_t)((uint64_t)off + sizeof(uint64_t));
                if ((m < off) || ((uint64_t)m < sizeof(uint64_t)) ||
                    ((uint64_t)m > (uint64_t)tif->tif_size))
                {
                    *nextdiroff = 0;
                }
                else
                {
                    _TIFFmemcpy(nextdiroff, tif->tif_base + off,
                                sizeof(uint64_t));
                }
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(nextdiroff);
                }
            }
        }
    }
    /* No check against filesize needed here because "dir" should have same size
     * than "origdir" checked above. */
    dir = (TIFFDirEntry *)_TIFFCheckMalloc(
        tif, dircount16, sizeof(TIFFDirEntry), "to read TIFF directory");
    if (dir == 0)
    {
        _TIFFfreeExt(tif, origdir);
        return 0;
    }
    ma = (uint8_t *)origdir;
    mb = dir;
    /* The entries are packed, so their fields are not aligned in origdir:
     * copy each one into a local before swapping it. */
    for (n = 0; n < dircount16; n++)
    {
        uint16_t value16;
        mb->tdir_ignore = FALSE;
        memcpy(&value16, ma, sizeof(uint16_t));
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabShort(&value16);
        }
        mb->tdir_tag = value16;
        ma += sizeof(uint16_t);
        memcpy(&value16, ma, sizeof(uint16_t));
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabShort(&value16);
        }
        mb->tdir_type = value16;
        ma += sizeof(uint16_t);
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            uint32_t value32;
            memcpy(&value32, ma, sizeof(uint32_t));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&value32);
            }
            mb->tdir_count = (uint64_t)value32;
            ma += sizeof(uint32_t);
            /* The offset is kept in file byte order. */
            mb->tdir_offset.toff_long8 = 0;
            memcpy(&mb->tdir_offset, ma, sizeof(uint32_t));
            ma += sizeof(uint32_t);
        }
        else
        {
            uint64_t value64;
            memcpy(&value64, ma, sizeof(uint64_t));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&value64);
            }
            mb->tdir_count = value64;
            ma += sizeof(uint64_t);
            mb->tdir_offset.toff_long8 = TIFFReadUInt64(ma);
            ma += sizeof(uint64_t);
        }
        mb++;
    }
    _TIFFfreeExt(tif, origdir);
    *pdir = dir;
    return dircount16;
}

/*
 * Fetch a tag that is not handled by special case code.
 */
/**
 * @brief Decode a parsed value according to its registered set/get
 * representation.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires a matching descriptor and representation/count/passcount
 * invariants; OTHER, INT, and C0_ASCII are not generic stored-tag cases.
 * Allocates conversion buffers, can repair/terminate ASCII, then calls
 * TIFFSetField() with representation-specific arguments. The count of a
 * fixed-count ASCII value holding several strings is recorded in the handle
 * for that call, so that the setter stores all of them. Temporary arrays
 * are released after dispatch; setters must copy rather than retain them.
 * Changes values/codec/dirty state without rollback. recover selects
 * warning severity but conversion failure still returns zero; the parent
 * decides whether to ignore it. UNDEFINED representation reports an error
 * and skips the value yet returns one because the local conversion code
 * remains Ok. Diagnostics can come from both converter and setter.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] dp Non-NULL parsed borrowed entry; count/type must match the
 * selected representation.
 * @param[in] recover Nonzero for ignored-tag warning severity, zero for
 * error severity; does not change failed conversion to success.
 * @param[in] countEnforced Nonzero if the caller holds the count of a
 * fixed-count tag to its definition, as TIFFReadCustomDirectory() does. A
 * missing terminator of an ASCII value holding several strings then replaces
 * its last byte; otherwise, it is added.
 * @return One after accepted dispatch, or after diagnosed
 * UNDEFINED-representation skip; zero on conversion,
 * schema/count/allocation, or setter failure, even with recover nonzero.
 */
static int TIFFFetchNormalTag(TIFF *tif, TIFFDirEntry *dp, int recover,
                              int countEnforced)
{
    static const char module[] = "TIFFFetchNormalTag";
    enum TIFFReadDirEntryErr err;
    uint32_t fii;
    const TIFFField *fip = NULL;
    TIFFReadDirectoryFindFieldInfo(tif, dp->tdir_tag, &fii);
    if (fii == FAILED_FII)
    {
        TIFFErrorExtR(tif, "TIFFFetchNormalTag",
                      "No definition found for tag %" PRIu16, dp->tdir_tag);
        return 0;
    }
    fip = tif->tif_fields[fii];
    assert(fip != NULL); /* should not happen */
    assert(fip->set_get_field_type !=
           TIFF_SETGET_OTHER); /* if so, we shouldn't arrive here but deal with
                                  this in specialized code */
    assert(fip->set_get_field_type !=
           TIFF_SETGET_INT); /* if so, we shouldn't arrive here as this is only
                                the case for pseudo-tags */
    /* A numeric C0 value is read as exactly field_readcount elements and
     * passed without a count to a setter that copies field_writecount
     * elements, or takes a single value for a write count of one.
     * _TIFFMergeFields() refuses other counts, with the same rule; should a
     * definition be changed after registration, skip the tag rather than
     * pass a short array (a heap over-read), an array for a single value,
     * or reach the asserts below. */
    if (!_TIFFFieldC0CountsAreValid(fip))
    {
        TIFFWarningExtR(tif, module,
                        "Cannot read field \"%s\": its definition does not "
                        "have equal fixed read and write counts of at least "
                        "two for its array set/get type",
                        fip->field_name);
        return 0;
    }
    err = TIFFReadDirEntryErrOk;
    switch (fip->set_get_field_type)
    {
        case TIFF_SETGET_UNDEFINED:
            TIFFErrorExtR(
                tif, "TIFFFetchNormalTag",
                "Defined set_get_field_type of custom tag %u (%s) is "
                "TIFF_SETGET_UNDEFINED and thus tag is not read from file",
                fip->field_tag, fip->field_name);
            break;
        case TIFF_SETGET_ASCII:
        {
            uint8_t *data;
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntryByteArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                size_t mb = 0;
                int n;
                int keepAll;
                uint32_t count = (uint32_t)dp->tdir_count;
                if (data != NULL)
                {
                    if (dp->tdir_count > 0 && data[dp->tdir_count - 1] == 0)
                    {
                        /* optimization: if data is known to be 0 terminated, we
                         * can use strlen() */
                        mb = strlen((const char *)data);
                    }
                    else
                    {
                        /* general case. equivalent to non-portable */
                        /* mb = strnlen((const char*)data,
                         * (uint32_t)dp->tdir_count); */
                        uint8_t *ma = data;
                        while (mb < (uint32_t)dp->tdir_count)
                        {
                            if (*ma == 0)
                            {
                                break;
                            }
                            ma++;
                            mb++;
                        }
                    }
                }
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != NULL)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return (0);
                }
                /* An ASCII value can hold several strings. TIFFSetField()
                 * takes no count, and so only the first, unless the handle
                 * records the count, as below for a fixed-count tag. */
                keepAll = fip->field_bit == FIELD_CUSTOM &&
                          fip->field_readcount > 1 && data != NULL &&
                          mb + 1 < (uint32_t)dp->tdir_count;
                if (!keepAll && mb + 1 < (uint32_t)dp->tdir_count)
                {
                    TIFFWarningExtR(
                        tif, module,
                        "ASCII value for tag \"%s\" contains null byte in "
                        "value; value incorrectly truncated during reading due "
                        "to implementation limitations",
                        fip->field_name);
                }
                else if (keepAll && countEnforced &&
                         data[dp->tdir_count - 1] != 0)
                {
                    /* With one more byte, the next read would trim the value
                     * and repair it again. */
                    TIFFWarningExtR(tif, module,
                                    "ASCII value for tag \"%s\" does not end "
                                    "in null byte. Replacing its last byte "
                                    "with null",
                                    fip->field_name);
                    data[dp->tdir_count - 1] = 0;
                }
                else if (mb + 1 > (uint32_t)dp->tdir_count ||
                         (keepAll && data[dp->tdir_count - 1] != 0))
                {
                    TIFFWarningExtR(tif, module,
                                    "ASCII value for tag \"%s\" does not end "
                                    "in null byte. Forcing it to be null",
                                    fip->field_name);
                    /* TIFFReadDirEntryArrayWithLimit() ensures this can't be
                     * larger than MAX_SIZE_TAG_DATA */
                    assert((uint32_t)dp->tdir_count + 1 == dp->tdir_count + 1);
                    uint8_t *o = (uint8_t *)_TIFFmallocExt(
                        tif, (uint32_t)dp->tdir_count + 1);
                    if (o == NULL)
                    {
                        if (data != NULL)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return (0);
                    }
                    if (dp->tdir_count > 0)
                    {
                        _TIFFmemcpy(o, data, (uint32_t)dp->tdir_count);
                    }
                    o[(uint32_t)dp->tdir_count] = 0;
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    data = o;
                    count++;
                }
                if (keepAll)
                {
                    tif->tif_readascii = (const char *)data;
                    tif->tif_readasciitag = dp->tdir_tag;
                    tif->tif_readasciicount = count;
                }
                n = TIFFSetField(tif, dp->tdir_tag, (const char *)data);
                tif->tif_readascii = NULL;
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!n)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_UINT8:
        {
            uint8_t data = 0;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntryByte(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk &&
                !TIFFSetField(tif, dp->tdir_tag, data))
            {
                return (0);
            }
        }
        break;
        case TIFF_SETGET_SINT8:
        {
            int8_t data = 0;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntrySbyte(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk &&
                !TIFFSetField(tif, dp->tdir_tag, data))
            {
                return (0);
            }
        }
        break;
        case TIFF_SETGET_UINT16:
        {
            uint16_t data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntryShort(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk &&
                !TIFFSetField(tif, dp->tdir_tag, data))
            {
                return (0);
            }
        }
        break;
        case TIFF_SETGET_SINT16:
        {
            int16_t data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntrySshort(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk &&
                !TIFFSetField(tif, dp->tdir_tag, data))
            {
                return (0);
            }
        }
        break;
        case TIFF_SETGET_UINT32:
        {
            uint32_t data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntryLong(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk &&
                !TIFFSetField(tif, dp->tdir_tag, data))
            {
                return (0);
            }
        }
        break;
        case TIFF_SETGET_SINT32:
        {
            int32_t data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntrySlong(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk &&
                !TIFFSetField(tif, dp->tdir_tag, data))
            {
                return (0);
            }
        }
        break;
        case TIFF_SETGET_UINT64:
        {
            uint64_t data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntryLong8(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    return 0;
                }
                if (!TIFFSetField(tif, dp->tdir_tag, data))
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_SINT64:
        {
            int64_t data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntrySlong8(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    return 0;
                }
                if (!TIFFSetField(tif, dp->tdir_tag, data))
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_FLOAT:
        {
            float data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntryFloat(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    return 0;
                }
                if (!TIFFSetField(tif, dp->tdir_tag, (double)data))
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_DOUBLE:
        {
            double data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntryDouble(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    return 0;
                }
                if (!TIFFSetField(tif, dp->tdir_tag, data))
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_IFD8:
        {
            uint64_t data;
            assert(fip->field_readcount == 1);
            assert(fip->field_passcount == 0);
            err = TIFFReadDirEntryIfd8(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    return 0;
                }
                if (!TIFFSetField(tif, dp->tdir_tag, data))
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_UINT16_PAIR:
        {
            uint16_t *data;
            assert(fip->field_readcount == 2);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != 2)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected 2, "
                                "got %" PRIu64,
                                fip->field_name, dp->tdir_count);
                return (0);
            }
            err = TIFFReadDirEntryShortArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                int m;
                assert(data); /* avoid CLang static Analyzer false positive */
                m = TIFFSetField(tif, dp->tdir_tag, data[0], data[1]);
                _TIFFfreeExt(tif, data);
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C0_UINT8:
        {
            uint8_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntryByteArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_SINT8:
        {
            int8_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntrySbyteArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_UINT16:
        {
            uint16_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntryShortArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_SINT16:
        {
            int16_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntrySshortArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_UINT32:
        {
            uint32_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntryLongArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_SINT32:
        {
            int32_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntrySlongArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_UINT64:
        {
            uint64_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntryLong8Array(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_SINT64:
        {
            int64_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntrySlong8Array(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_FLOAT:
        {
            float *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntryFloatArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        /*--: Rational2Double: Extend for Double Arrays and Rational-Arrays read
         * into Double-Arrays. */
        case TIFF_SETGET_C0_DOUBLE:
        {
            double *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntryDoubleArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C0_IFD8:
        {
            uint64_t *data;
            assert(fip->field_readcount >= 1);
            assert(fip->field_passcount == 0);
            if (dp->tdir_count != (uint64_t)fip->field_readcount)
            {
                TIFFWarningExtR(tif, module,
                                "incorrect count for field \"%s\", expected "
                                "%d, got %" PRIu64,
                                fip->field_name, (int)fip->field_readcount,
                                dp->tdir_count);
                return (0);
            }
            else
            {
                err = TIFFReadDirEntryIfd8Array(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag, data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_ASCII:
        {
            uint8_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntryByteArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    if (data != 0 && dp->tdir_count > 0 &&
                        data[dp->tdir_count - 1] != '\0')
                    {
                        if (dp->tdir_count >= 0xFFFF)
                        {
                            TIFFWarningExtR(
                                tif, module,
                                "ASCII value for ASCII array tag \"%s\" does "
                                "not end in null byte and exceeds maximum "
                                "16-bit count",
                                fip->field_name);
                            _TIFFfreeExt(tif, data);
                            err = TIFFReadDirEntryErrCount;
                            break;
                        }
                        TIFFWarningExtR(tif, module,
                                        "ASCII value for ASCII array tag "
                                        "\"%s\" does not end in null "
                                        "byte. Forcing it to be null",
                                        fip->field_name);
                        /* Enlarge buffer and add terminating null. */
                        uint8_t *o = (uint8_t *)_TIFFmallocExt(
                            tif, (uint32_t)dp->tdir_count + 1);
                        if (o == NULL)
                        {
                            if (data != NULL)
                            {
                                _TIFFfreeExt(tif, data);
                            }
                            return (0);
                        }
                        if (dp->tdir_count > 0)
                        {
                            _TIFFmemcpy(o, data, (uint32_t)dp->tdir_count);
                        }
                        o[(uint32_t)dp->tdir_count] = 0;
                        dp->tdir_count++; /* Increment for added null. */
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        data = o;
                    }
                    if (dp->tdir_tag == TIFFTAG_INKNAMES)
                    {
                        /* The setter of this tag reads char *, and that of
                         * other ASCII tags const char *. */
                        char *names = (char *)data;
                        m = TIFFSetField(tif, dp->tdir_tag,
                                         (uint16_t)(dp->tdir_count), names);
                    }
                    else
                    {
                        m = TIFFSetField(tif, dp->tdir_tag,
                                         (uint16_t)(dp->tdir_count),
                                         (const char *)data);
                    }
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_UINT8:
        {
            uint8_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntryByteArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_SINT8:
        {
            int8_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntrySbyteArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_UINT16:
        {
            uint16_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntryShortArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_SINT16:
        {
            int16_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntrySshortArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_UINT32:
        {
            uint32_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                /* The tag is dropped, as its count is 16 bits in the API, but
                 * the strips can still be checked against it. */
                if (dp->tdir_tag == TIFFTAG_STRIPROWCOUNTS &&
                    TIFFReadDirEntryLongArray(tif, dp, &data) ==
                        TIFFReadDirEntryErrOk)
                {
                    _TIFFRecordStripRowCounts(&tif->tif_dir, data,
                                              (uint32_t)dp->tdir_count);
                    _TIFFfreeExt(tif, data);
                }
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntryLongArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_SINT32:
        {
            int32_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntrySlongArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_UINT64:
        {
            uint64_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntryLong8Array(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_SINT64:
        {
            int64_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntrySlong8Array(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_FLOAT:
        {
            float *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntryFloatArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_DOUBLE:
        {
            double *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntryDoubleArray(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C16_IFD8:
        {
            uint64_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE);
            assert(fip->field_passcount == 1);
            if (dp->tdir_count > 0xFFFF)
            {
                err = TIFFReadDirEntryErrCount;
            }
            else
            {
                err = TIFFReadDirEntryIfd8Array(tif, dp, &data);
                if (err == TIFFReadDirEntryErrOk)
                {
                    if (!EvaluateIFDdatasizeReading(tif, dp))
                    {
                        if (data != 0)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return 0;
                    }
                    int m;
                    m = TIFFSetField(tif, dp->tdir_tag,
                                     (uint16_t)(dp->tdir_count), data);
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    if (!m)
                    {
                        return (0);
                    }
                }
            }
        }
        break;
        case TIFF_SETGET_C32_ASCII:
        {
            uint8_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntryByteArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                if (data != 0 && dp->tdir_count > 0 &&
                    data[dp->tdir_count - 1] != '\0')
                {
                    if (dp->tdir_count >= 0x7FFFFFFFU)
                    {
                        TIFFWarningExtR(
                            tif, module,
                            "ASCII value for ASCII array tag \"%s\" does not "
                            "end in null byte and exceeds maximum supported "
                            "count",
                            fip->field_name);
                        _TIFFfreeExt(tif, data);
                        err = TIFFReadDirEntryErrCount;
                        break;
                    }
                    TIFFWarningExtR(
                        tif, module,
                        "ASCII value for ASCII array tag \"%s\" does not end "
                        "in null byte. Forcing it to be null",
                        fip->field_name);
                    /* Enlarge buffer and add terminating null. */
                    uint8_t *o = (uint8_t *)_TIFFmallocExt(
                        tif, (uint32_t)dp->tdir_count + 1);
                    if (o == NULL)
                    {
                        if (data != NULL)
                        {
                            _TIFFfreeExt(tif, data);
                        }
                        return (0);
                    }
                    if (dp->tdir_count > 0)
                    {
                        _TIFFmemcpy(o, data, (uint32_t)dp->tdir_count);
                    }
                    o[(uint32_t)dp->tdir_count] = 0;
                    dp->tdir_count++; /* Increment for added null. */
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    data = o;
                }
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 (const char *)data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_UINT8:
        {
            uint8_t *data;
            uint32_t count = 0;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            if (fip->field_tag == TIFFTAG_RICHTIFFIPTC &&
                dp->tdir_type == TIFF_LONG)
            {
                /* Adobe's software (wrongly) writes RichTIFFIPTC tag with
                 * data type LONG instead of UNDEFINED. Work around this
                 * frequently found issue */
                void *origdata;
                err = TIFFReadDirEntryArray(tif, dp, &count, 4, &origdata);
                if ((err != TIFFReadDirEntryErrOk) || (origdata == 0))
                {
                    data = NULL;
                }
                else
                {
                    if (tif->tif_flags & TIFF_SWAB)
                    {
                        TIFFSwabArrayOfLong((uint32_t *)origdata, count);
                    }
                    data = (uint8_t *)origdata;
                    count = (count * 4);
                }
            }
            else
            {
                err = TIFFReadDirEntryByteArray(tif, dp, &data);
                count = (uint32_t)(dp->tdir_count);
            }
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, count, data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_SINT8:
        {
            int8_t *data = NULL;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntrySbyteArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_UINT16:
        {
            uint16_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntryShortArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_SINT16:
        {
            int16_t *data = NULL;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntrySshortArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_UINT32:
        {
            uint32_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntryLongArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_SINT32:
        {
            int32_t *data = NULL;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntrySlongArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_UINT64:
        {
            uint64_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntryLong8Array(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_SINT64:
        {
            int64_t *data = NULL;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntrySlong8Array(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_FLOAT:
        {
            float *data;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntryFloatArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_DOUBLE:
        {
            double *data;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntryDoubleArray(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_C32_IFD8:
        {
            uint64_t *data;
            assert(fip->field_readcount == TIFF_VARIABLE2);
            assert(fip->field_passcount == 1);
            err = TIFFReadDirEntryIfd8Array(tif, dp, &data);
            if (err == TIFFReadDirEntryErrOk)
            {
                if (!EvaluateIFDdatasizeReading(tif, dp))
                {
                    if (data != 0)
                    {
                        _TIFFfreeExt(tif, data);
                    }
                    return 0;
                }
                int m;
                m = TIFFSetField(tif, dp->tdir_tag, (uint32_t)(dp->tdir_count),
                                 data);
                if (data != 0)
                {
                    _TIFFfreeExt(tif, data);
                }
                if (!m)
                {
                    return (0);
                }
            }
        }
        break;
        case TIFF_SETGET_INT:
        case TIFF_SETGET_C0_ASCII:
        case TIFF_SETGET_OTHER: /* these should not arrive here */
        default:
            assert(0); /* we should never get here */
            break;
    }
    if (err != TIFFReadDirEntryErrOk)
    {
        TIFFReadDirEntryOutputErr(tif, err, module, fip->field_name, recover);
        return (0);
    }
    return (1);
}

/*
 * Fetch a set of offsets or lengths.
 * While this routine says "strips", in fact it's also used for tiles.
 */
/**
 * @brief Read a strile array and pad permitted missing elements with zero.
 * @ingroup libtiff_private_strile_metadata
 *
 * Reads at most nstrips values into newly owned host-order uint64_t
 * storage; excess entries are ignored. A short array warns and is zero-padded
 * to nstrips when nstrips is within LIBTIFF_STRILE_ARRAY_MAX_RESIZE_COUNT
 * (default one million; a malformed or out-of-range value keeps the
 * default); otherwise an error is reported
 * and zero is returned. A padded array larger than 100 MiB that also exceeds
 * the file size is refused with a warning and zero is returned. Does not free
 * prior *lpp; provide an empty slot. On failure frees new temporary data;
 * conversion and allocation errors are reported. Success transfers an Ext
 * allocation to be released with _TIFFfreeExt(tif,...); I/O position may
 * change.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] dir Non-NULL parsed offset/count entry.
 * @param[in] nstrips Positive expected number of logical striles.
 * @param[out] lpp Non-NULL empty owner slot; assigned on success.
 * @return One with the new array (NULL when nstrips is zero), zero on
 * rejected resize or conversion/allocation/I/O error.
 */
static int TIFFFetchStripThing(TIFF *tif, TIFFDirEntry *dir, uint32_t nstrips,
                               uint64_t **lpp)
{
    static const char module[] = "TIFFFetchStripThing";
    enum TIFFReadDirEntryErr err;
    uint64_t *data;
    err = TIFFReadDirEntryLong8ArrayWithLimit(tif, dir, &data, nstrips);
    if (err != TIFFReadDirEntryErrOk)
    {
        const TIFFField *fip = TIFFFieldWithTag(tif, dir->tdir_tag);
        TIFFReadDirEntryOutputErr(tif, err, module,
                                  fip ? fip->field_name : "unknown tagname", 0);
        return (0);
    }
    if (dir->tdir_count < (uint64_t)nstrips)
    {
        uint64_t *resizeddata;
        const TIFFField *fip = TIFFFieldWithTag(tif, dir->tdir_tag);
        const char *pszMax = getenv("LIBTIFF_STRILE_ARRAY_MAX_RESIZE_COUNT");
        uint32_t max_nstrips = 1000000;
        if (pszMax)
        {
            max_nstrips = _TIFFParseUInt32(pszMax, 1000000, UINT32_MAX);
        }
        TIFFReadDirEntryOutputErr(tif, TIFFReadDirEntryErrCount, module,
                                  fip ? fip->field_name : "unknown tagname",
                                  (nstrips <= max_nstrips));

        if (nstrips > max_nstrips)
        {
            _TIFFfreeExt(tif, data);
            return (0);
        }

        const uint64_t allocsize = (uint64_t)nstrips * sizeof(uint64_t);
        if (allocsize > 100 * 1024 * 1024)
        {
            /* Before allocating a huge amount of memory for corrupted files,
             * check if size of requested memory is not greater than file size.
             */
            const uint64_t filesize = TIFFGetFileSize(tif);
            if (allocsize > filesize)
            {
                TIFFWarningExtR(
                    tif, module,
                    "Requested memory size for StripArray of %" PRIu64
                    " is greater than filesize %" PRIu64
                    ". Memory not allocated",
                    allocsize, filesize);
                _TIFFfreeExt(tif, data);
                return (0);
            }
        }
        resizeddata = (uint64_t *)_TIFFCheckMalloc(
            tif, nstrips, sizeof(uint64_t), "for strip array");
        if (resizeddata == 0)
        {
            _TIFFfreeExt(tif, data);
            return (0);
        }
        if (dir->tdir_count)
        {
            _TIFFmemcpy(resizeddata, data,
                        (tmsize_t)dir->tdir_count * (tmsize_t)sizeof(uint64_t));
        }
        _TIFFmemset(resizeddata + (uint32_t)dir->tdir_count, 0,
                    (tmsize_t)(nstrips - (uint32_t)dir->tdir_count) *
                        (tmsize_t)sizeof(uint64_t));
        _TIFFfreeExt(tif, data);
        data = resizeddata;
    }
    *lpp = data;
    return (1);
}

/*
 * Fetch and set the SubjectDistance EXIF tag.
 */
/**
 * @brief Decode EXIF SubjectDistance with its special sentinel values.
 * @ingroup libtiff_private_ifd_reading
 *
 * Requires the EXIF schema to be active. Checks one RATIONAL, reads raw
 * components, and uses zero for a zero numerator, minus one for UINT32_MAX
 * numerator or zero denominator, otherwise their quotient. Dispatches
 * through TIFFSetField(); no new ownership is exposed. Failed conversion
 * warns and returns zero; setter effects/diagnostics and partial failure
 * rules still apply. Classic TIFF access can change I/O position.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] dir Non-NULL parsed SubjectDistance entry.
 * @return TIFFSetField() result on decoded input, zero on count/type/I/O
 * error; the custom top-level reader ignores this result.
 */
static int TIFFFetchSubjectDistance(TIFF *tif, TIFFDirEntry *dir)
{
    static const char module[] = "TIFFFetchSubjectDistance";
    enum TIFFReadDirEntryErr err;
    UInt64Aligned_t m;
    m.l = 0;
    assert(sizeof(double) == 8);
    assert(sizeof(uint64_t) == 8);
    assert(sizeof(uint32_t) == 4);
    if (dir->tdir_count != 1)
    {
        err = TIFFReadDirEntryErrCount;
    }
    else if (dir->tdir_type != TIFF_RATIONAL)
    {
        err = TIFFReadDirEntryErrType;
    }
    else
    {
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            uint32_t offset;
            memcpy(&offset, &dir->tdir_offset, sizeof(offset));
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&offset);
            }
            err = TIFFReadDirEntryData(tif, offset, 8, m.i);
        }
        else
        {
            m.l = dir->tdir_offset.toff_long8;
            err = TIFFReadDirEntryErrOk;
        }
    }
    if (err == TIFFReadDirEntryErrOk)
    {
        double n;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabArrayOfLong(m.i, 2);
        }
        if (m.i[0] == 0)
        {
            n = 0.0;
        }
        else if (m.i[0] == 0xFFFFFFFF || m.i[1] == 0)
        {
            /*
             * XXX: Numerator 0xFFFFFFFF means that we have infinite
             * distance. Indicate that with a negative floating point
             * SubjectDistance value.
             */
            n = -1.0;
        }
        else
        {
            n = (double)m.i[0] / (double)m.i[1];
        }
        return (TIFFSetField(tif, dir->tdir_tag, n));
    }
    else
    {
        TIFFReadDirEntryOutputErr(tif, err, module, "SubjectDistance", TRUE);
        return (0);
    }
}

/**
 * @brief Replace uncompressed strip metadata with a logical subdivision.
 * @ingroup libtiff_private_strile_metadata
 *
 * Requires consistent existing contiguous uncompressed geometry and nonzero
 * old/new strip counts. Computes the old total span, allocates both new
 * arrays, and only then frees/replaces old arrays, adjusts counts and
 * RowsPerStrip, and marks chopped arrays. Allocation/large-size rejection
 * can diagnose; span rejection is silent and leaves old arrays. May load
 * deferred old values first, so caches/I/O can change even on refusal.
 * Ignores RowsPerStrip setter status. Arrays remain handle-owned and
 * borrowed views can be invalidated; does not rewrite the on-disk IFD.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] nstrips Positive new number of logical strips.
 * @param[in] stripbytes Requested full-strip bytes, clipped to remaining
 * total span.
 * @param[in] rowsperstrip Positive logical row count per new strip.
 */
static void allocChoppedUpStripArrays(TIFF *tif, uint32_t nstrips,
                                      uint64_t stripbytes,
                                      uint32_t rowsperstrip)
{
    TIFFDirectory *td = &tif->tif_dir;
    uint64_t bytecount;
    uint64_t offset;
    uint64_t last_offset;
    uint64_t last_bytecount;
    uint32_t i;
    uint64_t *newcounts;
    uint64_t *newoffsets;

    offset = TIFFGetStrileOffset(tif, 0);
    last_offset = TIFFGetStrileOffset(tif, td->td_nstrips - 1);
    last_bytecount = TIFFGetStrileByteCount(tif, td->td_nstrips - 1);
    if (last_offset > UINT64_MAX - last_bytecount ||
        last_offset + last_bytecount < offset)
    {
        return;
    }
    bytecount = last_offset + last_bytecount - offset;

    /* Before allocating a huge amount of memory for corrupted files, check if
     * size of StripByteCount and StripOffset tags is not greater than
     * file size.
     */
    const uint64_t allocsize = (uint64_t)nstrips * sizeof(uint64_t) * 2;
    if (allocsize > 100 * 1024 * 1024)
    {
        const uint64_t filesize = TIFFGetFileSize(tif);
        if (allocsize > filesize)
        {
            TIFFWarningExtR(tif, "allocChoppedUpStripArrays",
                            "Requested memory size for StripByteCount and "
                            "StripOffsets %" PRIu64
                            " is greater than filesize %" PRIu64
                            ". Memory not allocated",
                            allocsize, filesize);
            return;
        }
    }

    newcounts =
        (uint64_t *)_TIFFCheckMalloc(tif, nstrips, sizeof(uint64_t),
                                     "for chopped \"StripByteCounts\" array");
    newoffsets = (uint64_t *)_TIFFCheckMalloc(
        tif, nstrips, sizeof(uint64_t), "for chopped \"StripOffsets\" array");
    if (newcounts == NULL || newoffsets == NULL)
    {
        /*
         * Unable to allocate new strip information, give up and use
         * the original one strip information.
         */
        if (newcounts != NULL)
        {
            _TIFFfreeExt(tif, newcounts);
        }
        if (newoffsets != NULL)
        {
            _TIFFfreeExt(tif, newoffsets);
        }
        return;
    }

    /*
     * Fill the strip information arrays with new bytecounts and offsets
     * that reflect the broken-up format.
     */
    for (i = 0; i < nstrips; i++)
    {
        if (stripbytes > bytecount)
        {
            stripbytes = bytecount;
        }
        newcounts[i] = stripbytes;
        newoffsets[i] = stripbytes ? offset : 0;
        offset += stripbytes;
        bytecount -= stripbytes;
    }

    /*
     * Replace old single strip info with multi-strip info.
     */
    td->td_stripsperimage = td->td_nstrips = nstrips;
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsperstrip);

    _TIFFfreeExt(tif, td->td_stripbytecount_p);
    _TIFFfreeExt(tif, td->td_stripoffset_p);
    td->td_stripbytecount_p = newcounts;
    td->td_stripoffset_p = newoffsets;
    td->td_stripoffsetbyteallocsize = nstrips;
#ifdef STRIPBYTECOUNTSORTED_UNUSED
    td->td_stripbytecountsorted = 1;
#endif
    tif->tif_flags |= TIFF_CHOPPEDUPARRAYS;
}

/*
 * Replace a single strip (tile) of uncompressed data by multiple strips
 * (tiles), each approximately STRIP_SIZE_DEFAULT bytes. This is useful for
 * dealing with large images or for dealing with machines with a limited
 * amount memory.
 */
/**
 * @brief Try to subdivide one contiguous uncompressed strip.
 * @ingroup libtiff_private_strile_metadata
 *
 * Requires strip-chopping enabled, contiguous samples, one uncompressed
 * non-tiled strip, and established geometry. Targets STRIP_SIZE_DEFAULT
 * with rowblock/YCbCr alignment. Oversized geometry, suspicious file
 * extents, or allocation failure can leave the original layout; diagnostics
 * follow size/allocation helpers. May load metadata and change I/O/caches
 * before declining. Successful replacement changes directory-owned strile
 * arrays/RowsPerStrip without changing on-disk entries; old borrowed views
 * may be invalidated.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 */
static void ChopUpSingleUncompressedStrip(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;
    uint64_t bytecount;
    uint64_t offset;
    uint32_t rowblock;
    uint64_t rowblockbytes;
    uint64_t stripbytes;
    uint32_t nstrips;
    uint32_t rowsperstrip;

    bytecount = TIFFGetStrileByteCount(tif, 0);
    /* On a newly created file, just re-opened to be filled, we */
    /* don't want strip chop to trigger as it is going to cause issues */
    /* later ( StripOffsets and StripByteCounts improperly filled) . */
    if (bytecount == 0 && tif->tif_mode != O_RDONLY)
    {
        return;
    }
    offset = TIFFGetStrileOffset(tif, 0);
    assert(td->td_planarconfig == PLANARCONFIG_CONTIG);
    if ((td->td_photometric == PHOTOMETRIC_YCBCR) && (!isUpSampled(tif)))
    {
        rowblock = td->td_ycbcrsubsampling[1];
    }
    else
    {
        rowblock = 1;
    }
    rowblockbytes = TIFFVTileSize64(tif, rowblock);
    /*
     * Make the rows hold at least one scanline, but fill specified amount
     * of data if possible.
     */
    if (rowblockbytes > STRIP_SIZE_DEFAULT)
    {
        stripbytes = rowblockbytes;
        rowsperstrip = rowblock;
    }
    else if (rowblockbytes > 0)
    {
        uint32_t rowblocksperstrip;
        rowblocksperstrip = (uint32_t)(STRIP_SIZE_DEFAULT / rowblockbytes);
        rowsperstrip = rowblocksperstrip * rowblock;
        stripbytes = rowblocksperstrip * rowblockbytes;
    }
    else
    {
        return;
    }

    /*
     * never increase the number of rows per strip
     */
    if (rowsperstrip >= td->td_rowsperstrip || rowsperstrip == 0)
    {
        return;
    }
    nstrips = TIFFhowmany_32(td->td_imagelength, rowsperstrip);
    if (nstrips == 0)
    {
        return;
    }

    /* If we are going to allocate a lot of memory, make sure that the */
    /* file is as big as needed */
    if (tif->tif_mode == O_RDONLY && nstrips > 1000000 &&
        (offset >= TIFFGetFileSize(tif) ||
         stripbytes > (TIFFGetFileSize(tif) - offset) / (nstrips - 1)))
    {
        return;
    }

    allocChoppedUpStripArrays(tif, nstrips, stripbytes, rowsperstrip);
}

/*
 * Replace a file with contiguous strips > 2 GB of uncompressed data by
 * multiple smaller strips. This is useful for
 * dealing with large images or for dealing with machines with a limited
 * amount memory.
 */
/**
 * @brief Try to subdivide huge contiguous uncompressed strip data.
 * @ingroup libtiff_private_strile_metadata
 *
 * Requires contiguous, non-tiled, uncompressed, chop-enabled geometry with
 * strip size above INT32_MAX. Checks existing strip sizes/contiguity and
 * rowblock bounds, then aims for 512 MiB logical strips, respecting YCbCr
 * rowblocks. Refuses unsupported/suspicious cases without a status;
 * allocation helpers can diagnose. May allocate/load metadata and change
 * I/O/caches. On replacement directory arrays/RowsPerStrip change and
 * borrowed views are invalidated; file bytes are unchanged.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 */
static void TryChopUpUncompressedBigTiff(TIFF *tif)
{
    TIFFDirectory *td = &tif->tif_dir;
    uint32_t rowblock;
    uint64_t rowblockbytes;
    uint32_t i;
    uint64_t stripsize;
    uint32_t rowblocksperstrip;
    uint32_t rowsperstrip;
    uint64_t stripbytes;
    uint32_t nstrips;

    stripsize = TIFFStripSize64(tif);

    assert(tif->tif_dir.td_planarconfig == PLANARCONFIG_CONTIG);
    assert(tif->tif_dir.td_compression == COMPRESSION_NONE);
    assert((tif->tif_flags & (TIFF_STRIPCHOP | TIFF_ISTILED)) ==
           TIFF_STRIPCHOP);
    assert(stripsize > 0x7FFFFFFFUL);

    /* On a newly created file, just re-opened to be filled, we */
    /* don't want strip chop to trigger as it is going to cause issues */
    /* later ( StripOffsets and StripByteCounts improperly filled) . */
    if (TIFFGetStrileByteCount(tif, 0) == 0 && tif->tif_mode != O_RDONLY)
    {
        return;
    }

    if ((td->td_photometric == PHOTOMETRIC_YCBCR) && (!isUpSampled(tif)))
    {
        rowblock = td->td_ycbcrsubsampling[1];
    }
    else
    {
        rowblock = 1;
    }
    rowblockbytes = TIFFVStripSize64(tif, rowblock);
    if (rowblockbytes == 0 || rowblockbytes > 0x7FFFFFFFUL)
    {
        /* In case of file with gigantic width */
        return;
    }

    /* Check that the strips are contiguous and of the expected size */
    for (i = 0; i < td->td_nstrips; i++)
    {
        if (i == td->td_nstrips - 1)
        {
            if (TIFFGetStrileByteCount(tif, i) <
                TIFFVStripSize64(tif,
                                 td->td_imagelength - i * td->td_rowsperstrip))
            {
                return;
            }
        }
        else
        {
            if (TIFFGetStrileByteCount(tif, i) != stripsize)
            {
                return;
            }
        }
        /* Every strip, the last one included, must start where the
         * previous one ends. */
        if (i > 0 && TIFFGetStrileOffset(tif, i) !=
                         TIFFGetStrileOffset(tif, i - 1) +
                             TIFFGetStrileByteCount(tif, i - 1))
        {
            return;
        }
    }

    /* Aim for 512 MB strips (that will still be manageable by 32 bit builds */
    rowblocksperstrip = (uint32_t)(512 * 1024 * 1024 / rowblockbytes);
    if (rowblocksperstrip == 0)
    {
        rowblocksperstrip = 1;
    }
    rowsperstrip = rowblocksperstrip * rowblock;
    stripbytes = rowblocksperstrip * rowblockbytes;
    assert(stripbytes <= 0x7FFFFFFFUL);

    if (rowsperstrip == 0)
    {
        return;
    }
    nstrips = TIFFhowmany_32(td->td_imagelength, rowsperstrip);
    if (nstrips == 0)
    {
        return;
    }

    /* If we are going to allocate a lot of memory, make sure that the */
    /* file is as big as needed */
    if (tif->tif_mode == O_RDONLY && nstrips > 1000000)
    {
        uint64_t last_offset = TIFFGetStrileOffset(tif, td->td_nstrips - 1);
        uint64_t filesize = TIFFGetFileSize(tif);
        uint64_t last_bytecount =
            TIFFGetStrileByteCount(tif, td->td_nstrips - 1);
        if (last_offset > filesize || last_bytecount > filesize - last_offset)
        {
            return;
        }
    }

    allocChoppedUpStripArrays(tif, nstrips, stripbytes, rowsperstrip);
}

/**
 * @brief Add a signed displacement with intentional unsigned wrap.
 * @ingroup libtiff_private_strile_metadata
 *
 * Uses modulo-2^64 arithmetic after converting b to uint64_t. No
 * diagnostics, allocation, state, or ownership effects. The source disables
 * unsigned-overflow sanitisation for this helper.
 *
 * @param[in] a Unsigned base value.
 * @param[in] b Signed displacement, including negative page-relative
 * indices.
 * @return Wrapped unsigned sum, not a checked size/offset result.
 */
TIFF_NOSANITIZE_UNSIGNED_INT_OVERFLOW
static uint64_t _TIFFUnsanitizedAddUInt64AndInt(uint64_t a, int b)
{
    return a + (uint64_t)b;
}

/* Read the value of [Strip|Tile]Offset or [Strip|Tile]ByteCount around
 * strip/tile of number strile. Also fetch the neighbouring values using a
 * 4096 byte page size.
 */
/**
 * @def IO_CACHE_PAGE_SIZE
 * @brief Set the lazy strile metadata read page size to 4096 bytes.
 * @ingroup libtiff_private_strile_metadata
 *
 * The local helper can span two pages when an element crosses a boundary.
 * The macro is defined/undefined inside _TIFFPartialReadStripArray().
 */

/**
 * @brief Decide whether a failed lazy strile page load may be retried.
 * @ingroup libtiff_private_strile_metadata
 *
 * A page that starts beyond the range a seek can reach, or is known to
 * extend past the end of the file, fails every time. Any other failed seek
 * or short read may be a passing I/O failure. A file size of zero means the
 * size is unknown, as an open TIFF file is never empty: native size
 * callbacks return zero when the query fails. Queries the file size.
 *
 * @param[in,out] tif Non-NULL live handle; serialise access externally.
 * @param[in] nOffsetStartPage File offset of the first byte of the page.
 * @param[in] nOffsetEndPage File offset just past the last byte of the page.
 * @return One for a failure a later call may get past, zero for one that
 * recurs.
 */
static int _TIFFStripArrayPageFailureIsRetryable(TIFF *tif,
                                                 uint64_t nOffsetStartPage,
                                                 uint64_t nOffsetEndPage)
{
    uint64_t nFileSize;

    /* The limit _TIFFSeekOK() applies without calling the client. */
    if (nOffsetStartPage > (~(uint64_t)0) / 2)
    {
        return 0;
    }
    nFileSize = TIFFGetFileSize(tif);
    return nFileSize == 0 || nOffsetEndPage <= nFileSize;
}

/**
 * @brief Load a strile value and neighbouring page entries into a cache.
 * @ingroup libtiff_private_strile_metadata
 *
 * Requires an external entry with count greater than four, a valid
 * nonnegative cache index, and a sufficiently allocated panVals array.
 * Accepts SHORT/LONG/LONG8 and nonconforming SLONG8; negative signed values
 * are cast modulo 2^64 without a nonnegative range check. Uses a stack buffer
 * for one/two 4096-byte pages, normalises endianness, and updates multiple
 * cache elements, only once the whole page has been read. Errors leave the
 * cache unchanged, so the target keeps its UINT64_MAX "not loaded" marker;
 * diagnostics vary and I/O position changes. Does not allocate or transfer
 * ownership.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] dirent Non-NULL deferred parsed entry with raw offset bytes.
 * @param[in] strile Index within the allocated logical cache; representable
 * by int.
 * @param[in,out] panVals Writable borrowed uint64_t cache with
 * td_stripoffsetbyteallocsize elements.
 * @param[out] pbIoError Non-NULL; set to one when the seek or read of a page
 * fails or is short and a later call may get past it, and left unchanged
 * otherwise. A page known to extend past the end of the file, or starting
 * beyond the range a seek can reach, fails every time; see
 * _TIFFStripArrayPageFailureIsRetryable().
 * @return One after page conversion, zero on type/range/seek/read failure
 * (with the cache unchanged).
 */
static int _TIFFPartialReadStripArray(TIFF *tif, TIFFDirEntry *dirent,
                                      int strile, uint64_t *panVals,
                                      int *pbIoError)
{
    static const char module[] = "_TIFFPartialReadStripArray";
#define IO_CACHE_PAGE_SIZE 4096

    size_t sizeofval;
    const int bSwab = (tif->tif_flags & TIFF_SWAB) != 0;
    int sizeofvalint;
    uint64_t nBaseOffset;
    uint64_t nOffset;
    uint64_t nOffsetStartPage;
    uint64_t nOffsetEndPage;
    tmsize_t nToRead;
    tmsize_t nRead;
    uint64_t nLastStripOffset;
    int iStartBefore;
    int i;
    const uint32_t arraySize = tif->tif_dir.td_stripoffsetbyteallocsize;
    unsigned char buffer[2 * IO_CACHE_PAGE_SIZE];

    assert(dirent->tdir_count > 4);

    if (dirent->tdir_type == TIFF_SHORT)
    {
        sizeofval = sizeof(uint16_t);
    }
    else if (dirent->tdir_type == TIFF_LONG)
    {
        sizeofval = sizeof(uint32_t);
    }
    else if (dirent->tdir_type == TIFF_LONG8)
    {
        sizeofval = sizeof(uint64_t);
    }
    else if (dirent->tdir_type == TIFF_SLONG8)
    {
        /* Non conformant but used by some images as in */
        /* https://github.com/OSGeo/gdal/issues/2165 */
        sizeofval = sizeof(int64_t);
    }
    else
    {
        TIFFErrorExtR(tif, module,
                      "Invalid type for [Strip|Tile][Offset/ByteCount] tag");
        return 0;
    }
    sizeofvalint = (int)(sizeofval);

    if (tif->tif_flags & TIFF_BIGTIFF)
    {
        uint64_t offset = dirent->tdir_offset.toff_long8;
        if (bSwab)
        {
            TIFFSwabLong8(&offset);
        }
        nBaseOffset = offset;
    }
    else
    {
        uint32_t offset = dirent->tdir_offset.toff_long;
        if (bSwab)
        {
            TIFFSwabLong(&offset);
        }
        nBaseOffset = offset;
    }
    /* To avoid later unsigned integer overflows */
    if (nBaseOffset > (uint64_t)INT64_MAX)
    {
        TIFFErrorExtR(tif, module, "Cannot read offset/size for strile %d",
                      strile);
        return 0;
    }
    nOffset = nBaseOffset + (uint64_t)sizeofval * (uint64_t)strile;
    nOffsetStartPage = (nOffset / IO_CACHE_PAGE_SIZE) * IO_CACHE_PAGE_SIZE;
    nOffsetEndPage = nOffsetStartPage + IO_CACHE_PAGE_SIZE;

    if (nOffset + sizeofval > nOffsetEndPage)
    {
        nOffsetEndPage += IO_CACHE_PAGE_SIZE;
    }
#undef IO_CACHE_PAGE_SIZE

    nLastStripOffset = nBaseOffset + (uint64_t)arraySize * sizeofval;
    if (nLastStripOffset < nOffsetEndPage)
    {
        nOffsetEndPage = nLastStripOffset;
    }
    if (nOffsetStartPage >= nOffsetEndPage)
    {
        TIFFErrorExtR(tif, module, "Cannot read offset/size for strile %d",
                      strile);
        return 0;
    }
    /*
     * Whether a failure may be retried depends on where the page lies, not
     * on the read result: a client may return zero or a short count on an
     * I/O error.
     */
    if (!SeekOK(tif, nOffsetStartPage))
    {
        if (_TIFFStripArrayPageFailureIsRetryable(tif, nOffsetStartPage,
                                                  nOffsetEndPage))
        {
            *pbIoError = 1;
        }
        return 0;
    }

    nToRead = (tmsize_t)(nOffsetEndPage - nOffsetStartPage);
    nRead = TIFFReadFile(tif, buffer, nToRead);
    if (nRead < nToRead)
    {
        if (_TIFFStripArrayPageFailureIsRetryable(tif, nOffsetStartPage,
                                                  nOffsetEndPage))
        {
            *pbIoError = 1;
        }
        TIFFErrorExtR(tif, module,
                      "Cannot read offset/size for strile around ~%d", strile);
        return 0;
    }
    iStartBefore = -(int)((nOffset - nOffsetStartPage) / sizeofval);
    if (strile + iStartBefore < 0)
    {
        iStartBefore = -strile;
    }
    for (i = iStartBefore;
         (uint32_t)(strile + i) < arraySize &&
         _TIFFUnsanitizedAddUInt64AndInt(nOffset, (i + 1) * sizeofvalint) <=
             nOffsetEndPage;
         ++i)
    {
        if (dirent->tdir_type == TIFF_SHORT)
        {
            uint16_t val;
            memcpy(&val,
                   buffer + (nOffset - nOffsetStartPage) +
                       (ptrdiff_t)i * sizeofvalint,
                   sizeof(val));
            if (bSwab)
            {
                TIFFSwabShort(&val);
            }
            panVals[strile + i] = val;
        }
        else if (dirent->tdir_type == TIFF_LONG)
        {
            uint32_t val;
            memcpy(&val,
                   buffer + (nOffset - nOffsetStartPage) +
                       (ptrdiff_t)i * sizeofvalint,
                   sizeof(val));
            if (bSwab)
            {
                TIFFSwabLong(&val);
            }
            panVals[strile + i] = val;
        }
        else if (dirent->tdir_type == TIFF_LONG8)
        {
            uint64_t val;
            memcpy(&val,
                   buffer + (nOffset - nOffsetStartPage) +
                       (ptrdiff_t)i * sizeofvalint,
                   sizeof(val));
            if (bSwab)
            {
                TIFFSwabLong8(&val);
            }
            panVals[strile + i] = val;
        }
        else /* if( dirent->tdir_type == TIFF_SLONG8 ) */
        {
            /* Non conformant data type */
            int64_t val;
            memcpy(&val,
                   buffer + (nOffset - nOffsetStartPage) +
                       (ptrdiff_t)i * sizeofvalint,
                   sizeof(val));
            if (bSwab)
            {
                TIFFSwabLong8((uint64_t *)&val);
            }
            panVals[strile + i] = (uint64_t)val;
        }
    }
    return 1;
}

/**
 * @def TIFF_MAX(a, b)
 * @brief Select the larger of two expressions.
 * @ingroup libtiff_private_strile_metadata
 *
 * Uses C comparison/conditional usual conversions. Each argument is
 * evaluated in the comparison and the selected argument again; avoid side
 * effects. Does not allocate or report diagnostics. Parenthesised expansion
 * yields a value, not a checked size operation.
 *
 * @param[in] a First comparable expression; may be evaluated twice.
 * @param[in] b Second comparable expression; may be evaluated twice.
 * @return Selected maximum according to the C comparison.
 */

/**
 * @def TIFF_MIN(a, b)
 * @brief Select the smaller of two expressions.
 * @ingroup libtiff_private_strile_metadata
 *
 * Uses C comparison/conditional usual conversions. Each argument is
 * evaluated in the comparison and the selected argument again; avoid side
 * effects. Does not allocate or report diagnostics. Parenthesised expansion
 * yields a value, not a checked size operation.
 *
 * @param[in] a First comparable expression; may be evaluated twice.
 * @param[in] b Second comparable expression; may be evaluated twice.
 * @return Selected minimum according to the C comparison.
 */

/**
 * @brief Grow paired strile caches and fetch an uncached value.
 * @ingroup libtiff_private_strile_metadata
 *
 * Requires consistent deferred entries and a strile index below td_nstrips
 * and representable by int for the page reader.
 * Expands both handle-owned arrays together, using UINT64_MAX as uncached
 * sentinel, then loads a page if needed. On either realloc failure frees
 * both current arrays and resets their capacity, losing old cache contents.
 * Partial read failure leaves the requested slot's UINT64_MAX marker in
 * place, so a later call retries the read. Can allocate, seek/read,
 * diagnose, and invalidate borrowed array pointers. No ownership transfers.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] strile Logical strile index in range.
 * @param[in] dirent Non-NULL external deferred entry with more than four
 * elements.
 * @param[in,out] parray Pointer to the matching handle-owned offset or
 * byte-count array slot.
 * @param[out] pbIoError Non-NULL; set to one when the seek or read of a page
 * within the file fails, as for _TIFFPartialReadStripArray(), and left
 * unchanged otherwise.
 * @return One when an array slot is available/cached, zero on detected
 * extent/allocation/read failure; a failure is not cached.
 */
static int _TIFFFetchStrileValue(TIFF *tif, uint32_t strile,
                                 TIFFDirEntry *dirent, uint64_t **parray,
                                 int *pbIoError)
{
    static const char module[] = "_TIFFFetchStrileValue";
    TIFFDirectory *td = &tif->tif_dir;
    if (strile >= dirent->tdir_count)
    {
        return 0;
    }
    if (strile >= td->td_stripoffsetbyteallocsize)
    {
        uint32_t nStripArrayAllocBefore = td->td_stripoffsetbyteallocsize;
        uint32_t nStripArrayAllocNew;
        uint64_t nArraySize64;
        size_t nArraySize;
        uint64_t *offsetArray;
        uint64_t *bytecountArray;

        if (strile > 1000000)
        {
            uint64_t filesize = TIFFGetFileSize(tif);
            /* Avoid excessive memory allocation attempt */
            /* For such a big blockid we need at least a TIFF_LONG per strile */
            /* for the offset array. */
            if (strile > filesize / sizeof(uint32_t))
            {
                TIFFErrorExtR(tif, module, "File too short");
                return 0;
            }
        }

        if (td->td_stripoffsetbyteallocsize == 0 &&
            td->td_nstrips < 1024 * 1024)
        {
            nStripArrayAllocNew = td->td_nstrips;
        }
        else
        {
#define TIFF_MAX(a, b) (((a) > (b)) ? (a) : (b))
#define TIFF_MIN(a, b) (((a) < (b)) ? (a) : (b))
            nStripArrayAllocNew = TIFF_MAX(strile + 1, 1024U * 512U);
            if (nStripArrayAllocNew < 0xFFFFFFFFU / 2)
            {
                nStripArrayAllocNew *= 2;
            }
            nStripArrayAllocNew = TIFF_MIN(nStripArrayAllocNew, td->td_nstrips);
        }
        assert(strile < nStripArrayAllocNew);
        nArraySize64 = (uint64_t)sizeof(uint64_t) * nStripArrayAllocNew;
        if (nArraySize64 > (uint64_t)TIFF_TMSIZE_T_MAX)
        {
            TIFFErrorExtR(tif, module,
                          "Cannot allocate strip offset and bytecount arrays");
            return 0;
        }
        nArraySize = (size_t)(nArraySize64);
        offsetArray = (uint64_t *)(_TIFFreallocExt(tif, td->td_stripoffset_p,
                                                   (tmsize_t)nArraySize));
        bytecountArray = (uint64_t *)(_TIFFreallocExt(
            tif, td->td_stripbytecount_p, (tmsize_t)nArraySize));
        if (offsetArray)
        {
            td->td_stripoffset_p = offsetArray;
        }
        if (bytecountArray)
        {
            td->td_stripbytecount_p = bytecountArray;
        }
        if (offsetArray && bytecountArray)
        {
            td->td_stripoffsetbyteallocsize = nStripArrayAllocNew;
            /* Initialize new entries to ~0 / -1 */
            /* coverity[overrun-buffer-arg] */
            memset(td->td_stripoffset_p + nStripArrayAllocBefore, 0xFF,
                   (td->td_stripoffsetbyteallocsize - nStripArrayAllocBefore) *
                       sizeof(uint64_t));
            /* coverity[overrun-buffer-arg] */
            memset(td->td_stripbytecount_p + nStripArrayAllocBefore, 0xFF,
                   (td->td_stripoffsetbyteallocsize - nStripArrayAllocBefore) *
                       sizeof(uint64_t));
        }
        else
        {
            TIFFErrorExtR(tif, module,
                          "Cannot allocate strip offset and bytecount arrays");
            _TIFFfreeExt(tif, td->td_stripoffset_p);
            td->td_stripoffset_p = NULL;
            _TIFFfreeExt(tif, td->td_stripbytecount_p);
            td->td_stripbytecount_p = NULL;
            td->td_stripoffsetbyteallocsize = 0;
        }
    }
    if (*parray == NULL || strile >= td->td_stripoffsetbyteallocsize)
    {
        return 0;
    }

    /* On failure the ~0 "not loaded" marker is left in place, so that
     * a later call retries the read rather than returning a cached 0
     * as if the file stored it. */
    if (~((*parray)[strile]) == 0 &&
        !_TIFFPartialReadStripArray(tif, dirent, (int)strile, *parray,
                                    pbIoError))
    {
        return 0;
    }

    return 1;
}

/**
 * @brief Resolve a cached, fully deferred, or lazy strile metadata value.
 * @ingroup libtiff_private_strile_metadata
 *
 * Validates index and consistency of the two small/large-entry paths. Loads
 * full arrays or a lazy page as required, potentially freeing/reallocating
 * paired caches. Initialises optional error status to zero; sets it for
 * errors detected now, not historical cached failures. A failed full fill
 * does not force an immediate zero if an array value remains available. No
 * pixel decoding, ownership transfer, or range validation of the resulting
 * file payload.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] strile Zero-based logical strile index.
 * @param[in,out] dirent Borrowed matching deferred entry; may be cleared
 * indirectly by full fill.
 * @param[in,out] parray Matching handle-owned offset/count array slot; may
 * be replaced/cleared.
 * @param[out] pbErr Optional current-call error slot.
 * @param[out] pbIoError Optional; set to one when the error is a seek or
 * client read failure while loading a lazy page, which a later call may get
 * past, and to zero otherwise.
 * @return Cached value, or zero on unavailable/out-of-range data; pbErr can
 * flag a fill failure even when a nonzero value is returned.
 */
static uint64_t _TIFFGetStrileOffsetOrByteCountValue(TIFF *tif, uint32_t strile,
                                                     TIFFDirEntry *dirent,
                                                     uint64_t **parray,
                                                     int *pbErr, int *pbIoError)
{
    TIFFDirectory *td = &tif->tif_dir;
    int bIoError = 0;
    if (pbErr)
    {
        *pbErr = 0;
    }
    if (pbIoError)
    {
        *pbIoError = 0;
    }

    if (strile >= td->td_nstrips)
    {
        if (pbErr)
        {
            *pbErr = 1;
        }
        return 0;
    }

    /* Avoid the "dirent->tdir_count <= 4" code path for one of
     * StripOffsets/StripByteCounts, and the other code path for the other one,
     * which will lead to inconsistencies and potential out-of-bounds reads.
     */
    if ((td->td_stripoffset_entry.tdir_count <= 4) !=
        (td->td_stripbytecount_entry.tdir_count <= 4))
    {
        TIFFErrorExtR(tif, "_TIFFGetStrileOffsetOrByteCountValue",
                      "Inconsistent directory count between StripOffsets and "
                      "StripByteCounts");
        if (pbErr)
        {
            *pbErr = 1;
        }
        return 0;
    }

    if ((tif->tif_flags & TIFF_DEFERSTRILELOAD) &&
        !(tif->tif_flags & TIFF_CHOPPEDUPARRAYS))
    {
        if (!(tif->tif_flags & TIFF_LAZYSTRILELOAD_ASKED) ||
            /* If the values may fit in the toff_long/toff_long8 member */
            /* then use _TIFFFillStriles to simplify _TIFFFetchStrileValue */
            dirent->tdir_count <= 4)
        {
            if (!_TIFFFillStriles(tif) && pbErr)
            {
                *pbErr = 1;
            }
            /* Do not return, as we want this function to always */
            /* return the same value if called several times with */
            /* the same arguments */
        }
        else
        {
            if (!_TIFFFetchStrileValue(tif, strile, dirent, parray, &bIoError))
            {
                if (pbErr)
                {
                    *pbErr = 1;
                }
                if (pbIoError)
                {
                    *pbIoError = bIoError;
                }
                return 0;
            }
        }
    }
    if (*parray == NULL)
    {
        if (pbErr)
        {
            *pbErr = 1;
        }
        return 0;
    }
    return (*parray)[strile];
}

/* Return the value of the TileOffsets/StripOffsets array for the specified
 * tile/strile */
uint64_t TIFFGetStrileOffset(TIFF *tif, uint32_t strile)
{
    return TIFFGetStrileOffsetWithErr(tif, strile, NULL);
}

/* Return the value of the TileOffsets/StripOffsets array for the specified
 * tile/strile */
uint64_t TIFFGetStrileOffsetWithErr(TIFF *tif, uint32_t strile, int *pbErr)
{
    TIFFDirectory *td = &tif->tif_dir;
    return _TIFFGetStrileOffsetOrByteCountValue(
        tif, strile, &(td->td_stripoffset_entry), &(td->td_stripoffset_p),
        pbErr, NULL);
}

/* Return the value of the TileByteCounts/StripByteCounts array for the
 * specified tile/strile */
uint64_t TIFFGetStrileByteCount(TIFF *tif, uint32_t strile)
{
    return TIFFGetStrileByteCountWithErr(tif, strile, NULL);
}

/* Return the value of the TileByteCounts/StripByteCounts array for the
 * specified tile/strile */
uint64_t TIFFGetStrileByteCountWithErr(TIFF *tif, uint32_t strile, int *pbErr)
{
    TIFFDirectory *td = &tif->tif_dir;
    return _TIFFGetStrileOffsetOrByteCountValue(
        tif, strile, &(td->td_stripbytecount_entry), &(td->td_stripbytecount_p),
        pbErr, NULL);
}

/**
 * @brief Convert the error flags of a strile lookup to a status.
 * @ingroup libtiff_private_strile_metadata
 *
 * @param[in] bErr Nonzero when the lookup failed.
 * @param[in] bIoError Nonzero when the failure was a seek or client read
 * error.
 * @return The matching TIFFStrileStatus.
 */
static TIFFStrileStatus _TIFFStrileStatusFromErr(int bErr, int bIoError)
{
    if (!bErr)
    {
        return TIFF_STRILE_OK;
    }
    return bIoError ? TIFF_STRILE_IO_ERROR : TIFF_STRILE_DATA_ERROR;
}

uint64_t _TIFFGetStrileOffsetWithStatus(TIFF *tif, uint32_t strile,
                                        TIFFStrileStatus *status)
{
    TIFFDirectory *td = &tif->tif_dir;
    int bErr = 0;
    int bIoError = 0;
    uint64_t value = _TIFFGetStrileOffsetOrByteCountValue(
        tif, strile, &(td->td_stripoffset_entry), &(td->td_stripoffset_p),
        &bErr, &bIoError);
    *status = _TIFFStrileStatusFromErr(bErr, bIoError);
    return value;
}

uint64_t _TIFFGetStrileByteCountWithStatus(TIFF *tif, uint32_t strile,
                                           TIFFStrileStatus *status)
{
    TIFFDirectory *td = &tif->tif_dir;
    int bErr = 0;
    int bIoError = 0;
    uint64_t value = _TIFFGetStrileOffsetOrByteCountValue(
        tif, strile, &(td->td_stripbytecount_entry), &(td->td_stripbytecount_p),
        &bErr, &bIoError);
    *status = _TIFFStrileStatusFromErr(bErr, bIoError);
    return value;
}

int _TIFFFillStriles(TIFF *tif) { return _TIFFFillStrilesInternal(tif, 1); }

/**
 * @brief Materialise deferred strile arrays or recognise an already-loaded
 * state.
 * @ingroup libtiff_private_strile_metadata
 *
 * Returns one without work for non-deferred/chopped arrays. First full load
 * in lazy mode frees both partial caches and marks lazy loading done. An
 * existing offset array is treated as success without revalidating counts.
 * Otherwise fetches offsets and optionally byte counts; clears both
 * deferred entries after attempts, even on failure or when counts were not
 * requested. Owns resulting arrays in the handle; borrowed views can be
 * invalidated. Allocations/I/O/diagnostics and partial-state effects follow
 * the fetch helpers; no rollback.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] loadStripByteCount Nonzero to fetch counts too; zero for
 * offset-only recovery.
 * @return One on completed load/no work, zero on absent deferred offset
 * count or detected load error; partial arrays/state may remain.
 */
static int _TIFFFillStrilesInternal(TIFF *tif, int loadStripByteCount)
{
    TIFFDirectory *td = &tif->tif_dir;
    int return_value = 1;

    /* Do not do anything if TIFF_DEFERSTRILELOAD is not set */
    if (!(tif->tif_flags & TIFF_DEFERSTRILELOAD) ||
        (tif->tif_flags & TIFF_CHOPPEDUPARRAYS) != 0)
    {
        return 1;
    }

    if ((tif->tif_flags & TIFF_LAZYSTRILELOAD_ASKED) &&
        !(tif->tif_flags & TIFF_LAZYSTRILELOAD_DONE))
    {
        /* In case of lazy loading, reload completely the arrays */
        _TIFFfreeExt(tif, td->td_stripoffset_p);
        _TIFFfreeExt(tif, td->td_stripbytecount_p);
        td->td_stripoffset_p = NULL;
        td->td_stripbytecount_p = NULL;
        td->td_stripoffsetbyteallocsize = 0;
        tif->tif_flags |= TIFF_LAZYSTRILELOAD_DONE;
    }

    /* If stripoffset array is already loaded, exit with success */
    if (td->td_stripoffset_p != NULL)
    {
        return 1;
    }

    /* If tdir_count was canceled, then we already got there, but in error */
    if (td->td_stripoffset_entry.tdir_count == 0)
    {
        return 0;
    }

    if (!TIFFFetchStripThing(tif, &(td->td_stripoffset_entry), td->td_nstrips,
                             &td->td_stripoffset_p))
    {
        return_value = 0;
    }
    else
    {
        _TIFFSetStrileArrayCapacity(td, td->td_stripbytecount_p,
                                    td->td_nstrips);
    }

    if (loadStripByteCount)
    {
        if (!TIFFFetchStripThing(tif, &(td->td_stripbytecount_entry),
                                 td->td_nstrips, &td->td_stripbytecount_p))
        {
            return_value = 0;
        }
        else
        {
            _TIFFSetStrileArrayCapacity(td, td->td_stripoffset_p,
                                        td->td_nstrips);
        }
    }

    _TIFFmemset(&(td->td_stripoffset_entry), 0, sizeof(TIFFDirEntry));
    _TIFFmemset(&(td->td_stripbytecount_entry), 0, sizeof(TIFFDirEntry));

#ifdef STRIPBYTECOUNTSORTED_UNUSED
    if (tif->tif_dir.td_nstrips > 1 && return_value == 1)
    {
        uint32_t strip;

        tif->tif_dir.td_stripbytecountsorted = 1;
        for (strip = 1; strip < tif->tif_dir.td_nstrips; strip++)
        {
            if (tif->tif_dir.td_stripoffset_p[strip - 1] >
                tif->tif_dir.td_stripoffset_p[strip])
            {
                tif->tif_dir.td_stripbytecountsorted = 0;
                break;
            }
        }
    }
#endif

    return return_value;
}
