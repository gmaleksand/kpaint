/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kp-image.h"
#include <math.h>
#include <string.h>

struct _KpImage {
  cairo_surface_t *surface;
  guint32         *data;
  int              width, height, stride;
};

/* ------------------------------------------------------------------ rects */

KpRect kp_rect_empty(void) { KpRect r = { 0, 0, 0, 0 }; return r; }

gboolean kp_rect_valid(KpRect r) { return r.w > 0 && r.h > 0; }

KpRect
kp_rect_intersect(KpRect a, KpRect b)
{
  int x0 = MAX(a.x, b.x), y0 = MAX(a.y, b.y);
  int x1 = MIN(a.x + a.w, b.x + b.w), y1 = MIN(a.y + a.h, b.y + b.h);
  KpRect r = { x0, y0, x1 - x0, y1 - y0 };
  return kp_rect_valid(r) ? r : kp_rect_empty();
}

void
kp_rect_expand(KpRect *a, KpRect b)
{
  if (!kp_rect_valid(b))
    return;
  if (!kp_rect_valid(*a)) { *a = b; return; }

  int x0 = MIN(a->x, b.x), y0 = MIN(a->y, b.y);
  int x1 = MAX(a->x + a->w, b.x + b.w), y1 = MAX(a->y + a->h, b.y + b.h);
  a->x = x0; a->y = y0; a->w = x1 - x0; a->h = y1 - y0;
}

/* ------------------------------------------------------------- lifecycle */

static void
kp_image_attach(KpImage *img)
{
  img->data = (guint32 *) cairo_image_surface_get_data(img->surface);
  img->stride = cairo_image_surface_get_stride(img->surface);
}

/* Cairo's direct-access contract, and the fix for
 *   cairo_surface_mark_dirty_rectangle: Assertion
 *   `! _cairo_surface_has_snapshots (surface)' failed
 *
 * Any drawing operation can take a snapshot of this surface - the canvas uses
 * it as a source pattern every frame and GTK keeps that context alive past the
 * draw call. While a snapshot is live the cached data pointer is stale and
 * cairo_surface_mark_dirty() is an assertion rather than a no-op. So: flush
 * before touching pixels (releases snapshots, may move the buffer), then read
 * or write, then mark dirty. */
static void
kp_image_ensure_current(const KpImage *img)
{
  cairo_surface_flush(img->surface);
  kp_image_attach((KpImage *) img);
}

KpImage *
kp_image_new(int width, int height)
{
  if (width < 1 || height < 1)
    return NULL;

  KpImage *img = g_new0(KpImage, 1);
  img->width = width;
  img->height = height;
  img->surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  if (cairo_surface_status(img->surface) != CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(img->surface);
    g_free(img);
    return NULL;
  }
  kp_image_attach(img);

  /* cairo leaves the buffer uninitialised; be explicit about transparent. */
  cairo_t *cr = cairo_create(img->surface);
  cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
  cairo_paint(cr);
  cairo_destroy(cr);
  cairo_surface_flush(img->surface);
  return img;
}

KpImage *
kp_image_from_surface(cairo_surface_t *src)
{
  int w = cairo_image_surface_get_width(src);
  int h = cairo_image_surface_get_height(src);
  KpImage *img = kp_image_new(w, h);

  cairo_t *cr = cairo_create(img->surface);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  cairo_set_source_surface(cr, src, 0, 0);
  cairo_paint(cr);
  cairo_destroy(cr);
  cairo_surface_flush(img->surface);
  return img;
}

KpImage *
kp_image_copy(const KpImage *src)
{
  kp_image_ensure_current(src);

  KpImage *img = kp_image_new(src->width, src->height);
  memcpy(img->data, src->data, (gsize) src->stride * src->height);
  cairo_surface_mark_dirty(img->surface);
  return img;
}

void
kp_image_free(KpImage *img)
{
  if (!img)
    return;
  cairo_surface_destroy(img->surface);
  g_free(img);
}

int   kp_image_width(const KpImage *img)  { return img->width; }
int   kp_image_height(const KpImage *img) { return img->height; }
gsize kp_image_size_in_bytes(const KpImage *img) { return (gsize) img->stride * img->height; }

cairo_surface_t *kp_image_surface(KpImage *img) { return img->surface; }

/* Locking accessor: hands out the pixel buffer with cairo's snapshots
 * released, so the tools can scribble on it safely. */
guint32 *
kp_image_data(KpImage *img)
{
  kp_image_ensure_current(img);
  return img->data;
}

int kp_image_stride(const KpImage *img) { return img->stride; }

/* ---------------------------------------------------------------- pixels */

static inline guint32 *
kp_pixel(const KpImage *img, int x, int y)
{
  return (guint32 *) ((char *) img->data + (gsize) y * img->stride + (gsize) x * 4);
}

KpColor
kp_image_get_color(const KpImage *img, int x, int y)
{
  if (x < 0 || y < 0 || x >= img->width || y >= img->height)
    return KP_COLOR_TRANSPARENT;
  kp_image_ensure_current(img);
  return kp_color_from_premul(*kp_pixel(img, x, y));
}

void
kp_image_set_color(KpImage *img, int x, int y, KpColor c)
{
  if (x < 0 || y < 0 || x >= img->width || y >= img->height)
    return;
  kp_image_ensure_current(img);
  *kp_pixel(img, x, y) = kp_color_to_premul(c);
  cairo_surface_mark_dirty(img->surface);
}

/* ----------------------------------------------------------------- paint */

static cairo_t *
kp_begin(KpImage *img)
{
  cairo_t *cr = cairo_create(img->surface);
  return cr;
}

static void
kp_end(KpImage *img, cairo_t *cr)
{
  cairo_destroy(cr);
  cairo_surface_flush(img->surface);
}

static void
kp_source(cairo_t *cr, KpColor c)
{
  cairo_set_source_rgba(cr, c.r / 255.0, c.g / 255.0, c.b / 255.0, c.a / 255.0);
}

void
kp_image_clear(KpImage *img, KpColor c)
{
  cairo_t *cr = kp_begin(img);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  kp_source(cr, c);
  cairo_paint(cr);
  kp_end(img, cr);
}

void
kp_image_fill_rect(KpImage *img, KpRect r, KpColor c)
{
  r = kp_rect_intersect(r, (KpRect){ 0, 0, img->width, img->height });
  if (!kp_rect_valid(r))
    return;

  cairo_t *cr = kp_begin(img);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  kp_source(cr, c);
  cairo_rectangle(cr, r.x, r.y, r.w, r.h);
  cairo_fill(cr);
  kp_end(img, cr);
}

void
kp_image_blit(KpImage *img, const KpImage *src, int dx, int dy, gboolean replace)
{
  cairo_t *cr = kp_begin(img);
  cairo_set_operator(cr, replace ? CAIRO_OPERATOR_SOURCE : CAIRO_OPERATOR_OVER);
  /* Clip to the source rectangle: without this the pattern repeats and the
   * SOURCE operator repaints the whole destination. */
  cairo_rectangle(cr, dx, dy, src->width, src->height);
  cairo_clip(cr);
  cairo_set_source_surface(cr, src->surface, dx, dy);
  cairo_paint(cr);
  kp_end(img, cr);
}

void
kp_image_draw_line(KpImage *img, int x0, int y0, int x1, int y1, KpColor c, int thickness)
{
  cairo_t *cr = kp_begin(img);
  kp_source(cr, c);
  cairo_set_line_width(cr, MAX(1, thickness));
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_move_to(cr, x0 + 0.5, y0 + 0.5);
  cairo_line_to(cr, x1 + 0.5, y1 + 0.5);
  cairo_stroke(cr);
  kp_end(img, cr);
}

void
kp_image_draw_rect(KpImage *img, KpRect r, KpColor c, gboolean fill, int thickness)
{
  cairo_t *cr = kp_begin(img);
  kp_source(cr, c);
  if (fill) {
    cairo_rectangle(cr, r.x, r.y, r.w, r.h);
    cairo_fill(cr);
  } else {
    int t = MAX(1, thickness);
    cairo_set_line_width(cr, t);
    cairo_rectangle(cr, r.x + t / 2.0, r.y + t / 2.0, MAX(1, r.w - t), MAX(1, r.h - t));
    cairo_stroke(cr);
  }
  kp_end(img, cr);
}

void
kp_image_draw_ellipse(KpImage *img, KpRect r, KpColor c, gboolean fill, int thickness)
{
  if (r.w < 1 || r.h < 1)
    return;

  cairo_t *cr = kp_begin(img);
  kp_source(cr, c);
  cairo_save(cr);
  cairo_translate(cr, r.x + r.w / 2.0, r.y + r.h / 2.0);
  cairo_scale(cr, r.w / 2.0, r.h / 2.0);
  cairo_arc(cr, 0, 0, 1.0, 0, 2.0 * G_PI);
  cairo_restore(cr);

  if (fill)
    cairo_fill(cr);
  else {
    cairo_set_line_width(cr, MAX(1, thickness));
    cairo_stroke(cr);
  }
  kp_end(img, cr);
}

/* kpPolygonTool's output. Two points are an open polyline; three or more close
 * the path, and a filled polygon is filled *and* outlined the way KolourPaint
 * does it, so the edge thickness matches the other shapes. */
void
kp_image_draw_polygon(KpImage *img, const KpPoint *pts, int n, KpColor c,
                      gboolean fill, int thickness)
{
  if (!pts || n < 2)
    return;

  cairo_t *cr = kp_begin(img);
  kp_source(cr, c);
  cairo_set_line_width(cr, MAX(1, thickness));
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

  cairo_move_to(cr, pts[0].x + 0.5, pts[0].y + 0.5);
  for (int k = 1; k < n; k++)
    cairo_line_to(cr, pts[k].x + 0.5, pts[k].y + 0.5);

  if (n < 3) {
    cairo_stroke(cr);
    kp_end(img, cr);
    return;
  }

  cairo_close_path(cr);
  if (fill) {
    cairo_fill_preserve(cr);
    cairo_stroke(cr);
  } else {
    cairo_stroke(cr);
  }

  kp_end(img, cr);
}

void
kp_image_draw_curve(KpImage *img, const KpPoint *pts, int n, KpColor c, int thickness)
{
  if (!pts || n < 2)
    return;

  KpPoint start = pts[0], end = pts[1];
  KpPoint p, q;
  if (n == 2) {
    p = start; q = end;
  } else if (n == 3) {
    p = q = pts[2];
  } else {
    p = pts[2]; q = pts[3];
  }

  cairo_t *cr = kp_begin(img);
  kp_source(cr, c);
  cairo_set_line_width(cr, MAX(1, thickness));
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  cairo_move_to(cr, start.x + 0.5, start.y + 0.5);
  cairo_curve_to(cr, p.x + 0.5, p.y + 0.5, q.x + 0.5, q.y + 0.5, end.x + 0.5, end.y + 0.5);
  cairo_stroke(cr);
  kp_end(img, cr);
}

/* ------------------------------------------------------------- transforms */

KpImage *
kp_image_scaled(const KpImage *img, int w, int h, gboolean smooth)
{
  KpImage *out = kp_image_new(w, h);
  cairo_t *cr = cairo_create(out->surface);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  cairo_pattern_t *p = cairo_pattern_create_for_surface(img->surface);
  cairo_pattern_set_filter(p, smooth ? CAIRO_FILTER_GOOD : CAIRO_FILTER_NEAREST);
  cairo_scale(cr, (double) w / img->width, (double) h / img->height);
  cairo_set_source(cr, p);
  cairo_paint(cr);
  cairo_pattern_destroy(p);
  cairo_destroy(cr);
  cairo_surface_flush(out->surface);
  return out;
}

/* Grow or trim the canvas at the top-left. Pixels that fall outside the new
 * size are dropped, new area is transparent - the shape of a paste that does
 * not fit, or of a crop that reaches past the edge. */
KpImage *
kp_image_extended(const KpImage *img, int w, int h)
{
  if (w < 1 || h < 1)
    return NULL;

  KpImage *out = kp_image_new(w, h);
  kp_image_ensure_current(img);

  int cw = MIN(w, img->width), ch = MIN(h, img->height);
  cairo_t *cr = kp_begin(out);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  cairo_rectangle(cr, 0, 0, cw, ch);
  cairo_clip(cr);
  cairo_set_source_surface(cr, img->surface, 0, 0);
  cairo_paint(cr);
  kp_end(out, cr);

  return out;
}

KpImage *
kp_image_resized_at(const KpImage *img, int w, int h, int dx, int dy)
{
  if (!img || w < 1 || h < 1)
    return NULL;

  KpImage *out = kp_image_new(w, h);
  kp_image_blit(out, img, dx, dy, FALSE);
  return out;
}

void
kp_image_flip(KpImage *img, gboolean horizontal)
{
  KpImage *tmp = kp_image_copy(img);
  kp_image_ensure_current(img);

  for (int y = 0; y < img->height; y++) {
    for (int x = 0; x < img->width; x++) {
      int sx = horizontal ? (img->width - 1 - x) : x;
      int sy = horizontal ? y : (img->height - 1 - y);
      *kp_pixel(img, x, y) = *kp_pixel(tmp, sx, sy);
    }
  }

  kp_image_free(tmp);
  cairo_surface_mark_dirty(img->surface);
}

KpImage *
kp_image_extract(const KpImage *img, KpRect r)
{
  r = kp_rect_intersect(r, (KpRect){ 0, 0, img->width, img->height });
  if (!kp_rect_valid(r))
    return NULL;

  KpImage *out = kp_image_new(r.w, r.h);
  kp_image_ensure_current(img);

  for (int y = 0; y < r.h; y++)
    memcpy(kp_pixel(out, 0, y), kp_pixel(img, r.x, r.y + y), (gsize) r.w * 4);

  cairo_surface_mark_dirty(out->surface);
  return out;
}

KpImage *
kp_image_rotated(const KpImage *img, int degrees)
{
  /* Quarter turns only: they are pixel-exact, which is what an editor wants
   * (KolourPaint's Image menu offers exactly these). */
  int d = ((degrees % 360) + 360) % 360;
  if (d != 90 && d != 180 && d != 270)
    return kp_image_copy(img);

  gboolean swap = (d == 90 || d == 270);
  int ow = swap ? img->height : img->width;
  int oh = swap ? img->width  : img->height;

  KpImage *out = kp_image_new(ow, oh);
  kp_image_ensure_current(img);

  for (int y = 0; y < oh; y++) {
    for (int x = 0; x < ow; x++) {
      int sx, sy;
      if (d == 90) {            /* clockwise */
        sx = y;
        sy = img->height - 1 - x;
      } else if (d == 270) {    /* counter-clockwise */
        sx = img->width - 1 - y;
        sy = x;
      } else {                  /* 180 */
        sx = img->width - 1 - x;
        sy = img->height - 1 - y;
      }
      *kp_pixel(out, x, y) = *kp_pixel(img, sx, sy);
    }
  }

  cairo_surface_mark_dirty(out->surface);
  return out;
}

KpImage *
kp_image_rotated_angle(const KpImage *img, double degrees)
{
  if (!img)
    return NULL;

  double normalized = fmod(fmod(degrees, 360.0) + 360.0, 360.0);

  /* Quarter turns (and the full turn) go through the pixel-exact path:
   * kpPixmapFX::isLosslessRotation() exists for the same reason, and a
   * 90-degree turn through the generic sampler would soften edges that
   * should only ever move. */
  double nearest_quarter = lround(normalized / 90.0) * 90.0;
  if (fabs(normalized - nearest_quarter) < 1e-9)
    return kp_image_rotated(img, (int) nearest_quarter % 360);
  if (fabs(normalized) < 1e-9 || fabs(normalized - 360.0) < 1e-9)
    return kp_image_copy(img);

  double rad = normalized * G_PI / 180.0;
  double cos_r = cos(rad), sin_r = sin(rad);
  double cx = img->width / 2.0, cy = img->height / 2.0;

  /* Bounding box of the rotated corners, re-origined at its minimum
   * (MatrixWithZeroOrigin), clockwise in screen coordinates: (1,0)
   * turns toward (0,1) as the angle grows. */
  double minx = 0.0, miny = 0.0, maxx = 0.0, maxy = 0.0;
  const double corners[4][2] = {
    { 0.0, 0.0 }, { (double) img->width, 0.0 },
    { 0.0, (double) img->height }, { (double) img->width, (double) img->height },
  };
  for (int i = 0; i < 4; i++) {
    double dx = corners[i][0] - cx, dy = corners[i][1] - cy;
    double xf = cx + dx * cos_r - dy * sin_r;
    double yf = cy + dx * sin_r + dy * cos_r;
    if (i == 0) {
      minx = maxx = xf;
      miny = maxy = yf;
    } else {
      minx = MIN(minx, xf); maxx = MAX(maxx, xf);
      miny = MIN(miny, yf); maxy = MAX(maxy, yf);
    }
  }

  int ow = MAX(1, (int) lround(maxx - minx));
  int oh = MAX(1, (int) lround(maxy - miny));
  KpImage *out = kp_image_new(ow, oh);
  kp_image_ensure_current(img);

  /* Inverse-map each destination pixel centre (the transpose rotation)
   * and sample nearest, as QPainter does without smoothing here. */
  for (int y = 0; y < oh; y++)
    for (int x = 0; x < ow; x++) {
      double dx = x + 0.5 + minx - cx, dy = y + 0.5 + miny - cy;
      double sx = cx + dx * cos_r + dy * sin_r;
      double sy = cy - dx * sin_r + dy * cos_r;
      int ix = (int) floor(sx), iy = (int) floor(sy);
      if (ix >= 0 && iy >= 0 && ix < img->width && iy < img->height)
        *kp_pixel(out, x, y) = *kp_pixel(img, ix, iy);
    }

  cairo_surface_mark_dirty(out->surface);
  return out;
}

KpImage *
kp_image_skewed(const KpImage *img, double hangle, double vangle)
{
  if (!img)
    return NULL;

  double th = tan(hangle * G_PI / 180.0), tv = tan(vangle * G_PI / 180.0);
  double det = 1.0 - th * tv;
  if (fabs(det) < 1e-9 || fabs(hangle) >= 90.0 || fabs(vangle) >= 90.0)
    return kp_image_copy(img);

  /* The parallelogram's bounding box, re-origined at its minimum corner
   * (kpPixmapFX::MatrixWithZeroOrigin): no part of the picture is cut. */
  double minx = 0.0, miny = 0.0, maxx = 0.0, maxy = 0.0;
  const double corners[4][2] = {
    { 0.0, 0.0 }, { (double) img->width, 0.0 },
    { 0.0, (double) img->height }, { (double) img->width, (double) img->height },
  };
  for (int i = 0; i < 4; i++) {
    double xf = corners[i][0] + corners[i][1] * th;
    double yf = corners[i][1] + corners[i][0] * tv;
    minx = MIN(minx, xf); maxx = MAX(maxx, xf);
    miny = MIN(miny, yf); maxy = MAX(maxy, yf);
  }

  int ow = MAX(1, (int) lround(maxx - minx));
  int oh = MAX(1, (int) lround(maxy - miny));
  KpImage *out = kp_image_new(ow, oh);
  kp_image_ensure_current(img);

  /* Inverse-map each destination pixel centre through the shear's
   * inverse. Outside the source parallelogram stays transparent. */
  for (int y = 0; y < oh; y++)
    for (int x = 0; x < ow; x++) {
      double dx = x + 0.5 + minx, dy = y + 0.5 + miny;
      double sx = (dx - th * dy) / det;
      double sy = (dy - tv * dx) / det;
      int ix = (int) floor(sx), iy = (int) floor(sy);
      if (ix >= 0 && iy >= 0 && ix < img->width && iy < img->height)
        *kp_pixel(out, x, y) = *kp_pixel(img, ix, iy);
    }

  cairo_surface_mark_dirty(out->surface);
  return out;
}

/* ------------------------------------------------------------ flood fill */

/* Scanline flood fill, mirroring the role of KolourPaint's kpFloodFill: it is
 * the one place the similarity threshold really matters.
 *
 * Filled pixels are their own visited marker (the replacement color is
 * guaranteed not to match the target), so the span loop can only terminate.
 * Neighbour rows may get pushed more than once; those duplicates are rejected
 * cheaply at pop time. Marking pixels visited when they are *pushed* instead
 * would be wrong: the span loop would then skip the pixel it needs to fill. */
int
kp_image_flood_fill(KpImage *img, int x, int y, KpColor replacement,
                    int similarity, KpRect *out_dirty)
{
  if (out_dirty)
    *out_dirty = kp_rect_empty();

  if (x < 0 || y < 0 || x >= img->width || y >= img->height)
    return 0;

  KpColor target = kp_image_get_color(img, x, y);
  kp_image_ensure_current(img);
  guint32 target_px = *kp_pixel(img, x, y);
  guint32 repl_px = kp_color_to_premul(replacement);

  /* Nothing to do - and worse, an infinite loop if we allowed it. */
  if (kp_color_similar(target, replacement, similarity))
    return 0;

  const int w = img->width, h = img->height;
  GArray *stack = g_array_new(FALSE, FALSE, sizeof(int));

#define MATCH(px, py)                                                   \
  ((px) >= 0 && (px) < w && (py) >= 0 && (py) < h &&                     \
   (similarity <= 0 ? *kp_pixel(img, px, py) == target_px                \
                    : kp_color_similar(kp_image_get_color(img, px, py),  \
                                       target, similarity)))

  g_array_append_val(stack, x);
  g_array_append_val(stack, y);

  int changed = 0;
  int minx = x, miny = y, maxx = x, maxy = y;

  while (stack->len > 0) {
    int sy = g_array_index(stack, int, stack->len - 1);
    int sx = g_array_index(stack, int, stack->len - 2);
    g_array_remove_range(stack, stack->len - 2, 2);

    if (!MATCH(sx, sy))
      continue;

    int left = sx;
    while (left > 0 && MATCH(left - 1, sy))
      left--;

    int cx = left;
    while (cx < w && MATCH(cx, sy)) {
      *kp_pixel(img, cx, sy) = repl_px;
      changed++;

      if (cx < minx) minx = cx;
      if (cx > maxx) maxx = cx;
      if (sy < miny) miny = sy;
      if (sy > maxy) maxy = sy;

      for (int dy = -1; dy <= 1; dy += 2) {
        int ny = sy + dy;
        if (MATCH(cx, ny)) {
          g_array_append_val(stack, cx);
          g_array_append_val(stack, ny);
        }
      }
      cx++;
    }
  }

#undef MATCH

  g_array_free(stack, TRUE);
  cairo_surface_mark_dirty(img->surface);

  if (changed > 0 && out_dirty) {
    KpRect dirty = { minx, miny, maxx - minx + 1, maxy - miny + 1 };
    *out_dirty = dirty;
  }
  return changed;
}

/* --------------------------------------------------------------- regions */

guint32 *
kp_image_region_get(const KpImage *img, KpRect r)
{
  r = kp_rect_intersect(r, (KpRect){ 0, 0, img->width, img->height });
  if (!kp_rect_valid(r))
    return g_new0(guint32, 1);

  kp_image_ensure_current(img);
  guint32 *px = g_new(guint32, (gsize) r.w * r.h);

  for (int y = 0; y < r.h; y++)
    memcpy(px + (gsize) y * r.w, kp_pixel(img, r.x, r.y + y), (gsize) r.w * 4);

  return px;
}

void
kp_image_region_put(KpImage *img, KpRect r, const guint32 *px)
{
  r = kp_rect_intersect(r, (KpRect){ 0, 0, img->width, img->height });
  if (!kp_rect_valid(r))
    return;

  kp_image_ensure_current(img);
  for (int y = 0; y < r.h; y++)
    memcpy(kp_pixel(img, r.x, r.y + y), px + (gsize) y * r.w, (gsize) r.w * 4);
  cairo_surface_mark_dirty(img->surface);
}
