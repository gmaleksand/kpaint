/* kp-tools.c - the M0 tool set: pen, eraser, line, rectangle, ellipse,
 * flood fill, color picker. Every tool ends by pushing a region command onto
 * the history, so undo/redo is uniform across the whole app.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "kp-tool.h"
#include <float.h>
#include <limits.h>
#include <math.h>
#include <string.h>

/* ------------------------------------------------------------ the stroke */

typedef struct {
  GHashTable *old;   /* pixel index -> original premultiplied value */
  KpColor     color;
  int minx, miny, maxx, maxy;
} KpStroke;

static KpStroke *
stroke_new(int x, int y, KpColor color)
{
  KpStroke *s = g_new0(KpStroke, 1);
  s->old = g_hash_table_new(g_direct_hash, g_direct_equal);
  s->color = color;
  s->minx = s->maxx = x;
  s->miny = s->maxy = y;
  return s;
}

static void
stroke_free(KpStroke *s)
{
  if (!s)
    return;
  g_hash_table_destroy(s->old);
  g_free(s);
}

static void
stroke_touch(KpStroke *s, KpImage *img, int x, int y, KpColor c)
{
  int w = kp_image_width(img), h = kp_image_height(img);
  if (x < 0 || y < 0 || x >= w || y >= h)
    return;

  guint idx = (guint) y * w + x;
  if (!g_hash_table_contains(s->old, GUINT_TO_POINTER(idx))) {
    char *data = (char *) kp_image_data(img);
    guint32 *px = (guint32 *) (data + (gsize) y * kp_image_stride(img) + (gsize) x * 4);
    g_hash_table_insert(s->old, GUINT_TO_POINTER(idx), GUINT_TO_POINTER(*px));
  }

  kp_image_set_color(img, x, y, c);

  if (x < s->minx) s->minx = x;
  if (x > s->maxx) s->maxx = x;
  if (y < s->miny) s->miny = y;
  if (y > s->maxy) s->maxy = y;
}

static void
stroke_dab(KpStroke *s, KpImage *img, int cx, int cy, int diameter, KpColor c)
{
  int r = MAX(0, (diameter - 1) / 2);
  for (int y = cy - r; y <= cy + r; y++)
    for (int x = cx - r; x <= cx + r; x++)
      if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r + r)
        stroke_touch(s, img, x, y, c);
}

static void
stroke_line(KpStroke *s, KpImage *img, int x0, int y0, int x1, int y1, int diameter, KpColor c)
{
  int steps = MAX(MAX(abs(x1 - x0), abs(y1 - y0)), 1);
  for (int i = 0; i <= steps; i++) {
    double t = (double) i / steps;
    stroke_dab(s, img, (int) lround(x0 + t * (x1 - x0)), (int) lround(y0 + t * (y1 - y0)),
               diameter, c);
  }
}

/* Turn the accumulated edits into a history command. */
static void
stroke_commit(KpStroke *s, KpToolContext *ctx, const char *name)
{
  KpRect rect = { s->minx, s->miny, s->maxx - s->minx + 1, s->maxy - s->miny + 1 };
  /* Clamp before sizing the buffers: a stroke that runs off the edge of the
   * canvas has a bounding box larger than the region that actually exists. */
  rect = kp_rect_intersect(rect, (KpRect){ 0, 0, kp_image_width(ctx->image),
                                           kp_image_height(ctx->image) });
  if (!kp_rect_valid(rect) || g_hash_table_size(s->old) == 0)
    return;

  int w = kp_image_width(ctx->image);
  guint32 *new_px = kp_image_region_get(ctx->image, rect);
  guint32 *old_px = g_new(guint32, (gsize) rect.w * rect.h);
  memcpy(old_px, new_px, (gsize) rect.w * rect.h * sizeof(guint32));

  GHashTableIter it;
  gpointer key, value;
  g_hash_table_iter_init(&it, s->old);
  while (g_hash_table_iter_next(&it, &key, &value)) {
    /* The hash keys are absolute pixel indices (image stride), while the
     * command buffers are packed rectangles (rect stride). */
    guint idx = GPOINTER_TO_UINT(key);
    guint px = idx % (guint) w, py = idx / (guint) w;
    guint local = (py - (guint) rect.y) * (guint) rect.w + (px - (guint) rect.x);
    old_px[local] = GPOINTER_TO_UINT(value);
  }

  kp_history_push(ctx->history, kp_command_region_new(name, rect, old_px, new_px));
  g_free(old_px);
  g_free(new_px);

  if (ctx->changed)
    ctx->changed(ctx);
}

/* Whole-image snapshot variant, used when the affected area is only known
 * after the operation ran (flood fill, clear). */
static void
snapshot_commit(KpImage *before, KpImage *img, KpRect rect, KpToolContext *ctx, const char *name)
{
  if (!kp_rect_valid(rect)) {
    kp_image_free(before);
    return;
  }

  guint32 *old_px = kp_image_region_get(before, rect);
  guint32 *new_px = kp_image_region_get(img, rect);
  kp_history_push(ctx->history, kp_command_region_new(name, rect, old_px, new_px));
  g_free(old_px);
  g_free(new_px);
  kp_image_free(before);

  if (ctx->changed)
    ctx->changed(ctx);
}

/* ------------------------------------------------------- modifier keys */

/* kpToolPolygonalBase::applyModifiers(): with Shift (and/or Ctrl) held, a
 * line snaps to the nearest permitted angle - Shift alone allows
 * 0/45/90 degrees, Ctrl alone 0/30/60/90, both together
 * 0/30/45/60/90. Horizontal and vertical snap the free coordinate away
 * (distance is not preserved); a diagonal preserves the distance from
 * (x0, y0) and rounds each component before adding it, so the result is
 * the same point whichever way the line was dragged. */
static KpPoint
clamp_segment_point(KpToolContext *ctx, int x0, int y0, int x, int y)
{
  KpPoint p = { x, y };
  if (!ctx->shift_pressed && !ctx->control_pressed)
    return p;

  int diffx = x - x0, diffy = y - y0;
  if (diffx == 0 && diffy == 0)
    return p;

  double ratio = diffx == 0 ? DBL_MAX : fabs((double) diffy / (double) diffx);

  double angles[5];
  int n_angles = 0;
  angles[n_angles++] = 0.0;
  if (ctx->control_pressed)
    angles[n_angles++] = G_PI / 6.0;          /* 30 degrees */
  if (ctx->shift_pressed)
    angles[n_angles++] = G_PI / 4.0;          /* 45 degrees */
  if (ctx->control_pressed)
    angles[n_angles++] = G_PI / 3.0;          /* 60 degrees */
  angles[n_angles++] = G_PI / 2.0;            /* 90 degrees */

  double angle = angles[n_angles - 1];
  for (int i = 0; i < n_angles - 1; i++) {
    if (ratio < tan((angles[i] + angles[i + 1]) / 2.0)) {
      angle = angles[i];
      break;
    }
  }

  if (angle == 0.0) {
    p.y = y0;
  } else if (angle == G_PI / 2.0) {
    p.x = x0;
  } else {
    double dist = sqrt((double) diffx * diffx + (double) diffy * diffy);
    int sgnx = diffx < 0 ? -1 : 1, sgny = diffy < 0 ? -1 : 1;
    p.x = x0 + (int) lround(dist * cos(angle) * sgnx);
    p.y = y0 + (int) lround(dist * sin(angle) * sgny);
  }
  return p;
}

/* kpToolRectangularBase::applyModifiers(): the rectangle (or ellipse) from
 * the drag start to (cur_x, cur_y), centred on the start point when Ctrl
 * is held, and squeezed to a square - the smaller side wins, anchored at
 * the start corner (or kept centred under Ctrl) - when Shift is held. */
static KpRect
constrained_shape_rect(KpTool *tool, KpToolContext *ctx, int cur_x, int cur_y)
{
  int x0 = tool->start_x, y0 = tool->start_y;
  int dx = cur_x - x0, dy = cur_y - y0;

  KpRect r;
  if (ctx->control_pressed)
    r = (KpRect){ x0 - abs(dx), y0 - abs(dy), 2 * abs(dx) + 1, 2 * abs(dy) + 1 };
  else
    r = (KpRect){ MIN(x0, cur_x), MIN(y0, cur_y), abs(dx) + 1, abs(dy) + 1 };

  if (ctx->shift_pressed) {
    int s = MIN(r.w, r.h);
    if (ctx->control_pressed) {
      int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
      r = (KpRect){ cx - s / 2, cy - s / 2, s, s };
    } else {
      if (dx < 0)
        r.x += r.w - s;
      if (dy < 0)
        r.y += r.h - s;
      r.w = r.h = s;
    }
  }
  return r;
}

/* Shape tools: nothing is drawn during the drag, only previewed. */
static void
shape_commit(KpTool *tool, KpToolContext *ctx, const char *name, int kind)
{
  int t = MAX(1, ctx->brush_width);
  /* The same constrained rect the preview drew - a square under Shift,
   * centred under Ctrl - so releasing the button lands the figure that
   * was on screen. Lines carry their clamped endpoint in cur_x/cur_y. */
  KpRect shape = constrained_shape_rect(tool, ctx, tool->cur_x, tool->cur_y);
  int x0 = shape.x, y0 = shape.y;
  int x1 = shape.x + shape.w - 1, y1 = shape.y + shape.h - 1;

  KpRect rect = { MIN(x0, x1) - t, MIN(y0, y1) - t,
                  (x1 - x0) + 2 * t + 1, (y1 - y0) + 2 * t + 1 };
  if (kind == KP_PREVIEW_LINE) {
    int lx0 = MIN(tool->start_x, tool->cur_x), ly0 = MIN(tool->start_y, tool->cur_y);
    int lx1 = MAX(tool->start_x, tool->cur_x), ly1 = MAX(tool->start_y, tool->cur_y);
    rect = (KpRect){ lx0 - t, ly0 - t, (lx1 - lx0) + 2 * t + 1, (ly1 - ly0) + 2 * t + 1 };
  }
  rect = kp_rect_intersect(rect, (KpRect){ 0, 0, kp_image_width(ctx->image),
                                           kp_image_height(ctx->image) });
  if (!kp_rect_valid(rect))
    return;

  /* Right drag paints with the secondary color. KolourPaint goes further and
   * swaps outline/fill; that lands when shapes carry two colors. */
  KpColor color = (tool->button == 3) ? ctx->secondary : ctx->primary;

  KpImage *before = kp_image_copy(ctx->image);

  if (kind == KP_PREVIEW_LINE)
    kp_image_draw_line(ctx->image, tool->start_x, tool->start_y, tool->cur_x, tool->cur_y,
                       color, t);
  else if (kind == KP_PREVIEW_ELLIPSE)
    kp_image_draw_ellipse(ctx->image, shape, color, ctx->fill_shapes, t);
  else
    kp_image_draw_rect(ctx->image, shape, color, ctx->fill_shapes, t);

  snapshot_commit(before, ctx->image, rect, ctx, name);
}

static void
preview(KpTool *tool, KpToolContext *ctx, KpPreviewKind kind)
{
  if (!ctx->preview)
    return;

  /* Rectangles and ellipses preview their constrained rect; a line's rect
   * is only its bounding box (the canvas draws the endpoints). */
  KpRect r = kind == KP_PREVIEW_LINE
               ? (KpRect){ MIN(tool->start_x, tool->cur_x), MIN(tool->start_y, tool->cur_y),
                           abs(tool->cur_x - tool->start_x) + 1,
                           abs(tool->cur_y - tool->start_y) + 1 }
               : constrained_shape_rect(tool, ctx, tool->cur_x, tool->cur_y);
  ctx->preview(ctx, kind, r, ctx->fill_shapes);
}

/* ---------------------------------------------------------------- tools */

static void
pen_begin(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  KpColor c = (button == 3) ? ctx->secondary : ctx->primary;
  t->stroke = stroke_new(x, y, c);
  stroke_dab(t->stroke, ctx->image, x, y, ctx->brush_width, c);
  t->cur_x = x; t->cur_y = y;
}

static void
pen_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpStroke *s = t->stroke;
  if (!s)
    return;
  stroke_line(s, ctx->image, t->cur_x, t->cur_y, x, y, ctx->brush_width, s->color);
  t->cur_x = x; t->cur_y = y;
  if (ctx->changed)
    ctx->changed(ctx);
}

static void
pen_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  pen_update(t, ctx, x, y);
  stroke_commit(t->stroke, ctx, "Pen");
  stroke_free(t->stroke);
  t->stroke = NULL;
}

static void
eraser_begin(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  (void) button;
  t->stroke = stroke_new(x, y, KP_COLOR_TRANSPARENT);
  stroke_dab(t->stroke, ctx->image, x, y, ctx->brush_width * 2, KP_COLOR_TRANSPARENT);
  t->cur_x = x; t->cur_y = y;
}

static void
eraser_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpStroke *s = t->stroke;
  if (!s)
    return;
  stroke_line(s, ctx->image, t->cur_x, t->cur_y, x, y, ctx->brush_width * 2, s->color);
  t->cur_x = x; t->cur_y = y;
  if (ctx->changed)
    ctx->changed(ctx);
}

static void
eraser_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  eraser_update(t, ctx, x, y);
  stroke_commit(t->stroke, ctx, "Eraser");
  stroke_free(t->stroke);
  t->stroke = NULL;
}

static void
shape_begin(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  (void) ctx;                      /* the color is chosen at commit time */
  t->button = button;
  t->start_x = t->cur_x = x;
  t->start_y = t->cur_y = y;
}

static void
line_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpPoint p = clamp_segment_point(ctx, t->start_x, t->start_y, x, y);
  t->cur_x = p.x; t->cur_y = p.y;
  preview(t, ctx, KP_PREVIEW_LINE);
}

static void
line_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpPoint p = clamp_segment_point(ctx, t->start_x, t->start_y, x, y);
  t->cur_x = p.x; t->cur_y = p.y;
  if (ctx->preview)
    ctx->preview(ctx, KP_PREVIEW_NONE, kp_rect_empty(), FALSE);
  shape_commit(t, ctx, "Line", KP_PREVIEW_LINE);
}

static void
rect_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  t->cur_x = x; t->cur_y = y;
  preview(t, ctx, KP_PREVIEW_RECT);
}

static void
rect_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  t->cur_x = x; t->cur_y = y;
  if (ctx->preview)
    ctx->preview(ctx, KP_PREVIEW_NONE, kp_rect_empty(), FALSE);
  shape_commit(t, ctx, ctx->fill_shapes ? "Filled Rectangle" : "Rectangle", KP_PREVIEW_RECT);
}

static void
ellipse_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  t->cur_x = x; t->cur_y = y;
  preview(t, ctx, KP_PREVIEW_ELLIPSE);
}

static void
ellipse_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  t->cur_x = x; t->cur_y = y;
  if (ctx->preview)
    ctx->preview(ctx, KP_PREVIEW_NONE, kp_rect_empty(), FALSE);
  shape_commit(t, ctx, ctx->fill_shapes ? "Filled Ellipse" : "Ellipse", KP_PREVIEW_ELLIPSE);
}

static void
fill_clicked(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  (void) t;
  KpImage *before = kp_image_copy(ctx->image);
  KpColor target = (button == 3) ? ctx->secondary : ctx->primary;

  KpRect dirty;
  int changed = kp_image_flood_fill(ctx->image, x, y, target, ctx->similarity, &dirty);
  if (changed == 0) {
    kp_image_free(before);
    return;
  }
  snapshot_commit(before, ctx->image, dirty, ctx, "Fill");
}

static void
picker_clicked(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  (void) t;
  KpColor c = kp_image_get_color(ctx->image, x, y);
  if (button == 3)
    ctx->secondary = c;
  else
    ctx->primary = c;
  if (ctx->picked)
    ctx->picked(ctx, c);
}

/* ---------------------------------------------------------------- selection */

/* KolourPaint's kpToolTextSelectionBrush / kpAbstractSelectionTool boils down
 * to two modes on mouse press: start a new rubber band, or grab the pixels
 * inside the existing selection and drag them. Same here. */
typedef struct {
  gboolean moving;
  gboolean resizing;
  int      handle;      /* KpHandle mask, while resizing */
  gboolean lifted;      /* the pixels are out of the image already */
  gboolean punched;     /* this stroke is the one that made the hole */
  KpImage *before;      /* whole-image snapshot, for the undo command */
  KpImage *content;     /* the pixels being dragged, until they are lifted */
  KpRect   orig;        /* where they came from - the hole left behind */
  int      grab_x, grab_y;   /* cursor offset inside the selection */
} KpSelState;

static KpRect
norm_rect(int x0, int y0, int x1, int y1)
{
  int ax = MIN(x0, x1), ay = MIN(y0, y1);
  return (KpRect){ ax, ay, MAX(x0, x1) - ax + 1, MAX(y0, y1) - ay + 1 };
}

static gboolean
rect_contains(KpRect r, int x, int y)
{
  return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

/* The eight grab squares of kpView::selectionResizeHandleAtomicSize(). Their
 * side is a screen measure - 9..13 px whatever the zoom - and they shrink one
 * at a time until the selection is large enough to carry them (kpView's test:
 * one side at least five of them long), and disappear below that so that a
 * small selection stays movable. In image pixels the side is a different number
 * at every zoom, which is why the zoom is an argument. */
int
kp_selection_handles(KpRect sel, double zoom, KpRect out[8])
{
  if (!kp_rect_valid(sel) || zoom <= 0.0)
    return 0;

  int atomic = MIN(13, MAX(9, (int) (zoom * 100.0) / 100));
  while (atomic > 0 && !(sel.w * zoom >= atomic * 5 || sel.h * zoom >= atomic * 5))
    atomic--;
  if (atomic <= 0)
    return 0;

  /* Round up: a grab square may be a pixel bigger on screen than the 9..13
   * KolourPaint asks for, but never smaller, and never zero wide. */
  int a = MAX(1, (int) ceil(atomic / zoom));
  int x = sel.x, y = sel.y, w = sel.w, h = sel.h;

  out[0] = (KpRect){ x,               y,               a, a };   /* top left     */
  out[1] = (KpRect){ x + (w - a) / 2, y,               a, a };   /* top          */
  out[2] = (KpRect){ x + w - a,       y,               a, a };   /* top right    */
  out[3] = (KpRect){ x,               y + (h - a) / 2, a, a };   /* left         */
  out[4] = (KpRect){ x + w - a,       y + (h - a) / 2, a, a };   /* right        */
  out[5] = (KpRect){ x,               y + h - a,       a, a };   /* bottom left  */
  out[6] = (KpRect){ x + (w - a) / 2, y + h - a,       a, a };   /* bottom       */
  out[7] = (KpRect){ x + w - a,       y + h - a,       a, a };   /* bottom right */
  return a;
}

/* The same eight squares as kp_selection_handles, but the size they are painted
 * at: kpView::selectionResizeHandlesViewRegion() draws them a screen pixel
 * smaller than the area that grabs whenever the zoom is 150% or less - "at low
 * zoom, resize handles will probably be too big and overlap text / cursor / too
 * much of selection. So limit the _visual_ size of handles at low zoom. The
 * handles' grab area remains the same for usability". The shrink is one screen
 * pixel there; here it is one image pixel, which is the same thing at 100% and
 * at most half a pixel off at 150%. */
int
kp_selection_handles_drawn (KpRect sel, double zoom, KpRect out[8])
{
  int a = kp_selection_handles(sel, zoom, out);
  if (a == 0 || zoom > 1.5)
    return a;

  for (int i = 0; i < 8; i++) {
    out[i].w = MAX(1, a - 1);
    out[i].h = MAX(1, a - 1);
  }
  return a;
}

/* kpView::mouseOnSelectionResizeHandle()'s order of preference: "Favour the
 * bottom & right and the corners", so a corner wins where its square overlaps
 * an edge's. */
static const int HANDLE_ORDER[8] = {
  KP_HANDLE_BOTTOM | KP_HANDLE_RIGHT,
  KP_HANDLE_TOP    | KP_HANDLE_RIGHT,
  KP_HANDLE_BOTTOM | KP_HANDLE_LEFT,
  KP_HANDLE_TOP    | KP_HANDLE_LEFT,
  KP_HANDLE_RIGHT,
  KP_HANDLE_BOTTOM,
  KP_HANDLE_TOP,
  KP_HANDLE_LEFT,
};
static const int HANDLE_SLOT[8] = { 7, 2, 5, 0, 4, 6, 1, 3 };

int
kp_selection_handle_at(KpRect sel, double zoom, int x, int y)
{
  KpRect h[8];
  if (!kp_selection_handles(sel, zoom, h))
    return KP_HANDLE_NONE;

  for (int i = 0; i < 8; i++)
    if (rect_contains(h[HANDLE_SLOT[i]], x, y))
      return HANDLE_ORDER[i];
  return KP_HANDLE_NONE;
}

static void
sel_state_free(KpSelState *s)
{
  if (!s)
    return;
  kp_image_free(s->before);
  kp_image_free(s->content);
  g_free(s);
}

static void
select_begin(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  (void) button;

  KpSelState *s = g_new0(KpSelState, 1);

  /* kpAbstractSelectionTool::calculateDrawType(): a press on a handle resizes
   * the selection, a press inside it moves its pixels, and anywhere else
   * starts a new rubber band. */
  int handle = ctx->has_selection
                 ? kp_selection_handle_at(ctx->selection, ctx->zoom, x, y)
                 : KP_HANDLE_NONE;

  if (handle) {
    s->resizing = TRUE;
    s->handle = handle;
    s->orig = ctx->selection;
    /* The pixels are scaled from what they were when the drag began, not from
     * the previous frame of it - kpToolSelectionResizeScaleCommand keeps its
     * original selection for the same reason. */
    if (ctx->floating)
      s->content = kp_image_copy(ctx->floating);
  } else if (ctx->has_selection && rect_contains(ctx->selection, x, y)) {
    s->moving = TRUE;
    s->orig = ctx->selection;
    s->grab_x = x - s->orig.x;
    s->grab_y = y - s->orig.y;
    s->before = kp_image_copy(ctx->image);

    if (ctx->floating) {
      /* Already lifted by an earlier drag, so the image has a hole where the
       * pixels are. Leave them in the float - the drag moves it, and there is
       * no second hole to punch. */
      s->lifted = TRUE;
    } else {
      s->content = kp_image_extract(ctx->image, s->orig);
    }
  }

  t->stroke = s;
  t->start_x = t->cur_x = x;
  t->start_y = t->cur_y = y;
}

static void
select_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpSelState *s = t->stroke;
  if (!s)
    return;

  int w = kp_image_width(ctx->image), h = kp_image_height(ctx->image);

  if (s->resizing) {
    /* drawResizeScaleCalculateNewSelectionPosSize(): the dragged edge follows
     * the cursor, the opposite one does not move, and the selection never
     * collapses below a pixel. KolourPaint lets a selection hang off the
     * canvas; ours is clipped to it everywhere else, so the clamp goes here
     * too and a handle cannot be dragged into nowhere. */
    int dx = x - t->start_x, dy = y - t->start_y;
    int l = s->orig.x, tp = s->orig.y;
    int r = s->orig.x + s->orig.w - 1, b = s->orig.y + s->orig.h - 1;

    if (s->handle & KP_HANDLE_LEFT)   l = CLAMP(l + dx, 0, r);
    if (s->handle & KP_HANDLE_RIGHT)  r = CLAMP(r + dx, l, w - 1);
    if (s->handle & KP_HANDLE_TOP)    tp = CLAMP(tp + dy, 0, b);
    if (s->handle & KP_HANDLE_BOTTOM) b = CLAMP(b + dy, tp, h - 1);

    KpRect n = (KpRect){ l, tp, r - l + 1, b - tp + 1 };
    if (n.x == ctx->selection.x && n.y == ctx->selection.y &&
        n.w == ctx->selection.w && n.h == ctx->selection.h)
      return;

    ctx->selection = n;

    /* Resizing a selection that has content resizes the content with it -
     * kpToolSelectionResizeScaleCommand::resizeAndMoveTo() smooth-scales it,
     * which is what a handle drag does in KolourPaint. */
    if (s->content) {
      KpImage *scaled = kp_image_scaled(s->content, n.w, n.h, TRUE);
      if (scaled) {
        kp_image_free(ctx->floating);
        ctx->floating = scaled;
        if (ctx->changed)
          ctx->changed(ctx);
      }
    }

    if (ctx->selection_changed)
      ctx->selection_changed(ctx);
    return;
  }

  if (s->moving) {
    /* Once the pixels are lifted they live in the float, not in the stroke. */
    KpImage *pixels = s->content ? s->content : ctx->floating;
    if (!pixels)
      return;

    int cw = kp_image_width(pixels), ch = kp_image_height(pixels);

    /* Keep at least one column/row of the selection on the canvas, the way
     * KolourPaint clamps a dragged selection. */
    int nx = CLAMP(x - s->grab_x, -(cw - 1), w - 1);
    int ny = CLAMP(y - s->grab_y, -(ch - 1), h - 1);
    t->cur_x = nx;
    t->cur_y = ny;

    /* The first time the selection actually moves, its pixels come out of the
     * image and travel on their own. From then on the drag writes nothing to
     * the image at all: the canvas the selection passes over, and whatever it
     * stopped on before, is left exactly as it was. */
    if (!s->lifted) {
      KpRect hole = kp_rect_intersect(s->orig, (KpRect){ 0, 0, w, h });
      if (kp_rect_valid(hole))
        kp_image_fill_rect(ctx->image, hole, KP_COLOR_TRANSPARENT);
      ctx->floating = s->content;
      s->content = NULL;
      s->lifted = TRUE;
      s->punched = TRUE;
    }

    ctx->selection = (KpRect){ nx, ny, cw, ch };
    ctx->has_selection = TRUE;
    if (ctx->selection_changed)
      ctx->selection_changed(ctx);
    if (ctx->changed)
      ctx->changed(ctx);
    return;
  }

  t->cur_x = x;
  t->cur_y = y;
  if (ctx->preview)
    ctx->preview(ctx, KP_PREVIEW_SELECTION, norm_rect(t->start_x, t->start_y, x, y), FALSE);
}

static void
select_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpSelState *s = t->stroke;
  t->stroke = NULL;
  if (!s)
    return;

  if (s->resizing) {
    select_update(t, ctx, x, y);

    /* Nothing to undo: a border-only resize changes no pixels at all, and the
     * pixels of a floating selection are still above the canvas rather than in
     * it - the hole they came out of was punched by an earlier, already
     * recorded drag. */
    sel_state_free(s);
    return;
  }

  if (s->moving) {
    select_update(t, ctx, x, y);

    if (!s->lifted) {
      sel_state_free(s);              /* a click inside the selection: no-op */
      return;
    }

    if (t->cur_x == s->orig.x && t->cur_y == s->orig.y) {
      /* Dragged back to where it started: put the pixels down again and leave
       * neither a trace nor an undo step. */
      kp_image_blit(ctx->image, ctx->floating, s->orig.x, s->orig.y, TRUE);
      kp_image_free(ctx->floating);
      ctx->floating = NULL;
      sel_state_free(s);
      if (ctx->changed)
        ctx->changed(ctx);
      return;
    }

    /* All the image lost is the hole the pixels were dragged out of; the
     * pixels themselves are still floating above the canvas. A drag of a
     * selection that was already floating changes the image not at all, so it
     * gets no command - there is nothing for undo to take back. */
    if (s->punched) {
      KpRect hole = kp_rect_intersect(s->orig, (KpRect){ 0, 0, kp_image_width(ctx->image),
                                                         kp_image_height(ctx->image) });
      snapshot_commit(s->before, ctx->image, hole, ctx, "Move Selection");
      s->before = NULL;               /* handed to the command */
    }

    sel_state_free(s);
    return;
  }

  /* A new rubber band, or a click that clears the old selection: whatever was
   * floating has to land first or its pixels are stranded. */
  if (ctx->floating && ctx->merge_floating)
    ctx->merge_floating(ctx, NULL);

  KpRect r = norm_rect(t->start_x, t->start_y, x, y);
  r = kp_rect_intersect(r, (KpRect){ 0, 0, kp_image_width(ctx->image),
                                     kp_image_height(ctx->image) });
  if (ctx->preview)
    ctx->preview(ctx, KP_PREVIEW_NONE, kp_rect_empty(), FALSE);

  /* A click that is not a drag clears the selection. */
  if (r.w < 2 || r.h < 2) {
    ctx->has_selection = FALSE;
    ctx->selection = kp_rect_empty();
  } else {
    ctx->selection = r;
    ctx->has_selection = TRUE;
  }
  if (ctx->selection_changed)
    ctx->selection_changed(ctx);

  sel_state_free(s);
}

/* kpAbstractSelectionTool::keyPressEvent(): Escape with a selection and no drag
 * in progress pushes the selection onto the document - the floating pixels land
 * where they are and the border goes away - and the arrow keys nudge it a pixel
 * at a time. Delete and Cut are the window's, and they drop the selection too. */
static gboolean
select_key(KpTool *t, KpToolContext *ctx, KpKey key, const char *utf8)
{
  (void) utf8;

  if (key == KP_KEY_CANCEL) {
    if (!ctx->has_selection || t->dragging)
      return FALSE;
    if (ctx->merge_floating)
      ctx->merge_floating(ctx, NULL);
    ctx->has_selection = FALSE;
    ctx->selection = kp_rect_empty();
    if (ctx->selection_changed)
      ctx->selection_changed(ctx);
    return TRUE;
  }

  int dx = 0, dy = 0;
  switch (key) {
    case KP_KEY_LEFT:  dx = -1; break;
    case KP_KEY_RIGHT: dx =  1; break;
    case KP_KEY_UP:    dy = -1; break;
    case KP_KEY_DOWN:  dy =  1; break;
    default: return FALSE;
  }

  if (!ctx->has_selection || t->dragging)
    return FALSE;

  /* The same clamp as a drag: at least one pixel of the selection stays on the
   * canvas, so nudging cannot push it off the edge and lose it. */
  KpRect s = ctx->selection;
  s.x = CLAMP(s.x + dx, -(int) s.w + 1, kp_image_width(ctx->image) - 1);
  s.y = CLAMP(s.y + dy, -(int) s.h + 1, kp_image_height(ctx->image) - 1);
  if (s.x == ctx->selection.x && s.y == ctx->selection.y)
    return TRUE;

  ctx->selection = s;
  if (ctx->selection_changed)
    ctx->selection_changed(ctx);
  return TRUE;
}

/* hover() + setCursorCreate/Move/ResizeScale(): the pointer takes the shape of
 * whatever a press would do - resize a handle, move the selection, or start a
 * new band. Qt's SizeFDiag is the top-left/bottom-right pair and SizeBDiag the
 * other diagonal; GTK names the same two by the direction they run. */
static const char *
select_cursor(KpTool *t, KpToolContext *ctx, int x, int y)
{
  (void) t;

  if (!ctx->has_selection)
    return NULL;

  int h = kp_selection_handle_at(ctx->selection, ctx->zoom, x, y);
  if (h) {
    if ((h & (KP_HANDLE_TOP | KP_HANDLE_BOTTOM)) == 0)
      return "ew-resize";
    if ((h & (KP_HANDLE_LEFT | KP_HANDLE_RIGHT)) == 0)
      return "ns-resize";
    return ((h & KP_HANDLE_TOP) != 0) == ((h & KP_HANDLE_LEFT) != 0)
             ? "nwse-resize" : "nesw-resize";
  }

  return rect_contains(ctx->selection, x, y) ? "move" : NULL;
}

/* -------------------------------------------------------------- spray can */

static void
spray_scatter(KpStroke *s, KpToolContext *ctx, int cx, int cy)
{
  int radius = 4 + ctx->brush_width;
  for (int i = 0; i < 24; i++) {
    double a = g_random_double_range(0, 2 * G_PI);
    /* sqrt() keeps the droplets evenly spread over the disc instead of
     * clustering at the centre. */
    double r = radius * sqrt(g_random_double_range(0, 1));
    stroke_touch(s, ctx->image, cx + (int) lround(r * cos(a)),
                 cy + (int) lround(r * sin(a)), s->color);
  }
}

static void
spray_begin(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  KpColor c = (button == 3) ? ctx->secondary : ctx->primary;
  t->stroke = stroke_new(x, y, c);
  spray_scatter(t->stroke, ctx, x, y);
  t->cur_x = x;
  t->cur_y = y;
  if (ctx->changed)
    ctx->changed(ctx);
}

static void
spray_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpStroke *s = t->stroke;
  if (!s)
    return;
  spray_scatter(s, ctx, x, y);
  t->cur_x = x;
  t->cur_y = y;
  if (ctx->changed)
    ctx->changed(ctx);
}

static void
spray_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  spray_update(t, ctx, x, y);
  stroke_commit(t->stroke, ctx, "Spray");
  stroke_free(t->stroke);
  t->stroke = NULL;
}

/* ------------------------------------------------------------ registry */

/* Designated so the transient stroke state below is left at zero without
 * having to spell it out for every tool. */
/* ------------------------------------------------------------ polygon
 *
 * kpPolygonTool: click to drop a vertex, the rubber band follows the cursor
 * from the last one, and a click of the other mouse button (KolourPaint's
 * way), Return, or clicking back on the first vertex closes the shape.
 * Backspace drops the last vertex, Escape throws it away. That needs
 * keyboard input, which is why KpTool has key()/cancel() and the canvas
 * forwards presses to the active tool.
 */

typedef struct {
  GArray *pts;     /* KpPoint - the vertices fixed so far */
  GArray *shown;   /* pts + the cursor, what the preview draws */
} KpPolygon;

static void
polygon_preview(KpTool *t, KpToolContext *ctx)
{
  KpPolygon *poly = t->stroke;
  if (!poly || !ctx->preview)
    return;

  g_array_set_size(poly->shown, 0);
  g_array_append_vals(poly->shown, poly->pts->data, poly->pts->len);
  KpPoint cursor = { t->cur_x, t->cur_y };
  g_array_append_val(poly->shown, cursor);

  int minx = t->cur_x, miny = t->cur_y, maxx = t->cur_x, maxy = t->cur_y;
  for (guint i = 0; i < poly->pts->len; i++) {
    KpPoint p = g_array_index(poly->pts, KpPoint, i);
    minx = MIN(minx, p.x); miny = MIN(miny, p.y);
    maxx = MAX(maxx, p.x); maxy = MAX(maxy, p.y);
  }

  ctx->preview_poly = (const KpPoint *) poly->shown->data;
  ctx->n_preview_poly = (int) poly->shown->len;
  ctx->preview(ctx, KP_PREVIEW_POLYGON,
               (KpRect){ minx, miny, maxx - minx + 1, maxy - miny + 1 },
               ctx->fill_shapes);
}

static void
polygon_clear(KpTool *t, KpToolContext *ctx)
{
  KpPolygon *poly = t->stroke;
  if (!poly)
    return;

  g_array_free(poly->pts, TRUE);
  g_array_free(poly->shown, TRUE);
  g_free(poly);
  t->stroke = NULL;
  t->dragging = FALSE;
  ctx->preview_poly = NULL;
  ctx->n_preview_poly = 0;

  if (ctx->preview)
    ctx->preview(ctx, KP_PREVIEW_NONE, kp_rect_empty(), FALSE);
}

static void
polygon_commit(KpTool *t, KpToolContext *ctx)
{
  KpPolygon *poly = t->stroke;
  if (!poly || poly->pts->len < 2) {
    polygon_clear(t, ctx);
    return;
  }

  int thick = MAX(1, ctx->brush_width);
  int minx = INT_MAX, miny = INT_MAX, maxx = INT_MIN, maxy = INT_MIN;
  for (guint i = 0; i < poly->pts->len; i++) {
    KpPoint p = g_array_index(poly->pts, KpPoint, i);
    minx = MIN(minx, p.x); miny = MIN(miny, p.y);
    maxx = MAX(maxx, p.x); maxy = MAX(maxy, p.y);
  }

  KpRect rect = { minx - thick, miny - thick,
                  (maxx - minx) + 2 * thick + 1, (maxy - miny) + 2 * thick + 1 };
  rect = kp_rect_intersect(rect, (KpRect){ 0, 0, kp_image_width(ctx->image),
                                           kp_image_height(ctx->image) });
  if (!kp_rect_valid(rect)) {
    polygon_clear(t, ctx);
    return;
  }

  KpColor color = (t->button == 3) ? ctx->secondary : ctx->primary;
  KpImage *before = kp_image_copy(ctx->image);

  kp_image_draw_polygon(ctx->image, (const KpPoint *) poly->pts->data,
                        (int) poly->pts->len, color,
                        ctx->fill_shapes && poly->pts->len >= 3, thick);

  snapshot_commit(before, ctx->image, rect, ctx,
                  (ctx->fill_shapes && poly->pts->len >= 3) ? "Filled Polygon" : "Polygon");

  polygon_clear(t, ctx);
}

/* The current segment's free end, angle-clamped from the last fixed
 * vertex when Shift/Ctrl is held. */
static KpPoint
poly_segment_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpPolygon *poly = t->stroke;
  if (!poly || poly->pts->len == 0)
    return (KpPoint){ x, y };
  KpPoint last = g_array_index(poly->pts, KpPoint, poly->pts->len - 1);
  return clamp_segment_point(ctx, last.x, last.y, x, y);
}

static void
poly_begin(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  /* KolourPaint finishes a polygon with a click of the other mouse button
   * (kpToolPolygonalBase::beginDraw(): "Clicking the other mouse button?
   * Finish shape."). That press arrives here, between segments, with the
   * vertices fixed - so it commits them instead of dropping another one.
   * The originating button is remembered from the first press; it used to
   * be overwritten by every press, which made the comparison (and the
   * outline color) follow whichever button came last. */
  if (t->stroke && button != t->button) {
    polygon_commit(t, ctx);
    return;
  }

  t->cur_x = x;
  t->cur_y = y;

  if (!t->stroke) {
    KpPolygon *poly = g_new0(KpPolygon, 1);
    poly->pts = g_array_new(FALSE, FALSE, sizeof(KpPoint));
    poly->shown = g_array_new(FALSE, FALSE, sizeof(KpPoint));
    t->stroke = poly;
    t->dragging = TRUE;
    t->button = button;
    KpPoint first = { x, y };
    g_array_append_val(poly->pts, first);
  } else {
    KpPoint p = poly_segment_end(t, ctx, x, y);
    t->cur_x = p.x; t->cur_y = p.y;
  }

  polygon_preview(t, ctx);
}

static void
poly_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpPoint p = poly_segment_end(t, ctx, x, y);
  t->cur_x = p.x; t->cur_y = p.y;
  polygon_preview(t, ctx);
}

static void
poly_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpPolygon *poly = t->stroke;
  if (!poly)
    return;

  KpPoint p = poly_segment_end(t, ctx, x, y);
  t->cur_x = p.x; t->cur_y = p.y;

  KpPoint first = g_array_index(poly->pts, KpPoint, 0);
  if (poly->pts->len >= 3 && p.x == first.x && p.y == first.y) {
    polygon_commit(t, ctx);        /* clicking the first vertex closes the shape */
    return;
  }

  /* A click (press and release on the spot) must not duplicate the vertex
   * the press already fixed: poly_begin() appended the first point, and
   * the release used to append it again, leaving a zero-length first
   * segment that Backspace then had to eat through. */
  KpPoint last = g_array_index(poly->pts, KpPoint, poly->pts->len - 1);
  if (p.x != last.x || p.y != last.y)
    g_array_append_val(poly->pts, p);
  polygon_preview(t, ctx);
}

static gboolean
poly_key(KpTool *t, KpToolContext *ctx, KpKey key, const char *utf8)
{
  (void) utf8;
  KpPolygon *poly = t->stroke;
  if (!poly)
    return FALSE;                 /* nothing in progress, nothing to consume */

  switch (key) {
    case KP_KEY_CONFIRM:
      polygon_commit(t, ctx);
      return TRUE;
    case KP_KEY_CANCEL:
      polygon_clear(t, ctx);
      return TRUE;
    case KP_KEY_UNDO_POINT:
      if (poly->pts->len > 0)
        g_array_set_size(poly->pts, poly->pts->len - 1);
      polygon_preview(t, ctx);
      return TRUE;
    default:
      return FALSE;               /* the text tool's keys are not the polygon's */
  }
}

/* ---------------------------------------------------------------- curve
 *
 * kpToolCurve on kpToolPolygonalBase: drag out the start and end points,
 * then drag the first control point, then the second - the fourth point
 * landing finishes the curve by itself - or click the other mouse
 * button (or press Return) to finish early with a line or a
 * single-control-point curve. Points keep the base class's order
 * [start, end, control1, control2], stored in the polygon's state
 * struct. Only the initial line is angle-clamped under Shift/Ctrl;
 * control drags are not (drawingALine() is false for them). The state
 * struct, its preview arrays and its teardown are the polygon's. */
static void
curve_preview(KpTool *t, KpToolContext *ctx)
{
  KpPolygon *poly = t->stroke;
  if (!poly || !ctx->preview)
    return;

  g_array_set_size(poly->shown, 0);
  g_array_append_vals(poly->shown, poly->pts->data, poly->pts->len);
  KpPoint cursor = { t->cur_x, t->cur_y };
  g_array_append_val(poly->shown, cursor);

  int minx = t->cur_x, miny = t->cur_y, maxx = t->cur_x, maxy = t->cur_y;
  for (guint i = 0; i < poly->pts->len; i++) {
    KpPoint p = g_array_index(poly->pts, KpPoint, i);
    minx = MIN(minx, p.x); miny = MIN(miny, p.y);
    maxx = MAX(maxx, p.x); maxy = MAX(maxy, p.y);
  }

  ctx->preview_poly = (const KpPoint *) poly->shown->data;
  ctx->n_preview_poly = (int) poly->shown->len;
  ctx->preview(ctx, KP_PREVIEW_CURVE,
               (KpRect){ minx, miny, maxx - minx + 1, maxy - miny + 1 }, FALSE);
}

static void
curve_commit(KpTool *t, KpToolContext *ctx)
{
  KpPolygon *poly = t->stroke;
  if (!poly || poly->pts->len < 2) {
    polygon_clear(t, ctx);
    return;
  }

  int thick = MAX(1, ctx->brush_width);
  int minx = INT_MAX, miny = INT_MAX, maxx = INT_MIN, maxy = INT_MIN;
  for (guint i = 0; i < poly->pts->len; i++) {
    KpPoint p = g_array_index(poly->pts, KpPoint, i);
    minx = MIN(minx, p.x); miny = MIN(miny, p.y);
    maxx = MAX(maxx, p.x); maxy = MAX(maxy, p.y);
  }

  /* A cubic bezier stays inside its points' bounding box, so the stroke
   * margin is all the dirty rect needs. */
  KpRect rect = { minx - thick, miny - thick,
                  (maxx - minx) + 2 * thick + 1, (maxy - miny) + 2 * thick + 1 };
  rect = kp_rect_intersect(rect, (KpRect){ 0, 0, kp_image_width(ctx->image),
                                           kp_image_height(ctx->image) });
  if (!kp_rect_valid(rect)) {
    polygon_clear(t, ctx);
    return;
  }

  KpColor color = (t->button == 3) ? ctx->secondary : ctx->primary;
  KpImage *before = kp_image_copy(ctx->image);
  kp_image_draw_curve(ctx->image, (const KpPoint *) poly->pts->data,
                      (int) poly->pts->len, color, thick);
  snapshot_commit(before, ctx->image, rect, ctx, "Curve");

  polygon_clear(t, ctx);
}

static void
curve_begin(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  if (t->stroke && button != t->button) {
    curve_commit(t, ctx);          /* other button finishes, as polygons do */
    return;
  }

  t->cur_x = x;
  t->cur_y = y;

  if (!t->stroke) {
    KpPolygon *poly = g_new0(KpPolygon, 1);
    poly->pts = g_array_new(FALSE, FALSE, sizeof(KpPoint));
    poly->shown = g_array_new(FALSE, FALSE, sizeof(KpPoint));
    t->stroke = poly;
    t->dragging = TRUE;
    t->button = button;
    KpPoint first = { x, y };
    g_array_append_val(poly->pts, first);
  }

  curve_preview(t, ctx);
}

static void
curve_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpPolygon *poly = t->stroke;
  if (poly && poly->pts->len == 1) {
    KpPoint start = g_array_index(poly->pts, KpPoint, 0);
    KpPoint p = clamp_segment_point(ctx, start.x, start.y, x, y);
    t->cur_x = p.x; t->cur_y = p.y;
  } else {
    t->cur_x = x; t->cur_y = y;
  }
  curve_preview(t, ctx);
}

static void
curve_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpPolygon *poly = t->stroke;
  if (!poly)
    return;

  if (poly->pts->len == 1) {
    /* Release of the initial drag fixes the end point (angle-clamped from
     * the start), even when it is a click on the start itself. */
    KpPoint start = g_array_index(poly->pts, KpPoint, 0);
    KpPoint p = clamp_segment_point(ctx, start.x, start.y, x, y);
    t->cur_x = p.x; t->cur_y = p.y;
    g_array_append_val(poly->pts, p);
    curve_preview(t, ctx);
    return;
  }

  KpPoint p = { x, y };
  t->cur_x = p.x; t->cur_y = p.y;
  g_array_append_val(poly->pts, p);

  if (poly->pts->len >= 4)
    curve_commit(t, ctx);          /* both control points are in: done */
  else
    curve_preview(t, ctx);
}

static gboolean
curve_key(KpTool *t, KpToolContext *ctx, KpKey key, const char *utf8)
{
  (void) utf8;
  KpPolygon *poly = t->stroke;
  if (!poly)
    return FALSE;

  switch (key) {
    case KP_KEY_CONFIRM:
      curve_commit(t, ctx);
      return TRUE;
    case KP_KEY_CANCEL:
      polygon_clear(t, ctx);
      return TRUE;
    case KP_KEY_UNDO_POINT:
      if (poly->pts->len > 1)
        g_array_set_size(poly->pts, poly->pts->len - 1);
      curve_preview(t, ctx);
      return TRUE;
    default:
      return FALSE;
  }
}

/* ---------------------------------------------------------------- text */

/* KolourPaint's tools/selection/text: a click or drag makes a box, the box is
 * typed into, and the string only becomes pixels when the box is finished -
 * Escape, a tool change, or a click outside it. Until then the box is live
 * state the canvas draws, exactly like kpTextSelection. The size constants are
 * kpTextSelection's: a 1px border, a 7px floor, and a click that makes a box
 * about 15 characters wide and one line tall. */

#define TEXT_BORDER 1
#define TEXT_MIN_DIM 7

static void
text_commit(KpTool *t, KpToolContext *ctx)
{
  KpTextBox *box = t->stroke;
  if (!box)
    return;

  t->stroke = NULL;
  ctx->text = NULL;

  if (kp_text_box_is_empty(box)) {
    kp_text_box_free(box);
    if (ctx->changed) ctx->changed(ctx);
    return;
  }

  KpImage *img = ctx->image;
  KpRect canvas = { 0, 0, kp_image_width(img), kp_image_height(img) };
  KpRect r = kp_rect_intersect(kp_text_box_rect(box), canvas);

  if (kp_rect_valid(r) && ctx->history) {
    guint32 *before = kp_image_region_get(img, r);
    kp_text_box_render(box, img);
    guint32 *after = kp_image_region_get(img, r);
    kp_history_push(ctx->history, kp_command_region_new("Add Text", r, before, after));
    g_free(before);
    g_free(after);
  } else {
    kp_text_box_render(box, img);
  }

  kp_text_box_free(box);
  if (ctx->changed) ctx->changed(ctx);
}

/* Grow the box to keep the text and the caret inside it - KolourPaint's
 * kpTextSelection resizes itself the same way as you type. */
static void
text_fit(KpTool *t, KpToolContext *ctx)
{
  KpTextBox *box = t->stroke;
  KpRect r = kp_text_box_rect(box);

  int tw = 0, th = 0;
  kp_text_box_extent(box, &tw, &th);

  KpRect caret = kp_text_box_caret_rect(box);
  int need_w = MAX(tw, caret.x + 1 - r.x);
  int need_h = MAX(th, caret.y + caret.h - r.y);

  int cw = kp_image_width(ctx->image), ch = kp_image_height(ctx->image);
  r.w = MIN(MAX(r.w, need_w + TEXT_BORDER * 2), MAX(TEXT_MIN_DIM, cw - r.x));
  r.h = MIN(MAX(r.h, need_h + TEXT_BORDER * 2), MAX(TEXT_MIN_DIM, ch - r.y));
  kp_text_box_set_rect(box, r);
}

static void
text_begin(KpTool *t, KpToolContext *ctx, int x, int y, guint button)
{
  KpTextBox *box = t->stroke;

  /* A click inside the open box moves the caret; a click outside finishes it.
   * (kpToolText_Create's "text box deselect - NOP" vs. creating a new one.) */
  if (box) {
    KpRect r = kp_text_box_rect(box);
    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
      kp_text_box_caret_at(box, x, y);
      t->dragging = FALSE;
      if (ctx->changed) ctx->changed(ctx);
      return;
    }
    text_commit(t, ctx);
  }

  box = kp_text_box_new();
  kp_text_box_set_font(box, ctx->text_family ? ctx->text_family : "Sans",
                       ctx->text_size > 0 ? ctx->text_size : 12.0);
  kp_text_box_set_color(box, button == 3 ? ctx->secondary : ctx->primary);
  kp_text_box_set_rect(box, (KpRect){ x, y, 0, 0 });

  t->stroke = box;
  ctx->text = box;
  t->dragging = TRUE;
  t->button = button;
  t->start_x = t->cur_x = x;
  t->start_y = t->cur_y = y;

  if (ctx->changed) ctx->changed(ctx);
}

static void
text_update(KpTool *t, KpToolContext *ctx, int x, int y)
{
  KpTextBox *box = t->stroke;
  if (!box || !t->dragging)
    return;

  t->cur_x = x; t->cur_y = y;

  int x0 = MIN(t->start_x, t->cur_x), y0 = MIN(t->start_y, t->cur_y);
  int x1 = MAX(t->start_x, t->cur_x), y1 = MAX(t->start_y, t->cur_y);

  KpRect r = { x0, y0, x1 - x0 + 1, y1 - y0 + 1 };
  if (r.w < TEXT_MIN_DIM) r.w = TEXT_MIN_DIM;
  if (r.h < TEXT_MIN_DIM) r.h = TEXT_MIN_DIM;

  int cw = kp_image_width(ctx->image), ch = kp_image_height(ctx->image);
  r.x = CLAMP(r.x, 0, MAX(0, cw - r.w));
  r.y = CLAMP(r.y, 0, MAX(0, ch - r.h));

  kp_text_box_set_rect(box, r);
  if (ctx->changed) ctx->changed(ctx);
}

static void
text_end(KpTool *t, KpToolContext *ctx, int x, int y)
{
  (void) x; (void) y;
  KpTextBox *box = t->stroke;
  if (!box)
    return;

  t->dragging = FALSE;

  /* A click, not a drag: make a box of "preferred minimum" size - about 15
   * characters wide, one line tall (kpTextSelection::PreferredMinimum*). */
  KpRect r = kp_text_box_rect(box);
  if (r.w <= TEXT_MIN_DIM && r.h <= TEXT_MIN_DIM) {
    int probe_w = 0, probe_h = 0;
    kp_text_box_extent_of(box, "1234567890abcde", &probe_w, &probe_h);  /* ~15 chars, as kpTextSelection measures */

    int pref_w = CLAMP(MAX(150, TEXT_BORDER * 2 + probe_w), TEXT_MIN_DIM, 250);
    int pref_h = CLAMP(TEXT_BORDER * 2 + probe_h, TEXT_MIN_DIM, 150);

    int cw = kp_image_width(ctx->image), ch = kp_image_height(ctx->image);
    r.w = MIN(pref_w, cw - t->start_x);
    r.h = MIN(pref_h, ch - t->start_y);
    r.x = t->start_x;
    r.y = t->start_y;
    kp_text_box_set_rect(box, r);
  }

  if (ctx->changed) ctx->changed(ctx);
}

static gboolean
text_key(KpTool *t, KpToolContext *ctx, KpKey key, const char *utf8)
{
  KpTextBox *box = t->stroke;
  if (!box)
    return FALSE;

  /* Same dispatch as kpToolText_KeyboardEvents.cpp: arrows, Home/End,
   * Backspace, Delete, Enter, and everything else is typed text. */
  switch (key) {
    case KP_KEY_CHARACTER: kp_text_box_insert(box, utf8);   break;
    case KP_KEY_CONFIRM:   kp_text_box_newline(box);        break;
    case KP_KEY_UNDO_POINT: kp_text_box_backspace(box);     break;
    case KP_KEY_DELETE:    kp_text_box_delete(box);         break;
    case KP_KEY_LEFT:      kp_text_box_caret_move(box, KP_CARET_LEFT);  break;
    case KP_KEY_RIGHT:     kp_text_box_caret_move(box, KP_CARET_RIGHT); break;
    case KP_KEY_UP:        kp_text_box_caret_move(box, KP_CARET_UP);    break;
    case KP_KEY_DOWN:      kp_text_box_caret_move(box, KP_CARET_DOWN);  break;
    case KP_KEY_HOME:      kp_text_box_caret_move(box, KP_CARET_HOME);  break;
    case KP_KEY_END:       kp_text_box_caret_move(box, KP_CARET_END);   break;
    case KP_KEY_CANCEL:
      /* Escape ends the text. KolourPaint lets it fall through to the
       * selection tool's cancel, which merges the box into the image. */
      text_commit(t, ctx);
      return TRUE;
    default:
      return FALSE;
  }

  text_fit(t, ctx);
  if (ctx->changed) ctx->changed(ctx);
  return TRUE;
}

#define KP_TOOL(_id, _label, _icon, _cursor, _key, _point, _begin, _update, _end, _clicked) \
  { .id = _id, .label = _label, .icon_name = _icon, .cursor_name = _cursor,        \
    .shortcut = _key, .is_point_tool = _point,                                     \
    .begin = _begin, .update = _update, .end = _end, .clicked = _clicked }
#define KP_TOOL_KBD(_id, _label, _icon, _cursor, _key, _point, _begin, _update, _end, _kbd, _cancel) \
  { .id = _id, .label = _label, .icon_name = _icon, .cursor_name = _cursor,        \
    .shortcut = _key, .is_point_tool = _point,                                     \
    .begin = _begin, .update = _update, .end = _end,                               \
    .key = _kbd, .cancel = _cancel }

static KpTool tool_pen    = KP_TOOL("pen",    "Pen",          "kp-tool-pen-symbolic",    "crosshair", "p", FALSE, pen_begin,    pen_update,    pen_end,    NULL);
static KpTool tool_eraser = KP_TOOL("eraser", "Eraser",       "kp-tool-eraser-symbolic", "cell",      "e", FALSE, eraser_begin, eraser_update, eraser_end, NULL);
static KpTool tool_spray  = KP_TOOL("spray",  "Spray Can",    "kp-tool-spray-symbolic",  "cell",      "s", FALSE, spray_begin,  spray_update,  spray_end,  NULL);
static KpTool tool_line   = KP_TOOL("line",   "Line",         "kp-tool-line-symbolic",   "crosshair", "l", FALSE, shape_begin,  line_update,   line_end,   NULL);
static KpTool tool_rect   = KP_TOOL("rect",   "Rectangle",    "kp-tool-rect-symbolic",   "crosshair", "r", FALSE, shape_begin,  rect_update,   rect_end,   NULL);
static KpTool tool_ellipse= KP_TOOL("ellipse","Ellipse",      "kp-tool-ellipse-symbolic","crosshair", "c", FALSE, shape_begin,  ellipse_update,ellipse_end,NULL);
static KpTool tool_fill   = KP_TOOL("fill",   "Flood Fill",   "kp-tool-fill-symbolic",   "crosshair", "f", TRUE,  NULL, NULL, NULL, fill_clicked);
static KpTool tool_picker = KP_TOOL("picker", "Color Picker", "kp-tool-picker-symbolic", "crosshair", "i", TRUE,  NULL, NULL, NULL, picker_clicked);
/* The one tool whose cursor depends on where the pointer is, so it is spelled
 * out rather than built with KP_TOOL_KBD. */
static KpTool tool_select = {
  .id = "select", .label = "Selection", .icon_name = "kp-tool-select-symbolic",
  .cursor_name = "crosshair", .shortcut = "v", .is_point_tool = FALSE,
  .begin = select_begin, .update = select_update, .end = select_end,
  .key = select_key, .cursor = select_cursor,
};
static KpTool tool_curve  = KP_TOOL_KBD("curve",   "Curve",    "kp-tool-curve-symbolic",  "crosshair", "k", FALSE, curve_begin,  curve_update,  curve_end,  curve_key, polygon_clear);
static KpTool tool_polygon= KP_TOOL_KBD("polygon", "Polygon",  "kp-tool-polygon-symbolic","crosshair", "y", FALSE, poly_begin,   poly_update,   poly_end,   poly_key, polygon_clear);
static KpTool tool_text   = KP_TOOL_KBD("text",    "Text",       "kp-tool-text-symbolic",   "x-text",    "t", FALSE, text_begin,   text_update,   text_end,   text_key, text_commit);

const GList *
kp_tools(void)
{
  static GList *tools = NULL;
  if (!tools) {
    tools = g_list_append(tools, &tool_pen);
    tools = g_list_append(tools, &tool_eraser);
    tools = g_list_append(tools, &tool_spray);
    tools = g_list_append(tools, &tool_line);
    tools = g_list_append(tools, &tool_rect);
    tools = g_list_append(tools, &tool_ellipse);
    tools = g_list_append(tools, &tool_curve);
    tools = g_list_append(tools, &tool_polygon);
    tools = g_list_append(tools, &tool_fill);
    tools = g_list_append(tools, &tool_picker);
    tools = g_list_append(tools, &tool_select);
    tools = g_list_append(tools, &tool_text);
  }
  return tools;
}

KpTool *
kp_tool_find(const char *id)
{
  if (!id)
    return NULL;

  for (const GList *l = kp_tools(); l; l = l->next) {
    KpTool *t = l->data;
    if (g_strcmp0(t->id, id) == 0)
      return t;
  }
  return NULL;
}
