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
 * TIFF Library
 *
 * Compression Scheme Configuration Support.
 */
/**
 * @file tif_compress.c
 * @brief Register, look up and select compression schemes, and provide the
 * default codec methods.
 */

#include "tiffiop.h"

/**
 * @brief Diagnose an unsupported encoder operation.
 * @ingroup libtiff_private_codecs
 *
 * Looks up the name and invokes handle diagnostics; no buffer access,
 * allocation or pixel I/O.
 *
 * @param[in] tif Non-NULL live handle; td_compression and tif_name are read
 * for the diagnostic and codec state is unchanged.
 * @param[in] method Borrowed method label used only during diagnostics.
 * @return Zero unconditionally, the encoder failure value.
 */
static int TIFFNoEncode(TIFF *tif, const char *method)
{
    static const char module[] = "TIFFNoEncode";
    const TIFFCodec *c = TIFFFindCODEC(tif->tif_dir.td_compression);

    if (c)
    {
        TIFFErrorExtR(tif, module, "%s: %s %s encoding is not implemented",
                      tif->tif_name, c->name, method);
    }
    else
    {
        TIFFErrorExtR(tif, module,
                      "%s: Compression scheme %" PRIu16
                      " %s encoding is not implemented",
                      tif->tif_name, tif->tif_dir.td_compression, method);
    }
    return (0);
}

int _TIFFNoRowEncode(TIFF *tif, uint8_t *pp, tmsize_t cc, uint16_t s)
{
    (void)pp;
    (void)cc;
    (void)s;
    return (TIFFNoEncode(tif, "scanline"));
}

int _TIFFNoStripEncode(TIFF *tif, uint8_t *pp, tmsize_t cc, uint16_t s)
{
    (void)pp;
    (void)cc;
    (void)s;
    return (TIFFNoEncode(tif, "strip"));
}

int _TIFFNoTileEncode(TIFF *tif, uint8_t *pp, tmsize_t cc, uint16_t s)
{
    (void)pp;
    (void)cc;
    (void)s;
    return (TIFFNoEncode(tif, "tile"));
}

/**
 * @brief Diagnose an unsupported decoder operation.
 * @ingroup libtiff_private_codecs
 *
 * Looks up the name and invokes handle diagnostics; no buffer access,
 * allocation or pixel I/O.
 *
 * @param[in] tif Non-NULL live handle; td_compression and tif_name are read
 * for the diagnostic and codec state is unchanged.
 * @param[in] method Borrowed method label used only during diagnostics.
 * @return Zero unconditionally.
 */
static int TIFFNoDecode(TIFF *tif, const char *method)
{
    static const char module[] = "TIFFNoDecode";
    const TIFFCodec *c = TIFFFindCODEC(tif->tif_dir.td_compression);

    if (c)
    {
        TIFFErrorExtR(tif, module, "%s: %s %s decoding is not implemented",
                      tif->tif_name, c->name, method);
    }
    else
    {
        TIFFErrorExtR(tif, module,
                      "%s: Compression scheme %" PRIu16
                      " %s decoding is not implemented",
                      tif->tif_name, tif->tif_dir.td_compression, method);
    }
    return (0);
}

/**
 * @brief Accept a no-op codec tag fixup.
 * @ingroup libtiff_private_codecs
 *
 * Ignores the handle; no state, allocation, I/O, diagnostics or ownership
 * effects.
 *
 * @param[in] tif Handle (ignored).
 * @return One unconditionally.
 */
static int _TIFFNoFixupTags(TIFF *tif)
{
    (void)tif;
    return (1);
}

int _TIFFNoRowDecode(TIFF *tif, uint8_t *pp, tmsize_t cc, uint16_t s)
{
    (void)pp;
    (void)cc;
    (void)s;
    return (TIFFNoDecode(tif, "scanline"));
}

int _TIFFNoStripDecode(TIFF *tif, uint8_t *pp, tmsize_t cc, uint16_t s)
{
    (void)pp;
    (void)cc;
    (void)s;
    return (TIFFNoDecode(tif, "strip"));
}

int _TIFFNoTileDecode(TIFF *tif, uint8_t *pp, tmsize_t cc, uint16_t s)
{
    (void)pp;
    (void)cc;
    (void)s;
    return (TIFFNoDecode(tif, "tile"));
}

int _TIFFNoSeek(TIFF *tif, uint32_t off)
{
    static const char module[] = "_TIFFNoSeek";
    (void)off;
    TIFFErrorExtR(tif, module,
                  "%s: Compression algorithm does not support random access",
                  tif->tif_name);
    return (0);
}

int _TIFFNoPreCode(TIFF *tif, uint16_t s)
{
    (void)tif;
    (void)s;
    return (1);
}

/**
 * @brief Accept a no-op codec setup or completion.
 * @ingroup libtiff_private_codecs
 *
 * Ignores the handle; no state, allocation, I/O, diagnostics or ownership
 * effects.
 *
 * @param[in] tif Handle (ignored).
 * @return One unconditionally.
 */
static int _TIFFtrue(TIFF *tif)
{
    (void)tif;
    return (1);
}
/**
 * @brief Perform no codec close or cleanup work.
 * @ingroup libtiff_private_codecs
 *
 * Ignores the handle; does not free codec state, flush, diagnose, allocate
 * or transfer ownership.
 *
 * @param[in] tif Handle (ignored).
 */
static void _TIFFvoid(TIFF *tif) { (void)tif; }

/**
 * @brief Report an unknown codec compression ratio.
 * @ingroup libtiff_private_codecs
 *
 * No state, allocation, I/O, diagnostics or ownership effects.
 *
 * @param[in] tif Handle (ignored).
 * @return Zero for unknown.
 */
static uint64_t _TIFFDefaultGetMaxCompressionRatio(TIFF *tif)
{
    (void)tif;
    return 0; /* unknown */
}

/**
 * @brief Report the uncompressed ratio of one.
 * @ingroup libtiff_private_codecs
 *
 * No state, allocation, I/O, diagnostics or ownership effects.
 *
 * @param[in] tif Handle (ignored).
 * @return One unconditionally.
 */
static uint64_t _TIFFGetMaxCompressionRatioOne(TIFF *tif)
{
    (void)tif;
    return 1; /* no compression */
}

/**
 * @brief Select the default post-decoding step for the current samples.
 * @ingroup libtiff_private_codecs
 *
 * Installs the byte-swapping routine that the BitsPerSample and
 * SampleFormat setters select for a byte-swapped file, or no post-decoding
 * step when no swapping is needed. Codecs may replace it with their own
 * step, OJPEG when it is initialised and others when they are set up, so it
 * is restored when the codec is reset: otherwise a step left by a previous
 * codec, which may use that codec's freed state, would run after the next
 * decode (#939). No allocation, I/O, diagnostics or ownership effects.
 *
 * @param[in,out] tif Non-NULL live handle whose tif_postdecode is set.
 */
static void SetDefaultPostDecode(TIFF *tif)
{
    const TIFFDirectory *td = &tif->tif_dir;

    tif->tif_postdecode = _TIFFNoPostDecode;
    if ((tif->tif_flags & TIFF_SWAB) == 0)
    {
        return;
    }
    switch (td->td_bitspersample)
    {
        case 16:
            tif->tif_postdecode = _TIFFSwab16BitData;
            break;
        case 24:
            tif->tif_postdecode = _TIFFSwab24BitData;
            break;
        case 32:
            /* A complex integer is two 16-bit values. */
            tif->tif_postdecode = td->td_sampleformat == SAMPLEFORMAT_COMPLEXINT
                                      ? _TIFFSwab16BitData
                                      : _TIFFSwab32BitData;
            break;
        case 64:
            /* A complex value is two 32-bit values. */
            tif->tif_postdecode =
                (td->td_sampleformat == SAMPLEFORMAT_COMPLEXINT ||
                 td->td_sampleformat == SAMPLEFORMAT_COMPLEXIEEEFP)
                    ? _TIFFSwab32BitData
                    : _TIFFSwab64BitData;
            break;
        case 128: /* two 64-bit values */
            tif->tif_postdecode = _TIFFSwab64BitData;
            break;
        default:
            break;
    }
}

void _TIFFSetDefaultCompressionState(TIFF *tif)
{
    SetDefaultPostDecode(tif);
    tif->tif_fixuptags = _TIFFNoFixupTags;
    tif->tif_decodestatus = TRUE;
    tif->tif_setupdecode = _TIFFtrue;
    tif->tif_predecode = _TIFFNoPreCode;
    tif->tif_decoderow = _TIFFNoRowDecode;
    tif->tif_decodestrip = _TIFFNoStripDecode;
    tif->tif_decodetile = _TIFFNoTileDecode;
    tif->tif_encodestatus = TRUE;
    tif->tif_setupencode = _TIFFtrue;
    tif->tif_preencode = _TIFFNoPreCode;
    tif->tif_postencode = _TIFFtrue;
    tif->tif_encoderow = _TIFFNoRowEncode;
    tif->tif_encodestrip = _TIFFNoStripEncode;
    tif->tif_encodetile = _TIFFNoTileEncode;
    tif->tif_close = _TIFFvoid;
    tif->tif_seek = _TIFFNoSeek;
    tif->tif_cleanup = _TIFFvoid;
    tif->tif_defstripsize = _TIFFDefaultStripSize;
    tif->tif_deftilesize = _TIFFDefaultTileSize;
    tif->tif_getmaxcompressionratio = _TIFFDefaultGetMaxCompressionRatio;
    tif->tif_flags &=
        ~(TIFF_NOBITREV | TIFF_NOREADRAW | TIFF_UPSAMPLED |
          TIFF_RESUMABLEENCODE | TIFF_NULLDECODEOK | TIFF_PREDICTORSTATE);
}

void _TIFFSetNoCompressionScheme(TIFF *tif)
{
    _TIFFSetDefaultCompressionState(tif);
    tif->tif_getmaxcompressionratio = _TIFFGetMaxCompressionRatioOne;
    (void)TIFFInitDumpMode(tif, COMPRESSION_NONE);
    tif->tif_flags |= TIFF_RESUMABLEENCODE;
    /* The built-in codec chains no tag methods. */
    tif->tif_basetagmethods = tif->tif_tagmethods;
    tif->tif_codectagmethods = 0;
}

int TIFFSetCompressionScheme(TIFF *tif, int scheme)
{
    const TIFFCodec *c = TIFFFindCODEC((uint16_t)scheme);
    int status;

    _TIFFSetDefaultCompressionState(tif);
    tif->tif_basetagmethods = tif->tif_tagmethods;
    if (scheme == COMPRESSION_NONE)
    {
        tif->tif_getmaxcompressionratio = _TIFFGetMaxCompressionRatioOne;
    }
    /*
     * Don't treat an unknown compression scheme as an error.
     * This permits applications to open files with data that
     * the library does not have builtin support for, but which
     * may still be meaningful.
     */
    status = c ? (*c->init)(tif, scheme) : 1;
    /* Which tag methods the codec replaced, for a later change of codec. */
    tif->tif_codectagmethods =
        (tif->tif_tagmethods.vsetfield != tif->tif_basetagmethods.vsetfield
             ? TIFF_CODEC_VSETFIELD
             : 0U) |
        (tif->tif_tagmethods.vgetfield != tif->tif_basetagmethods.vgetfield
             ? TIFF_CODEC_VGETFIELD
             : 0U) |
        (tif->tif_tagmethods.printdir != tif->tif_basetagmethods.printdir
             ? TIFF_CODEC_PRINTDIR
             : 0U);
    /* A codec that kept the default post-encode step does not end the
     * strip's stream there; others set TIFF_RESUMABLEENCODE themselves if
     * theirs does not. */
    if (tif->tif_postencode == _TIFFtrue)
    {
        tif->tif_flags |= TIFF_RESUMABLEENCODE;
    }
    return status;
}

uint64_t TIFFGetMaxCompressionRatio(TIFF *tif)
{
    if (tif->tif_getmaxcompressionratio)
    {
        return tif->tif_getmaxcompressionratio(tif);
    }
    return 0;
}

/*
 * Other compression schemes may be registered.  Registered
 * schemes can also override the builtin versions provided
 * by this library.
 */
/**
 * @brief Link a dynamically registered codec allocation.
 * @ingroup libtiff_private_codecs
 *
 * The node, descriptor and copied name share one allocation released by
 * unregister. Global list operations require external serialisation.
 */
typedef struct _codec
{
    /** @brief Next older registered node, borrowed within the global list. */
    struct _codec *next;
    /** @brief Descriptor returned to callers; points to @c storage. */
    TIFFCodec *info;
    /** @brief Storage for the descriptor, followed by the copied name. */
    TIFFCodec storage;
} codec_t;
/**
 * @brief Head the newest-first registered codec list.
 * @ingroup libtiff_private_codecs
 *
 * Process-global unsynchronised state; nodes are owned until unregister.
 */
static codec_t *registeredCODECS = NULL;

const TIFFCodec *TIFFFindCODEC(uint16_t scheme)
{
    const TIFFCodec *c;
    codec_t *cd;

    for (cd = registeredCODECS; cd; cd = cd->next)
    {
        if (cd->info->scheme == scheme)
        {
            return ((const TIFFCodec *)cd->info);
        }
    }
    for (c = _TIFFBuiltinCODECS; c->name; c++)
    {
        if (c->scheme == scheme)
        {
            return (c);
        }
    }
    return NULL;
}

TIFFCodec *TIFFRegisterCODEC(uint16_t scheme, const char *name,
                             TIFFInitMethod init)
{
    size_t name_len = strlen(name) + 1;
    codec_t *cd = (codec_t *)_TIFFmallocExt(NULL, (tmsize_t)sizeof(codec_t) +
                                                      (tmsize_t)name_len);

    if (cd != NULL)
    {
        char *codec_name;
        cd->info = &cd->storage;
        codec_name = (char *)(cd + 1);
        _TIFFmemcpy(codec_name, name, (tmsize_t)name_len);
        cd->info->name = codec_name;
        cd->info->scheme = scheme;
        cd->info->init = init;
        cd->next = registeredCODECS;
        registeredCODECS = cd;
    }
    else
    {
        TIFFErrorExt(0, "TIFFRegisterCODEC",
                     "No space to register compression scheme %s", name);
        return NULL;
    }
    return (cd->info);
}

void TIFFUnRegisterCODEC(TIFFCodec *c)
{
    codec_t *cd;
    codec_t **pcd;

    for (pcd = &registeredCODECS; (cd = *pcd) != NULL; pcd = &cd->next)
    {
        if (cd->info == c)
        {
            *pcd = cd->next;
            _TIFFfreeExt(NULL, cd);
            return;
        }
    }
    TIFFErrorExt(0, "TIFFUnRegisterCODEC",
                 "Cannot remove compression scheme %s; not registered",
                 c->name);
}

/************************************************************************/
/*                      TIFFGetConfiguredCODECs()                       */
/************************************************************************/

/* The public contract is documented with the declaration in tiffio.h. */

TIFFCodec *TIFFGetConfiguredCODECs(void)
{
    static const char module[] = "TIFFGetConfiguredCODECs";
    const size_t max_count = (size_t)TIFF_TMSIZE_T_MAX / sizeof(TIFFCodec);
    size_t count = 1; /* the terminating record */
    size_t i = 0;
    codec_t *cd;
    const TIFFCodec *c;
    TIFFCodec *codecs;

    /*
     * Count the entries first and allocate the array once.  Bounding the
     * count keeps the allocation size positive and representable as a
     * tmsize_t, so the allocation never takes the size <= 0 path.
     */
    for (cd = registeredCODECS; cd; cd = cd->next)
    {
        if (count >= max_count)
        {
            TIFFErrorExt(0, module, "Too many registered codecs");
            return NULL;
        }
        count++;
    }
    for (c = _TIFFBuiltinCODECS; c->name; c++)
    {
        if (TIFFIsCODECConfigured(c->scheme))
        {
            if (count >= max_count)
            {
                TIFFErrorExt(0, module, "Too many registered codecs");
                return NULL;
            }
            count++;
        }
    }

    codecs = (TIFFCodec *)_TIFFmallocExt(NULL, (tmsize_t)count *
                                                   (tmsize_t)sizeof(TIFFCodec));
    if (!codecs)
    {
        return NULL;
    }

    for (cd = registeredCODECS; cd && i < count - 1; cd = cd->next)
    {
        _TIFFmemcpy(codecs + i, cd->info, sizeof(TIFFCodec));
        i++;
    }
    for (c = _TIFFBuiltinCODECS; c->name && i < count - 1; c++)
    {
        if (TIFFIsCODECConfigured(c->scheme))
        {
            _TIFFmemcpy(codecs + i, c, sizeof(TIFFCodec));
            i++;
        }
    }
    _TIFFmemset(codecs + i, 0, sizeof(TIFFCodec));

    return codecs;
}
