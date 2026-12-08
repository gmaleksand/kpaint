/* kp-color.h - color model and the similarity metric.
 *
 * Design reference: KolourPaint's kpColor (imagelib/kpColor.h, BSD-2-Clause).
 * KolourPaint threads a single "color similarity" distance through flood fill,
 * eraser, color eraser and the color picker; we keep that idea.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef KP_COLOR_H
#define KP_COLOR_H

#include <glib.h>

/* Unpremultiplied 8-bit RGBA. This is the "user facing" color space: what the
 * palette, the tools and the file formats speak. The image buffer itself stores
 * cairo's premultiplied ARGB32, so use the conversions at the edges only. */
typedef struct {
  guint8 r, g, b, a;
} KpColor;

#define KP_COLOR_TRANSPARENT ((KpColor){ 0, 0, 0, 0 })

KpColor  kp_color_new(guint8 r, guint8 g, guint8 b, guint8 a);

/* cairo ARGB32 (native endian, premultiplied) <-> KpColor */
guint32  kp_color_to_premul(KpColor c);
KpColor  kp_color_from_premul(guint32 px);

/* Distance in unpremultiplied space: the largest single-channel delta.
 * KolourPaint uses a cube metric; max-delta keeps "same hue, slightly off
 * brightness" similar while separating channels cleanly. */
int      kp_color_distance(KpColor a, KpColor b);

/* similarity is 0..255 (0 = exact match). */
gboolean kp_color_similar(KpColor a, KpColor b, int similarity);
gboolean kp_color_equal(KpColor a, KpColor b);

/* "#rrggbb" / "#rrggbbaa" parsing and formatting (for GSettings later). */
gboolean kp_color_from_string(const char *s, KpColor *out);
char    *kp_color_to_string(KpColor c);

#endif /* KP_COLOR_H */
