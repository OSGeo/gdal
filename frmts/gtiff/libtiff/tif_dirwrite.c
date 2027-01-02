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
 * Directory Write Support Routines.
 */
/**
 * @file tif_dirwrite.c
 * @brief Serialise, link, and patch classic TIFF and BigTIFF directories.
 */

#include "tiffiop.h"
#include <float.h> /*--: for Rational2Double */
#include <math.h>  /*--: for Rational2Double */

#ifdef HAVE_IEEEFP
/**
 * @brief Recognise already compatible float storage without conversion.
 * @ingroup libtiff_private_ifd_writing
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
#define TIFFCvtNativeToIEEEFloat(tif, n, fp)
/**
 * @brief Recognise already compatible double storage without conversion.
 * @ingroup libtiff_private_ifd_writing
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
#define TIFFCvtNativeToIEEEDouble(tif, n, dp)
#else
/* If your machine does not support IEEE floating point then you will need to
 * add support to tif_machdep.c to convert between the native format and
 * IEEE format. */
/**
 * @brief Convert float elements through a non-IEEE platform hook.
 * @ingroup libtiff_private_ifd_writing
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
extern void TIFFCvtNativeToIEEEFloat(TIFF *tif, uint32_t n, float *fp);
/**
 * @brief Convert double elements through a non-IEEE platform hook.
 * @ingroup libtiff_private_ifd_writing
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
extern void TIFFCvtNativeToIEEEDouble(TIFF *tif, uint32_t n, double *dp);
#endif

static int TIFFWriteDirectorySec(TIFF *tif, int isimage, int imagedone,
                                 uint64_t *pdiroff);

static int TIFFWriteDirectoryTagSampleformatArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  double *value);

static int TIFFWriteDirectoryTagAscii(TIFF *tif, uint32_t *ndir,
                                      TIFFDirEntry *dir, uint16_t tag,
                                      uint32_t count, char *value);
static int TIFFWriteDirectoryTagUndefinedArray(TIFF *tif, uint32_t *ndir,
                                               TIFFDirEntry *dir, uint16_t tag,
                                               uint32_t count, uint8_t *value);
static int TIFFWriteDirectoryTagByteArray(TIFF *tif, uint32_t *ndir,
                                          TIFFDirEntry *dir, uint16_t tag,
                                          uint32_t count, uint8_t *value);
static int TIFFWriteDirectoryTagSbyteArray(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, int8_t *value);
static int TIFFWriteDirectoryTagShort(TIFF *tif, uint32_t *ndir,
                                      TIFFDirEntry *dir, uint16_t tag,
                                      uint16_t value);
static int TIFFWriteDirectoryTagShortArray(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, uint16_t *value);
static int TIFFWriteDirectoryTagShortPerSample(TIFF *tif, uint32_t *ndir,
                                               TIFFDirEntry *dir, uint16_t tag,
                                               uint16_t value);
static int TIFFWriteDirectoryTagSshortArray(TIFF *tif, uint32_t *ndir,
                                            TIFFDirEntry *dir, uint16_t tag,
                                            uint32_t count, int16_t *value);
static int TIFFWriteDirectoryTagLong(TIFF *tif, uint32_t *ndir,
                                     TIFFDirEntry *dir, uint16_t tag,
                                     uint32_t value);
static int TIFFWriteDirectoryTagLongArray(TIFF *tif, uint32_t *ndir,
                                          TIFFDirEntry *dir, uint16_t tag,
                                          uint32_t count, uint32_t *value);
static int TIFFWriteDirectoryTagSlongArray(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, int32_t *value);
static int TIFFWriteDirectoryTagLong8Array(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, uint64_t *value);
static int TIFFWriteDirectoryTagSlong8Array(TIFF *tif, uint32_t *ndir,
                                            TIFFDirEntry *dir, uint16_t tag,
                                            uint32_t count, int64_t *value);
static int TIFFWriteDirectoryTagRational(TIFF *tif, uint32_t *ndir,
                                         TIFFDirEntry *dir, uint16_t tag,
                                         double value);
static int TIFFWriteDirectoryTagRationalArray(TIFF *tif, uint32_t *ndir,
                                              TIFFDirEntry *dir, uint16_t tag,
                                              uint32_t count, float *value);
static int TIFFWriteDirectoryTagSrationalArray(TIFF *tif, uint32_t *ndir,
                                               TIFFDirEntry *dir, uint16_t tag,
                                               uint32_t count, float *value);
static int TIFFWriteDirectoryTagFloatArray(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, float *value);
static int TIFFWriteDirectoryTagDoubleArray(TIFF *tif, uint32_t *ndir,
                                            TIFFDirEntry *dir, uint16_t tag,
                                            uint32_t count, double *value);
static int TIFFWriteDirectoryTagIfdArray(TIFF *tif, uint32_t *ndir,
                                         TIFFDirEntry *dir, uint16_t tag,
                                         uint32_t count, uint32_t *value);
static int TIFFWriteDirectoryTagShortLong(TIFF *tif, uint32_t *ndir,
                                          TIFFDirEntry *dir, uint16_t tag,
                                          uint32_t value);
static int TIFFWriteDirectoryTagLongLong8Array(TIFF *tif, uint32_t *ndir,
                                               TIFFDirEntry *dir, uint16_t tag,
                                               uint32_t count, uint64_t *value);
static int TIFFWriteDirectoryTagIfdIfd8Array(TIFF *tif, uint32_t *ndir,
                                             TIFFDirEntry *dir, uint16_t tag,
                                             uint32_t count, uint64_t *value);
static int TIFFWriteDirectoryTagColormap(TIFF *tif, uint32_t *ndir,
                                         TIFFDirEntry *dir);
static int TIFFWriteDirectoryTagTransferfunction(TIFF *tif, uint32_t *ndir,
                                                 TIFFDirEntry *dir);
static int TIFFWriteDirectoryTagSubifd(TIFF *tif, uint32_t *ndir,
                                       TIFFDirEntry *dir, uint64_t *subifdoff);

static int TIFFWriteDirectoryTagCheckedAscii(TIFF *tif, uint32_t *ndir,
                                             TIFFDirEntry *dir, uint16_t tag,
                                             uint32_t count, char *value);
static int TIFFWriteDirectoryTagCheckedUndefinedArray(TIFF *tif, uint32_t *ndir,
                                                      TIFFDirEntry *dir,
                                                      uint16_t tag,
                                                      uint32_t count,
                                                      uint8_t *value);
static int TIFFWriteDirectoryTagCheckedByteArray(TIFF *tif, uint32_t *ndir,
                                                 TIFFDirEntry *dir,
                                                 uint16_t tag, uint32_t count,
                                                 uint8_t *value);
static int TIFFWriteDirectoryTagCheckedSbyteArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  int8_t *value);
static int TIFFWriteDirectoryTagCheckedShort(TIFF *tif, uint32_t *ndir,
                                             TIFFDirEntry *dir, uint16_t tag,
                                             uint16_t value);
static int TIFFWriteDirectoryTagCheckedShortArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  uint16_t *value);
static int TIFFWriteDirectoryTagCheckedSshortArray(TIFF *tif, uint32_t *ndir,
                                                   TIFFDirEntry *dir,
                                                   uint16_t tag, uint32_t count,
                                                   int16_t *value);
static int TIFFWriteDirectoryTagCheckedLong(TIFF *tif, uint32_t *ndir,
                                            TIFFDirEntry *dir, uint16_t tag,
                                            uint32_t value);
static int TIFFWriteDirectoryTagCheckedLongArray(TIFF *tif, uint32_t *ndir,
                                                 TIFFDirEntry *dir,
                                                 uint16_t tag, uint32_t count,
                                                 uint32_t *value);
static int TIFFWriteDirectoryTagCheckedSlongArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  int32_t *value);
static int TIFFWriteDirectoryTagCheckedLong8Array(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  uint64_t *value);
static int TIFFWriteDirectoryTagCheckedSlong8Array(TIFF *tif, uint32_t *ndir,
                                                   TIFFDirEntry *dir,
                                                   uint16_t tag, uint32_t count,
                                                   int64_t *value);
static int TIFFWriteDirectoryTagCheckedRational(TIFF *tif, uint32_t *ndir,
                                                TIFFDirEntry *dir, uint16_t tag,
                                                double value);
static int TIFFWriteDirectoryTagCheckedRationalArray(TIFF *tif, uint32_t *ndir,
                                                     TIFFDirEntry *dir,
                                                     uint16_t tag,
                                                     uint32_t count,
                                                     float *value);
static int TIFFWriteDirectoryTagCheckedSrationalArray(TIFF *tif, uint32_t *ndir,
                                                      TIFFDirEntry *dir,
                                                      uint16_t tag,
                                                      uint32_t count,
                                                      float *value);

/*--: Rational2Double: New functions to support true double-precision for custom
 * rational tag types. */
static int TIFFWriteDirectoryTagRationalDoubleArray(TIFF *tif, uint32_t *ndir,
                                                    TIFFDirEntry *dir,
                                                    uint16_t tag,
                                                    uint32_t count,
                                                    double *value);
static int TIFFWriteDirectoryTagSrationalDoubleArray(TIFF *tif, uint32_t *ndir,
                                                     TIFFDirEntry *dir,
                                                     uint16_t tag,
                                                     uint32_t count,
                                                     double *value);
static int
TIFFWriteDirectoryTagCheckedRationalDoubleArray(TIFF *tif, uint32_t *ndir,
                                                TIFFDirEntry *dir, uint16_t tag,
                                                uint32_t count, double *value);
static int TIFFWriteDirectoryTagCheckedSrationalDoubleArray(
    TIFF *tif, uint32_t *ndir, TIFFDirEntry *dir, uint16_t tag, uint32_t count,
    double *value);
static void DoubleToRational(TIFF *tif, double value, uint32_t *num,
                             uint32_t *denom);
static void DoubleToSrational(TIFF *tif, double value, int32_t *num,
                              int32_t *denom);

static int TIFFWriteDirectoryTagCheckedFloatArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  float *value);
static int TIFFWriteDirectoryTagCheckedDoubleArray(TIFF *tif, uint32_t *ndir,
                                                   TIFFDirEntry *dir,
                                                   uint16_t tag, uint32_t count,
                                                   double *value);
static int TIFFWriteDirectoryTagCheckedIfdArray(TIFF *tif, uint32_t *ndir,
                                                TIFFDirEntry *dir, uint16_t tag,
                                                uint32_t count,
                                                uint32_t *value);
static int TIFFWriteDirectoryTagCheckedIfd8Array(TIFF *tif, uint32_t *ndir,
                                                 TIFFDirEntry *dir,
                                                 uint16_t tag, uint32_t count,
                                                 uint64_t *value);

static int TIFFWriteDirectoryTagData(TIFF *tif, uint32_t *ndir,
                                     TIFFDirEntry *dir, uint16_t tag,
                                     uint16_t datatype, uint32_t count,
                                     uint32_t datalength, void *data);

static int TIFFLocateDirectoryLink(TIFF *tif, uint64_t *linkoff, tdir_t *ndir);
static int TIFFLinkDirectory(TIFF *tif, uint64_t linkoff, tdir_t ndir);

/*
 * Write the contents of the current directory
 * to the specified file.  This routine doesn't
 * handle overwriting a directory with auxiliary
 * storage that's been changed.
 */
/* Recursion: TIFFRewriteDirectorySec() calls this only for an unwritten
 * directory (tif_diroff == 0), which is never rewritten, so the recursion
 * is at most one level deep.
 * NOLINTNEXTLINE(misc-no-recursion) */
int TIFFWriteDirectory(TIFF *tif)
{
    return TIFFWriteDirectorySec(tif, TRUE, TRUE, NULL);
}

/*
 * This is an advanced writing function that must be used in a particular
 * sequence, and generally together with TIFFForceStrileArrayWriting(),
 * to make its intended effect. Its aim is to modify the location
 * where the [Strip/Tile][Offsets/ByteCounts] arrays are located in the file.
 * More precisely, when TIFFWriteCheck() will be called, the tag entries for
 * those arrays will be written with type = count = offset = 0 as a temporary
 * value.
 *
 * Its effect is only valid for the current directory, and before
 * TIFFWriteDirectory() is first called, and  will be reset when
 * changing directory.
 *
 * The typical sequence of calls is:
 * TIFFOpen()
 * [ TIFFCreateDirectory(tif) ]
 * Set fields with calls to TIFFSetField(tif, ...)
 * TIFFDeferStrileArrayWriting(tif)
 * TIFFWriteCheck(tif, ...)
 * TIFFWriteDirectory(tif)
 * ... potentially create other directories and come back to the above directory
 * TIFFForceStrileArrayWriting(tif): emit the arrays at the end of file
 *
 * Returns 1 in case of success, 0 otherwise.
 */
int TIFFDeferStrileArrayWriting(TIFF *tif)
{
    static const char module[] = "TIFFDeferStrileArrayWriting";
    if (tif->tif_mode == O_RDONLY)
    {
        TIFFErrorExtR(tif, module, "%s: File opened in read-only mode",
                      tif->tif_name);
        return 0;
    }
    if (tif->tif_diroff != 0)
    {
        TIFFErrorExtR(tif, module, "Directory has already been written");
        return 0;
    }

    tif->tif_dir.td_deferstrilearraywriting = TRUE;
    return 1;
}

/*
 * Similar to TIFFWriteDirectory(), writes the directory out
 * but leaves all data structures in memory so that it can be
 * written again.  This will make a partially written TIFF file
 * readable before it is successfully completed/closed.
 */
int TIFFCheckpointDirectory(TIFF *tif)
{
    static const char module[] = "TIFFCheckpointDirectory";
    int rc;
    uint64_t eof;
    /* Setup the strips arrays, if they haven't already been. */
    if (tif->tif_dir.td_stripoffset_p == NULL)
    {
        (void)TIFFSetupStrips(tif);
    }
    rc = TIFFWriteDirectorySec(tif, TRUE, FALSE, NULL);
    /* The directory may have been written after the strip or tile being
     * written, so new data must go at the end of the file.  The write
     * offset no longer matches the end of a strip or tile in progress, so
     * TIFFAppendToStrip() moves that strip or tile to the end of the file
     * before continuing it.  If the seek fails, the write position is
     * unknown: (uint64_t)-1 never matches the end of a strip either, so the
     * same relocation is attempted on the next append. */
    eof = TIFFSeekFile(tif, 0, SEEK_END);
    if (eof == (uint64_t)-1)
    {
        TIFFErrorExtR(tif, module, "Seek error");
        rc = 0;
    }
    TIFFSetWriteOffset(tif, eof);
    return rc;
}

int TIFFWriteCustomDirectory(TIFF *tif, uint64_t *pdiroff)
{
    return TIFFWriteDirectorySec(tif, FALSE, FALSE, pdiroff);
}

/*
 * Similar to TIFFWriteDirectorySec(), but if the directory has already
 * been written once, it is relocated to the end of the file, in case it
 * has changed in size.  Note that this will result in the loss of the
 * previously used directory space.
 */

/**
 * @brief Detach and relocate an IFD using the requested writer mode.
 * @ingroup libtiff_private_ifd_writing
 *
 * Requires an existing main-chain-reachable IFD on a writable seekable
 * resource. Clears its header/preceding link and map entry before calling
 * TIFFWriteDirectorySec(); old bytes remain unused. The link is cleared in the
 * file first, and only then in the handle, so that the directory stays linked
 * and current if that write fails. The walk to the preceding link checks each
 * IFD through _TIFFCheckDirNumberAndOffset() and fails on a detected IFD loop
 * before patching anything. Partial link/file/cache changes survive failure,
 * and some seek/map-removal results are unchecked. Does not independently
 * reject read-only mode before detachment. If current offset is zero, delegates
 * to TIFFWriteDirectory() and ignores the requested mode/output arguments.
 * Allocations, callback/encoder work, ownership invalidation, and diagnostics
 * otherwise follow the shared writer.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] isimage Nonzero for image-bit plus custom values; zero for
 * custom values only.
 * @param[in] imagedone Nonzero to finish encoding and reset values; zero to
 * retain directory state.
 * @param[out] pdiroff Optional custom-offset slot as required by the
 * downstream mode; not assigned on the zero-offset fallback.
 * @return One on downstream write completion, zero on detected
 * traversal/IFD-loop/write failure; not transactional.
 */
/* Recursion: it writes the directory again only after setting tif_diroff
 * to 0, so that it is not rewritten again.
 * NOLINTNEXTLINE(misc-no-recursion) */
static int TIFFRewriteDirectorySec(TIFF *tif, int isimage, int imagedone,
                                   uint64_t *pdiroff)
{
    static const char module[] = "TIFFRewriteDirectory";

    /* Refuse before the directory in the file is unlinked below. */
    if (isimage && !_TIFFCheckDirectoryRetry(tif, module))
    {
        return (0);
    }
    if (imagedone && !_TIFFCheckYCbCrScanlineRows(tif))
    {
        return (0);
    }

    /* We don't need to do anything special if it hasn't been written. */
    if (tif->tif_diroff == 0)
    {
        return TIFFWriteDirectory(tif);
    }

    /*
     * Find and zero the pointer to this directory, so that
     * TIFFLocateDirectoryLink() will cause it to be added after this
     * directories current pre-link.
     */
    uint64_t torewritediroff = tif->tif_diroff;

    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        if (tif->tif_header.classic.tiff_diroff == tif->tif_diroff)
        {
            uint32_t m = 0;
            if (!SeekOK(tif, 4) || !WriteOK(tif, &m, 4))
            {
                TIFFErrorExtR(tif, module, "%s: Error updating TIFF header",
                              tif->tif_name);
                return (0);
            }
            tif->tif_header.classic.tiff_diroff = 0;
            tif->tif_diroff = 0;
        }
        else if (tif->tif_diroff > 0xFFFFFFFFU)
        {
            TIFFErrorExtR(tif, module,
                          "tif->tif_diroff exceeds 32 bit range allowed for "
                          "Classic TIFF");
            return (0);
        }
        else
        {
            uint32_t nextdir;
            tdir_t nextdirnum = 0;
            nextdir = tif->tif_header.classic.tiff_diroff;
            while (1)
            {
                uint16_t dircount;
                uint32_t nextnextdir;

                if (!_TIFFCheckDirNumberAndOffset(tif, nextdirnum, nextdir))
                {
                    TIFFErrorExtR(tif, module, "Error IFD loop detected");
                    return (0);
                }

                if (!SeekOK(tif, nextdir) || !ReadOK(tif, &dircount, 2))
                {
                    TIFFErrorExtR(tif, module,
                                  "Error fetching directory count");
                    return (0);
                }
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabShort(&dircount);
                }
                (void)TIFFSeekFile(tif, nextdir + 2 + dircount * 12U, SEEK_SET);
                if (!ReadOK(tif, &nextnextdir, 4))
                {
                    TIFFErrorExtR(tif, module, "Error fetching directory link");
                    return (0);
                }
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong(&nextnextdir);
                }
                if (nextnextdir == tif->tif_diroff)
                {
                    uint32_t m;
                    m = 0;
                    (void)TIFFSeekFile(tif, nextdir + 2 + dircount * 12U,
                                       SEEK_SET);
                    if (!WriteOK(tif, &m, 4))
                    {
                        TIFFErrorExtR(tif, module,
                                      "Error writing directory link");
                        return (0);
                    }
                    tif->tif_diroff = 0;
                    /* Force a full-traversal to reach the zeroed pointer */
                    tif->tif_lastdiroff = 0;
                    break;
                }
                nextdir = nextnextdir;
                nextdirnum++;
            }
        }
        /* Remove skipped offset from IFD loop directory list. */
        _TIFFRemoveEntryFromDirectoryListByOffset(tif, torewritediroff);
    }
    else
    {
        if (tif->tif_header.big.tiff_diroff == tif->tif_diroff)
        {
            uint64_t m = 0;
            if (!SeekOK(tif, 8) || !WriteOK(tif, &m, 8))
            {
                TIFFErrorExtR(tif, module, "%s: Error updating TIFF header",
                              tif->tif_name);
                return (0);
            }
            tif->tif_header.big.tiff_diroff = 0;
            tif->tif_diroff = 0;
        }
        else
        {
            uint64_t nextdir;
            tdir_t nextdirnum = 0;
            nextdir = tif->tif_header.big.tiff_diroff;
            while (1)
            {
                uint64_t dircount64;
                uint64_t nextnextdir;

                if (!_TIFFCheckDirNumberAndOffset(tif, nextdirnum, nextdir))
                {
                    TIFFErrorExtR(tif, module, "Error IFD loop detected");
                    return (0);
                }

                if (!SeekOK(tif, nextdir) || !ReadOK(tif, &dircount64, 8))
                {
                    TIFFErrorExtR(tif, module,
                                  "Error fetching directory count");
                    return (0);
                }
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(&dircount64);
                }
                if (dircount64 > 0xFFFF)
                {
                    TIFFErrorExtR(tif, module,
                                  "Sanity check on tag count failed, likely "
                                  "corrupt TIFF");
                    return (0);
                }
                (void)TIFFSeekFile(tif, nextdir + 8 + dircount64 * 20,
                                   SEEK_SET);
                if (!ReadOK(tif, &nextnextdir, 8))
                {
                    TIFFErrorExtR(tif, module, "Error fetching directory link");
                    return (0);
                }
                if (tif->tif_flags & TIFF_SWAB)
                {
                    TIFFSwabLong8(&nextnextdir);
                }
                if (nextnextdir == tif->tif_diroff)
                {
                    uint64_t m;
                    m = 0;
                    (void)TIFFSeekFile(tif, nextdir + 8 + dircount64 * 20,
                                       SEEK_SET);
                    if (!WriteOK(tif, &m, 8))
                    {
                        TIFFErrorExtR(tif, module,
                                      "Error writing directory link");
                        return (0);
                    }
                    tif->tif_diroff = 0;
                    /* Force a full-traversal to reach the zeroed pointer */
                    tif->tif_lastdiroff = 0;
                    break;
                }
                nextdir = nextnextdir;
                nextdirnum++;
            }
        }
        /* Remove skipped offset from IFD loop directory list. */
        _TIFFRemoveEntryFromDirectoryListByOffset(tif, torewritediroff);
    }

    /*
     * Now use TIFFWriteDirectorySec() normally.
     */
    return TIFFWriteDirectorySec(tif, isimage, imagedone, pdiroff);
} /*-- TIFFRewriteDirectorySec() --*/

/*
 * Similar to TIFFWriteDirectory(), but if the directory has already
 * been written once, it is relocated to the end of the file, in case it
 * has changed in size.  Note that this will result in the loss of the
 * previously used directory space.
 */
int TIFFRewriteDirectory(TIFF *tif)
{
    return TIFFRewriteDirectorySec(tif, TRUE, TRUE, NULL);
}

/**
 * @brief Serialise the current IFD using image/custom and completion modes.
 * @ingroup libtiff_private_ifd_writing
 *
 * Read-only mode returns one immediately without assigning pdiroff or
 * finalising state. Otherwise attempts strile fill (unchecked), optionally
 * finishes encoding/raw data, and performs count/size and emission passes.
 * Builds sorted entries, writes external data, relocates/reuses IFD
 * space, writes raw IFD bytes, then links a new IFD, starts its SubIFDs, and
 * updates index/count/maps. After linking, the file position is
 * the end of the file; failing to seek there is diagnosed but does not change
 * success. Codec-range tags whose field bit is set but
 * whose value TIFFGetField() cannot fetch, as when an earlier codec on this
 * directory shared that bit, are skipped.
 * A custom value whose field type has no writer reports an error and fails.
 * Appending a custom IFD fails if the end-of-file seek fails. Some arrays
 * are swapped in place. Final map-check errors are diagnosed but do not
 * change success. Completion frees/resets directory/codec storage;
 * retaining mode keeps values and records written size. If a new image IFD
 * fails, it is not linked, TIFF_INSUBIFD and the pending SubIFD slot are
 * unchanged and tif_diroff is zero again, so that it can be written again or
 * abandoned with TIFFCreateDirectory(). A failure can still leave partial
 * unused bytes, finished encoder state, or mutated arrays, and an existing
 * IFD partly overwritten or, when relocated, detached; temporary
 * entry/serialisation buffers are freed on the ordinary bad path, without
 * rollback. Only BitsPerSample, SampleFormat and SamplesPerPixel are restored,
 * because tif_close can replace them with values that describe the stored data
 * instead of the application's samples (PixarLog, SGILog).
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] isimage Nonzero for image directory including core field bits;
 * zero for custom-value-only emission.
 * @param[in] imagedone Nonzero to finalise encoder/raw data and
 * release/reset directory after writing.
 * @param[out] pdiroff Optional (may be NULL) slot that receives the IFD
 * offset in either mode; may be set before a later failure; untouched by the
 * read-only no-op.
 * @return One after write/reset attempt or read-only no-op, zero for
 * detected encoding/size/allocation/I/O failure; nested failures are not
 * uniformly propagated.
 */
/* Recursion: it rewrites only a directory already written
 * (tif_diroff != 0); see TIFFRewriteDirectorySec().
 * NOLINTNEXTLINE(misc-no-recursion) */
static int TIFFWriteDirectorySec(TIFF *tif, int isimage, int imagedone,
                                 uint64_t *pdiroff)
{
    static const char module[] = "TIFFWriteDirectorySec";
    uint32_t ndir;
    TIFFDirEntry *dir = NULL;
    uint32_t dirsize;
    void *dirmem = NULL;
    uint32_t m;
    /* The application's values of the tags that tif_close() can change. */
    const uint16_t bitspersample = tif->tif_dir.td_bitspersample;
    const uint16_t sampleformat = tif->tif_dir.td_sampleformat;
    const uint16_t samplesperpixel = tif->tif_dir.td_samplesperpixel;
    int tolink = FALSE;     /* new directory, not linked into the file yet */
    uint64_t linkoff = 0;   /* where its offset is to be written */
    tdir_t linkndir = 0;    /* number of main IFDs before it */
    uint64_t subifdoff = 0; /* where the offsets of its SubIFDs are */
    if (tif->tif_mode == O_RDONLY)
    {
        return (1);
    }

    _TIFFFillStriles(tif);

    if (isimage && !_TIFFCheckDirectoryRetry(tif, module))
    {
        return (0);
    }

    /*
     * Clear write state so that subsequent images with
     * different characteristics get the right buffers
     * setup for them.
     */
    if (imagedone)
    {
        if (!_TIFFCheckYCbCrScanlineRows(tif))
        {
            return (0);
        }
        if (tif->tif_flags & TIFF_POSTENCODE)
        {
            tif->tif_flags &= ~TIFF_POSTENCODE;
            /* As in TIFFFlushData(): the strip cannot take more rows, even
             * if the step fails. */
            if ((tif->tif_flags & TIFF_RESUMABLEENCODE) == 0)
            {
                tif->tif_flags &= ~TIFF_SCANLINESTRIP;
            }
            if (!(*tif->tif_postencode)(tif))
            {
                TIFFErrorExtR(tif, module,
                              "Error post-encoding before directory write");
                return (0);
            }
        }
        (*tif->tif_close)(tif); /* shutdown encoder */
        /*
         * Flush any data that might have been written
         * by the compression close+cleanup routines.  But
         * be careful not to write stuff if we didn't add data
         * in the previous steps as the "rawcc" data may well be
         * a previously read tile/strip in mixed read/write mode.
         */
        if (tif->tif_rawcc > 0 && (tif->tif_flags & TIFF_BEENWRITING) != 0 &&
            !TIFFFlushData1(tif))
        {
            TIFFErrorExtR(tif, module,
                          "Error flushing data before directory write");
            goto bad;
        }
        if ((tif->tif_flags & TIFF_MYBUFFER) && tif->tif_rawdata)
        {
            _TIFFfreeExt(tif, tif->tif_rawdata);
            tif->tif_rawdata = NULL;
            tif->tif_rawcp = NULL;
            tif->tif_rawcc = 0;
            tif->tif_rawdatasize = 0;
            tif->tif_rawdataoff = 0;
            tif->tif_rawdataloaded = 0;
        }
        /* The encoder was shut down above: if this write fails and the
         * application goes on writing on the handle, the next strip or tile
         * must set it up again, for the directory as it is then (#1227). */
        if (tif->tif_flags & TIFF_BEENWRITING)
        {
            _TIFFRecordStrileLayout(tif);
        }
        tif->tif_flags &=
            ~(TIFF_BEENWRITING | TIFF_BUFFERSETUP | TIFF_CODERSETUP);
    }

    if (TIFFFieldSet(tif, FIELD_COMPRESSION) &&
        (tif->tif_dir.td_compression == COMPRESSION_DEFLATE))
    {
        TIFFWarningExtR(tif, module,
                        "Creating TIFF with legacy Deflate codec identifier, "
                        "COMPRESSION_ADOBE_DEFLATE is more widely supported");
    }
    dirsize = 0;
    while (1)
    {
        /* The first loop only determines "ndir" and uses
         * TIFFLocateDirectoryLink() to set the offset at which the IFD is to
         * be written to the file.
         * The second loop writes IFD entries to the file. */
        ndir = 0;
        if (dir == NULL)
        {
            tif->tif_dir.td_dirdatasize_write = 0;
        }
        if (isimage)
        {
            /*-- Step 1: Process named tags for an image with FIELD bits
             *           associated. --*/
            if (TIFFFieldSet(tif, FIELD_IMAGEDIMENSIONS))
            {
                if (!TIFFWriteDirectoryTagShortLong(tif, &ndir, dir,
                                                    TIFFTAG_IMAGEWIDTH,
                                                    tif->tif_dir.td_imagewidth))
                {
                    goto bad;
                }
                if (!TIFFWriteDirectoryTagShortLong(
                        tif, &ndir, dir, TIFFTAG_IMAGELENGTH,
                        tif->tif_dir.td_imagelength))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_TILEDIMENSIONS))
            {
                if (!TIFFWriteDirectoryTagShortLong(tif, &ndir, dir,
                                                    TIFFTAG_TILEWIDTH,
                                                    tif->tif_dir.td_tilewidth))
                {
                    goto bad;
                }
                if (!TIFFWriteDirectoryTagShortLong(tif, &ndir, dir,
                                                    TIFFTAG_TILELENGTH,
                                                    tif->tif_dir.td_tilelength))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_RESOLUTION))
            {
                if (!TIFFWriteDirectoryTagRational(
                        tif, &ndir, dir, TIFFTAG_XRESOLUTION,
                        (double)tif->tif_dir.td_xresolution))
                {
                    goto bad;
                }
                if (!TIFFWriteDirectoryTagRational(
                        tif, &ndir, dir, TIFFTAG_YRESOLUTION,
                        (double)tif->tif_dir.td_yresolution))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_POSITION))
            {
                if (!TIFFWriteDirectoryTagRational(
                        tif, &ndir, dir, TIFFTAG_XPOSITION,
                        (double)tif->tif_dir.td_xposition))
                {
                    goto bad;
                }
                if (!TIFFWriteDirectoryTagRational(
                        tif, &ndir, dir, TIFFTAG_YPOSITION,
                        (double)tif->tif_dir.td_yposition))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_SUBFILETYPE))
            {
                if (!TIFFWriteDirectoryTagLong(tif, &ndir, dir,
                                               TIFFTAG_SUBFILETYPE,
                                               tif->tif_dir.td_subfiletype))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_BITSPERSAMPLE))
            {
                if (!TIFFWriteDirectoryTagShortPerSample(
                        tif, &ndir, dir, TIFFTAG_BITSPERSAMPLE,
                        tif->tif_dir.td_bitspersample))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_COMPRESSION))
            {
                if (!TIFFWriteDirectoryTagShort(tif, &ndir, dir,
                                                TIFFTAG_COMPRESSION,
                                                tif->tif_dir.td_compression))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_PHOTOMETRIC))
            {
                if (!TIFFWriteDirectoryTagShort(tif, &ndir, dir,
                                                TIFFTAG_PHOTOMETRIC,
                                                tif->tif_dir.td_photometric))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_THRESHHOLDING))
            {
                if (!TIFFWriteDirectoryTagShort(tif, &ndir, dir,
                                                TIFFTAG_THRESHHOLDING,
                                                tif->tif_dir.td_threshholding))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_FILLORDER))
            {
                if (!TIFFWriteDirectoryTagShort(tif, &ndir, dir,
                                                TIFFTAG_FILLORDER,
                                                tif->tif_dir.td_fillorder))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_ORIENTATION))
            {
                if (!TIFFWriteDirectoryTagShort(tif, &ndir, dir,
                                                TIFFTAG_ORIENTATION,
                                                tif->tif_dir.td_orientation))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_SAMPLESPERPIXEL))
            {
                if (!TIFFWriteDirectoryTagShort(
                        tif, &ndir, dir, TIFFTAG_SAMPLESPERPIXEL,
                        tif->tif_dir.td_samplesperpixel))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_ROWSPERSTRIP))
            {
                if (!TIFFWriteDirectoryTagShortLong(
                        tif, &ndir, dir, TIFFTAG_ROWSPERSTRIP,
                        tif->tif_dir.td_rowsperstrip))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_MINSAMPLEVALUE))
            {
                if (!TIFFWriteDirectoryTagShortPerSample(
                        tif, &ndir, dir, TIFFTAG_MINSAMPLEVALUE,
                        tif->tif_dir.td_minsamplevalue))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_MAXSAMPLEVALUE))
            {
                if (!TIFFWriteDirectoryTagShortPerSample(
                        tif, &ndir, dir, TIFFTAG_MAXSAMPLEVALUE,
                        tif->tif_dir.td_maxsamplevalue))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_PLANARCONFIG))
            {
                if (!TIFFWriteDirectoryTagShort(tif, &ndir, dir,
                                                TIFFTAG_PLANARCONFIG,
                                                tif->tif_dir.td_planarconfig))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_RESOLUTIONUNIT))
            {
                if (!TIFFWriteDirectoryTagShort(tif, &ndir, dir,
                                                TIFFTAG_RESOLUTIONUNIT,
                                                tif->tif_dir.td_resolutionunit))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_PAGENUMBER))
            {
                if (!TIFFWriteDirectoryTagShortArray(
                        tif, &ndir, dir, TIFFTAG_PAGENUMBER, 2,
                        &tif->tif_dir.td_pagenumber[0]))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_STRIPBYTECOUNTS))
            {
                /*  Check td_stripbytecount_p for NULL pointer (bug#749) */
                if (tif->tif_dir.td_stripbytecount_p == NULL)
                {
                    TIFFErrorExtR(
                        tif, module,
                        "StripByteCount array is not set, pointer is NULL");
                    goto bad;
                }
                if (!isTiled(tif))
                {
                    if (!TIFFWriteDirectoryTagLongLong8Array(
                            tif, &ndir, dir, TIFFTAG_STRIPBYTECOUNTS,
                            tif->tif_dir.td_nstrips,
                            tif->tif_dir.td_stripbytecount_p))
                    {
                        goto bad;
                    }
                }
                else
                {
                    if (!TIFFWriteDirectoryTagLongLong8Array(
                            tif, &ndir, dir, TIFFTAG_TILEBYTECOUNTS,
                            tif->tif_dir.td_nstrips,
                            tif->tif_dir.td_stripbytecount_p))
                    {
                        goto bad;
                    }
                }
            }
            if (TIFFFieldSet(tif, FIELD_STRIPOFFSETS))
            {
                /*  Check td_stripoffset_p for NULL pointer (bug#749) */
                if (tif->tif_dir.td_stripoffset_p == NULL)
                {
                    TIFFErrorExtR(
                        tif, module,
                        "StripByteOffset array is not set, pointer is NULL");
                    goto bad;
                }
                if (!isTiled(tif))
                {
                    /* td_stripoffset_p might be NULL in an odd OJPEG case. See
                     *  tif_dirread.c around line 3634.
                     * XXX: OJPEG hack.
                     * If a) compression is OJPEG, b) it's not a tiled TIFF,
                     * and c) the number of strips is 1,
                     * then we tolerate the absence of stripoffsets tag,
                     * because, presumably, all required data is in the
                     * JpegInterchangeFormat stream.
                     * We can get here when using tiffset on such a file.
                     * See http://bugzilla.maptools.org/show_bug.cgi?id=2500
                     */
                    if (tif->tif_dir.td_stripoffset_p != NULL &&
                        !TIFFWriteDirectoryTagLongLong8Array(
                            tif, &ndir, dir, TIFFTAG_STRIPOFFSETS,
                            tif->tif_dir.td_nstrips,
                            tif->tif_dir.td_stripoffset_p))
                    {
                        goto bad;
                    }
                }
                else
                {
                    if (!TIFFWriteDirectoryTagLongLong8Array(
                            tif, &ndir, dir, TIFFTAG_TILEOFFSETS,
                            tif->tif_dir.td_nstrips,
                            tif->tif_dir.td_stripoffset_p))
                    {
                        goto bad;
                    }
                }
            }
            if (TIFFFieldSet(tif, FIELD_COLORMAP))
            {
                if (!TIFFWriteDirectoryTagColormap(tif, &ndir, dir))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_EXTRASAMPLES))
            {
                if (tif->tif_dir.td_extrasamples)
                {
                    uint16_t na;
                    uint16_t *nb;
                    TIFFGetFieldDefaulted(tif, TIFFTAG_EXTRASAMPLES, &na, &nb);
                    if (!TIFFWriteDirectoryTagShortArray(
                            tif, &ndir, dir, TIFFTAG_EXTRASAMPLES, na, nb))
                    {
                        goto bad;
                    }
                }
            }
            if (TIFFFieldSet(tif, FIELD_SAMPLEFORMAT))
            {
                if (!TIFFWriteDirectoryTagShortPerSample(
                        tif, &ndir, dir, TIFFTAG_SAMPLEFORMAT,
                        tif->tif_dir.td_sampleformat))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_SMINSAMPLEVALUE))
            {
                if (!TIFFWriteDirectoryTagSampleformatArray(
                        tif, &ndir, dir, TIFFTAG_SMINSAMPLEVALUE,
                        tif->tif_dir.td_samplesperpixel,
                        tif->tif_dir.td_sminsamplevalue))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_SMAXSAMPLEVALUE))
            {
                if (!TIFFWriteDirectoryTagSampleformatArray(
                        tif, &ndir, dir, TIFFTAG_SMAXSAMPLEVALUE,
                        tif->tif_dir.td_samplesperpixel,
                        tif->tif_dir.td_smaxsamplevalue))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_IMAGEDEPTH))
            {
                if (!TIFFWriteDirectoryTagLong(tif, &ndir, dir,
                                               TIFFTAG_IMAGEDEPTH,
                                               tif->tif_dir.td_imagedepth))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_TILEDEPTH))
            {
                if (!TIFFWriteDirectoryTagLong(tif, &ndir, dir,
                                               TIFFTAG_TILEDEPTH,
                                               tif->tif_dir.td_tiledepth))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_HALFTONEHINTS))
            {
                if (!TIFFWriteDirectoryTagShortArray(
                        tif, &ndir, dir, TIFFTAG_HALFTONEHINTS, 2,
                        &tif->tif_dir.td_halftonehints[0]))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_YCBCRSUBSAMPLING))
            {
                if (!TIFFWriteDirectoryTagShortArray(
                        tif, &ndir, dir, TIFFTAG_YCBCRSUBSAMPLING, 2,
                        &tif->tif_dir.td_ycbcrsubsampling[0]))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_YCBCRPOSITIONING))
            {
                if (!TIFFWriteDirectoryTagShort(
                        tif, &ndir, dir, TIFFTAG_YCBCRPOSITIONING,
                        tif->tif_dir.td_ycbcrpositioning))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_REFBLACKWHITE))
            {
                if (!TIFFWriteDirectoryTagRationalArray(
                        tif, &ndir, dir, TIFFTAG_REFERENCEBLACKWHITE, 6,
                        tif->tif_dir.td_refblackwhite))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_TRANSFERFUNCTION))
            {
                if (!TIFFWriteDirectoryTagTransferfunction(tif, &ndir, dir))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_INKNAMES))
            {
                if (!TIFFWriteDirectoryTagAscii(
                        tif, &ndir, dir, TIFFTAG_INKNAMES,
                        (uint32_t)tif->tif_dir.td_inknameslen,
                        tif->tif_dir.td_inknames))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_NUMBEROFINKS))
            {
                if (!TIFFWriteDirectoryTagShort(tif, &ndir, dir,
                                                TIFFTAG_NUMBEROFINKS,
                                                tif->tif_dir.td_numberofinks))
                {
                    goto bad;
                }
            }
            if (TIFFFieldSet(tif, FIELD_SUBIFD))
            {
                if (!TIFFWriteDirectoryTagSubifd(tif, &ndir, dir, &subifdoff))
                {
                    goto bad;
                }
            }
            /*-- Step 2: Process named tags for an image with FIELD bits
                         added by a codec.
                         Attention: There is only code for some field_types,
                         which are actually used by current codecs. --*/
            {
                uint32_t n;
                for (n = 0; n < tif->tif_nfields; n++)
                {
                    const TIFFField *o;
                    o = tif->tif_fields[n];
                    if ((o->field_bit >= FIELD_CODEC) &&
                        (TIFFFieldSet(tif, o->field_bit)))
                    {
                        /* The field table keeps the tags of a codec that was
                         * previously set on this directory, and codecs share
                         * the field bits from FIELD_CODEC on. Such a tag looks
                         * set, but TIFFGetField() fails and leaves its
                         * arguments uninitialized: skip it. */
                        switch (o->set_get_field_type)
                        {
                            case TIFF_SETGET_ASCII:
                            {
                                uint32_t pa;
                                char *pb;
                                assert(o->field_type == TIFF_ASCII);
                                assert(o->field_readcount == TIFF_VARIABLE);
                                assert(o->field_passcount == 0);
                                if (!TIFFGetField(tif, o->field_tag, &pb))
                                {
                                    break;
                                }
                                pa = (uint32_t)(strlen(pb) + 1);
                                if (!TIFFWriteDirectoryTagAscii(
                                        tif, &ndir, dir, (uint16_t)o->field_tag,
                                        pa, pb))
                                {
                                    goto bad;
                                }
                            }
                            break;
                            case TIFF_SETGET_UINT16:
                            {
                                uint16_t p;
                                assert(o->field_type == TIFF_SHORT);
                                assert(o->field_readcount == 1);
                                assert(o->field_passcount == 0);
                                if (!TIFFGetField(tif, o->field_tag, &p))
                                {
                                    break;
                                }
                                if (!TIFFWriteDirectoryTagShort(
                                        tif, &ndir, dir, (uint16_t)o->field_tag,
                                        p))
                                {
                                    goto bad;
                                }
                            }
                            break;
                            case TIFF_SETGET_UINT32:
                            {
                                uint32_t p;
                                assert(o->field_type == TIFF_LONG);
                                assert(o->field_readcount == 1);
                                assert(o->field_passcount == 0);
                                if (!TIFFGetField(tif, o->field_tag, &p))
                                {
                                    break;
                                }
                                if (!TIFFWriteDirectoryTagLong(
                                        tif, &ndir, dir, (uint16_t)o->field_tag,
                                        p))
                                {
                                    goto bad;
                                }
                            }
                            break;
                            case TIFF_SETGET_C32_UINT8:
                            {
                                uint32_t pa;
                                void *pb;
                                assert(o->field_type == TIFF_UNDEFINED);
                                assert(o->field_readcount == TIFF_VARIABLE2);
                                assert(o->field_passcount == 1);
                                if (!TIFFGetField(tif, o->field_tag, &pa, &pb))
                                {
                                    break;
                                }
                                if (!TIFFWriteDirectoryTagUndefinedArray(
                                        tif, &ndir, dir, (uint16_t)o->field_tag,
                                        pa, (uint8_t *)pb))
                                {
                                    goto bad;
                                }
                            }
                            break;
                            case TIFF_SETGET_UNDEFINED:
                            case TIFF_SETGET_SINT8:
                            case TIFF_SETGET_SINT16:
                            case TIFF_SETGET_SINT32:
                            case TIFF_SETGET_UINT64:
                            case TIFF_SETGET_SINT64:
                            case TIFF_SETGET_FLOAT:
                            case TIFF_SETGET_DOUBLE:
                            case TIFF_SETGET_IFD8:
                            case TIFF_SETGET_INT:
                            case TIFF_SETGET_UINT16_PAIR:
                            case TIFF_SETGET_C0_ASCII:
                            case TIFF_SETGET_C0_UINT8:
                            case TIFF_SETGET_C0_SINT8:
                            case TIFF_SETGET_C0_UINT16:
                            case TIFF_SETGET_C0_SINT16:
                            case TIFF_SETGET_C0_UINT32:
                            case TIFF_SETGET_C0_SINT32:
                            case TIFF_SETGET_C0_UINT64:
                            case TIFF_SETGET_C0_SINT64:
                            case TIFF_SETGET_C0_FLOAT:
                            case TIFF_SETGET_C0_DOUBLE:
                            case TIFF_SETGET_C0_IFD8:
                            case TIFF_SETGET_C16_ASCII:
                            case TIFF_SETGET_C16_UINT8:
                            case TIFF_SETGET_C16_SINT8:
                            case TIFF_SETGET_C16_UINT16:
                            case TIFF_SETGET_C16_SINT16:
                            case TIFF_SETGET_C16_UINT32:
                            case TIFF_SETGET_C16_SINT32:
                            case TIFF_SETGET_C16_UINT64:
                            case TIFF_SETGET_C16_SINT64:
                            case TIFF_SETGET_C16_FLOAT:
                            case TIFF_SETGET_C16_DOUBLE:
                            case TIFF_SETGET_C16_IFD8:
                            case TIFF_SETGET_C32_ASCII:
                            case TIFF_SETGET_C32_SINT8:
                            case TIFF_SETGET_C32_UINT16:
                            case TIFF_SETGET_C32_SINT16:
                            case TIFF_SETGET_C32_UINT32:
                            case TIFF_SETGET_C32_SINT32:
                            case TIFF_SETGET_C32_UINT64:
                            case TIFF_SETGET_C32_SINT64:
                            case TIFF_SETGET_C32_FLOAT:
                            case TIFF_SETGET_C32_DOUBLE:
                            case TIFF_SETGET_C32_IFD8:
                            case TIFF_SETGET_UINT8:
                            case TIFF_SETGET_OTHER:
                            default:
                                TIFFErrorExtR(
                                    tif, module,
                                    "Cannot write tag %" PRIu32 " (%s)",
                                    TIFFFieldTag(o),
                                    o->field_name ? o->field_name : "unknown");
                                goto bad;
                        }
                    }
                }
            }
        }
        /*-- Step 3: Process custom tags without FIELD bit for an image
         *           or for custom IFDs (e.g. EXIF) with !isimage. --*/
        for (m = 0; m < (uint32_t)(tif->tif_dir.td_customValueCount); m++)
        {
            uint16_t tag =
                (uint16_t)tif->tif_dir.td_customValues[m].info->field_tag;
            uint32_t count = (uint32_t)tif->tif_dir.td_customValues[m].count;
            switch (tif->tif_dir.td_customValues[m].info->field_type)
            {
                case TIFF_ASCII:
                    if (!TIFFWriteDirectoryTagAscii(
                            tif, &ndir, dir, tag, count,
                            (char *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_UNDEFINED:
                    if (!TIFFWriteDirectoryTagUndefinedArray(
                            tif, &ndir, dir, tag, count,
                            (uint8_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_BYTE:
                    if (!TIFFWriteDirectoryTagByteArray(
                            tif, &ndir, dir, tag, count,
                            (uint8_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_SBYTE:
                    if (!TIFFWriteDirectoryTagSbyteArray(
                            tif, &ndir, dir, tag, count,
                            (int8_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_SHORT:
                    if (!TIFFWriteDirectoryTagShortArray(
                            tif, &ndir, dir, tag, count,
                            (uint16_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_SSHORT:
                    if (!TIFFWriteDirectoryTagSshortArray(
                            tif, &ndir, dir, tag, count,
                            (int16_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_LONG:
                    if (!TIFFWriteDirectoryTagLongArray(
                            tif, &ndir, dir, tag, count,
                            (uint32_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_SLONG:
                    if (!TIFFWriteDirectoryTagSlongArray(
                            tif, &ndir, dir, tag, count,
                            (int32_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_LONG8:
                    if (!TIFFWriteDirectoryTagLong8Array(
                            tif, &ndir, dir, tag, count,
                            (uint64_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_SLONG8:
                    if (!TIFFWriteDirectoryTagSlong8Array(
                            tif, &ndir, dir, tag, count,
                            (int64_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_RATIONAL:
                {
                    /*-- Rational2Double: For Rationals evaluate
                     * "set_get_field_type" to determine internal storage size.
                     */
                    int tv_size;
                    tv_size = TIFFFieldSetGetSize(
                        tif->tif_dir.td_customValues[m].info);
                    if (tv_size == 8)
                    {
                        if (!TIFFWriteDirectoryTagRationalDoubleArray(
                                tif, &ndir, dir, tag, count,
                                (double *)tif->tif_dir.td_customValues[m]
                                    .value))
                        {
                            goto bad;
                        }
                    }
                    else
                    {
                        /*-- default should be tv_size == 4 */
                        if (!TIFFWriteDirectoryTagRationalArray(
                                tif, &ndir, dir, tag, count,
                                (float *)tif->tif_dir.td_customValues[m].value))
                        {
                            goto bad;
                        }
                        /*-- ToDo: After Testing, this should be removed and
                         * tv_size==4 should be set as default. */
                        if (tv_size != 4)
                        {
                            TIFFErrorExtR(
                                tif, module,
                                "Rational2Double: .set_get_field_type is "
                                "not 4 but %d",
                                tv_size);
                        }
                    }
                }
                break;
                case TIFF_SRATIONAL:
                {
                    /*-- Rational2Double: For Rationals evaluate
                     * "set_get_field_type" to determine internal storage size.
                     */
                    int tv_size;
                    tv_size = TIFFFieldSetGetSize(
                        tif->tif_dir.td_customValues[m].info);
                    if (tv_size == 8)
                    {
                        if (!TIFFWriteDirectoryTagSrationalDoubleArray(
                                tif, &ndir, dir, tag, count,
                                (double *)tif->tif_dir.td_customValues[m]
                                    .value))
                        {
                            goto bad;
                        }
                    }
                    else
                    {
                        /*-- default should be tv_size == 4 */
                        if (!TIFFWriteDirectoryTagSrationalArray(
                                tif, &ndir, dir, tag, count,
                                (float *)tif->tif_dir.td_customValues[m].value))
                        {
                            goto bad;
                        }
                        /*-- ToDo: After Testing, this should be removed and
                         * tv_size==4 should be set as default. */
                        if (tv_size != 4)
                        {
                            TIFFErrorExtR(
                                tif, module,
                                "Rational2Double: .set_get_field_type is "
                                "not 4 but %d",
                                tv_size);
                        }
                    }
                }
                break;
                case TIFF_FLOAT:
                    if (!TIFFWriteDirectoryTagFloatArray(
                            tif, &ndir, dir, tag, count,
                            (float *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_DOUBLE:
                    if (!TIFFWriteDirectoryTagDoubleArray(
                            tif, &ndir, dir, tag, count,
                            (double *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_IFD:
                    if (count > 0 &&
                        TIFFFieldSetGetSize(
                            tif->tif_dir.td_customValues[m].info) == 8)
                    {
                        /* Merged and anonymous TIFF_IFD fields store 64-bit
                         * values.  Write them as IFD when they all fit, else
                         * as IFD8, which only BigTIFF allows. */
                        uint64_t *v64 =
                            (uint64_t *)tif->tif_dir.td_customValues[m].value;
                        uint32_t *v32;
                        uint32_t i;
                        int ok;
                        for (i = 0; i < count; i++)
                        {
                            if (v64[i] > 0xFFFFFFFFU)
                            {
                                break;
                            }
                        }
                        if (i < count)
                        {
                            if (!(tif->tif_flags & TIFF_BIGTIFF))
                            {
                                TIFFErrorExtR(tif, module,
                                              "Cannot write IFD value %" PRIu64
                                              " of tag %" PRIu16
                                              " in ClassicTIFF",
                                              v64[i], tag);
                                goto bad;
                            }
                            if (!TIFFWriteDirectoryTagIfdIfd8Array(
                                    tif, &ndir, dir, tag, count, v64))
                            {
                                goto bad;
                            }
                            break;
                        }
                        /* Convert to a copy, which the writer may swab. */
                        v32 = (uint32_t *)_TIFFCheckMalloc(
                            tif, count, sizeof(uint32_t), module);
                        if (v32 == NULL)
                        {
                            goto bad;
                        }
                        for (i = 0; i < count; i++)
                        {
                            v32[i] = (uint32_t)v64[i];
                        }
                        ok = TIFFWriteDirectoryTagIfdArray(tif, &ndir, dir, tag,
                                                           count, v32);
                        _TIFFfreeExt(tif, v32);
                        if (!ok)
                        {
                            goto bad;
                        }
                    }
                    else if (!TIFFWriteDirectoryTagIfdArray(
                                 tif, &ndir, dir, tag, count,
                                 (uint32_t *)tif->tif_dir.td_customValues[m]
                                     .value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_IFD8:
                    if (!TIFFWriteDirectoryTagIfdIfd8Array(
                            tif, &ndir, dir, tag, count,
                            (uint64_t *)tif->tif_dir.td_customValues[m].value))
                    {
                        goto bad;
                    }
                    break;
                case TIFF_NOTYPE:
                default:
                    TIFFErrorExtR(tif, module,
                                  "Cannot write custom field with tag %" PRIu32
                                  ": unhandled field type %u",
                                  (uint32_t)tif->tif_dir.td_customValues[m]
                                      .info->field_tag,
                                  (unsigned)tif->tif_dir.td_customValues[m]
                                      .info->field_type);
                    goto bad;
            }
        }
        /* "break" if IFD has been written above in second pass.*/
        if (dir != NULL)
        {
            break;
        }

        /* Evaluate IFD data size: Finally, add the size of the IFD tag entries
         * themselves. */
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            tif->tif_dir.td_dirdatasize_write += 2 + ndir * 12 + 4;
        }
        else
        {
            tif->tif_dir.td_dirdatasize_write += 8 + ndir * 20 + 8;
        }

        /* An IFD must have at least one entry.  Without this check the
         * zero-size allocation below would fail and be reported as being
         * out of memory. */
        if (ndir == 0)
        {
            TIFFErrorExtR(tif, module,
                          "Cannot write a directory with no entries");
            goto bad;
        }

        /* Setup a new directory within first pass. */
        dir = (TIFFDirEntry *)_TIFFCheckMalloc(tif, ndir, sizeof(TIFFDirEntry),
                                               module);
        if (dir == NULL)
        {
            TIFFErrorExtR(tif, module, "Out of memory");
            goto bad;
        }
        if (isimage)
        {
            /* Check, weather the IFD to be written is new or an already written
             * IFD can be overwritten or needs to be re-written to a different
             * location in the file because the IFD is extended with additional
             * tags or the IFD data size is increased.
             * - tif_diroff == 0, if a new directory has to be linked.
             * - tif_diroff != 0, IFD has been re-read from file and will be
             *   overwritten or re-written.
             */
            if (tif->tif_diroff == 0)
            {
                /* Only find the place for the link: it is written after the
                 * directory, so that a failure in between leaves no link to
                 * an incomplete directory (#1258). */
                tolink = TRUE;
                if (!TIFFLocateDirectoryLink(tif, &linkoff, &linkndir))
                {
                    goto bad;
                }
            }
            else if (tif->tif_dir.td_dirdatasize_write >
                     tif->tif_dir.td_dirdatasize_read)
            {
                if (dir != NULL)
                {
                    _TIFFfreeExt(tif, dir);
                    dir = NULL;
                }
                if (!TIFFRewriteDirectorySec(tif, isimage, imagedone, pdiroff))
                {
                    goto bad;
                }
                return (1);
            }
        }
        else
        {
            /* For !isimage, which means custom-IFD like EXIFIFD or
             * checkpointing an IFD, determine whether to overwrite or append at
             * the end of the file.
             */
            if (!((tif->tif_dir.td_dirdatasize_read > 0) &&
                  (tif->tif_dir.td_dirdatasize_write <=
                   tif->tif_dir.td_dirdatasize_read)))
            {
                /* Append at end of file and increment to an even offset. */
                const toff_t end_offset = TIFFSeekFile(tif, 0, SEEK_END);
                if (end_offset == (toff_t)-1)
                {
                    TIFFErrorExtR(tif, module,
                                  "Error seeking to end of file before "
                                  "writing custom directory");
                    goto bad;
                }
                tif->tif_diroff = (end_offset + 1) & (~((toff_t)1));
            }
        }
        /* Return IFD offset */
        if (pdiroff != NULL)
        {
            *pdiroff = tif->tif_diroff;
        }
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            dirsize = 2 + ndir * 12 + 4;
        }
        else
        {
            dirsize = 8 + ndir * 20 + 8;
        }
        /* Append IFD data stright after the IFD tag entries.
         * Data that does not fit into an IFD tag entry is written to the file
         * in the second pass of the while loop. That offset is stored in "dir".
         */
        tif->tif_dataoff = tif->tif_diroff + dirsize;
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            tif->tif_dataoff = (uint32_t)tif->tif_dataoff;
        }
        if ((tif->tif_dataoff < tif->tif_diroff) ||
            (tif->tif_dataoff < (uint64_t)dirsize))
        {
            TIFFErrorExtR(tif, module, "Maximum TIFF file size exceeded");
            goto bad;
        }
        if (tif->tif_dataoff & 1)
        {
            tif->tif_dataoff++;
        }
    } /* while() */
    if (isimage)
    {
        /* For SubIFDs remember offset of SubIFD tag within main IFD.
         * However, might be already done in TIFFWriteDirectoryTagSubifd() if
         * there are more than one SubIFD. */
        if (TIFFFieldSet(tif, FIELD_SUBIFD) && tif->tif_dir.td_nsubifd > 0 &&
            subifdoff == 0)
        {
            uint32_t na;
            TIFFDirEntry *nb;
            for (na = 0, nb = dir;; na++, nb++)
            {
                if (na == ndir)
                {
                    TIFFErrorExtR(tif, module, "Cannot find SubIFD tag");
                    goto bad;
                }
                if (nb->tdir_tag == TIFFTAG_SUBIFD)
                {
                    break;
                }
            }
            if (!(tif->tif_flags & TIFF_BIGTIFF))
            {
                subifdoff = tif->tif_diroff + 2 + (uint64_t)na * 12 + 8;
            }
            else
            {
                subifdoff = tif->tif_diroff + 8 + (uint64_t)na * 20 + 12;
            }
        }
    }
    /* Copy/swab IFD entries from "dir" into "dirmem",
     * which is then written to file. */
    dirmem = _TIFFmallocExt(tif, dirsize);
    if (dirmem == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        goto bad;
    }
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        /* Entries are packed: the 4-byte fields are not 4-byte aligned in
         * dirmem, so values are swapped in locals and then copied. */
        uint8_t *n;
        uint16_t sTmp;
        uint32_t nTmp;
        TIFFDirEntry *o;
        n = (uint8_t *)dirmem;
        sTmp = (uint16_t)ndir;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabShort(&sTmp);
        }
        _TIFFmemcpy(n, &sTmp, 2);
        n += 2;
        o = dir;
        for (m = 0; m < ndir; m++)
        {
            sTmp = o->tdir_tag;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&sTmp);
            }
            _TIFFmemcpy(n, &sTmp, 2);
            n += 2;
            sTmp = o->tdir_type;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&sTmp);
            }
            _TIFFmemcpy(n, &sTmp, 2);
            n += 2;
            nTmp = (uint32_t)o->tdir_count;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&nTmp);
            }
            _TIFFmemcpy(n, &nTmp, 4);
            n += 4;
            /* This is correct. The data has been */
            /* swabbed previously in TIFFWriteDirectoryTagData */
            _TIFFmemcpy(n, &o->tdir_offset, 4);
            n += 4;
            o++;
        }
        nTmp = (uint32_t)tif->tif_nextdiroff;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&nTmp);
        }
        _TIFFmemcpy(n, &nTmp, 4);
    }
    else
    {
        /* Entries are packed: the 8-byte fields are not 8-byte aligned in
         * dirmem, so values are swapped in locals and then copied. */
        uint8_t *n;
        uint16_t sTmp;
        uint64_t nTmp;
        TIFFDirEntry *o;
        n = (uint8_t *)dirmem;
        nTmp = ndir;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&nTmp);
        }
        _TIFFmemcpy(n, &nTmp, 8);
        n += 8;
        o = dir;
        for (m = 0; m < ndir; m++)
        {
            sTmp = o->tdir_tag;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&sTmp);
            }
            _TIFFmemcpy(n, &sTmp, 2);
            n += 2;
            sTmp = o->tdir_type;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&sTmp);
            }
            _TIFFmemcpy(n, &sTmp, 2);
            n += 2;
            nTmp = o->tdir_count;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&nTmp);
            }
            _TIFFmemcpy(n, &nTmp, 8);
            n += 8;
            _TIFFmemcpy(n, &o->tdir_offset, 8);
            n += 8;
            o++;
        }
        nTmp = tif->tif_nextdiroff;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&nTmp);
        }
        _TIFFmemcpy(n, &nTmp, 8);
    }
    _TIFFfreeExt(tif, dir);
    dir = NULL;
    if (!SeekOK(tif, tif->tif_diroff))
    {
        TIFFErrorExtR(tif, module,
                      "IO error writing directory at seek to offset");
        goto bad;
    }
    if (!WriteOK(tif, dirmem, (tmsize_t)dirsize))
    {
        TIFFErrorExtR(tif, module, "IO error writing directory");
        goto bad;
    }
    _TIFFfreeExt(tif, dirmem);
    dirmem = NULL;

    /* The directory is complete in the file: link it. */
    if (tolink)
    {
        if (!TIFFLinkDirectory(tif, linkoff, linkndir))
        {
            goto bad;
        }
        tolink = FALSE;
        /* Leave the file position at the end of the file, where writing the
         * directory left it: a client that goes on using its stream may rely
         * on that.  The directory is complete, so a failure here is reported
         * but is not a failure to write it. */
        if (TIFFSeekFile(tif, 0, SEEK_END) == (toff_t)-1)
        {
            TIFFErrorExtR(tif, module,
                          "Error seeking to end of file after linking "
                          "directory");
        }
    }

    /*
     * Total hack: if this directory includes a SubIFD
     * tag then force the next <n> directories to be
     * written as ``sub directories'' of this one.  This
     * is used to write things like thumbnails and
     * image masks that one wants to keep out of the
     * normal directory linkage access mechanism.
     */
    if (isimage && TIFFFieldSet(tif, FIELD_SUBIFD) &&
        tif->tif_dir.td_nsubifd > 0)
    {
        tif->tif_flags |= TIFF_INSUBIFD;
        tif->tif_nsubifd = tif->tif_dir.td_nsubifd;
        tif->tif_subifdoff = subifdoff;
    }

    if (isimage)
    {
        /* The tags in the file now describe the strips or tiles. */
        tif->tif_dir.td_dirwritefailed = 0;
    }

    /* Increment tif_curdir if IFD wasn't already written to file and no error
     * occurred during IFD writing above. */
    if (isimage && !tif->tif_dir.td_iswrittentofile)
    {
        if (!((tif->tif_flags & TIFF_INSUBIFD) &&
              !(TIFFFieldSet(tif, FIELD_SUBIFD))))
        {
            /*-- Normal main-IFD case --*/
            if (tif->tif_curdircount != TIFF_NON_EXISTENT_DIR_NUMBER)
            {
                tif->tif_curdir = tif->tif_curdircount;
            }
            else
            {
                /*ToDo SU: NEW_IFD_CURDIR_INCREMENTING:  Delete this
                 * unexpected case after some testing time. */
                /* Attention: tif->tif_curdircount is already set within
                 * TIFFNumberOfDirectories() */
                tif->tif_curdircount = TIFFNumberOfDirectories(tif);
                tif->tif_curdir = tif->tif_curdircount;
                TIFFErrorExtR(
                    tif, module,
                    "tif_curdircount is TIFF_NON_EXISTENT_DIR_NUMBER, "
                    "not expected !! Line %d",
                    __LINE__);
                goto bad;
            }
        }
        else
        {
            /*-- SubIFD case -- */
            /* tif_curdir is always set to 0 for all SubIFDs. */
            tif->tif_curdir = 0;
        }
    }
    /* Increment tif_curdircount only if main-IFD of an image was not already
     * present on file. */
    /* Check in combination with (... && !(TIFFFieldSet(tif, FIELD_SUBIFD)))
     * is necessary here because TIFF_INSUBIFD was already set above for the
     * next SubIFD when this main-IFD (with FIELD_SUBIFD) is currently being
     * written. */
    if (isimage && !tif->tif_dir.td_iswrittentofile &&
        !((tif->tif_flags & TIFF_INSUBIFD) &&
          !(TIFFFieldSet(tif, FIELD_SUBIFD))))
    {
        tif->tif_curdircount++;
    }

    tif->tif_dir.td_iswrittentofile = TRUE;

    /* Reset SubIFD writing stage after last SubIFD has been written. */
    if (imagedone && (tif->tif_flags & TIFF_INSUBIFD) && tif->tif_nsubifd == 0)
    {
        tif->tif_flags &= ~TIFF_INSUBIFD;
    }

    /* Add or update this directory to the IFD list. */
    if (!_TIFFCheckDirNumberAndOffset(tif, tif->tif_curdir, tif->tif_diroff))
    {
        TIFFErrorExtR(tif, module,
                      "Starting directory %u at offset 0x%" PRIx64 " (%" PRIu64
                      ") might cause an IFD loop",
                      tif->tif_curdir, tif->tif_diroff, tif->tif_diroff);
    }

    if (imagedone)
    {
        TIFFFreeDirectory(tif);
        tif->tif_flags &= ~TIFF_DIRTYDIRECT;
        tif->tif_flags &= ~TIFF_DIRTYSTRIP;
        /* Reset directory-related state for subsequent directories. */
        TIFFCreateDirectory(tif);
    }
    else
    {
        /* IFD is only checkpointed to file (or a custom IFD like EXIF is
         * written), thus set IFD data size written to file. */
        tif->tif_dir.td_dirdatasize_read = tif->tif_dir.td_dirdatasize_write;
    }
    return (1);
bad:
    if (tolink)
    {
        /* Nothing in the file refers to the directory: it can be written
         * again as a new one, or abandoned with TIFFCreateDirectory(). */
        tif->tif_diroff = 0;
    }
    if (dir != NULL)
    {
        _TIFFfreeExt(tif, dir);
    }
    if (dirmem != NULL)
    {
        _TIFFfreeExt(tif, dirmem);
    }
    /* The PixarLog and SGILog codecs changed these to describe the data in the
     * file.  The application still passes samples of its own type if it goes
     * on writing, and the sizes of rows, strips and tiles depend on them.  A
     * repeated call closes the encoder, and so changes them, again. */
    tif->tif_dir.td_bitspersample = bitspersample;
    tif->tif_dir.td_sampleformat = sampleformat;
    tif->tif_dir.td_samplesperpixel = samplesperpixel;
    /* The file position is no longer at the end of a strip or tile that was
     * being written.  If the application goes on with it, move it to the end
     * of the file first, as after TIFFCheckpointDirectory(). */
    if (tif->tif_curoff != 0)
    {
        TIFFSetWriteOffset(tif, TIFFSeekFile(tif, 0, SEEK_END));
    }
    return (0);
}

/**
 * @brief Clamp and convert a double to int8.
 * @ingroup libtiff_private_ifd_writing
 *
 * Clamps infinities/out-of-range values to target bounds, then truncates
 * finite in-range values toward zero. NaN maps to the signed minimum. No
 * allocation, diagnostic, handle state, or ownership effects.
 *
 * @param[in] val Input double, including infinities or NaN.
 * @return Bounded target integer; NaN uses the documented endpoint.
 */
static int8_t TIFFClampDoubleToInt8(double val)
{
    if (val > 127)
    {
        return 127;
    }
    if (val < -128 || isnan(val))
    {
        return -128;
    }
    return (int8_t)val;
}

/**
 * @brief Clamp and convert a double to int16.
 * @ingroup libtiff_private_ifd_writing
 *
 * Clamps infinities/out-of-range values to target bounds, then truncates
 * finite in-range values toward zero. NaN maps to the signed minimum. No
 * allocation, diagnostic, handle state, or ownership effects.
 *
 * @param[in] val Input double, including infinities or NaN.
 * @return Bounded target integer; NaN uses the documented endpoint.
 */
static int16_t TIFFClampDoubleToInt16(double val)
{
    if (val > 32767)
    {
        return 32767;
    }
    if (val < -32768 || isnan(val))
    {
        return -32768;
    }
    return (int16_t)val;
}

/**
 * @brief Clamp and convert a double to int32.
 * @ingroup libtiff_private_ifd_writing
 *
 * Clamps infinities/out-of-range values to target bounds, then truncates
 * finite in-range values toward zero. NaN maps to the signed minimum. No
 * allocation, diagnostic, handle state, or ownership effects.
 *
 * @param[in] val Input double, including infinities or NaN.
 * @return Bounded target integer; NaN uses the documented endpoint.
 */
static int32_t TIFFClampDoubleToInt32(double val)
{
    if (val > 0x7FFFFFFF)
    {
        return 0x7FFFFFFF;
    }
    if (val < -0x7FFFFFFF - 1 || isnan(val))
    {
        return -0x7FFFFFFF - 1;
    }
    return (int32_t)val;
}

/**
 * @brief Clamp and convert a double to uint8.
 * @ingroup libtiff_private_ifd_writing
 *
 * Clamps infinities/out-of-range values to target bounds, then truncates
 * finite in-range values toward zero. NaN maps to the unsigned maximum. No
 * allocation, diagnostic, handle state, or ownership effects.
 *
 * @param[in] val Input double, including infinities or NaN.
 * @return Bounded target integer; NaN uses the documented endpoint.
 */
static uint8_t TIFFClampDoubleToUInt8(double val)
{
    if (val < 0)
    {
        return 0;
    }
    if (val > 255 || isnan(val))
    {
        return 255;
    }
    return (uint8_t)val;
}

/**
 * @brief Clamp and convert a double to uint16.
 * @ingroup libtiff_private_ifd_writing
 *
 * Clamps infinities/out-of-range values to target bounds, then truncates
 * finite in-range values toward zero. NaN maps to the unsigned maximum. No
 * allocation, diagnostic, handle state, or ownership effects.
 *
 * @param[in] val Input double, including infinities or NaN.
 * @return Bounded target integer; NaN uses the documented endpoint.
 */
static uint16_t TIFFClampDoubleToUInt16(double val)
{
    if (val < 0)
    {
        return 0;
    }
    if (val > 65535 || isnan(val))
    {
        return 65535;
    }
    return (uint16_t)val;
}

/**
 * @brief Clamp and convert a double to uint32.
 * @ingroup libtiff_private_ifd_writing
 *
 * Clamps infinities/out-of-range values to target bounds, then truncates
 * finite in-range values toward zero. NaN maps to the unsigned maximum. No
 * allocation, diagnostic, handle state, or ownership effects.
 *
 * @param[in] val Input double, including infinities or NaN.
 * @return Bounded target integer; NaN uses the documented endpoint.
 */
static uint32_t TIFFClampDoubleToUInt32(double val)
{
    if (val < 0)
    {
        return 0;
    }
    if (val > 0xFFFFFFFFU || isnan(val))
    {
        return 0xFFFFFFFFU;
    }
    return (uint32_t)val;
}

/**
 * @brief Clamp a double to the range of int64, keeping it a double.
 * @ingroup libtiff_private_ifd_writing
 *
 * For integer samples wider than 32 bits, whose sample values are written as
 * DOUBLE. Clamps out-of-range values to the int64 bounds as doubles: -2^63,
 * and 2^63, the double that INT64_MAX rounds to. No double lies between
 * INT64_MAX and 2^63, so 2^63 is the only one that bounds INT64_MAX from
 * above; it does not convert to int64. Truncates finite in-range values
 * toward zero, which gives a valid bound for integer samples. NaN maps to the
 * signed minimum. No allocation, diagnostic, handle state, or ownership
 * effects.
 *
 * @param[in] val Input double, including infinities or NaN.
 * @return An integral double in [-2^63, 2^63].
 */
static double TIFFClampDoubleToInt64Range(double val)
{
    if (isnan(val) || val < -9223372036854775808.0)
    {
        return -9223372036854775808.0;
    }
    if (val >= 9223372036854775808.0)
    {
        return 9223372036854775808.0;
    }
    return (double)(int64_t)val;
}

/**
 * @brief Clamp a double to the range of uint64, keeping it a double.
 * @ingroup libtiff_private_ifd_writing
 *
 * For integer samples wider than 32 bits, whose sample values are written as
 * DOUBLE. Clamps out-of-range values to the uint64 bounds as doubles: 0, and
 * 2^64, the double that UINT64_MAX rounds to. No double lies between
 * UINT64_MAX and 2^64, so 2^64 is the only one that bounds UINT64_MAX from
 * above; it does not convert to uint64. Truncates finite in-range values
 * toward zero, which gives a valid bound for integer samples. NaN maps to the
 * unsigned maximum. No allocation, diagnostic, handle state, or ownership
 * effects.
 *
 * @param[in] val Input double, including infinities or NaN.
 * @return An integral double in [0, 2^64].
 */
static double TIFFClampDoubleToUInt64Range(double val)
{
    if (isnan(val) || val >= 18446744073709551616.0)
    {
        return 18446744073709551616.0;
    }
    if (val < 0)
    {
        return 0;
    }
    return (double)(uint64_t)val;
}

/**
 * @brief Account for or emit Sampleformat array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Converts value to the directory's SampleFormat and BitsPerSample in a
 * temporary buffer (allocated in both passes) and writes it as
 * SBYTE/SSHORT/SLONG, BYTE/SHORT/LONG or FLOAT, clamping out-of-range values
 * (NaN becomes the signed minimum or the unsigned maximum). Integer samples
 * wider than 32 bits, which no 32-bit type holds, are clamped in the same way
 * to the int64 or uint64 range as doubles (up to 2^63 or 2^64, the doubles
 * that INT64_MAX and UINT64_MAX round to), truncated, and written as
 * DOUBLE, in classic TIFF and BigTIFF alike. IEEE floating point
 * samples wider than 32 bits are written as DOUBLE directly from value, which
 * the emission pass then byte-swaps in place when TIFF_SWAB is set. Any other
 * SampleFormat returns zero without a diagnostic. Sizing pass (dir NULL): adds
 * any payload too large for the entry to td_dirdatasize_write and increments
 * *ndir. Emission pass: inserts the entry in tag order and writes any
 * out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count double values; modified in place only on
 * the DOUBLE path.
 * @return One on success; zero on allocation failure, an unsupported
 * SampleFormat, or a failure from the type-specific helper.
 */
static int TIFFWriteDirectoryTagSampleformatArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  double *value)
{
    static const char module[] = "TIFFWriteDirectoryTagSampleformatArray";
    void *conv;
    uint32_t i;
    int ok;
    conv = _TIFFCheckMalloc(tif, count, sizeof(double), module);
    if (conv == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }

    switch (tif->tif_dir.td_sampleformat)
    {
        case SAMPLEFORMAT_IEEEFP:
            if (tif->tif_dir.td_bitspersample <= 32)
            {
                for (i = 0; i < count; ++i)
                {
                    ((float *)conv)[i] = _TIFFClampDoubleToFloat(value[i]);
                }
                ok = TIFFWriteDirectoryTagFloatArray(tif, ndir, dir, tag, count,
                                                     (float *)conv);
            }
            else
            {
                ok = TIFFWriteDirectoryTagDoubleArray(tif, ndir, dir, tag,
                                                      count, value);
            }
            break;
        case SAMPLEFORMAT_INT:
            if (tif->tif_dir.td_bitspersample <= 8)
            {
                for (i = 0; i < count; ++i)
                {
                    ((int8_t *)conv)[i] = TIFFClampDoubleToInt8(value[i]);
                }
                ok = TIFFWriteDirectoryTagSbyteArray(tif, ndir, dir, tag, count,
                                                     (int8_t *)conv);
            }
            else if (tif->tif_dir.td_bitspersample <= 16)
            {
                for (i = 0; i < count; ++i)
                {
                    ((int16_t *)conv)[i] = TIFFClampDoubleToInt16(value[i]);
                }
                ok = TIFFWriteDirectoryTagSshortArray(tif, ndir, dir, tag,
                                                      count, (int16_t *)conv);
            }
            else if (tif->tif_dir.td_bitspersample <= 32)
            {
                for (i = 0; i < count; ++i)
                {
                    ((int32_t *)conv)[i] = TIFFClampDoubleToInt32(value[i]);
                }
                ok = TIFFWriteDirectoryTagSlongArray(tif, ndir, dir, tag, count,
                                                     (int32_t *)conv);
            }
            else
            {
                /* Wider integer samples: no 32-bit type holds their values,
                 * and classic TIFF has no 64-bit integer type, so write the
                 * values as DOUBLE, in either format, clamped to the range of
                 * int64.  From conv, which the emission pass may byte-swap in
                 * place. */
                for (i = 0; i < count; ++i)
                {
                    ((double *)conv)[i] = TIFFClampDoubleToInt64Range(value[i]);
                }
                ok = TIFFWriteDirectoryTagDoubleArray(tif, ndir, dir, tag,
                                                      count, (double *)conv);
            }
            break;
        case SAMPLEFORMAT_UINT:
            if (tif->tif_dir.td_bitspersample <= 8)
            {
                for (i = 0; i < count; ++i)
                {
                    ((uint8_t *)conv)[i] = TIFFClampDoubleToUInt8(value[i]);
                }
                ok = TIFFWriteDirectoryTagByteArray(tif, ndir, dir, tag, count,
                                                    (uint8_t *)conv);
            }
            else if (tif->tif_dir.td_bitspersample <= 16)
            {
                for (i = 0; i < count; ++i)
                {
                    ((uint16_t *)conv)[i] = TIFFClampDoubleToUInt16(value[i]);
                }
                ok = TIFFWriteDirectoryTagShortArray(tif, ndir, dir, tag, count,
                                                     (uint16_t *)conv);
            }
            else if (tif->tif_dir.td_bitspersample <= 32)
            {
                for (i = 0; i < count; ++i)
                {
                    ((uint32_t *)conv)[i] = TIFFClampDoubleToUInt32(value[i]);
                }
                ok = TIFFWriteDirectoryTagLongArray(tif, ndir, dir, tag, count,
                                                    (uint32_t *)conv);
            }
            else
            {
                /* As for SAMPLEFORMAT_INT, with the range of uint64. */
                for (i = 0; i < count; ++i)
                {
                    ((double *)conv)[i] =
                        TIFFClampDoubleToUInt64Range(value[i]);
                }
                ok = TIFFWriteDirectoryTagDoubleArray(tif, ndir, dir, tag,
                                                      count, (double *)conv);
            }
            break;
        default:
            ok = 0;
    }

    _TIFFfreeExt(tif, conv);
    return (ok);
}

/**
 * @brief Account for or emit Ascii tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedAscii(). Writes exactly count bytes
 * as ASCII; any NUL terminator must be included in count. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count char values; not modified.
 * @return One on success; zero on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagAscii(TIFF *tif, uint32_t *ndir,
                                      TIFFDirEntry *dir, uint16_t tag,
                                      uint32_t count, char *value)
{
    return (
        TIFFWriteDirectoryTagCheckedAscii(tif, ndir, dir, tag, count, value));
}

/**
 * @brief Account for or emit Undefined array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedUndefinedArray(). Writes count bytes
 * as UNDEFINED without conversion. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). A failed emission can leave
 * dir shifted and payload bytes written without incrementing *ndir; nothing is
 * rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count uint8_t values; not modified.
 * @return One on success; zero on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagUndefinedArray(TIFF *tif, uint32_t *ndir,
                                               TIFFDirEntry *dir, uint16_t tag,
                                               uint32_t count, uint8_t *value)
{
    return (TIFFWriteDirectoryTagCheckedUndefinedArray(tif, ndir, dir, tag,
                                                       count, value));
}

/**
 * @brief Account for or emit Byte array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedByteArray(). Writes count bytes as
 * BYTE without conversion. Sizing pass (dir NULL): adds any payload too large
 * for the entry to td_dirdatasize_write and increments *ndir. Emission pass:
 * inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). A failed emission can leave
 * dir shifted and payload bytes written without incrementing *ndir; nothing is
 * rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count uint8_t values; not modified.
 * @return One on success; zero on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagByteArray(TIFF *tif, uint32_t *ndir,
                                          TIFFDirEntry *dir, uint16_t tag,
                                          uint32_t count, uint8_t *value)
{
    return (TIFFWriteDirectoryTagCheckedByteArray(tif, ndir, dir, tag, count,
                                                  value));
}

/**
 * @brief Account for or emit Sbyte array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedSbyteArray(). Writes count bytes as
 * SBYTE without conversion. Sizing pass (dir NULL): adds any payload too large
 * for the entry to td_dirdatasize_write and increments *ndir. Emission pass:
 * inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). A failed emission can leave
 * dir shifted and payload bytes written without incrementing *ndir; nothing is
 * rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count int8_t values; not modified.
 * @return One on success; zero on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagSbyteArray(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, int8_t *value)
{
    return (TIFFWriteDirectoryTagCheckedSbyteArray(tif, ndir, dir, tag, count,
                                                   value));
}

/**
 * @brief Account for or emit Short tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedShort(). Writes one SHORT. The value
 * always fits inline in the entry, so sizing adds no payload size and emission
 * cannot fail.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] value Value to write.
 * @return Always one.
 */
static int TIFFWriteDirectoryTagShort(TIFF *tif, uint32_t *ndir,
                                      TIFFDirEntry *dir, uint16_t tag,
                                      uint16_t value)
{
    return (TIFFWriteDirectoryTagCheckedShort(tif, ndir, dir, tag, value));
}

/**
 * @brief Account for or emit Short array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedShortArray(). Writes count values as
 * SHORT. Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). When the file byte order differs from the host
 * (TIFF_SWAB), the emission pass byte-swaps value in place and does not restore
 * it. A failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint16_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set.
 * @return One on success; zero if count exceeds UINT32_MAX/2 (reported as an
 * error), or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagShortArray(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, uint16_t *value)
{
    return (TIFFWriteDirectoryTagCheckedShortArray(tif, ndir, dir, tag, count,
                                                   value));
}

/**
 * @brief Account for or emit Short per sample tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes value repeated SamplesPerPixel times as a SHORT array. The sizing pass
 * passes a NULL array to TIFFWriteDirectoryTagCheckedShortArray(), which only
 * uses the count; the emission pass builds a temporary array. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] value Value to write.
 * @return One on success; zero on allocation failure or a size or I/O error
 * during emission.
 */
static int TIFFWriteDirectoryTagShortPerSample(TIFF *tif, uint32_t *ndir,
                                               TIFFDirEntry *dir, uint16_t tag,
                                               uint16_t value)
{
    static const char module[] = "TIFFWriteDirectoryTagShortPerSample";
    uint16_t *m;
    uint16_t *na;
    uint16_t nb;
    int o;
    if (dir == NULL)
    {
        /* only evaluate IFD data size and inc. ndir */
        return (TIFFWriteDirectoryTagCheckedShortArray(
            tif, ndir, dir, tag, tif->tif_dir.td_samplesperpixel, NULL));
    }
    m = (uint16_t *)_TIFFCheckMalloc(tif, tif->tif_dir.td_samplesperpixel,
                                     sizeof(uint16_t), module);
    if (m == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }
    for (na = m, nb = 0; nb < tif->tif_dir.td_samplesperpixel; na++, nb++)
    {
        *na = value;
    }
    o = TIFFWriteDirectoryTagCheckedShortArray(
        tif, ndir, dir, tag, tif->tif_dir.td_samplesperpixel, m);
    _TIFFfreeExt(tif, m);
    return (o);
}

/**
 * @brief Account for or emit Sshort array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedSshortArray(). Writes count values as
 * SSHORT. Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). When the file byte order differs from the host
 * (TIFF_SWAB), the emission pass byte-swaps value in place and does not restore
 * it. A failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count int16_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set.
 * @return One on success; zero if count exceeds UINT32_MAX/2 (reported as an
 * error), or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagSshortArray(TIFF *tif, uint32_t *ndir,
                                            TIFFDirEntry *dir, uint16_t tag,
                                            uint32_t count, int16_t *value)
{
    return (TIFFWriteDirectoryTagCheckedSshortArray(tif, ndir, dir, tag, count,
                                                    value));
}

/**
 * @brief Account for or emit Long tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedLong(). Writes one LONG. The value
 * always fits inline in the entry, so sizing adds no payload size and emission
 * cannot fail.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] value Value to write.
 * @return Always one.
 */
static int TIFFWriteDirectoryTagLong(TIFF *tif, uint32_t *ndir,
                                     TIFFDirEntry *dir, uint16_t tag,
                                     uint32_t value)
{
    return (TIFFWriteDirectoryTagCheckedLong(tif, ndir, dir, tag, value));
}

/**
 * @brief Account for or emit Long array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedLongArray(). Writes count values as
 * LONG. Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). When the file byte order differs from the host
 * (TIFF_SWAB), the emission pass byte-swaps value in place and does not restore
 * it. A failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint32_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set.
 * @return One on success; zero if count exceeds UINT32_MAX/4 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagLongArray(TIFF *tif, uint32_t *ndir,
                                          TIFFDirEntry *dir, uint16_t tag,
                                          uint32_t count, uint32_t *value)
{
    return (TIFFWriteDirectoryTagCheckedLongArray(tif, ndir, dir, tag, count,
                                                  value));
}

/**
 * @brief Account for or emit Slong array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedSlongArray(). Writes count values as
 * SLONG. Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). When the file byte order differs from the host
 * (TIFF_SWAB), the emission pass byte-swaps value in place and does not restore
 * it. A failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count int32_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set.
 * @return One on success; zero if count exceeds UINT32_MAX/4 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagSlongArray(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, int32_t *value)
{
    return (TIFFWriteDirectoryTagCheckedSlongArray(tif, ndir, dir, tag, count,
                                                   value));
}

/************************************************************************/
/*                 TIFFWriteDirectoryTagLong8Array()                    */
/*                                                                      */
/*      Write either Long8 or Long array depending on file type.        */
/************************************************************************/
/**
 * @brief Account for or emit Long8 array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * In BigTIFF, forwards to TIFFWriteDirectoryTagCheckedLong8Array(), which
 * writes LONG8 and byte-swaps value in place when TIFF_SWAB is set. In classic
 * TIFF, copies value to a temporary uint32_t array in both passes, reports an
 * error for any value above 0xFFFFFFFF, and writes the copy as LONG. Sizing
 * pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). A failed emission can leave dir shifted and
 * payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint64_t values; modified in place only
 * in BigTIFF.
 * @return One on success; zero on allocation failure, an out-of-range value in
 * classic TIFF, count too large for the file type (no diagnostic), or a size or
 * I/O error during emission.
 */
static int TIFFWriteDirectoryTagLong8Array(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, uint64_t *value)
{
    static const char module[] = "TIFFWriteDirectoryTagLong8Array";
    uint64_t *ma;
    uint32_t mb;
    uint32_t *p;
    uint32_t *q;
    int o;

    /* We always write Long8 for BigTIFF, no checking needed. */
    if (tif->tif_flags & TIFF_BIGTIFF)
    {
        return (TIFFWriteDirectoryTagCheckedLong8Array(tif, ndir, dir, tag,
                                                       count, value));
    }

    /*
    ** For classic tiff we want to verify everything is in range for long
    ** and convert to long format.
    */
    p = (uint32_t *)_TIFFCheckMalloc(tif, count, sizeof(uint32_t), module);
    if (p == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }

    for (q = p, ma = value, mb = 0; mb < count; ma++, mb++, q++)
    {
        if (*ma > 0xFFFFFFFF)
        {
            TIFFErrorExtR(tif, module,
                          "Attempt to write unsigned long value %" PRIu64
                          " larger than 0xFFFFFFFF for tag %d in Classic TIFF "
                          "file. TIFF file writing aborted",
                          *ma, tag);
            _TIFFfreeExt(tif, p);
            return (0);
        }
        *q = (uint32_t)(*ma);
    }

    o = TIFFWriteDirectoryTagCheckedLongArray(tif, ndir, dir, tag, count, p);
    _TIFFfreeExt(tif, p);

    return (o);
}

/************************************************************************/
/*                 TIFFWriteDirectoryTagSlong8Array()                   */
/*                                                                      */
/*      Write either SLong8 or SLong array depending on file type.      */
/************************************************************************/
/**
 * @brief Account for or emit Slong8 array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * In BigTIFF, forwards to TIFFWriteDirectoryTagCheckedSlong8Array(), which
 * writes SLONG8 and byte-swaps value in place when TIFF_SWAB is set. In classic
 * TIFF, copies value to a temporary int32_t array in both passes, reports an
 * error for any value outside the int32_t range, and writes the copy as SLONG.
 * Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). A failed emission can leave dir shifted and
 * payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count int64_t values; modified in place only in
 * BigTIFF.
 * @return One on success; zero on allocation failure, an out-of-range value in
 * classic TIFF, count too large for the file type (no diagnostic), or a size or
 * I/O error during emission.
 */
static int TIFFWriteDirectoryTagSlong8Array(TIFF *tif, uint32_t *ndir,
                                            TIFFDirEntry *dir, uint16_t tag,
                                            uint32_t count, int64_t *value)
{
    static const char module[] = "TIFFWriteDirectoryTagSlong8Array";
    int64_t *ma;
    uint32_t mb;
    int32_t *p;
    int32_t *q;
    int o;

    /* We always write SLong8 for BigTIFF, no checking needed. */
    if (tif->tif_flags & TIFF_BIGTIFF)
    {
        return (TIFFWriteDirectoryTagCheckedSlong8Array(tif, ndir, dir, tag,
                                                        count, value));
    }

    /*
    ** For classic tiff we want to verify everything is in range for signed-long
    ** and convert to signed-long format.
    */
    p = (int32_t *)_TIFFCheckMalloc(tif, count, sizeof(int32_t), module);
    if (p == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }

    for (q = p, ma = value, mb = 0; mb < count; ma++, mb++, q++)
    {
        if (*ma > (2147483647))
        {
            TIFFErrorExtR(tif, module,
                          "Attempt to write signed long value %" PRIi64
                          " larger than 0x7FFFFFFF (2147483647) for tag %d in "
                          "Classic TIFF file. TIFF writing to file aborted",
                          *ma, tag);
            _TIFFfreeExt(tif, p);
            return (0);
        }
        else if (*ma < (-2147483647 - 1))
        {
            TIFFErrorExtR(tif, module,
                          "Attempt to write signed long value %" PRIi64
                          " smaller than 0x80000000 (-2147483648) for tag %d "
                          "in Classic TIFF file. TIFF writing to file aborted",
                          *ma, tag);
            _TIFFfreeExt(tif, p);
            return (0);
        }
        *q = (int32_t)(*ma);
    }

    o = TIFFWriteDirectoryTagCheckedSlongArray(tif, ndir, dir, tag, count, p);
    _TIFFfreeExt(tif, p);

    return (o);
}

/**
 * @brief Account for or emit Rational tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedRational(). Rejects negative and NaN
 * values with an error in both passes, then converts value with
 * DoubleToRational() into one RATIONAL. Sizing adds 8 bytes of payload in
 * classic TIFF and none in BigTIFF, where the value is inline. A failed
 * emission can leave dir shifted and payload bytes written without incrementing
 * *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] value Value to write.
 * @return One on success; zero for a negative or NaN value or, in classic TIFF,
 * a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagRational(TIFF *tif, uint32_t *ndir,
                                         TIFFDirEntry *dir, uint16_t tag,
                                         double value)
{
    return (TIFFWriteDirectoryTagCheckedRational(tif, ndir, dir, tag, value));
}

/**
 * @brief Account for or emit Rational array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedRationalArray(). Converts each
 * element with DoubleToRational() into a temporary buffer of
 * numerator/denominator pairs (emission pass only) and writes them as RATIONAL,
 * byte-swapped when TIFF_SWAB is set. A negative or NaN element is reported by
 * DoubleToRational() and written as 0/0 without failing. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count float values; not modified.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (reported as an
 * error), on allocation failure, or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagRationalArray(TIFF *tif, uint32_t *ndir,
                                              TIFFDirEntry *dir, uint16_t tag,
                                              uint32_t count, float *value)
{
    return (TIFFWriteDirectoryTagCheckedRationalArray(tif, ndir, dir, tag,
                                                      count, value));
}

/**
 * @brief Account for or emit Srational array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedSrationalArray(). Converts each
 * element with DoubleToSrational() into a temporary buffer of
 * numerator/denominator pairs (emission pass only) and writes them as
 * SRATIONAL, byte-swapped when TIFF_SWAB is set. NaN elements are reported by
 * DoubleToSrational() and written as 0/0 without failing. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count float values; not modified.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (reported as an
 * error), on allocation failure, or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagSrationalArray(TIFF *tif, uint32_t *ndir,
                                               TIFFDirEntry *dir, uint16_t tag,
                                               uint32_t count, float *value)
{
    return (TIFFWriteDirectoryTagCheckedSrationalArray(tif, ndir, dir, tag,
                                                       count, value));
}

/*-- Rational2Double: additional write functions */
/**
 * @brief Account for or emit RationalDouble array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedRationalDoubleArray(). Converts each
 * element with DoubleToRational() into a temporary buffer of
 * numerator/denominator pairs (emission pass only) and writes them as RATIONAL,
 * byte-swapped when TIFF_SWAB is set. A negative or NaN element is reported by
 * DoubleToRational() and written as 0/0 without failing. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count double values; not modified.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (reported as an
 * error), on allocation failure, or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagRationalDoubleArray(TIFF *tif, uint32_t *ndir,
                                                    TIFFDirEntry *dir,
                                                    uint16_t tag,
                                                    uint32_t count,
                                                    double *value)
{
    return (TIFFWriteDirectoryTagCheckedRationalDoubleArray(tif, ndir, dir, tag,
                                                            count, value));
}

/**
 * @brief Account for or emit SrationalDouble array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedSrationalDoubleArray(). Converts each
 * element with DoubleToSrational() into a temporary buffer of
 * numerator/denominator pairs (emission pass only) and writes them as
 * SRATIONAL, byte-swapped when TIFF_SWAB is set. NaN elements are reported by
 * DoubleToSrational() and written as 0/0 without failing. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count double values; not modified.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (reported as an
 * error), on allocation failure, or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagSrationalDoubleArray(TIFF *tif, uint32_t *ndir,
                                                     TIFFDirEntry *dir,
                                                     uint16_t tag,
                                                     uint32_t count,
                                                     double *value)
{
    return (TIFFWriteDirectoryTagCheckedSrationalDoubleArray(
        tif, ndir, dir, tag, count, value));
}

/**
 * @brief Account for or emit Float array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedFloatArray(). Writes count values as
 * FLOAT. Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). The emission pass converts value in place to
 * IEEE format with TIFFCvtNativeToIEEEFloat() (a no-op on IEEE hosts) and, when
 * TIFF_SWAB is set, byte-swaps it in place; value is not restored. A failed
 * emission can leave dir shifted and payload bytes written without incrementing
 * *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count float values; converted and byte-swapped
 * in place by the emission pass.
 * @return One on success; zero if count exceeds UINT32_MAX/4 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagFloatArray(TIFF *tif, uint32_t *ndir,
                                           TIFFDirEntry *dir, uint16_t tag,
                                           uint32_t count, float *value)
{
    return (TIFFWriteDirectoryTagCheckedFloatArray(tif, ndir, dir, tag, count,
                                                   value));
}

/**
 * @brief Account for or emit Double array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedDoubleArray(). Writes count values as
 * DOUBLE. Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). The emission pass converts value in place to
 * IEEE format with TIFFCvtNativeToIEEEDouble() (a no-op on IEEE hosts) and,
 * when TIFF_SWAB is set, byte-swaps it in place; value is not restored. A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count double values; converted and byte-swapped
 * in place by the emission pass.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagDoubleArray(TIFF *tif, uint32_t *ndir,
                                            TIFFDirEntry *dir, uint16_t tag,
                                            uint32_t count, double *value)
{
    return (TIFFWriteDirectoryTagCheckedDoubleArray(tif, ndir, dir, tag, count,
                                                    value));
}

/**
 * @brief Account for or emit Ifd array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Forwards to TIFFWriteDirectoryTagCheckedIfdArray(). Writes count values as
 * IFD. Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). When the file byte order differs from the host
 * (TIFF_SWAB), the emission pass byte-swaps value in place and does not restore
 * it. A failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint32_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set.
 * @return One on success; zero if count exceeds UINT32_MAX/4 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagIfdArray(TIFF *tif, uint32_t *ndir,
                                         TIFFDirEntry *dir, uint16_t tag,
                                         uint32_t count, uint32_t *value)
{
    return (TIFFWriteDirectoryTagCheckedIfdArray(tif, ndir, dir, tag, count,
                                                 value));
}

/**
 * @brief Account for or emit ShortLong tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes value as one SHORT if it is at most 0xFFFF, otherwise as one LONG. The
 * value always fits inline in the entry, so sizing adds no payload size and
 * emission cannot fail.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] value Value to write.
 * @return Always one.
 */
static int TIFFWriteDirectoryTagShortLong(TIFF *tif, uint32_t *ndir,
                                          TIFFDirEntry *dir, uint16_t tag,
                                          uint32_t value)
{
    if (value <= 0xFFFF)
    {
        return (TIFFWriteDirectoryTagCheckedShort(tif, ndir, dir, tag,
                                                  (uint16_t)value));
    }
    else
    {
        return (TIFFWriteDirectoryTagCheckedLong(tif, ndir, dir, tag, value));
    }
}

/**
 * @brief Choose whether a strile count needs a wider integer type.
 * @ingroup libtiff_private_ifd_writing
 *
 * Uncompressed counts use a strict size-threshold comparison. Selected
 * codecs use a pessimistic factor-ten expansion threshold; other codecs
 * always choose wider storage. Pure selection heuristic: no payload
 * inspection, allocation, diagnostics, state change, or ownership transfer.
 *
 * @param[in] tif Non-NULL handle whose compression mode is inspected.
 * @param[in] strile_size Uncompressed strile size in bytes.
 * @param[in] uncompressed_threshold Narrower unsigned type's maximum byte
 * count.
 * @return Nonzero to select the wider type, zero to permit the narrower
 * type; not proof of actual compressed size.
 */
static int _WriteAsType(TIFF *tif, uint64_t strile_size,
                        uint64_t uncompressed_threshold)
{
    const uint16_t compression = tif->tif_dir.td_compression;
    if (compression == COMPRESSION_NONE)
    {
        return strile_size > uncompressed_threshold;
    }
    else if (compression == COMPRESSION_JPEG ||
             compression == COMPRESSION_LZW ||
             compression == COMPRESSION_ADOBE_DEFLATE ||
             compression == COMPRESSION_DEFLATE ||
             compression == COMPRESSION_LZMA ||
             compression == COMPRESSION_LERC ||
             compression == COMPRESSION_ZSTD ||
             compression == COMPRESSION_WEBP || compression == COMPRESSION_JXL)
    {
        /* For a few select compression types, we assume that in the worst */
        /* case the compressed size will be 10 times the uncompressed size. */
        /* This is overly pessismistic ! */
        return strile_size >= uncompressed_threshold / 10;
    }
    return 1;
}

/**
 * @brief Choose whether a strile count needs a wider integer type.
 * @ingroup libtiff_private_ifd_writing
 *
 * Uncompressed counts use a strict size-threshold comparison. Selected
 * codecs use a pessimistic factor-ten expansion threshold; other codecs
 * always choose wider storage. Uses UINT32_MAX as the narrower threshold.
 * Pure selection heuristic: no payload inspection, allocation, diagnostics,
 * state change, or ownership transfer.
 *
 * @param[in] tif Non-NULL handle whose compression mode is inspected.
 * @param[in] strile_size Uncompressed strile size in bytes.
 * @return Nonzero to select the wider type, zero to permit the narrower
 * type; not proof of actual compressed size.
 */
static int WriteAsLong8(TIFF *tif, uint64_t strile_size)
{
    return _WriteAsType(tif, strile_size, 0xFFFFFFFFU);
}

/**
 * @brief Choose whether a strile count needs a wider integer type.
 * @ingroup libtiff_private_ifd_writing
 *
 * Uncompressed counts use a strict size-threshold comparison. Selected
 * codecs use a pessimistic factor-ten expansion threshold; other codecs
 * always choose wider storage. Uses UINT16_MAX as the narrower threshold.
 * Pure selection heuristic: no payload inspection, allocation, diagnostics,
 * state change, or ownership transfer.
 *
 * @param[in] tif Non-NULL handle whose compression mode is inspected.
 * @param[in] strile_size Uncompressed strile size in bytes.
 * @return Nonzero to select the wider type, zero to permit the narrower
 * type; not proof of actual compressed size.
 */
static int WriteAsLong4(TIFF *tif, uint64_t strile_size)
{
    return _WriteAsType(tif, strile_size, 0xFFFFU);
}

/************************************************************************/
/*                TIFFWriteDirectoryTagLongLong8Array()                 */
/*                                                                      */
/*      Write out LONG8 array and write a SHORT/LONG/LONG8 depending    */
/*      on strile size and Classic/BigTIFF mode.                        */
/************************************************************************/

/**
 * @brief Account for or emit LongLong8 array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes a strip/tile offset or byte-count array. If strile-array writing is
 * deferred (td_deferstrilearraywriting), value is ignored: sizing only
 * increments *ndir, and emission inserts a TIFF_NOTYPE, zero-count placeholder
 * entry to be patched later by TIFFForceStrileArrayWriting(). Otherwise BigTIFF
 * writes LONG8 directly from value (byte-swapped in place when TIFF_SWAB is
 * set), unless the tag is StripByteCounts or TileByteCounts, count > 1, and
 * WriteAsLong8() decides the strip/tile size allows a narrower type. Classic
 * TIFF and narrowed BigTIFF copy value to a temporary array in both passes:
 * SHORT for those byte-count tags when WriteAsLong4() allows it, otherwise
 * LONG; a value that does not fit is reported and fails. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint64_t values; ignored in deferred
 * mode, and modified in place only on the direct BigTIFF LONG8 path.
 * @return One on success, including the deferred placeholder; zero on
 * allocation failure, an out-of-range value, count too large for the chosen
 * type (no diagnostic), or a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagLongLong8Array(TIFF *tif, uint32_t *ndir,
                                               TIFFDirEntry *dir, uint16_t tag,
                                               uint32_t count, uint64_t *value)
{
    static const char module[] = "TIFFWriteDirectoryTagLongLong8Array";
    int o;
    int write_aslong4;

    if (tif->tif_dir.td_deferstrilearraywriting)
    {
        if (dir == NULL)
        {
            /* This is just a counting pass to count IFD entries.
             * For deferstrilearraywriting no extra bytes will be written
             * into IFD space. */
            (*ndir)++;
            return 1;
        }
        return TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_NOTYPE, 0, 0,
                                         NULL);
    }

    if (tif->tif_flags & TIFF_BIGTIFF)
    {
        int write_aslong8 = 1;
        /* In the case of ByteCounts array, we may be able to write them on LONG
         * if the strip/tilesize is not too big. Also do that for count > 1 in
         * the case someone would want to create a single-strip file with a
         * growing height, in which case using LONG8 will be safer. */
        if (count > 1 && tag == TIFFTAG_STRIPBYTECOUNTS)
        {
            write_aslong8 = WriteAsLong8(tif, TIFFStripSize64(tif));
        }
        else if (count > 1 && tag == TIFFTAG_TILEBYTECOUNTS)
        {
            write_aslong8 = WriteAsLong8(tif, TIFFTileSize64(tif));
        }
        if (write_aslong8)
        {
            return TIFFWriteDirectoryTagCheckedLong8Array(tif, ndir, dir, tag,
                                                          count, value);
        }
    }

    write_aslong4 = 1;
    if (count > 1 && tag == TIFFTAG_STRIPBYTECOUNTS)
    {
        write_aslong4 = WriteAsLong4(tif, TIFFStripSize64(tif));
    }
    else if (count > 1 && tag == TIFFTAG_TILEBYTECOUNTS)
    {
        write_aslong4 = WriteAsLong4(tif, TIFFTileSize64(tif));
    }
    if (write_aslong4)
    {
        /*
        ** For classic tiff we want to verify everything is in range for LONG
        ** and convert to long format.
        */

        uint32_t *p =
            (uint32_t *)_TIFFCheckMalloc(tif, count, sizeof(uint32_t), module);
        uint32_t *q;
        uint64_t *ma;
        uint32_t mb;

        if (p == NULL)
        {
            TIFFErrorExtR(tif, module, "Out of memory");
            return (0);
        }

        for (q = p, ma = value, mb = 0; mb < count; ma++, mb++, q++)
        {
            if (*ma > 0xFFFFFFFF)
            {
                TIFFErrorExtR(tif, module,
                              "Attempt to write value larger than 0xFFFFFFFF "
                              "in LONG array.");
                _TIFFfreeExt(tif, p);
                return (0);
            }
            *q = (uint32_t)(*ma);
        }

        o = TIFFWriteDirectoryTagCheckedLongArray(tif, ndir, dir, tag, count,
                                                  p);
        _TIFFfreeExt(tif, p);
    }
    else
    {
        uint16_t *p =
            (uint16_t *)_TIFFCheckMalloc(tif, count, sizeof(uint16_t), module);
        uint16_t *q;
        uint64_t *ma;
        uint32_t mb;

        if (p == NULL)
        {
            TIFFErrorExtR(tif, module, "Out of memory");
            return (0);
        }

        for (q = p, ma = value, mb = 0; mb < count; ma++, mb++, q++)
        {
            if (*ma > 0xFFFF)
            {
                /* Should not happen normally given the check we did before */
                TIFFErrorExtR(tif, module,
                              "Attempt to write value larger than 0xFFFF in "
                              "SHORT array.");
                _TIFFfreeExt(tif, p);
                return (0);
            }
            *q = (uint16_t)(*ma);
        }

        o = TIFFWriteDirectoryTagCheckedShortArray(tif, ndir, dir, tag, count,
                                                   p);
        _TIFFfreeExt(tif, p);
    }

    return (o);
}

/************************************************************************/
/*                 TIFFWriteDirectoryTagIfdIfd8Array()                  */
/*                                                                      */
/*      Write either IFD8 or IFD array depending on file type.          */
/************************************************************************/

/**
 * @brief Account for or emit IfdIfd8 array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * In BigTIFF, forwards to TIFFWriteDirectoryTagCheckedIfd8Array(), which writes
 * IFD8 and byte-swaps value in place when TIFF_SWAB is set. In classic TIFF,
 * copies value to a temporary uint32_t array in both passes, reports an error
 * for any offset above 0xFFFFFFFF, and writes the copy as IFD. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint64_t IFD offsets; modified in place
 * only in BigTIFF.
 * @return One on success; zero on allocation failure, an out-of-range offset in
 * classic TIFF, count too large for the file type (no diagnostic), or a size or
 * I/O error during emission.
 */
static int TIFFWriteDirectoryTagIfdIfd8Array(TIFF *tif, uint32_t *ndir,
                                             TIFFDirEntry *dir, uint16_t tag,
                                             uint32_t count, uint64_t *value)
{
    static const char module[] = "TIFFWriteDirectoryTagIfdIfd8Array";
    uint64_t *ma;
    uint32_t mb;
    uint32_t *p;
    uint32_t *q;
    int o;

    /* We always write IFD8 for BigTIFF, no checking needed. */
    if (tif->tif_flags & TIFF_BIGTIFF)
    {
        return TIFFWriteDirectoryTagCheckedIfd8Array(tif, ndir, dir, tag, count,
                                                     value);
    }

    /*
    ** For classic tiff we want to verify everything is in range for IFD
    ** and convert to long format.
    */

    p = (uint32_t *)_TIFFCheckMalloc(tif, count, sizeof(uint32_t), module);
    if (p == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }

    for (q = p, ma = value, mb = 0; mb < count; ma++, mb++, q++)
    {
        if (*ma > 0xFFFFFFFF)
        {
            TIFFErrorExtR(tif, module,
                          "Attempt to write value larger than 0xFFFFFFFF in "
                          "Classic TIFF file.");
            _TIFFfreeExt(tif, p);
            return (0);
        }
        *q = (uint32_t)(*ma);
    }

    o = TIFFWriteDirectoryTagCheckedIfdArray(tif, ndir, dir, tag, count, p);
    _TIFFfreeExt(tif, p);

    return (o);
}

/*
 * Auxiliary function to determine the IFD data size to be written to the file.
 * The IFD data size is finally the size of the IFD tag entries plus the IFD
 * data that is written directly after the IFD tag entries.
 */
/**
 * @brief Accumulate external payload size and one IFD entry.
 * @ingroup libtiff_private_ifd_writing
 *
 * Computes count*typesize in uint64_t, adds even-padded payload bytes only
 * when larger than inline storage, and increments *ndir. Does not allocate,
 * write, emit diagnostics, or transfer ownership. Accumulation/increment
 * overflow is not checked here; caller must keep totals representable.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in] count Element count.
 * @param[in] typesize Positive file element width in bytes.
 * @param[in,out] ndir Non-NULL entry counter to increment.
 */
static void EvaluateIFDdatasizeWrite(TIFF *tif, uint32_t count,
                                     uint32_t typesize, uint32_t *ndir)
{
    uint64_t datalength = (uint64_t)count * typesize;
    if (datalength > ((tif->tif_flags & TIFF_BIGTIFF) ? 0x8U : 0x4U))
    {
        /* LibTIFF increments write address to an even offset, thus datalength
         * written is also incremented. */
        if (datalength & 1)
        {
            datalength++;
        }
        tif->tif_dir.td_dirdatasize_write += datalength;
    }
    (*ndir)++;
}

/**
 * @brief Account for or emit Colormap tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes the directory's three td_colormap planes, each of td_colormap_count
 * entries (the length they were installed with, not one derived from the
 * current BitsPerSample), as one SHORT array of 3 * td_colormap_count values.
 * A zero count warns, skips the tag, and returns one without incrementing
 * *ndir, in either pass. Size products that overflow are reported as errors.
 * The emission pass concatenates the planes into a temporary buffer, so
 * td_colormap is not modified. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). A failed emission can leave
 * dir shifted and payload bytes written without incrementing *ndir; nothing is
 * rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted, but not when the tag is skipped.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @return One on success or when the tag is skipped for a zero count; zero
 * for a size overflow, allocation failure, or a size or I/O error during
 * emission.
 */
static int TIFFWriteDirectoryTagColormap(TIFF *tif, uint32_t *ndir,
                                         TIFFDirEntry *dir)
{
    static const char module[] = "TIFFWriteDirectoryTagColormap";
    uint32_t m;
    uint32_t count;
    uint64_t count64;
    tmsize_t total_values;
    tmsize_t plane_bytes;
    uint16_t *n;
    int o;
    m = tif->tif_dir.td_colormap_count;
    if (m == 0)
    {
        TIFFWarningExtR(tif, module,
                        "No ColorMap entries stored. Tag not written to file");
        return (1); /* Not an error; only tag is not written. */
    }
    count64 = _TIFFMultiply64(tif, 3U, m, module);
    if (count64 == 0)
    {
        return (0);
    }
    count = _TIFFCastUInt64ToUInt32(tif, count64, module);
    total_values = _TIFFCastUInt64ToSSize(tif, count64, module);
    plane_bytes = _TIFFCastUInt64ToSSize(
        tif, _TIFFMultiply64(tif, m, sizeof(uint16_t), module), module);
    if (count == 0 || total_values == 0 || plane_bytes == 0)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, sizeof(uint16_t), ndir);
        return 1;
    }

    n = (uint16_t *)_TIFFCheckMalloc(tif, total_values, sizeof(uint16_t),
                                     module);
    if (n == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }
    _TIFFmemcpy(&n[0], tif->tif_dir.td_colormap[0], plane_bytes);
    _TIFFmemcpy(&n[m], tif->tif_dir.td_colormap[1], plane_bytes);
    _TIFFmemcpy(&n[2 * (size_t)m], tif->tif_dir.td_colormap[2], plane_bytes);
    o = TIFFWriteDirectoryTagCheckedShortArray(tif, ndir, dir, TIFFTAG_COLORMAP,
                                               count, n);
    _TIFFfreeExt(tif, n);
    return (o);
}

/**
 * @brief Account for or emit Transferfunction tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes TransferFunction as one SHORT array of n * td_transferfunction_count
 * values, where n is 3 if SamplesPerPixel - ExtraSamples > 1 and 1 otherwise;
 * three identical curves are written as one. The count is the length the
 * curves were installed with, not one derived from the current BitsPerSample.
 * If the count is zero or any of the n required td_transferfunction curves is
 * NULL, warns, skips the tag, and returns one without incrementing *ndir, in
 * either pass. The emission pass concatenates the curves into a
 * temporary buffer. Sizing pass (dir NULL): adds any payload too large for the
 * entry to td_dirdatasize_write and increments *ndir. Emission pass: inserts
 * the entry in tag order and writes any out-of-line payload at tif_dataoff
 * through TIFFWriteDirectoryTagData(). A failed emission can leave dir shifted
 * and payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted, but not when the tag is skipped.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @return One on success or when the tag is skipped for a zero count or
 * missing curves; zero for a size overflow, allocation failure, or a size or
 * I/O error during emission.
 */
static int TIFFWriteDirectoryTagTransferfunction(TIFF *tif, uint32_t *ndir,
                                                 TIFFDirEntry *dir)
{
    static const char module[] = "TIFFWriteDirectoryTagTransferfunction";
    uint32_t m;
    uint32_t count;
    uint64_t count64;
    tmsize_t total_values;
    tmsize_t plane_bytes;
    uint16_t n;
    uint16_t *o;
    int p;
    /* TIFFTAG_TRANSFERFUNCTION is (1 or 3) arrays of
     * td_transferfunction_count uint16_t values, that count being the
     * length they were allocated with.
     */
    m = tif->tif_dir.td_transferfunction_count;
    if (m == 0)
    {
        TIFFWarningExtR(
            tif, module,
            "No TransferFunction entries stored. Tag not written to file");
        return (1); /* Not an error; only tag is not written. */
    }
    plane_bytes = _TIFFCastUInt64ToSSize(
        tif, _TIFFMultiply64(tif, m, sizeof(uint16_t), module), module);
    if (plane_bytes == 0)
    {
        return (0);
    }
    /* clang-format off */
    n = (tif->tif_dir.td_samplesperpixel - tif->tif_dir.td_extrasamples) > 1 ? 3 : 1;
    /* clang-format on */

    /* Check for proper number of transferfunctions */
    for (int i = 0; i < n; i++)
    {
        if (tif->tif_dir.td_transferfunction[i] == NULL)
        {
            TIFFWarningExtR(tif, module,
                            "Too few TransferFunctions provided. Tag "
                            "not written to file");
            return (1); /* Not an error; only tag is not written. */
        }
    }
    /*
     * Check if the table can be written as a single column,
     * or if it must be written as 3 columns.  Note that we
     * write a 3-column tag if there are 2 samples/pixel and
     * a single column of data won't suffice--hmm.
     */
    if (n == 3 &&
        !_TIFFmemcmp(tif->tif_dir.td_transferfunction[0],
                     tif->tif_dir.td_transferfunction[2], plane_bytes) &&
        !_TIFFmemcmp(tif->tif_dir.td_transferfunction[0],
                     tif->tif_dir.td_transferfunction[1], plane_bytes))
    {
        n = 1;
    }
    count64 = _TIFFMultiply64(tif, n, m, module);
    if (count64 == 0)
    {
        return (0);
    }
    count = _TIFFCastUInt64ToUInt32(tif, count64, module);
    total_values = _TIFFCastUInt64ToSSize(tif, count64, module);
    if (count == 0 || total_values == 0)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 2, ndir);
        return 1;
    }

    o = (uint16_t *)_TIFFCheckMalloc(tif, total_values, sizeof(uint16_t),
                                     module);
    if (o == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }
    _TIFFmemcpy(&o[0], tif->tif_dir.td_transferfunction[0], plane_bytes);
    if (n > 1)
    {
        _TIFFmemcpy(&o[m], tif->tif_dir.td_transferfunction[1], plane_bytes);
    }
    if (n > 2)
    {
        _TIFFmemcpy(&o[2 * (size_t)m], tif->tif_dir.td_transferfunction[2],
                    plane_bytes);
    }
    p = TIFFWriteDirectoryTagCheckedShortArray(
        tif, ndir, dir, TIFFTAG_TRANSFERFUNCTION, count, o);
    _TIFFfreeExt(tif, o);
    return (p);
}

/**
 * @brief Account for or emit Subifd tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * If td_nsubifd is zero, there is no SubIFD tag to write: returns one without
 * adding an entry. Otherwise writes td_subifd as the SubIFD tag: in classic
 * TIFF as IFD from a temporary uint32_t copy made in both passes (an offset
 * above 0xFFFFFFFF is an error), and in BigTIFF as IFD8 directly from
 * td_subifd, which the emission pass byte-swaps in place when TIFF_SWAB is set.
 * After a successful emission, returns in subifdoff where the child links are
 * to be patched. TIFFWriteDirectorySec() makes the next td_nsubifd directories
 * the children, once this directory has been written. Sizing pass (dir NULL):
 * adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted, but not when there are no SubIFDs.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[out] subifdoff Receives, in the emission pass, the file offset of
 * the external array of child offsets, or zero for a single child, whose
 * offset is in the entry itself; not assigned in the sizing pass, on failure
 * or when there are no SubIFDs.
 * @return One on success or when there are no SubIFDs; zero for an oversized
 * offset in classic TIFF, allocation failure, or a size or I/O error during
 * emission.
 */
static int TIFFWriteDirectoryTagSubifd(TIFF *tif, uint32_t *ndir,
                                       TIFFDirEntry *dir, uint64_t *subifdoff)
{
    static const char module[] = "TIFFWriteDirectoryTagSubifd";
    uint64_t m;
    int n;
    if (tif->tif_dir.td_nsubifd == 0)
    {
        return (1);
    }
    m = tif->tif_dataoff;
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        uint32_t *o;
        uint64_t *pa;
        uint32_t *pb;
        uint16_t p;
        o = (uint32_t *)_TIFFCheckMalloc(tif, tif->tif_dir.td_nsubifd,
                                         sizeof(uint32_t), module);
        if (o == NULL)
        {
            TIFFErrorExtR(tif, module, "Out of memory");
            return (0);
        }
        pa = tif->tif_dir.td_subifd;
        pb = o;
        for (p = 0; p < tif->tif_dir.td_nsubifd; p++)
        {
            assert(pa != 0);

            /* Could happen if an classicTIFF has a SubIFD of type LONG8 (which
             * is illegal) */
            if (*pa > 0xFFFFFFFFUL)
            {
                TIFFErrorExtR(tif, module, "Illegal value for SubIFD tag");
                _TIFFfreeExt(tif, o);
                return (0);
            }
            *pb++ = (uint32_t)(*pa++);
        }
        n = TIFFWriteDirectoryTagCheckedIfdArray(tif, ndir, dir, TIFFTAG_SUBIFD,
                                                 tif->tif_dir.td_nsubifd, o);
        _TIFFfreeExt(tif, o);
    }
    else
    {
        n = TIFFWriteDirectoryTagCheckedIfd8Array(
            tif, ndir, dir, TIFFTAG_SUBIFD, tif->tif_dir.td_nsubifd,
            tif->tif_dir.td_subifd);
    }

    if (dir == NULL)
    {
        /* Just have evaluated IFD data size and incremented ndir
         * above in sub-functions. */
        return (n);
    }

    if (!n)
    {
        return (0);
    }
    /* A single offset is in the entry, whose place in the directory is not
     * known yet. */
    *subifdoff = tif->tif_dir.td_nsubifd == 1 ? 0 : m;
    return (1);
}

/**
 * @brief Account for or emit Ascii tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes exactly count bytes as ASCII; any NUL terminator must be included in
 * count. Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). A failed emission can leave dir shifted and
 * payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count char values; not modified. Not accessed by
 * the sizing pass.
 * @return One on success; zero on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedAscii(TIFF *tif, uint32_t *ndir,
                                             TIFFDirEntry *dir, uint16_t tag,
                                             uint32_t count, char *value)
{
    assert(sizeof(char) == 1);
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 1, ndir);
        return 1;
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_ASCII, count,
                                      count, value));
}

/**
 * @brief Account for or emit Undefined array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count bytes as UNDEFINED without conversion. Sizing pass (dir NULL):
 * adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count uint8_t values; not modified. Not accessed by
 * the sizing pass.
 * @return One on success; zero on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedUndefinedArray(TIFF *tif, uint32_t *ndir,
                                                      TIFFDirEntry *dir,
                                                      uint16_t tag,
                                                      uint32_t count,
                                                      uint8_t *value)
{
    assert(sizeof(uint8_t) == 1);
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 1, ndir);
        return 1;
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_UNDEFINED,
                                      count, count, value));
}

/**
 * @brief Account for or emit Byte array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count bytes as BYTE without conversion. Sizing pass (dir NULL): adds
 * any payload too large for the entry to td_dirdatasize_write and increments
 * *ndir. Emission pass: inserts the entry in tag order and writes any
 * out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count uint8_t values; not modified. Not accessed by
 * the sizing pass.
 * @return One on success; zero on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedByteArray(TIFF *tif, uint32_t *ndir,
                                                 TIFFDirEntry *dir,
                                                 uint16_t tag, uint32_t count,
                                                 uint8_t *value)
{
    assert(sizeof(uint8_t) == 1);
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 1, ndir);
        return 1;
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_BYTE, count,
                                      count, value));
}

/**
 * @brief Account for or emit Sbyte array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count bytes as SBYTE without conversion. Sizing pass (dir NULL): adds
 * any payload too large for the entry to td_dirdatasize_write and increments
 * *ndir. Emission pass: inserts the entry in tag order and writes any
 * out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count int8_t values; not modified. Not accessed by
 * the sizing pass.
 * @return One on success; zero on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedSbyteArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  int8_t *value)
{
    assert(sizeof(int8_t) == 1);
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 1, ndir);
        return 1;
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_SBYTE, count,
                                      count, value));
}

/**
 * @brief Account for or emit Short tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes one SHORT, byte-swapping a local copy when TIFF_SWAB is set. The value
 * always fits inline in the entry, so sizing adds no payload size and emission
 * cannot fail.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] value Value to write.
 * @return Always one.
 */
static int TIFFWriteDirectoryTagCheckedShort(TIFF *tif, uint32_t *ndir,
                                             TIFFDirEntry *dir, uint16_t tag,
                                             uint16_t value)
{
    uint16_t m;
    assert(sizeof(uint16_t) == 2);
    if (dir == NULL)
    {
        /* No additional data to IFD data size just increment ndir. */
        (*ndir)++;
        return 1;
    }
    m = value;
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabShort(&m);
    }
    return (
        TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_SHORT, 1, 2, &m));
}

/**
 * @brief Account for or emit Short array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as SHORT. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). When the file byte order
 * differs from the host (TIFF_SWAB), the emission pass byte-swaps value in
 * place and does not restore it. A failed emission can leave dir shifted and
 * payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint16_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set. Not accessed by the sizing pass. May
 * be NULL for sizing, as TIFFWriteDirectoryTagShortPerSample() passes.
 * @return One on success; zero if count exceeds UINT32_MAX/2 (reported as an
 * error), or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedShortArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  uint16_t *value)
{
    static const char module[] = "TIFFWriteDirectoryTagCheckedShortArray";
    if (count > UINT32_MAX / 2)
    {
        TIFFErrorExtR(tif, module,
                      "Tag %" PRIu16 ": count %" PRIu32
                      " exceeds maximum of %" PRIu32 " entries",
                      tag, count, UINT32_MAX / 2);
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 2, ndir);
        return 1;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfShort(value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_SHORT, count,
                                      count * 2, value));
}

/**
 * @brief Account for or emit Sshort array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as SSHORT. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). When the file byte order
 * differs from the host (TIFF_SWAB), the emission pass byte-swaps value in
 * place and does not restore it. A failed emission can leave dir shifted and
 * payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count int16_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set. Not accessed by the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/2 (reported as an
 * error), or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedSshortArray(TIFF *tif, uint32_t *ndir,
                                                   TIFFDirEntry *dir,
                                                   uint16_t tag, uint32_t count,
                                                   int16_t *value)
{
    static const char module[] = "TIFFWriteDirectoryTagCheckedSshortArray";
    if (count > UINT32_MAX / 2)
    {
        TIFFErrorExtR(tif, module,
                      "Tag %" PRIu16 ": count %" PRIu32
                      " exceeds maximum of %" PRIu32 " entries",
                      tag, count, UINT32_MAX / 2);
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 2, ndir);
        return 1;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfShort((uint16_t *)value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_SSHORT, count,
                                      count * 2, value));
}

/**
 * @brief Account for or emit Long tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes one LONG, byte-swapping a local copy when TIFF_SWAB is set. The value
 * always fits inline in the entry, so sizing adds no payload size and emission
 * cannot fail.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] value Value to write.
 * @return Always one.
 */
static int TIFFWriteDirectoryTagCheckedLong(TIFF *tif, uint32_t *ndir,
                                            TIFFDirEntry *dir, uint16_t tag,
                                            uint32_t value)
{
    uint32_t m;
    assert(sizeof(uint32_t) == 4);
    if (dir == NULL)
    {
        /* No additional data to IFD data size just increment ndir. */
        (*ndir)++;
        return 1;
    }
    m = value;
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabLong(&m);
    }
    return (
        TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_LONG, 1, 4, &m));
}

/**
 * @brief Account for or emit Long array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as LONG. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). When the file byte order
 * differs from the host (TIFF_SWAB), the emission pass byte-swaps value in
 * place and does not restore it. A failed emission can leave dir shifted and
 * payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint32_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set. Not accessed by the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/4 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedLongArray(TIFF *tif, uint32_t *ndir,
                                                 TIFFDirEntry *dir,
                                                 uint16_t tag, uint32_t count,
                                                 uint32_t *value)
{
    if (count > UINT32_MAX / 4)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 4, ndir);
        return 1;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong(value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_LONG, count,
                                      count * 4, value));
}

/**
 * @brief Account for or emit Slong array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as SLONG. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). When the file byte order
 * differs from the host (TIFF_SWAB), the emission pass byte-swaps value in
 * place and does not restore it. A failed emission can leave dir shifted and
 * payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count int32_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set. Not accessed by the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/4 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedSlongArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  int32_t *value)
{
    if (count > UINT32_MAX / 4)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 4, ndir);
        return 1;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong((uint32_t *)value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_SLONG, count,
                                      count * 4, value));
}

/**
 * @brief Account for or emit Long8 array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as LONG8. In classic TIFF, reports an error and returns
 * zero in both passes; narrowing is done only by
 * TIFFWriteDirectoryTagLong8Array(). Sizing pass (dir NULL): adds any payload
 * too large for the entry to td_dirdatasize_write and increments *ndir.
 * Emission pass: inserts the entry in tag order and writes any out-of-line
 * payload at tif_dataoff through TIFFWriteDirectoryTagData(). When the file
 * byte order differs from the host (TIFF_SWAB), the emission pass byte-swaps
 * value in place and does not restore it. A failed emission can leave dir
 * shifted and payload bytes written without incrementing *ndir; nothing is
 * rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint64_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set. Not accessed by the sizing pass.
 * @return One on success; zero in classic TIFF, if count exceeds UINT32_MAX/8
 * (no diagnostic), or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedLong8Array(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  uint64_t *value)
{
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        TIFFErrorExtR(tif, "TIFFWriteDirectoryTagCheckedLong8Array",
                      "LONG8 not allowed for ClassicTIFF");
        return (0);
    }
    if (count > UINT32_MAX / 8)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 8, ndir);
        return 1;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong8(value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_LONG8, count,
                                      count * 8, value));
}

/**
 * @brief Account for or emit Slong8 array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as SLONG8. In classic TIFF, reports an error and returns
 * zero in both passes; narrowing is done only by
 * TIFFWriteDirectoryTagSlong8Array(). Sizing pass (dir NULL): adds any payload
 * too large for the entry to td_dirdatasize_write and increments *ndir.
 * Emission pass: inserts the entry in tag order and writes any out-of-line
 * payload at tif_dataoff through TIFFWriteDirectoryTagData(). When the file
 * byte order differs from the host (TIFF_SWAB), the emission pass byte-swaps
 * value in place and does not restore it. A failed emission can leave dir
 * shifted and payload bytes written without incrementing *ndir; nothing is
 * rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count int64_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set. Not accessed by the sizing pass.
 * @return One on success; zero in classic TIFF, if count exceeds UINT32_MAX/8
 * (no diagnostic), or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedSlong8Array(TIFF *tif, uint32_t *ndir,
                                                   TIFFDirEntry *dir,
                                                   uint16_t tag, uint32_t count,
                                                   int64_t *value)
{
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        TIFFErrorExtR(tif, "TIFFWriteDirectoryTagCheckedSlong8Array",
                      "SLONG8 not allowed for ClassicTIFF");
        return (0);
    }
    if (count > UINT32_MAX / 8)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 8, ndir);
        return 1;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong8((uint64_t *)value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_SLONG8, count,
                                      count * 8, value));
}

/**
 * @brief Account for or emit Rational tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Rejects negative and NaN values with an error in both passes, then converts
 * value with DoubleToRational() into two uint32_t components, byte-swapped when
 * TIFF_SWAB is set. Sizing adds 8 bytes of payload in classic TIFF and none in
 * BigTIFF, where the value is inline. A failed emission can leave dir shifted
 * and payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] value Value to write.
 * @return One on success; zero for a negative or NaN value or, in classic TIFF,
 * a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedRational(TIFF *tif, uint32_t *ndir,
                                                TIFFDirEntry *dir, uint16_t tag,
                                                double value)
{
    static const char module[] = "TIFFWriteDirectoryTagCheckedRational";
    uint32_t m[2];
    assert(sizeof(uint32_t) == 4);
    if (value < 0)
    {
        TIFFErrorExtR(tif, module, "Negative value is illegal");
        return 0;
    }
    else if (isnan(value))
    {
        TIFFErrorExtR(tif, module, "Not-a-number value is illegal");
        return 0;
    }

    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        tif->tif_dir.td_dirdatasize_write +=
            (tif->tif_flags & TIFF_BIGTIFF) ? 0 : 0x8U;
        (*ndir)++;
        return 1;
    }

    DoubleToRational(tif, value, &m[0], &m[1]);

    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabLong(&m[0]);
        TIFFSwabLong(&m[1]);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_RATIONAL, 1, 8,
                                      &m[0]));
}

/**
 * @brief Account for or emit Rational array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Converts each element with DoubleToRational() into a temporary buffer of
 * numerator/denominator pairs (emission pass only) and writes them as RATIONAL,
 * byte-swapped when TIFF_SWAB is set. A negative or NaN element is reported by
 * DoubleToRational() and written as 0/0 without failing. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count float values; not modified. Not accessed by
 * the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (reported as an
 * error), on allocation failure, or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedRationalArray(TIFF *tif, uint32_t *ndir,
                                                     TIFFDirEntry *dir,
                                                     uint16_t tag,
                                                     uint32_t count,
                                                     float *value)
{
    static const char module[] = "TIFFWriteDirectoryTagCheckedRationalArray";
    uint32_t *m;
    float *na;
    uint32_t *nb;
    uint32_t nc;
    int o;
    if (count > UINT32_MAX / 8)
    {
        TIFFErrorExtR(tif, module,
                      "Tag %" PRIu16 ": count %" PRIu32
                      " exceeds maximum of %" PRIu32 " entries",
                      tag, count, UINT32_MAX / 8);
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count * 2, sizeof(uint32_t), ndir);
        return 1;
    }
    m = (uint32_t *)_TIFFCheckMalloc(tif, count, 2 * sizeof(uint32_t),
                                     "for rational array");
    if (m == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }
    for (na = value, nb = m, nc = 0; nc < count; na++, nb += 2, nc++)
    {
        DoubleToRational(tif, (double)*na, &nb[0], &nb[1]);
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong(m, (tmsize_t)count * 2);
    }
    o = TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_RATIONAL, count,
                                  count * 8, &m[0]);
    _TIFFfreeExt(tif, m);
    return (o);
}

/**
 * @brief Account for or emit Srational array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Converts each element with DoubleToSrational() into a temporary buffer of
 * numerator/denominator pairs (emission pass only) and writes them as
 * SRATIONAL, byte-swapped when TIFF_SWAB is set. NaN elements are reported by
 * DoubleToSrational() and written as 0/0 without failing. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count float values; not modified. Not accessed by
 * the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (reported as an
 * error), on allocation failure, or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedSrationalArray(TIFF *tif, uint32_t *ndir,
                                                      TIFFDirEntry *dir,
                                                      uint16_t tag,
                                                      uint32_t count,
                                                      float *value)
{
    static const char module[] = "TIFFWriteDirectoryTagCheckedSrationalArray";
    int32_t *m;
    float *na;
    int32_t *nb;
    uint32_t nc;
    int o;
    if (count > UINT32_MAX / 8)
    {
        TIFFErrorExtR(tif, module,
                      "Tag %" PRIu16 ": count %" PRIu32
                      " exceeds maximum of %" PRIu32 " entries",
                      tag, count, UINT32_MAX / 8);
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count * 2, sizeof(int32_t), ndir);
        return 1;
    }
    m = (int32_t *)_TIFFCheckMalloc(tif, count, 2 * sizeof(int32_t),
                                    "for srational array");
    if (m == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }
    for (na = value, nb = m, nc = 0; nc < count; na++, nb += 2, nc++)
    {
        DoubleToSrational(tif, (double)*na, &nb[0], &nb[1]);
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong((uint32_t *)m, (tmsize_t)count * 2);
    }
    o = TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_SRATIONAL, count,
                                  count * 8, &m[0]);
    _TIFFfreeExt(tif, m);
    return (o);
}

/*-- Rational2Double: additional write functions for double arrays */
/**
 * @brief Account for or emit RationalDouble array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Converts each element with DoubleToRational() into a temporary buffer of
 * numerator/denominator pairs (emission pass only) and writes them as RATIONAL,
 * byte-swapped when TIFF_SWAB is set. A negative or NaN element is reported by
 * DoubleToRational() and written as 0/0 without failing. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count double values; not modified. Not accessed by
 * the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (reported as an
 * error), on allocation failure, or on a size or I/O error during emission.
 */
static int
TIFFWriteDirectoryTagCheckedRationalDoubleArray(TIFF *tif, uint32_t *ndir,
                                                TIFFDirEntry *dir, uint16_t tag,
                                                uint32_t count, double *value)
{
    static const char module[] =
        "TIFFWriteDirectoryTagCheckedRationalDoubleArray";
    uint32_t *m;
    double *na;
    uint32_t *nb;
    uint32_t nc;
    int o;
    if (count > UINT32_MAX / 8)
    {
        TIFFErrorExtR(tif, module,
                      "Tag %" PRIu16 ": count %" PRIu32
                      " exceeds maximum of %" PRIu32 " entries",
                      tag, count, UINT32_MAX / 8);
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count * 2, sizeof(uint32_t), ndir);
        return 1;
    }
    m = (uint32_t *)_TIFFCheckMalloc(tif, count, 2 * sizeof(uint32_t),
                                     "for rational double array");
    if (m == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }
    for (na = value, nb = m, nc = 0; nc < count; na++, nb += 2, nc++)
    {
        DoubleToRational(tif, *na, &nb[0], &nb[1]);
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong(m, (tmsize_t)count * 2);
    }
    o = TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_RATIONAL, count,
                                  count * 8, &m[0]);
    _TIFFfreeExt(tif, m);
    return (o);
} /*-- TIFFWriteDirectoryTagCheckedRationalDoubleArray() ------- */

/**
 * @brief Account for or emit SrationalDouble array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Converts each element with DoubleToSrational() into a temporary buffer of
 * numerator/denominator pairs (emission pass only) and writes them as
 * SRATIONAL, byte-swapped when TIFF_SWAB is set. NaN elements are reported by
 * DoubleToSrational() and written as 0/0 without failing. Sizing pass (dir
 * NULL): adds any payload too large for the entry to td_dirdatasize_write and
 * increments *ndir. Emission pass: inserts the entry in tag order and writes
 * any out-of-line payload at tif_dataoff through TIFFWriteDirectoryTagData(). A
 * failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in] value Array of count double values; not modified. Not accessed by
 * the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (reported as an
 * error), on allocation failure, or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedSrationalDoubleArray(
    TIFF *tif, uint32_t *ndir, TIFFDirEntry *dir, uint16_t tag, uint32_t count,
    double *value)
{
    static const char module[] =
        "TIFFWriteDirectoryTagCheckedSrationalDoubleArray";
    int32_t *m;
    double *na;
    int32_t *nb;
    uint32_t nc;
    int o;
    if (count > UINT32_MAX / 8)
    {
        TIFFErrorExtR(tif, module,
                      "Tag %" PRIu16 ": count %" PRIu32
                      " exceeds maximum of %" PRIu32 " entries",
                      tag, count, UINT32_MAX / 8);
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count * 2, sizeof(int32_t), ndir);
        return 1;
    }
    m = (int32_t *)_TIFFCheckMalloc(tif, count, 2 * sizeof(int32_t),
                                    "for srational double array");
    if (m == NULL)
    {
        TIFFErrorExtR(tif, module, "Out of memory");
        return (0);
    }
    for (na = value, nb = m, nc = 0; nc < count; na++, nb += 2, nc++)
    {
        DoubleToSrational(tif, *na, &nb[0], &nb[1]);
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong((uint32_t *)m, (tmsize_t)count * 2);
    }
    o = TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_SRATIONAL, count,
                                  count * 8, &m[0]);
    _TIFFfreeExt(tif, m);
    return (o);
} /*--- TIFFWriteDirectoryTagCheckedSrationalDoubleArray() -------- */

/** -----  Rational2Double: Double To Rational Conversion
----------------------------------------------------------
* There is a mathematical theorem to convert real numbers into a rational
(integer fraction) number.
* This is called "continuous fraction" which uses the Euclidean algorithm to
find the greatest common divisor (GCD).
*  (ref. e.g. https://de.wikipedia.org/wiki/Kettenbruch or
https://en.wikipedia.org/wiki/Continued_fraction
*             https://en.wikipedia.org/wiki/Euclidean_algorithm)
* The following functions implement the
* - ToRationalEuclideanGCD()		auxiliary function which mainly
implements euclidean GCD
* - DoubleToRational()			conversion function for un-signed
rationals
* - DoubleToSrational()			conversion function for signed rationals
------------------------------------------------------------------------------------------------------------------*/

/**---- ToRationalEuclideanGCD() -----------------------------------------
* Calculates the rational fractional of a double input value
* using the Euclidean algorithm to find the greatest common divisor (GCD)
------------------------------------------------------------------------*/
/**
 * @def MAX_ITERATIONS
 * @brief Bound the rational approximation loop to 64 iterations.
 * @ingroup libtiff_private_ifd_writing
 *
 * Source-local macro used by ToRationalEuclideanGCD(); it does not bound
 * all setup work.
 */

/**
 * @brief Approximate a nonnegative scalar by bounded rational components.
 * @ingroup libtiff_private_ifd_writing
 *
 * Requires finite nonnegative input within the caller's established
 * magnitude range and distinct writable outputs. Constructs a binary
 * fraction then limits continued-fraction/GCD work to MAX_ITERATIONS, using
 * selected signed/unsigned component bounds and initial precision. Returns
 * unsigned magnitude components without applying a sign. No allocation,
 * handle state, diagnostics, or ownership transfer; unsuitable for
 * NaN/infinite/arbitrary out-of-range input.
 *
 * @param[in] value Finite nonnegative scalar within established converter
 * range.
 * @param[in] blnUseSignedRange Nonzero limits components to INT32_MAX, zero
 * to UINT32_MAX.
 * @param[in] blnUseSmallRange Nonzero uses the smaller initial precision
 * range.
 * @param[out] ullNum Non-NULL numerator magnitude slot.
 * @param[out] ullDenom Non-NULL denominator magnitude slot.
 */
static void ToRationalEuclideanGCD(double value, int blnUseSignedRange,
                                   int blnUseSmallRange, uint64_t *ullNum,
                                   uint64_t *ullDenom)
{
    /* Internally, the integer variables can be bigger than the external ones,
     * as long as the result will fit into the external variable size.
     */
    uint64_t numSum[3] = {0, 1, 0}, denomSum[3] = {1, 0, 0};
    uint64_t aux, bigNum, bigDenom;
    uint64_t returnLimit;
    int i;
    uint64_t nMax;
    double fMax;
    unsigned long maxDenom;
    /*-- nMax and fMax defines the initial accuracy of the starting fractional,
     *   or better, the highest used integer numbers used within the starting
     * fractional (bigNum/bigDenom). There are two approaches, which can
     * accidentally lead to different accuracies just depending on the value.
     *   Therefore, blnUseSmallRange steers this behavior.
     *   For long long nMax = ((9223372036854775807-1)/2); for long nMax =
     * ((2147483647-1)/2);
     */
    if (blnUseSmallRange)
    {
        nMax = (uint64_t)((2147483647 - 1) / 2); /* for ULONG range */
    }
    else
    {
        nMax = ((9223372036854775807 - 1) / 2); /* for ULLONG range */
    }
    fMax = (double)nMax;

    /*-- For the Euclidean GCD define the denominator range, so that it stays
     * within size of unsigned long variables. maxDenom should be LONG_MAX for
     * negative values and ULONG_MAX for positive ones. Also the final returned
     * value of ullNum and ullDenom is limited according to signed- or
     * unsigned-range.
     */
    if (blnUseSignedRange)
    {
        maxDenom = 2147483647UL; /*LONG_MAX = 0x7FFFFFFFUL*/
        returnLimit = maxDenom;
    }
    else
    {
        maxDenom = 0xFFFFFFFFUL; /*ULONG_MAX = 0xFFFFFFFFUL*/
        returnLimit = maxDenom;
    }

    /*-- First generate a rational fraction (bigNum/bigDenom) which represents
     *the value as a rational number with the highest accuracy. Therefore,
     *uint64_t (uint64_t) is needed. This rational fraction is then reduced
     *using the Euclidean algorithm to find the greatest common divisor (GCD).
     *   bigNum   = big numinator of value without fraction (or cut residual
     *fraction) bigDenom = big denominator of value
     *-- Break-criteria so that uint64_t cast to "bigNum" introduces no error
     *and bigDenom has no overflow, and stop with enlargement of fraction when
     *the double-value of it reaches an integer number without fractional part.
     */
    bigDenom = 1;
    while ((!TIFF_DOUBLE_EQ(value, floor(value))) && (value < fMax) &&
           (bigDenom < nMax))
    {
        bigDenom <<= 1;
        value *= 2;
    }
    bigNum = (uint64_t)value;

    /*-- Start Euclidean algorithm to find the greatest common divisor (GCD) --
     */
#define MAX_ITERATIONS 64
    for (i = 0; i < MAX_ITERATIONS; i++)
    {
        uint64_t val;
        /* if bigDenom is not zero, calculate integer part of fraction. */
        if (bigDenom == 0)
        {
            break;
        }
        val = bigNum / bigDenom;

        /* Set bigDenom to reminder of bigNum/bigDenom and bigNum to previous
         * denominator bigDenom. */
        aux = bigNum;
        bigNum = bigDenom;
        bigDenom = aux % bigDenom;

        /* calculate next denominator and check for its given maximum */
        aux = val;
        if (denomSum[1] * val + denomSum[0] >= maxDenom)
        {
            aux = (maxDenom - denomSum[0]) / denomSum[1];
            if (aux * 2 >= val || denomSum[1] >= maxDenom)
            {
                i = (MAX_ITERATIONS +
                     1); /* exit but execute rest of for-loop */
            }
            else
            {
                break;
            }
        }
        /* calculate next numerator to numSum2 and save previous one to numSum0;
         * numSum1 just copy of numSum2. */
        numSum[2] = aux * numSum[1] + numSum[0];
        numSum[0] = numSum[1];
        numSum[1] = numSum[2];
        /* calculate next denominator to denomSum2 and save previous one to
         * denomSum0; denomSum1 just copy of denomSum2. */
        denomSum[2] = aux * denomSum[1] + denomSum[0];
        denomSum[0] = denomSum[1];
        denomSum[1] = denomSum[2];
    }

    /*-- Check and adapt for final variable size and return values; reduces
     * internal accuracy; denominator is kept in ULONG-range with maxDenom -- */
    while (numSum[1] > returnLimit || denomSum[1] > returnLimit)
    {
        numSum[1] = numSum[1] / 2;
        denomSum[1] = denomSum[1] / 2;
    }

    /* return values */
    *ullNum = numSum[1];
    *ullDenom = denomSum[1];

} /*-- ToRationalEuclideanGCD() -------------- */

/**---- DoubleToRational() -----------------------------------------------
* Calculates the rational fractional of a double input value
* for UN-SIGNED rationals,
* using the Euclidean algorithm to find the greatest common divisor (GCD)
------------------------------------------------------------------------*/
/**
 * @brief Convert a double into unsigned 32-bit rational components.
 * @ingroup libtiff_private_ifd_writing
 *
 * Negative/NaN input reports an error through the handle and returns
 * zero/zero. Above UINT32_MAX returns maximum/zero without a diagnostic.
 * Exact integers use denominator one; tiny positive values use
 * zero/UINT32_MAX. Otherwise compares two bounded GCD approximations. No
 * allocation/ownership transfer or handle state change. Internal
 * range-invariant violations report an error through the handle and produce
 * maximum/zero; diagnostics are not a caller-visible status result.
 *
 * @param[in] tif Handle whose error handler receives the diagnostics.
 * @param[in] value Scalar to encode, including documented
 * negative/NaN/overflow cases.
 * @param[out] num Non-NULL numerator slot, distinct from denom.
 * @param[out] denom Non-NULL denominator slot; zero is a sentinel rather
 * than guaranteed finite quotient.
 */
static void DoubleToRational(TIFF *tif, double value, uint32_t *num,
                             uint32_t *denom)
{
    /*---- UN-SIGNED RATIONAL ---- */
    double dblDiff, dblDiff2;
    uint64_t ullNum, ullDenom, ullNum2, ullDenom2;

    /*-- Check for negative values. If so it is an error. */
    /* Test written that way to catch NaN */
    if (!(value >= 0))
    {
        *num = *denom = 0;
        TIFFErrorExtR(tif, "DoubleToRational",
                      isnan(value)
                          ? " NaN given for Unsigned Rational; written as 0/0."
                          : " Negative Value for Unsigned Rational given.");
        return;
    }

    /*-- Check for too big numbers (> ULONG_MAX) -- */
    if (value > 0xFFFFFFFFUL)
    {
        *num = 0xFFFFFFFFU;
        *denom = 0;
        return;
    }
    /*-- Check for easy integer numbers -- */
    if (TIFF_DOUBLE_EQ(value, (double)(uint32_t)value))
    {
        *num = (uint32_t)value;
        *denom = 1;
        return;
    }
    /*-- Check for too small numbers for "unsigned long" type rationals -- */
    if (value < 1.0 / (double)0xFFFFFFFFUL)
    {
        *num = 0;
        *denom = 0xFFFFFFFFU;
        return;
    }

    /*-- There are two approaches using the Euclidean algorithm,
     *   which can accidentally lead to different accuracies just depending on
     * the value. Try both and define which one was better.
     */
    ToRationalEuclideanGCD(value, FALSE, FALSE, &ullNum, &ullDenom);
    ToRationalEuclideanGCD(value, FALSE, TRUE, &ullNum2, &ullDenom2);
    /*-- Double-Check, that returned values fit into ULONG :*/
    if (ullNum > 0xFFFFFFFFUL || ullDenom > 0xFFFFFFFFUL ||
        ullNum2 > 0xFFFFFFFFUL || ullDenom2 > 0xFFFFFFFFUL)
    {
        TIFFErrorExtR(tif, "DoubleToRational",
                      " Num or Denom exceeds ULONG: val=%14.6f, num=%12" PRIu64
                      ", denom=%12" PRIu64 " | num2=%12" PRIu64
                      ", denom2=%12" PRIu64 "",
                      value, ullNum, ullDenom, ullNum2, ullDenom2);
        *num = 0xFFFFFFFFU;
        *denom = 0;
        return;
    }

    /* Check, which one has higher accuracy and take that. */
    dblDiff = fabs(value - ((double)ullNum / (double)ullDenom));
    dblDiff2 = fabs(value - ((double)ullNum2 / (double)ullDenom2));
    if (dblDiff < dblDiff2)
    {
        *num = (uint32_t)ullNum;
        *denom = (uint32_t)ullDenom;
    }
    else
    {
        *num = (uint32_t)ullNum2;
        *denom = (uint32_t)ullDenom2;
    }
} /*-- DoubleToRational() -------------- */

/*---- DoubleToSrational() -----------------------------------------------
* Calculates the rational fractional of a double input value
* for SIGNED rationals,
* using the Euclidean algorithm to find the greatest common divisor (GCD)
------------------------------------------------------------------------*/
/**
 * @brief Convert a double into signed 32-bit rational components.
 * @ingroup libtiff_private_ifd_writing
 *
 * NaN reports an error through the handle and returns zero/zero. Encodes
 * sign in numerator for normal values, with a positive denominator. INT32_MIN
 * is exact and gives INT32_MIN/one. Other magnitudes above INT32_MAX,
 * including either infinity, produce INT32_MAX/zero carrying the value's
 * sign. Exact integers use denominator one; tiny magnitudes use
 * zero/INT32_MAX. Otherwise selects the more accurate of two bounded GCD
 * approximations. No allocation/ownership transfer or handle state change.
 * Internal invariant violations report an error through the handle and
 * produce INT32_MAX/zero carrying the value's sign; there is no status
 * result.
 *
 * @param[in] tif Handle whose error handler receives the diagnostics.
 * @param[in] value Scalar to encode, including the documented NaN,
 * infinity and overflow cases.
 * @param[out] num Non-NULL signed numerator slot, distinct from denom.
 * @param[out] denom Non-NULL signed denominator slot; zero may encode
 * overflow.
 */
static void DoubleToSrational(TIFF *tif, double value, int32_t *num,
                              int32_t *denom)
{
    /*---- SIGNED RATIONAL ----*/
    int neg = 1;
    double dblDiff, dblDiff2;
    uint64_t ullNum, ullDenom, ullNum2, ullDenom2;

    /*-- NaN has no rational form, and converting it to an integer below
     * would be undefined behaviour (#1159). */
    if (isnan(value))
    {
        *num = *denom = 0;
        TIFFErrorExtR(tif, "DoubleToSrational",
                      " NaN given for Signed Rational; written as 0/0.");
        return;
    }

    /*-- INT32_MIN is exact, but its magnitude is above INT32_MAX -- */
    if (TIFF_DOUBLE_EQ(value, -2147483648.0))
    {
        *num = INT32_MIN;
        *denom = 1;
        return;
    }

    /*-- Check for negative values and use then the positive one for internal
     * calculations, but take the sign into account before returning. */
    if (value < 0)
    {
        neg = -1;
        value = -value;
    }

    /*-- Check for too big numbers (> LONG_MAX), keeping the sign -- */
    if (value > 0x7FFFFFFFL)
    {
        *num = (int32_t)(neg * 0x7FFFFFFFL);
        *denom = 0;
        return;
    }
    /*-- Check for easy numbers -- */
    if (TIFF_DOUBLE_EQ(value, (double)(int32_t)value))
    {
        *num = (int32_t)(neg * value);
        *denom = 1;
        return;
    }
    /*-- Check for too small numbers for "long" type rationals -- */
    if (value < 1.0 / (double)0x7FFFFFFFL)
    {
        *num = 0;
        *denom = 0x7FFFFFFFL;
        return;
    }

    /*-- There are two approaches using the Euclidean algorithm,
     *   which can accidentally lead to different accuracies just depending on
     * the value. Try both and define which one was better. Furthermore, set
     * behavior of ToRationalEuclideanGCD() to the range of signed-long.
     */
    ToRationalEuclideanGCD(value, TRUE, FALSE, &ullNum, &ullDenom);
    ToRationalEuclideanGCD(value, TRUE, TRUE, &ullNum2, &ullDenom2);
    /*-- Double-Check, that returned values fit into LONG :*/
    if (ullNum > 0x7FFFFFFFL || ullDenom > 0x7FFFFFFFL ||
        ullNum2 > 0x7FFFFFFFL || ullDenom2 > 0x7FFFFFFFL)
    {
        TIFFErrorExtR(tif, "DoubleToSrational",
                      " Num or Denom exceeds LONG: val=%14.6f, num=%12" PRIu64
                      ", denom=%12" PRIu64 " | num2=%12" PRIu64
                      ", denom2=%12" PRIu64 "",
                      neg * value, ullNum, ullDenom, ullNum2, ullDenom2);
        *num = (int32_t)(neg * 0x7FFFFFFFL);
        *denom = 0;
        return;
    }

    /* Check, which one has higher accuracy and take that. */
    dblDiff = fabs(value - ((double)ullNum / (double)ullDenom));
    dblDiff2 = fabs(value - ((double)ullNum2 / (double)ullDenom2));
    if (dblDiff < dblDiff2)
    {
        *num = (int32_t)(neg * (long)ullNum);
        *denom = (int32_t)ullDenom;
    }
    else
    {
        *num = (int32_t)(neg * (long)ullNum2);
        *denom = (int32_t)ullDenom2;
    }
} /*-- DoubleToSrational() --------------*/

/**
 * @brief Account for or emit Float array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as FLOAT. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). The emission pass converts
 * value in place to IEEE format with TIFFCvtNativeToIEEEFloat() (a no-op on
 * IEEE hosts) and, when TIFF_SWAB is set, byte-swaps it in place; value is not
 * restored. A failed emission can leave dir shifted and payload bytes written
 * without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count float values; converted and byte-swapped
 * in place by the emission pass. Not accessed by the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/4 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedFloatArray(TIFF *tif, uint32_t *ndir,
                                                  TIFFDirEntry *dir,
                                                  uint16_t tag, uint32_t count,
                                                  float *value)
{
    assert(sizeof(float) == 4);
    if (count > UINT32_MAX / 4)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 4, ndir);
        return 1;
    }
    TIFFCvtNativeToIEEEFloat(tif, count, value);
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfFloat(value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_FLOAT, count,
                                      count * 4, value));
}

/**
 * @brief Account for or emit Double array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as DOUBLE. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). The emission pass converts
 * value in place to IEEE format with TIFFCvtNativeToIEEEDouble() (a no-op on
 * IEEE hosts) and, when TIFF_SWAB is set, byte-swaps it in place; value is not
 * restored. A failed emission can leave dir shifted and payload bytes written
 * without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count double values; converted and byte-swapped
 * in place by the emission pass. Not accessed by the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedDoubleArray(TIFF *tif, uint32_t *ndir,
                                                   TIFFDirEntry *dir,
                                                   uint16_t tag, uint32_t count,
                                                   double *value)
{
    assert(sizeof(double) == 8);
    if (count > UINT32_MAX / 8)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 8, ndir);
        return 1;
    }
    TIFFCvtNativeToIEEEDouble(tif, count, value);
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfDouble(value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_DOUBLE, count,
                                      count * 8, value));
}

/**
 * @brief Account for or emit Ifd array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as IFD. Sizing pass (dir NULL): adds any payload too
 * large for the entry to td_dirdatasize_write and increments *ndir. Emission
 * pass: inserts the entry in tag order and writes any out-of-line payload at
 * tif_dataoff through TIFFWriteDirectoryTagData(). When the file byte order
 * differs from the host (TIFF_SWAB), the emission pass byte-swaps value in
 * place and does not restore it. A failed emission can leave dir shifted and
 * payload bytes written without incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint32_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set. Not accessed by the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/4 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedIfdArray(TIFF *tif, uint32_t *ndir,
                                                TIFFDirEntry *dir, uint16_t tag,
                                                uint32_t count, uint32_t *value)
{
    if (count > UINT32_MAX / 4)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 4, ndir);
        return 1;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong(value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_IFD, count,
                                      count * 4, value));
}

/**
 * @brief Account for or emit Ifd8 array tag data.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes count values as IFD8. Requires BigTIFF, which is checked only by
 * assert(). Sizing pass (dir NULL): adds any payload too large for the entry to
 * td_dirdatasize_write and increments *ndir. Emission pass: inserts the entry
 * in tag order and writes any out-of-line payload at tif_dataoff through
 * TIFFWriteDirectoryTagData(). When the file byte order differs from the host
 * (TIFF_SWAB), the emission pass byte-swaps value in place and does not restore
 * it. A failed emission can leave dir shifted and payload bytes written without
 * incrementing *ndir; nothing is rolled back.
 *
 * @param[in,out] tif Handle whose directory is being written.
 * @param[in,out] ndir Running entry count; incremented by one when the entry is
 * counted or inserted.
 * @param[in,out] dir NULL for the sizing pass, or the tag-sorted entry array
 * with room for one more entry after the first *ndir entries.
 * @param[in] tag Tag number; must not already be present in dir.
 * @param[in] count Number of elements in value.
 * @param[in,out] value Array of count uint64_t values; byte-swapped in place by
 * the emission pass when TIFF_SWAB is set. Not accessed by the sizing pass.
 * @return One on success; zero if count exceeds UINT32_MAX/8 (no diagnostic),
 * or on a size or I/O error during emission.
 */
static int TIFFWriteDirectoryTagCheckedIfd8Array(TIFF *tif, uint32_t *ndir,
                                                 TIFFDirEntry *dir,
                                                 uint16_t tag, uint32_t count,
                                                 uint64_t *value)
{
    assert(tif->tif_flags & TIFF_BIGTIFF);
    if (count > UINT32_MAX / 8)
    {
        return (0);
    }
    if (dir == NULL) /* Just evaluate IFD data size and increment ndir. */
    {
        EvaluateIFDdatasizeWrite(tif, count, 8, ndir);
        return 1;
    }
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabArrayOfLong8(value, count);
    }
    return (TIFFWriteDirectoryTagData(tif, ndir, dir, tag, TIFF_IFD8, count,
                                      count * 8, value));
}

/**
 * @brief Insert one sorted IFD entry and emit its raw payload.
 * @ingroup libtiff_private_ifd_writing
 *
 * Requires non-NULL dir with capacity and a unique tag; shifts existing
 * entries before payload I/O. Copies inline bytes or writes external bytes
 * at tif_dataoff, checks wrap/classic size and the external 2 GiB ceiling,
 * and aligns the next payload offset. Caller supplies already
 * encoded/file-order data; this helper only swaps the stored external
 * offset. Does not allocate or take ownership. On failure dir may already
 * be shifted/initialised and file bytes/position may change even though
 * *ndir was not incremented. Diagnostics accompany detected size/seek/write
 * failures; no rollback.
 *
 * @param[in,out] tif Non-NULL live handle with matching schema/state;
 * serialise access externally.
 * @param[in,out] ndir Non-NULL populated-entry count, incremented only on
 * successful completion.
 * @param[in,out] dir Writable borrowed sorted entry array with one spare
 * slot.
 * @param[in] tag Unique on-disk tag number.
 * @param[in] datatype File data-type code.
 * @param[in] count File element count.
 * @param[in] datalength Representable raw byte extent, consistent with file
 * type/count.
 * @param[in] data Readable borrowed file-order bytes; NULL is only
 * appropriate for a zero/placeholder inline payload.
 * @return One after insertion/payload completion, zero on detected size/I/O
 * failure; prior insertion/file effects are retained.
 */
static int TIFFWriteDirectoryTagData(TIFF *tif, uint32_t *ndir,
                                     TIFFDirEntry *dir, uint16_t tag,
                                     uint16_t datatype, uint32_t count,
                                     uint32_t datalength, void *data)
{
    static const char module[] = "TIFFWriteDirectoryTagData";
    uint32_t m;
    m = 0;
    while (m < (*ndir))
    {
        assert(dir[m].tdir_tag != tag);
        if (dir[m].tdir_tag > tag)
        {
            break;
        }
        m++;
    }
    if (m < (*ndir))
    {
        uint32_t n;
        for (n = *ndir; n > m; n--)
        {
            dir[n] = dir[n - 1];
        }
    }
    dir[m].tdir_tag = tag;
    dir[m].tdir_type = datatype;
    dir[m].tdir_count = count;
    dir[m].tdir_offset.toff_long8 = 0;
    if (datalength <= ((tif->tif_flags & TIFF_BIGTIFF) ? 0x8U : 0x4U))
    {
        if (data && datalength)
        {
            _TIFFmemcpy(&dir[m].tdir_offset, data, datalength);
        }
    }
    else
    {
        uint64_t na, nb;
        na = tif->tif_dataoff;
        nb = na + datalength;
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            nb = (uint32_t)nb;
        }
        if ((nb < na) || (nb < datalength))
        {
            TIFFErrorExtR(tif, module, "Maximum TIFF file size exceeded");
            return (0);
        }
        if (!SeekOK(tif, na))
        {
            TIFFErrorExtR(tif, module, "IO error writing tag data");
            return (0);
        }
        if (datalength >= 0x80000000UL)
        {
            TIFFErrorExtR(tif, module,
                          "libtiff does not allow writing more than 2147483647 "
                          "bytes in a tag");
            return (0);
        }
        if (!WriteOK(tif, data, (tmsize_t)datalength))
        {
            TIFFErrorExtR(tif, module, "IO error writing tag data");
            return (0);
        }
        tif->tif_dataoff = nb;
        if (tif->tif_dataoff & 1)
        {
            tif->tif_dataoff++;
        }
        if (!(tif->tif_flags & TIFF_BIGTIFF))
        {
            uint32_t o;
            o = (uint32_t)na;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&o);
            }
            _TIFFmemcpy(&dir[m].tdir_offset, &o, 4);
        }
        else
        {
            dir[m].tdir_offset.toff_long8 = na;
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&dir[m].tdir_offset.toff_long8);
            }
        }
    }
    (*ndir)++;
    return (1);
}

/**
 * @brief Choose the offset of a new IFD and find where its link goes.
 * @ingroup libtiff_private_ifd_writing
 *
 * Sets tif_diroff to the next even offset at the end of the file. The link is
 * written by TIFFLinkDirectory() after the directory itself; nothing is
 * written here. The link goes to the next pending SubIFD slot (TIFF_INSUBIFD),
 * to the file header if the file has no directory yet, or to the last IFD of
 * the main chain. The search starts from the cached offset of the last IFD
 * where that is known. It can seek/read, allocate map entries and dispatch
 * diagnostics, and is not general malformed-chain validation. On failure
 * tif_diroff may have been changed: the caller resets it.
 *
 * @param[in,out] tif Non-NULL writable, seekable live handle; serialise access
 * externally.
 * @param[out] linkoff File offset at which the offset of the new IFD is to be
 * written.
 * @param[out] ndir Number of main IFDs before the new one; zero if the link
 * goes to the file header or to a SubIFD slot.
 * @return One when the place was found, zero on detected end-of-file seek or
 * count/link read failure, BigTIFF count rejection, or
 * IFD-loop/directory-count rejection by _TIFFCheckDirNumberAndOffset().
 */
static int TIFFLocateDirectoryLink(TIFF *tif, uint64_t *linkoff, tdir_t *ndir)
{
    static const char module[] = "TIFFLocateDirectoryLink";
    const int isbig = (tif->tif_flags & TIFF_BIGTIFF) != 0;
    uint64_t nextdir;
    tdir_t dirn = 0;

    const toff_t end_offset = TIFFSeekFile(tif, 0, SEEK_END);
    if (end_offset == (toff_t)-1)
    {
        TIFFErrorExtR(tif, module,
                      "Error seeking to end of file before linking directory");
        return 0;
    }
    tif->tif_diroff = (end_offset + 1) & (~((toff_t)1));
    *ndir = 0;

    /*
     * Handle SubIFDs
     */
    if (tif->tif_flags & TIFF_INSUBIFD)
    {
        *linkoff = tif->tif_subifdoff;
        return (1);
    }

    /*
     * Handle main-IFDs
     */
    nextdir = isbig ? tif->tif_header.big.tiff_diroff
                    : tif->tif_header.classic.tiff_diroff;
    if (nextdir == 0)
    {
        /*
         * First directory, overwrite offset in header.
         */
        *linkoff = isbig ? 8 : 4;
        return (1);
    }
    /*
     * Not the first directory, search to the last and append.
     */
    if (tif->tif_lastdiroff != 0 &&
        _TIFFGetDirNumberFromOffset(tif, tif->tif_lastdiroff, &dirn))
    {
        /* Start searching from the lastely written IFD. Thus get its IFD
         * number. */
        nextdir = tif->tif_lastdiroff;
    }
    else
    {
        dirn = 0; /* start searching from the first IFD */
    }

    while (1)
    {
        uint64_t nextnextdir;

        /* Update IDF loop list and check for IFD loop. */
        if (!_TIFFCheckDirNumberAndOffset(tif, dirn, nextdir))
        {
            TIFFErrorExtR(tif, module, "Error IFD loop detected");
            return 0; /* bad offset (IFD looping or more than
                         TIFF_MAX_DIR_COUNT IFDs) */
        }
        if (!isbig)
        {
            uint16_t dircount;
            uint32_t nextdir32;
            if (!SeekOK(tif, nextdir) || !ReadOK(tif, &dircount, 2))
            {
                TIFFErrorExtR(tif, module, "Error fetching directory count");
                return (0);
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabShort(&dircount);
            }
            *linkoff = nextdir + 2 + (uint64_t)dircount * 12;
            if (!SeekOK(tif, *linkoff) || !ReadOK(tif, &nextdir32, 4))
            {
                TIFFErrorExtR(tif, module, "Error fetching directory link");
                return (0);
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong(&nextdir32);
            }
            nextnextdir = nextdir32;
        }
        else
        {
            uint64_t dircount64;
            if (!SeekOK(tif, nextdir) || !ReadOK(tif, &dircount64, 8))
            {
                TIFFErrorExtR(tif, module, "Error fetching directory count");
                return (0);
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&dircount64);
            }
            if (dircount64 > 0xFFFF)
            {
                TIFFErrorExtR(tif, module,
                              "Sanity check on tag count failed, "
                              "likely corrupt TIFF");
                return (0);
            }
            *linkoff = nextdir + 8 + dircount64 * 20;
            if (!SeekOK(tif, *linkoff) || !ReadOK(tif, &nextnextdir, 8))
            {
                TIFFErrorExtR(tif, module, "Error fetching directory link");
                return (0);
            }
            if (tif->tif_flags & TIFF_SWAB)
            {
                TIFFSwabLong8(&nextnextdir);
            }
        }
        dirn++;
        if (nextnextdir == 0)
        {
            break;
        }
        nextdir = nextnextdir;
    }
    *ndir = dirn;
    return (1);
}

/*
 * Link the current directory into the directory chain for the file.
 */
/**
 * @brief Link a new IFD, already written at tif_diroff, into the file.
 * @ingroup libtiff_private_ifd_writing
 *
 * Writes tif_diroff at the place found by TIFFLocateDirectoryLink(). Only
 * when that has succeeded, updates the handle: the next SubIFD slot, or the
 * cached first (for the header) and last directory offsets and, for a
 * directory not yet written, the main IFD count. A failed write changes no
 * handle state. Dispatches diagnostics; allocates nothing.
 *
 * @param[in,out] tif Non-NULL writable, seekable live handle, in the state in
 * which TIFFLocateDirectoryLink() left it; serialise access externally.
 * @param[in] linkoff File offset at which to write the link.
 * @param[in] ndir Number of main IFDs before the new one; zero if linkoff is
 * in the file header or a SubIFD slot.
 * @return One after the link was written, zero on seek or write failure, when
 * the link in the file may have been partly overwritten.
 */
static int TIFFLinkDirectory(TIFF *tif, uint64_t linkoff, tdir_t ndir)
{
    static const char module[] = "TIFFLinkDirectory";
    const int isbig = (tif->tif_flags & TIFF_BIGTIFF) != 0;
    int ok = SeekOK(tif, linkoff);

    if (ok && !isbig)
    {
        uint32_t m = (uint32_t)tif->tif_diroff;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&m);
        }
        ok = WriteOK(tif, &m, 4);
    }
    else if (ok)
    {
        uint64_t m = tif->tif_diroff;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&m);
        }
        ok = WriteOK(tif, &m, 8);
    }

    if (tif->tif_flags & TIFF_INSUBIFD)
    {
        if (!ok)
        {
            TIFFErrorExtR(tif, module, "Error writing SubIFD directory link");
            return (0);
        }
        /*
         * Advance to the next SubIFD or, if this is
         * the last one configured, reverting back to the
         * normal directory linkage is done in TIFFWriteDirectorySec()
         * by tif->tif_flags &= ~TIFF_INSUBIFD;.
         */
        if (--tif->tif_nsubifd)
        {
            tif->tif_subifdoff += isbig ? 8 : 4;
        }
        return (1);
    }

    if (ndir == 0)
    {
        if (!ok)
        {
            TIFFErrorExtR(tif, module, "%s: Error writing TIFF header",
                          tif->tif_name);
            return (0);
        }
        if (isbig)
        {
            tif->tif_header.big.tiff_diroff = tif->tif_diroff;
        }
        else
        {
            tif->tif_header.classic.tiff_diroff = (uint32_t)tif->tif_diroff;
        }
    }
    else if (!ok)
    {
        TIFFErrorExtR(tif, module, "Error writing directory link");
        return (0);
    }
    tif->tif_lastdiroff = tif->tif_diroff;

    /* Offset of next IFD is written to file.
     * Update number of main-IFDs in file.
     * However, tif_curdircount shall count only newly written main-IFDs with
     * entries and not only number of linked offsets! Thus, tif_curdircount is
     * incremented at the end of TIFFWriteDirectorySec().
     * TIFF_NON_EXISTENT_DIR_NUMBER means 'dont know number of IFDs'
     * 0 means 'empty file opened for writing, but no IFD written yet' */
    if (!tif->tif_dir.td_iswrittentofile)
    {
        tif->tif_curdircount = ndir;
    }
    return (1);
}

/************************************************************************/
/*                          TIFFRewriteField()                          */
/*                                                                      */
/*      Rewrite a field in the directory on disk without regard to      */
/*      updating the TIFF directory structure in memory.  Currently     */
/*      only supported for field that already exist in the on-disk      */
/*      directory.  Mainly used for updating stripoffset /              */
/*      stripbytecount values after the directory is already on         */
/*      disk.                                                           */
/*                                                                      */
/*      Returns zero on failure, and one on success.                    */
/************************************************************************/

int _TIFFRewriteField(TIFF *tif, uint16_t tag, TIFFDataType in_datatype,
                      tmsize_t count, void *data)
{
    static const char module[] = "_TIFFRewriteField";
    /* const TIFFField* fip = NULL; */
    uint64_t dircount;
    tmsize_t dirsize;
    uint8_t direntry_raw[20];
    int found = 0;
    uint16_t entry_tag = 0;
    uint16_t entry_type = 0;
    uint64_t entry_count = 0;
    uint64_t entry_offset = 0;
    int value_in_entry = 0;
    uint64_t read_offset;
    uint8_t *buf_to_write = NULL;
    TIFFDataType datatype;

    /* -------------------------------------------------------------------- */
    /*      Find field definition.                                          */
    /* -------------------------------------------------------------------- */
    /*fip =*/TIFFFindField(tif, tag, TIFF_ANY);

    /* -------------------------------------------------------------------- */
    /*      Do some checking this is a straight forward case.               */
    /* -------------------------------------------------------------------- */
    if (isMapped(tif))
    {
        TIFFErrorExtR(tif, module,
                      "Memory mapped files not currently supported for "
                      "this operation.");
        return 0;
    }

    if (tif->tif_diroff == 0)
    {
        TIFFErrorExtR(
            tif, module,
            "Attempt to reset field on directory not already on disk.");
        return 0;
    }

    /* -------------------------------------------------------------------- */
    /*      Read the directory entry count.                                 */
    /* -------------------------------------------------------------------- */
    if (!SeekOK(tif, tif->tif_diroff))
    {
        TIFFErrorExtR(tif, module, "%s: Seek error accessing TIFF directory",
                      tif->tif_name);
        return 0;
    }

    read_offset = tif->tif_diroff;

    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        uint16_t dircount16;
        if (!ReadOK(tif, &dircount16, sizeof(uint16_t)))
        {
            TIFFErrorExtR(tif, module, "%s: Can not read TIFF directory count",
                          tif->tif_name);
            return 0;
        }
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabShort(&dircount16);
        }
        dircount = dircount16;
        dirsize = 12;
        read_offset += 2;
    }
    else
    {
        if (!ReadOK(tif, &dircount, sizeof(uint64_t)))
        {
            TIFFErrorExtR(tif, module, "%s: Can not read TIFF directory count",
                          tif->tif_name);
            return 0;
        }
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&dircount);
        }
        dirsize = 20;
        read_offset += 8;
    }

    /* -------------------------------------------------------------------- */
    /*      Read through directory to find target tag.  The scan stops      */
    /*      after the last entry, so that bytes following the directory     */
    /*      are never mistaken for an entry.                                */
    /* -------------------------------------------------------------------- */
    for (; dircount > 0; dircount--)
    {
        if (!ReadOK(tif, direntry_raw, dirsize))
        {
            TIFFErrorExtR(tif, module, "%s: Can not read TIFF directory entry.",
                          tif->tif_name);
            return 0;
        }

        memcpy(&entry_tag, direntry_raw + 0, sizeof(uint16_t));
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabShort(&entry_tag);
        }

        if (entry_tag == tag)
        {
            found = 1;
            break;
        }

        read_offset += (uint64_t)dirsize;
    }

    if (!found)
    {
        TIFFErrorExtR(tif, module, "%s: Could not find tag %" PRIu16 ".",
                      tif->tif_name, tag);
        return 0;
    }

    /* -------------------------------------------------------------------- */
    /*      Extract the type, count and offset for this entry.              */
    /* -------------------------------------------------------------------- */
    memcpy(&entry_type, direntry_raw + 2, sizeof(uint16_t));
    if (tif->tif_flags & TIFF_SWAB)
    {
        TIFFSwabShort(&entry_type);
    }

    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        uint32_t value;

        memcpy(&value, direntry_raw + 4, sizeof(uint32_t));
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&value);
        }
        entry_count = value;

        memcpy(&value, direntry_raw + 8, sizeof(uint32_t));
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&value);
        }
        entry_offset = value;
    }
    else
    {
        memcpy(&entry_count, direntry_raw + 4, sizeof(uint64_t));
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&entry_count);
        }

        memcpy(&entry_offset, direntry_raw + 12, sizeof(uint64_t));
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&entry_offset);
        }
    }

    /* -------------------------------------------------------------------- */
    /*      When a dummy tag was written due to TIFFDeferStrileArrayWriting() */
    /* -------------------------------------------------------------------- */
    if (entry_offset == 0 && entry_count == 0 && entry_type == 0)
    {
        if (tag == TIFFTAG_TILEOFFSETS || tag == TIFFTAG_STRIPOFFSETS)
        {
            entry_type =
                (tif->tif_flags & TIFF_BIGTIFF) ? TIFF_LONG8 : TIFF_LONG;
        }
        else
        {
            int write_aslong8 = 1;
            if (count > 1 && tag == TIFFTAG_STRIPBYTECOUNTS)
            {
                write_aslong8 = WriteAsLong8(tif, TIFFStripSize64(tif));
            }
            else if (count > 1 && tag == TIFFTAG_TILEBYTECOUNTS)
            {
                write_aslong8 = WriteAsLong8(tif, TIFFTileSize64(tif));
            }
            if (write_aslong8)
            {
                entry_type = TIFF_LONG8;
            }
            else
            {
                int write_aslong4 = 1;
                if (count > 1 && tag == TIFFTAG_STRIPBYTECOUNTS)
                {
                    write_aslong4 = WriteAsLong4(tif, TIFFStripSize64(tif));
                }
                else if (count > 1 && tag == TIFFTAG_TILEBYTECOUNTS)
                {
                    write_aslong4 = WriteAsLong4(tif, TIFFTileSize64(tif));
                }
                if (write_aslong4)
                {
                    entry_type = TIFF_LONG;
                }
                else
                {
                    entry_type = TIFF_SHORT;
                }
            }
        }
    }

    /* -------------------------------------------------------------------- */
    /*      What data type do we want to write this as?                     */
    /* -------------------------------------------------------------------- */
    if (TIFFDataWidth(in_datatype) == 8 && !(tif->tif_flags & TIFF_BIGTIFF))
    {
        if (in_datatype == TIFF_LONG8)
        {
            datatype = entry_type == TIFF_SHORT ? TIFF_SHORT : TIFF_LONG;
        }
        else if (in_datatype == TIFF_SLONG8)
        {
            datatype = TIFF_SLONG;
        }
        else if (in_datatype == TIFF_IFD8)
        {
            datatype = TIFF_IFD;
        }
        else
        {
            datatype = in_datatype;
        }
    }
    else
    {
        if ((in_datatype == TIFF_LONG8 &&
             (entry_type == TIFF_SHORT || entry_type == TIFF_LONG ||
              entry_type == TIFF_LONG8)) ||
            (in_datatype == TIFF_SLONG8 &&
             (entry_type == TIFF_SLONG || entry_type == TIFF_SLONG8)) ||
            (in_datatype == TIFF_IFD8 &&
             (entry_type == TIFF_IFD || entry_type == TIFF_IFD8)))
        {
            datatype = (TIFFDataType)entry_type;
        }
        else
        {
            datatype = in_datatype;
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Prepare buffer of actual data to write.  This includes          */
    /*      swabbing as needed.                                             */
    /* -------------------------------------------------------------------- */
    /* Allocated, so aligned for the TIFF_ALIGNED_CAST() conversions below. */
    buf_to_write = (uint8_t *)_TIFFCheckMalloc(
        tif, count, TIFFDataWidth(datatype), "for field buffer.");
    if (!buf_to_write)
    {
        return 0;
    }

    if (datatype == in_datatype)
    {
        memcpy(buf_to_write, data,
               (size_t)count * (size_t)TIFFDataWidth(datatype));
    }
    else if (datatype == TIFF_SLONG && in_datatype == TIFF_SLONG8)
    {
        tmsize_t i;

        for (i = 0; i < count; i++)
        {
            TIFF_ALIGNED_CAST(int32_t *, buf_to_write)
            [i] = (int32_t)((int64_t *)data)[i];
            if ((int64_t)TIFF_ALIGNED_CAST(int32_t *, buf_to_write)[i] !=
                ((int64_t *)data)[i])
            {
                _TIFFfreeExt(tif, buf_to_write);
                TIFFErrorExtR(tif, module,
                              "Value exceeds 32bit range of output type.");
                return 0;
            }
        }
    }
    else if ((datatype == TIFF_LONG && in_datatype == TIFF_LONG8) ||
             (datatype == TIFF_IFD && in_datatype == TIFF_IFD8))
    {
        tmsize_t i;

        for (i = 0; i < count; i++)
        {
            TIFF_ALIGNED_CAST(uint32_t *, buf_to_write)
            [i] = (uint32_t)((uint64_t *)data)[i];
            if ((uint64_t)TIFF_ALIGNED_CAST(uint32_t *, buf_to_write)[i] !=
                ((uint64_t *)data)[i])
            {
                _TIFFfreeExt(tif, buf_to_write);
                TIFFErrorExtR(tif, module,
                              "Value exceeds 32bit range of output type.");
                return 0;
            }
        }
    }
    else if (datatype == TIFF_SHORT && in_datatype == TIFF_LONG8)
    {
        tmsize_t i;

        for (i = 0; i < count; i++)
        {
            TIFF_ALIGNED_CAST(uint16_t *, buf_to_write)
            [i] = (uint16_t)((uint64_t *)data)[i];
            if ((uint64_t)TIFF_ALIGNED_CAST(uint16_t *, buf_to_write)[i] !=
                ((uint64_t *)data)[i])
            {
                _TIFFfreeExt(tif, buf_to_write);
                TIFFErrorExtR(tif, module,
                              "Value exceeds 16bit range of output type.");
                return 0;
            }
        }
    }
    else
    {
        TIFFErrorExtR(tif, module, "Unhandled type conversion.");
        return 0;
    }

    if (TIFFDataWidth(datatype) > 1 && (tif->tif_flags & TIFF_SWAB))
    {
        if (TIFFDataWidth(datatype) == 2)
        {
            TIFFSwabArrayOfShort(TIFF_ALIGNED_CAST(uint16_t *, buf_to_write),
                                 count);
        }
        else if (TIFFDataWidth(datatype) == 4)
        {
            TIFFSwabArrayOfLong(TIFF_ALIGNED_CAST(uint32_t *, buf_to_write),
                                count);
        }
        else if (TIFFDataWidth(datatype) == 8)
        {
            TIFFSwabArrayOfLong8(TIFF_ALIGNED_CAST(uint64_t *, buf_to_write),
                                 count);
        }
    }

    /* -------------------------------------------------------------------- */
    /*      Is this a value that fits into the directory entry?             */
    /* -------------------------------------------------------------------- */
    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        if (TIFFDataWidth(datatype) * count <= 4)
        {
            entry_offset = read_offset + 8;
            value_in_entry = 1;
        }
    }
    else
    {
        if (TIFFDataWidth(datatype) * count <= 8)
        {
            entry_offset = read_offset + 12;
            value_in_entry = 1;
        }
    }

    if ((tag == TIFFTAG_TILEOFFSETS || tag == TIFFTAG_STRIPOFFSETS) &&
        tif->tif_dir.td_stripoffset_entry.tdir_count == 0 &&
        tif->tif_dir.td_stripoffset_entry.tdir_type == 0 &&
        tif->tif_dir.td_stripoffset_entry.tdir_offset.toff_long8 == 0)
    {
        tif->tif_dir.td_stripoffset_entry.tdir_type = (uint16_t)datatype;
        tif->tif_dir.td_stripoffset_entry.tdir_count = (uint64_t)count;
    }
    else if ((tag == TIFFTAG_TILEBYTECOUNTS ||
              tag == TIFFTAG_STRIPBYTECOUNTS) &&
             tif->tif_dir.td_stripbytecount_entry.tdir_count == 0 &&
             tif->tif_dir.td_stripbytecount_entry.tdir_type == 0 &&
             tif->tif_dir.td_stripbytecount_entry.tdir_offset.toff_long8 == 0)
    {
        tif->tif_dir.td_stripbytecount_entry.tdir_type = (uint16_t)datatype;
        tif->tif_dir.td_stripbytecount_entry.tdir_count = (uint64_t)count;
    }

    /* -------------------------------------------------------------------- */
    /*      If the tag type, and count match, then we just write it out     */
    /*      over the old values without altering the directory entry at     */
    /*      all.                                                            */
    /* -------------------------------------------------------------------- */
    if (entry_count == (uint64_t)count && entry_type == (uint16_t)datatype)
    {
        if (!SeekOK(tif, entry_offset))
        {
            _TIFFfreeExt(tif, buf_to_write);
            TIFFErrorExtR(tif, module,
                          "%s: Seek error accessing TIFF directory",
                          tif->tif_name);
            return 0;
        }
        if (!WriteOK(tif, buf_to_write, count * TIFFDataWidth(datatype)))
        {
            _TIFFfreeExt(tif, buf_to_write);
            TIFFErrorExtR(tif, module, "Error writing directory link");
            return (0);
        }

        _TIFFfreeExt(tif, buf_to_write);
        return 1;
    }

    /* -------------------------------------------------------------------- */
    /*      Otherwise, we write the new tag data at the end of the file.    */
    /* -------------------------------------------------------------------- */
    if (!value_in_entry)
    {
        entry_offset = TIFFSeekFile(tif, 0, SEEK_END);

        if (!WriteOK(tif, buf_to_write, count * TIFFDataWidth(datatype)))
        {
            _TIFFfreeExt(tif, buf_to_write);
            TIFFErrorExtR(tif, module, "Error writing directory link");
            return (0);
        }
    }
    else
    {
        if (count * TIFFDataWidth(datatype) == 4)
        {
            uint32_t value;
            memcpy(&value, buf_to_write,
                   (size_t)count * (size_t)TIFFDataWidth(datatype));
            entry_offset = value;
        }
        else
        {
            memcpy(&entry_offset, buf_to_write,
                   (size_t)count * (size_t)TIFFDataWidth(datatype));
        }
    }

    _TIFFfreeExt(tif, buf_to_write);
    buf_to_write = 0;

    /* -------------------------------------------------------------------- */
    /*      Adjust the directory entry.                                     */
    /* -------------------------------------------------------------------- */
    entry_type = (uint16_t)datatype;
    entry_count = (uint64_t)count;
    /* direntry_raw is a byte array, so values are swapped before they are
     * copied into it. */
    {
        uint16_t type_value = entry_type;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabShort(&type_value);
        }
        memcpy(direntry_raw + 2, &type_value, sizeof(uint16_t));
    }

    if (!(tif->tif_flags & TIFF_BIGTIFF))
    {
        uint32_t value;

        value = (uint32_t)entry_count;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&value);
        }
        memcpy(direntry_raw + 4, &value, sizeof(uint32_t));

        value = (uint32_t)entry_offset;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong(&value);
        }
        memcpy(direntry_raw + 8, &value, sizeof(uint32_t));
    }
    else
    {
        uint64_t value;

        value = entry_count;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&value);
        }
        memcpy(direntry_raw + 4, &value, sizeof(uint64_t));

        value = entry_offset;
        if (tif->tif_flags & TIFF_SWAB)
        {
            TIFFSwabLong8(&value);
        }
        memcpy(direntry_raw + 12, &value, sizeof(uint64_t));
    }

    /* -------------------------------------------------------------------- */
    /*      Write the directory entry out to disk.                          */
    /* -------------------------------------------------------------------- */
    if (!SeekOK(tif, read_offset))
    {
        TIFFErrorExtR(tif, module, "%s: Seek error accessing TIFF directory",
                      tif->tif_name);
        return 0;
    }

    if (!WriteOK(tif, direntry_raw, dirsize))
    {
        TIFFErrorExtR(tif, module, "%s: Can not write TIFF directory entry.",
                      tif->tif_name);
        return 0;
    }

    return 1;
}
