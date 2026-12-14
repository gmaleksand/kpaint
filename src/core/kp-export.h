/* kp-export.h - encode the image for saving, with choices KolourPaint
 * does not offer: lossless PNG, JPEG and WebP at a chosen quality, and
 * PNG compressed by pngquant at a chosen quality.
 *
 * Encoding is byte-oriented (GBytes out) rather than straight to a path
 * so the save dialog can preview exactly the bytes that will be written
 * together with their size, and so a pngquant palette can be edited on
 * the encoded bytes and saved verbatim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KP_EXPORT_H
#define KP_EXPORT_H

#include <gio/gio.h>
#include <glib.h>

#include "kp-color.h"
#include "kp-image.h"

typedef enum {
  KP_EXPORT_PNG,        /* lossless, original quality */
  KP_EXPORT_JPEG,       /* lossy, quality 0..100 */
  KP_EXPORT_WEBP,       /* lossy, quality 0..100 */
  KP_EXPORT_PNGQUANT,   /* pngquant palette PNG, quality 0..100 */
} KpExportFormat;

/* Whether this build/system can encode the format at all: a writable
 * gdk-pixbuf loader for JPEG/WebP, the pngquant binary for PNGQUANT.
 * Callers hide what is unavailable rather than failing at save time. */
gboolean kp_export_format_available(KpExportFormat format);

const char *kp_export_format_extension(KpExportFormat format);   /* "png", "jpg", "webp" */

/* By path extension (.png/.jpg/.jpeg/.webp, case-insensitive). */
gboolean kp_export_format_for_path(const char *path, KpExportFormat *out);

/* Encode the whole image. quality is 0..100 and ignored for PNG; for
 * pngquant it is the ceiling passed as pngquant's --quality=0-N (the
 * fewer-colors-below-max end of pngquant's range). Returns the exact
 * bytes a save would write. */
gboolean kp_export_encode(const KpImage *img, KpExportFormat format, int quality,
                          GBytes **out, GError **error);

/* ------------------------------------------------------------- palette
 *
 * A pngquant PNG is indexed: one PLTE chunk of RGB entries, an optional
 * tRNS chunk of alphas, and IDAT holding the indices. Editing a palette
 * colour therefore needs no re-encode - patch the PLTE (and tRNS where
 * an entry exists) bytes in place, fix the chunk CRCs, and every other
 * byte, IDAT included, is untouched, so the file size cannot change. */

/* The palette of an indexed PNG, in index order, alpha from tRNS
 * (255 where tRNS has no entry). FALSE for a PNG with no palette. */
gboolean kp_export_palette_extract(GBytes *png, GArray **out_colors);

/* A copy of png with colors (KpColor array, same length as the palette)
 * patched into its PLTE/tRNS. The result is exactly as large as the
 * input. An alpha for an index past the tRNS chunk's length has nowhere
 * to live without growing that chunk, so it is ignored (those entries
 * stay opaque, as encoded). FALSE when png - or the array - does not
 * carry a palette of that length. */
gboolean kp_export_palette_patch(GBytes *png, const GArray *colors, GBytes **out);

#endif /* KP_EXPORT_H */
