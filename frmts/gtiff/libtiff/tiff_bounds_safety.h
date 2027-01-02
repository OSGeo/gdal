/* tiff_bounds_safety.h - portability macros for optional -fbounds-safety
 *
 * Copyright (c) 2026 Jeff Bindel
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
 */

/**
 * @file tiff_bounds_safety.h
 * @brief Define portability macros for optional bounds-safety annotations.
 *
 * TIFF_COUNTED_BY_OR_NULL(n) documents that a pointer field points to n
 * elements (or is NULL). It expands to nothing unless TIFF_ENABLE_COUNTED_BY
 * is defined (CMake option tiff-counted-by, or configure --enable-counted-by)
 * and the compiler supports the counted_by_or_null attribute (Clang only, C
 * only). Combined with -fsanitize=bounds, out-of-bounds indexing of an
 * annotated field then traps at run time.
 */

#ifndef TIFF_BOUNDS_SAFETY_H
#define TIFF_BOUNDS_SAFETY_H

#if defined(TIFF_ENABLE_COUNTED_BY) && !defined(__cplusplus) &&                \
    defined(__has_attribute)
#if __has_attribute(counted_by_or_null)
#define TIFF_COUNTED_BY_OR_NULL(n) __attribute__((counted_by_or_null(n)))
#endif
#endif

#ifndef TIFF_COUNTED_BY_OR_NULL
/**
 * @brief Annotate a pointer member with the member holding its element count.
 * @ingroup libtiff_private_state
 *
 * Expands to __attribute__((counted_by_or_null(n))) when bounds-safety
 * annotations are enabled and supported, and to nothing otherwise, so it
 * never changes the layout or behaviour of a default build. The annotated
 * pointer must be NULL or point to at least @p n elements whenever it is
 * dereferenced, so every assignment to the pointer or the count must keep
 * the two in step.
 *
 * @param n Name of the sibling member holding the element count.
 */
#define TIFF_COUNTED_BY_OR_NULL(n)
#endif

#endif
