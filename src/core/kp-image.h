/* kp-image.h - the pixel engine.
 *
 * KolourPaint does this with `typedef QImage kpImage` (imagelib/kpImage.h) and
 * hand-written algorithms on top: kpPainter, kpFloodFill, effects/, transforms/.
 * Here the container is a cairo ARGB32 image surface instead, which keeps the
 * same "one contiguous premultiplied buffer" model and lets cairo do the
 * rasterisation of primitives while the flood fill stays ours.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef KP_IMAGE_H
#define KP_IMAGE_H

#include <cairo.h>
#include <glib.h>
#include "kp-color.h"

typedef struct { int x, y, w, h; } KpRect;
typedef struct { int x, y; } KpPoint;

typedef struct _KpImage KpImage;

KpImage        *kp_image_new(int width, int height);
KpImage        *kp_image_from_surface(cairo_surface_t *surface); /* copies */
KpImage        *kp_image_copy(const KpImage *src);
void            kp_image_free(KpImage *img);

int             kp_image_width(const KpImage *img);
int             kp_image_height(const KpImage *img);
gsize           kp_image_size_in_bytes(const KpImage *img);

/* Direct pixel access. kp_image_data() releases cairo's snapshots and returns a
 * current buffer; prefer kp_image_set_color(), which also marks the surface
 * dirty. Raw writes must be followed by cairo_surface_mark_dirty(). */
cairo_surface_t *kp_image_surface(KpImage *img);
guint32        *kp_image_data(KpImage *img);
int             kp_image_stride(const KpImage *img); /* bytes per row */

KpColor         kp_image_get_color(const KpImage *img, int x, int y);
void            kp_image_set_color(KpImage *img, int x, int y, KpColor c);

void            kp_image_clear(KpImage *img, KpColor c);
void            kp_image_fill_rect(KpImage *img, KpRect r, KpColor c);
/* Copy src onto img at dx,dy. With replace, the source's transparent pixels
 * wipe what is underneath - how a background patch goes back. Without it the
 * source is laid over the canvas and whatever shows through stays: what a
 * paste or a dragged selection does. */
void            kp_image_blit(KpImage *img, const KpImage *src, int dx, int dy,
                              gboolean replace);

/* transforms/ equivalents */
KpImage        *kp_image_scaled(const KpImage *img, int w, int h, gboolean smooth);

/* Grow or trim the canvas at the top-left, keeping the pixels that fit.
 * KolourPaint grows the document when a pasted image is larger than it. */
KpImage        *kp_image_extended(const KpImage *img, int w, int h);
/* kp_image_extended with an anchor: the old image placed at (dx, dy) in
 * the new w*h canvas - negative offsets crop its left/top, positive
 * ones crop from the other side by shifting it in and clipping. This is
 * what the canvas edge handles produce: dragging the left edge out
 * grows the canvas on the left and moves the picture right. */
KpImage        *kp_image_resized_at(const KpImage *img, int w, int h, int dx, int dy);
void            kp_image_flip(KpImage *img, gboolean horizontal);
KpImage        *kp_image_rotated(const KpImage *img, int degrees);  /* 90/180/270 CW */
/* kpPixmapFX::rotate() for any angle, clockwise positive: the source
 * rotated about its centre into its bounding box (transparent corners),
 * nearest-neighbour like the skew. Multiples of 90 degrees delegate to
 * kp_image_rotated(), so quarter turns stay pixel-exact. */
KpImage        *kp_image_rotated_angle(const KpImage *img, double degrees);
/* kpPixmapFX::skew(): a shear by hangle/vangle degrees, (x,y) ->
 * (x + y*tan(hangle), y + x*tan(vangle)), re-origined so nothing is
 * clipped; the result is the parallelogram's bounding box with
 * transparent corners. Nearest-neighbour, like the hard scale. The
 * skew dialog negates its angles before calling this, as KolourPaint's
 * does for kpPixmapFX. */
KpImage        *kp_image_skewed(const KpImage *img, double hangle, double vangle);

/* The selection/clipboard primitive: a rectangle of an image as an image of
 * its own. Out-of-bounds edges are clipped; an empty rectangle gives NULL. */
KpImage        *kp_image_extract(const KpImage *img, KpRect r);

/* kpPainter equivalents */
void            kp_image_draw_line(KpImage *img, int x0, int y0, int x1, int y1,
                                   KpColor c, int thickness);
void            kp_image_draw_rect(KpImage *img, KpRect r, KpColor c,
                                   gboolean fill, int thickness);
void            kp_image_draw_ellipse(KpImage *img, KpRect r, KpColor c,
                                      gboolean fill, int thickness);
/* kpPolygonTool's output: a closed path through n points. Two points draw a
 * line, which is what a polygon with no third vertex degenerates to. */
void            kp_image_draw_polygon(KpImage *img, const KpPoint *pts, int n,
                                      KpColor c, gboolean fill, int thickness);
/* kpToolCurve's output, in kpToolPolygonalBase's point order: pts[0] is
 * the start, pts[1] the end, pts[2] the first control point and pts[3]
 * the second. Two points draw the straight line between them (the
 * controls are the endpoints), three draw a cubic with both controls at
 * pts[2] - DrawCurveShape in kpToolCurve.cpp, exactly. */
void            kp_image_draw_curve(KpImage *img, const KpPoint *pts, int n,
                                    KpColor c, int thickness);

/* kpFloodFill equivalent: scanline fill honouring the similarity threshold.
 * Returns the number of pixels changed and, in out_dirty, the bounding box of
 * the change (empty box when nothing changed). */
int             kp_image_flood_fill(KpImage *img, int x, int y, KpColor replacement,
                                    int similarity, KpRect *out_dirty);

/* Region helpers - the undo system stores "before/after" rectangles, so these
 * are the primitives every command is built from. */
guint32        *kp_image_region_get(const KpImage *img, KpRect r);   /* caller frees */
void            kp_image_region_put(KpImage *img, KpRect r, const guint32 *px);
gboolean        kp_rect_valid(KpRect r);
KpRect          kp_rect_intersect(KpRect a, KpRect b);
void            kp_rect_expand(KpRect *a, KpRect b);
KpRect          kp_rect_empty(void);

#endif /* KP_IMAGE_H */
