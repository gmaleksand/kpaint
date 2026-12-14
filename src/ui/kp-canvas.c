/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kp-canvas.h"
#include <math.h>

enum { SIGNAL_CURSOR_MOVED, SIGNAL_MODIFIED, SIGNAL_SELECTION_CHANGED,
       SIGNAL_PREVIEW_CHANGED, SIGNAL_COLOR_PICKED,
       SIGNAL_SELECTION_CONTEXT_MENU, SIGNAL_CANVAS_RESIZED, N_SIGNALS };
static guint signals[N_SIGNALS];

struct _KpCanvas {
  GtkDrawingArea parent_instance;

  KpImage       *image;          /* not owned */
  double         zoom;
  GArray        *levels;         /* the zoom ladder, as percents */
  KpTool        *tool;
  KpToolContext  ctx;

  /* where the pointer is, in widget coordinates, so Ctrl+scroll can keep that
   * point of the image under the cursor instead of jumping to the top-left */
  double         pointer_x, pointer_y;

  /* preview overlay (rubber band for shape tools) */
  KpPreviewKind  preview_kind;
  KpRect         preview_rect;
  gboolean       preview_fill;

  gboolean       pointer_down;

  /* the cursor name currently on the widget, so a hover that changes nothing
   * does not ask GTK to set it again */
  const char    *cursor_name;

  /* the text caret's blink, while a text box is open */
  guint          caret_timeout;
  gboolean       caret_on;

  /* what the floating pixels were lifted for - "Paste", "Move Selection" - so
   * the undo step they create when they land is named after it */
  char          *float_name;

  GtkGesture          *press_gesture;   /* GtkGestureClick */
  GtkGesture          *touch_gesture;   /* GtkGestureDrag, touch-only */
  GtkEventController  *motion_controller;
  GtkEventController  *scroll_controller;

  /* a touch drag is in progress, fed by the drag gesture: the click
   * gesture's release for the same contact must not also end the stroke.
   * touch_active covers the wider window from finger-down to finger-up:
   * when the drag gesture claims the sequence the click gesture is
   * cancelled, and that cancel must not end the stroke either - doing
   * so lifted the selection, punched its hole, and left the rest of the
   * drag pressing on bare canvas (see on_cancelled). */
  gboolean             touch_dragging;
  gboolean             touch_active;

  /* a canvas-edge handle drag: which sides move, where it grabbed, and
   * the bounds it currently proposes (offset of the new top-left in old
   * image coordinates, plus the new size). The image itself only
   * changes on release, through the canvas-resized signal. A press on a
   * handle is only pending until the pointer actually drags: a plain
   * tap there is replayed to the tool, so drawing into a corner still
   * works - the handle only takes the gesture once it moves. */
  gboolean             resize_active;
  gboolean             resize_pending;
  gboolean             resize_bypass;
  guint                resize_button;
  double               resize_start_wx, resize_start_wy;
  int                  resize_handle;
  int                  resize_start_x, resize_start_y;
  int                  resize_start_w, resize_start_h;
  int                  resize_ox, resize_oy, resize_w, resize_h;
};

G_DEFINE_TYPE(KpCanvas, kp_canvas, GTK_TYPE_DRAWING_AREA)

/* The tool's cursor, or the one its cursor() hook asks for at this particular
 * point ("move" over a selection, "nwse-resize" over a handle). NULL means the
 * tool's own. Cached, because motion arrives for every pixel the pointer
 * crosses and re-setting the same name is pure overhead. */
static void
set_cursor(KpCanvas *canvas, const char *name)
{
  if (!name || !*name)
    name = (canvas->tool && canvas->tool->cursor_name) ? canvas->tool->cursor_name : "default";

  if (g_strcmp0(canvas->cursor_name, name) == 0)
    return;

  canvas->cursor_name = g_intern_string(name);
  gtk_widget_set_cursor_from_name(GTK_WIDGET(canvas), name);
}

/* ------------------------------------------------------------------ draw */

static void
draw_checkerboard(cairo_t *cr, int w, int h)
{
  const int tile = 8;
  cairo_set_source_rgb(cr, 0.92, 0.92, 0.92);
  cairo_rectangle(cr, 0, 0, w, h);
  cairo_fill(cr);
  cairo_set_source_rgb(cr, 0.78, 0.78, 0.78);
  for (int y = 0; y < h; y += tile)
    for (int x = 0; x < w; x += tile)
      if (((x / tile) + (y / tile)) % 2 == 0)
        cairo_rectangle(cr, x, y, MIN(tile, w - x), MIN(tile, h - y));
  cairo_fill(cr);
}

/* The border frames the selection's own pixels: the left line is on the
 * left side of the leftmost pixels, the right line on the right side of
 * the rightmost ones, and likewise top and bottom. The path is the
 * rect's true boundary inset by half the line width, so the one-device-
 * pixel stroke lands flush inside each side at every zoom - never
 * through the edge pixels' centres, and never on a pixel outside the
 * selection. (Running the path through the centres puts the line in
 * the middle of the edge pixels instead; insetting by a fixed half
 * image pixel, as it used to, only aligns at 100%.) */
static void
stipple_rect_path(KpCanvas *canvas, cairo_t *cr, KpRect r)
{
  double lw = 1.0 / canvas->zoom;
  cairo_new_path(cr);
  cairo_rectangle(cr, r.x + lw / 2.0, r.y + lw / 2.0,
                  MAX(r.w - lw, 0.0), MAX(r.h - lw, 0.0));
}

/* Marching ants, straight out of KolourPaint's kpPixmapFX::drawStippleRect():
 * a dashed blue pen laid over a solid yellow one, so the gaps between the dashes
 * come out yellow (Qt::DashLine is 1 on, 1 off; Blue and Yellow are the two
 * colors kpAbstractSelection::paintRectangularBorder hands it). The pair
 * survives whatever is underneath - which is the whole point of a selection
 * border, and the reason the rubber band gets the same treatment as the
 * finished selection. */
static void
draw_stipple_rect(KpCanvas *canvas, cairo_t *cr, KpRect r)
{
  double lw = 1.0 / canvas->zoom;

  cairo_save(cr);
  /* Hard edges. The ants are a one-pixel device pattern; antialiasing them at
   * a fractional zoom (67%, a fit) smears the pair into a pale grey line. */
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  cairo_set_line_width(cr, lw);

  cairo_set_source_rgb(cr, 1.0, 1.0, 0.0);   /* kpColor::Yellow */
  stipple_rect_path(canvas, cr, r);
  cairo_stroke(cr);

  const double dashes[] = { lw, lw };
  cairo_set_dash(cr, dashes, 2, 0);
  cairo_set_source_rgb(cr, 0.0, 0.0, 1.0);   /* kpColor::Blue */

  /* The path again, because cairo_stroke() consumes it. That is also why the
   * two-pass border this replaces only ever reached the screen with one pass on
   * it, and why a selection was so easy to lose sight of. */
  stipple_rect_path(canvas, cr, r);
  cairo_stroke(cr);

  cairo_restore(cr);
}

static void
draw_preview(cairo_t *cr, KpCanvas *canvas)
{
  KpRect r = canvas->preview_rect;
  if (canvas->preview_kind == KP_PREVIEW_NONE || !kp_rect_valid(r))
    return;

  if (canvas->preview_kind == KP_PREVIEW_SELECTION) {
    /* The band is the selection in the making, so it gets the selection's
     * border. The tool colors would do the opposite of their job: the primary
     * is black by default, and a black hairline over a dark canvas is exactly
     * the barely-visible rubber band this used to be. */
    draw_stipple_rect(canvas, cr, r);
    return;
  }

  /* The rubber band is the figure itself, drawn exactly as the commit at
   * mouse-up will draw it - KolourPaint's updateShape() renders the real
   * shape function into a temp image at the real line width, so what you
   * drag is what you get. A dashed 1px hairline at 85% opacity (the old
   * preview here) showed neither the width, the fill, nor the color the
   * stroke lands with, and only the selection band keeps the stipple. */
  KpColor c = (canvas->tool && canvas->tool->button == 3)
                ? canvas->ctx.secondary : canvas->ctx.primary;
  int t = MAX(1, canvas->ctx.brush_width);

  cairo_set_line_width(cr, t);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  cairo_set_dash(cr, NULL, 0, 0);
  cairo_set_source_rgba(cr, c.r / 255.0, c.g / 255.0, c.b / 255.0, c.a / 255.0);

  /* Mirror kp_image_draw_*() path for path, so the preview and the commit
   * rasterise identically: a filled rectangle or ellipse is a fill with no
   * outline on top of it, an unfilled one is the outline inset by half the
   * width, a filled polygon is filled and outlined. */
  switch (canvas->preview_kind) {
  case KP_PREVIEW_LINE: {
    /* The endpoints themselves, not the normalized rect's corners: the
     * rect of a (10,50)->(50,10) drag is the other diagonal. */
    int x0 = canvas->tool ? canvas->tool->start_x : r.x;
    int y0 = canvas->tool ? canvas->tool->start_y : r.y;
    int x1 = canvas->tool ? canvas->tool->cur_x : r.x + r.w - 1;
    int y1 = canvas->tool ? canvas->tool->cur_y : r.y + r.h - 1;
    cairo_move_to(cr, x0 + 0.5, y0 + 0.5);
    cairo_line_to(cr, x1 + 0.5, y1 + 0.5);
    cairo_stroke(cr);
    break;
  }
  case KP_PREVIEW_POLYGON: {
    const KpPoint *pts = canvas->ctx.preview_poly;
    int n = canvas->ctx.n_preview_poly;
    if (n < 2)
      break;
    cairo_move_to(cr, pts[0].x + 0.5, pts[0].y + 0.5);
    for (int i = 1; i < n; i++)
      cairo_line_to(cr, pts[i].x + 0.5, pts[i].y + 0.5);
    if (n >= 3) {
      cairo_close_path(cr);
      if (canvas->preview_fill) {
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
        cairo_fill_preserve(cr);
      }
    }
    cairo_stroke(cr);
    break;
  }
  case KP_PREVIEW_CURVE: {
    /* The same point mapping as kp_image_draw_curve(): start, end, then
     * the control points - shown points are the fixed ones plus cursor. */
    const KpPoint *pts = canvas->ctx.preview_poly;
    int n = canvas->ctx.n_preview_poly;
    if (n < 2)
      break;
    KpPoint p, q;
    if (n == 2) {
      p = pts[0]; q = pts[1];
    } else if (n == 3) {
      p = q = pts[2];
    } else {
      p = pts[2]; q = pts[3];
    }
    cairo_move_to(cr, pts[0].x + 0.5, pts[0].y + 0.5);
    cairo_curve_to(cr, p.x + 0.5, p.y + 0.5, q.x + 0.5, q.y + 0.5,
                   pts[1].x + 0.5, pts[1].y + 0.5);
    cairo_stroke(cr);
    break;
  }
  case KP_PREVIEW_ELLIPSE:
    cairo_save(cr);
    cairo_translate(cr, r.x + r.w / 2.0, r.y + r.h / 2.0);
    cairo_scale(cr, r.w / 2.0, r.h / 2.0);
    cairo_arc(cr, 0, 0, 1.0, 0, 2.0 * G_PI);
    cairo_restore(cr);
    if (canvas->preview_fill)
      cairo_fill(cr);
    else
      cairo_stroke(cr);
    break;
  default:   /* KP_PREVIEW_RECT */
    if (canvas->preview_fill) {
      cairo_rectangle(cr, r.x, r.y, r.w, r.h);
      cairo_fill(cr);
    } else {
      cairo_rectangle(cr, r.x + t / 2.0, r.y + t / 2.0, MAX(1, r.w - t), MAX(1, r.h - t));
      cairo_stroke(cr);
    }
  }
}

/* ------------------------------------------------------ canvas handles
 *
 * Eight grab squares on the image's own edges, made from the selection
 * handle geometry for the full-image rect. Dragging one proposes new
 * canvas bounds (previewed as a stipple rect in old-image coordinates);
 * the image changes only on release, via the canvas-resized signal, so
 * the drag is one undo step in the window and Escape can cancel it.
 * Selection handles win where the two sets overlap. */
static KpRect
canvas_full_rect(KpCanvas *canvas)
{
  return (KpRect){ 0, 0, kp_image_width(canvas->image), kp_image_height(canvas->image) };
}

static int
canvas_handle_at(KpCanvas *canvas, int ix, int iy)
{
  if (!canvas->image)
    return KP_HANDLE_NONE;
  return kp_selection_handle_at(canvas_full_rect(canvas), canvas->zoom, ix, iy);
}

static const char *
canvas_handle_cursor_name(int handle)
{
  if ((handle & (KP_HANDLE_TOP | KP_HANDLE_BOTTOM)) &&
      (handle & (KP_HANDLE_LEFT | KP_HANDLE_RIGHT)))
    return ((handle & KP_HANDLE_TOP) != 0) == ((handle & KP_HANDLE_LEFT) != 0)
             ? "nwse-resize" : "nesw-resize";
  if (handle & (KP_HANDLE_TOP | KP_HANDLE_BOTTOM))
    return "ns-resize";
  return "ew-resize";
}

static void
canvas_resize_propose(KpCanvas *canvas, int ix, int iy)
{
  int dx = ix - canvas->resize_start_x;
  int dy = iy - canvas->resize_start_y;
  int left = (canvas->resize_handle & KP_HANDLE_LEFT) ? dx : 0;
  int right = (canvas->resize_handle & KP_HANDLE_RIGHT) ? dx : 0;
  int top = (canvas->resize_handle & KP_HANDLE_TOP) ? dy : 0;
  int bottom = (canvas->resize_handle & KP_HANDLE_BOTTOM) ? dy : 0;

  /* the offset is where the old image lands in the new canvas:
   * dragging the left edge left (dx negative) puts it at +|dx| */
  canvas->resize_ox = -left;
  canvas->resize_oy = -top;
  canvas->resize_w = CLAMP(canvas->resize_start_w + right - left, 1, 8192);
  canvas->resize_h = CLAMP(canvas->resize_start_h + bottom - top, 1, 8192);
}

static void
draw_canvas_handles(KpCanvas *canvas, cairo_t *cr)
{
  if (!canvas->image)
    return;

  if (canvas->resize_active)
    draw_stipple_rect(canvas, cr, (KpRect){ canvas->resize_ox, canvas->resize_oy,
                                            canvas->resize_w, canvas->resize_h });

  KpRect handles[8];
  if (!kp_selection_handles_drawn(canvas_full_rect(canvas), canvas->zoom, handles))
    return;

  cairo_save(cr);
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  cairo_set_line_width(cr, 1.0 / canvas->zoom);
  for (int i = 0; i < 8; i++) {
    cairo_rectangle(cr, handles[i].x + 0.5,
                    handles[i].y + 0.5,
                    MAX(handles[i].w - 1, 1), MAX(handles[i].h - 1, 1));
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);   /* white: not the selection's cyan */
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
    cairo_stroke(cr);
  }
  cairo_restore(cr);
}

static void
draw_selection(KpCanvas *canvas, cairo_t *cr)
{
  if (!canvas->ctx.has_selection)
    return;

  draw_stipple_rect(canvas, cr, canvas->ctx.selection);

  /* kpView::paintEventDrawSelectionResizeHandles(): eight cyan squares with a
   * black outline, the grab points a handle drag moves. Only the finished
   * selection has them - a rubber band in the making is not yet something you
   * can resize, and KolourPaint draws them only once the border is "finished". */
  KpRect handles[8];
  if (!kp_selection_handles_drawn(canvas->ctx.selection, canvas->zoom, handles))
    return;

  cairo_save(cr);
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  cairo_set_line_width(cr, 1.0 / canvas->zoom);
  for (int i = 0; i < 8; i++) {
    /* The same half-pixel offset as the border, so the black outline sits on the
     * square's own outermost pixels instead of a pixel outside it. */
    cairo_rectangle(cr, handles[i].x + 0.5,
                    handles[i].y + 0.5,
                    MAX(handles[i].w - 1, 1), MAX(handles[i].h - 1, 1));
    cairo_set_source_rgb(cr, 0.0, 1.0, 1.0);   /* Qt::cyan */
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);   /* Qt::black */
    cairo_stroke(cr);
  }
  cairo_restore(cr);
}

static gboolean
caret_blink(gpointer user_data)
{
  KpCanvas *canvas = KP_CANVAS(user_data);

  if (!canvas->ctx.text) {
    canvas->caret_timeout = 0;
    return G_SOURCE_REMOVE;
  }

  canvas->caret_on = !canvas->caret_on;
  gtk_widget_queue_draw(GTK_WIDGET(canvas));
  return G_SOURCE_CONTINUE;
}

/* The text box the text tool is typing into: the border, the text itself, and
 * the caret. KolourPaint draws the same three for kpTextSelection. */
static void
draw_text_box(KpCanvas *canvas, cairo_t *cr)
{
  KpTextBox *box = canvas->ctx.text;
  if (!box)
    return;

  /* The box comes and goes through the tool, not through a canvas setter, so
   * the draw func is the one place that knows whether it is on screen. */
  if (!canvas->caret_timeout)
    canvas->caret_timeout = g_timeout_add(500, caret_blink, canvas);

  kp_text_box_draw(box, cr);

  KpRect r = kp_text_box_rect(box);
  double lw = 1.0 / canvas->zoom;

  cairo_set_line_width(cr, lw);
  cairo_rectangle(cr, r.x, r.y, r.w, r.h);
  cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.75);
  cairo_stroke(cr);

  if (canvas->caret_on) {
    KpRect c = kp_text_box_caret_rect(box);
    cairo_rectangle(cr, c.x, c.y, lw, c.h);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.9);
    cairo_fill(cr);
  }
}

static void
kp_canvas_draw(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer user_data)
{
  KpCanvas *canvas = KP_CANVAS(user_data);
  (void) area; (void) width; (void) height;

  if (!canvas->image) {
    cairo_set_source_rgb(cr, 0.5, 0.5, 0.5);
    cairo_paint(cr);
    return;
  }

  int iw = kp_image_width(canvas->image), ih = kp_image_height(canvas->image);

  cairo_save(cr);
  cairo_scale(cr, canvas->zoom, canvas->zoom);

  draw_checkerboard(cr, iw, ih);

  cairo_surface_t *surface = kp_image_surface(canvas->image);
  cairo_pattern_t *pattern = cairo_pattern_create_for_surface(surface);
  cairo_pattern_set_filter(pattern, canvas->zoom >= 2.0 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD);
  cairo_set_source(cr, pattern);
  cairo_pattern_destroy(pattern);
  cairo_rectangle(cr, 0, 0, iw, ih);
  cairo_fill(cr);

  /* The floating selection's pixels, wherever the selection has been dragged
   * to. They are not in the image, so the canvas underneath is untouched. */
  if (canvas->ctx.floating) {
    int fx = canvas->ctx.selection.x, fy = canvas->ctx.selection.y;
    int fw = kp_image_width(canvas->ctx.floating), fh = kp_image_height(canvas->ctx.floating);
    cairo_surface_t *fs = kp_image_surface(canvas->ctx.floating);
    cairo_pattern_t *fp = cairo_pattern_create_for_surface(fs);
    cairo_pattern_set_filter(fp, canvas->zoom >= 2.0 ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_GOOD);

    /* A surface pattern is anchored at the surface's own origin, so the
     * rectangle alone is not enough: without this the dragged pixels paint in
     * the top-left corner of the canvas no matter where the cursor is. The
     * pattern matrix maps user space *into* pattern space, so it is the
     * negative of the offset - translating by +fx,+fy pushes the pixels off
     * the top-left of the canvas instead. */
    cairo_matrix_t move;
    cairo_matrix_init_translate(&move, -fx, -fy);
    cairo_pattern_set_matrix(fp, &move);

    cairo_set_source(cr, fp);
    cairo_pattern_destroy(fp);
    cairo_rectangle(cr, fx, fy, fw, fh);
    cairo_fill(cr);
  }

  draw_preview(cr, canvas);
  draw_text_box(canvas, cr);
  draw_canvas_handles(canvas, cr);
  draw_selection(canvas, cr);
  cairo_restore(cr);

  /* 1px border around the image, in widget space so it stays crisp */
  cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
  cairo_set_line_width(cr, 1.0);
  cairo_rectangle(cr, 0.5, 0.5, iw * canvas->zoom - 1, ih * canvas->zoom - 1);
  cairo_stroke(cr);
}

/* Render the canvas into an image surface with the widget's own draw func.
 * Used by the tests to check what is actually on screen, not just what is in
 * the model. */
cairo_surface_t *
kp_canvas_render(KpCanvas *canvas, int width, int height)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), NULL);

  cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  cairo_t *cr = cairo_create(s);
  kp_canvas_draw(GTK_DRAWING_AREA(canvas), cr, width, height, canvas);
  cairo_destroy(cr);
  return s;
}

/* --------------------------------------------------------------- context */

static void
ctx_preview(KpToolContext *ctx, KpPreviewKind kind, KpRect rect, gboolean fill)
{
  KpCanvas *canvas = KP_CANVAS(ctx->user_data);
  kp_canvas_set_preview(canvas, kind, rect, fill);
}

static void
ctx_merge_floating(KpToolContext *ctx, const char *name)
{
  kp_canvas_merge_floating(KP_CANVAS(ctx->user_data), name);
}

static void
ctx_changed(KpToolContext *ctx)
{
  KpCanvas *canvas = KP_CANVAS(ctx->user_data);

  /* Typing restarts the blink: a caret that vanishes the instant you move it
   * looks like a dropped keystroke. */
  if (ctx->text)
    canvas->caret_on = TRUE;

  gtk_widget_queue_draw(GTK_WIDGET(canvas));
  g_signal_emit(canvas, signals[SIGNAL_MODIFIED], 0);
}

static void
ctx_selection_changed(KpToolContext *ctx)
{
  KpCanvas *canvas = KP_CANVAS(ctx->user_data);
  gtk_widget_queue_draw(GTK_WIDGET(canvas));
  g_signal_emit(canvas, signals[SIGNAL_SELECTION_CHANGED], 0);
}

/* The picker has already written the color into ctx->primary/secondary;
 * all that is left is telling the window, whose color boxes are the only
 * place that color is shown. Without this the context changes under the
 * buttons and the next stroke paints a color the palette still denies. */
static void
ctx_picked(KpToolContext *ctx, KpColor c)
{
  (void) c;
  KpCanvas *canvas = KP_CANVAS(ctx->user_data);
  g_signal_emit(canvas, signals[SIGNAL_COLOR_PICKED], 0);
}

gboolean
kp_canvas_key(KpCanvas *canvas, guint keyval, const char *utf8)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), FALSE);

  if ((canvas->resize_active || canvas->resize_pending) && keyval == GDK_KEY_Escape) {
    canvas->resize_active = FALSE;
    canvas->resize_pending = FALSE;
    canvas->pointer_down = FALSE;
    gtk_widget_queue_draw(GTK_WIDGET(canvas));
    return TRUE;
  }

  KpTool *tool = canvas->tool;
  if (!tool || !tool->key)
    return FALSE;

  /* The same mapping as kpToolText_KeyboardEvents.cpp: named keys become
   * KpKey's, and anything printable that is left over is typed text. */
  KpKey key;
  switch (keyval) {
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
    case GDK_KEY_ISO_Enter: key = KP_KEY_CONFIRM;    break;
    case GDK_KEY_Escape:    key = KP_KEY_CANCEL;     break;
    case GDK_KEY_BackSpace: key = KP_KEY_UNDO_POINT; break;
    case GDK_KEY_Delete:    key = KP_KEY_DELETE;     break;
    case GDK_KEY_Left:  case GDK_KEY_KP_Left:  key = KP_KEY_LEFT;  break;
    case GDK_KEY_Right: case GDK_KEY_KP_Right: key = KP_KEY_RIGHT; break;
    case GDK_KEY_Up:    case GDK_KEY_KP_Up:    key = KP_KEY_UP;    break;
    case GDK_KEY_Down:  case GDK_KEY_KP_Down:  key = KP_KEY_DOWN;  break;
    case GDK_KEY_Home:  key = KP_KEY_HOME; break;
    case GDK_KEY_End:   key = KP_KEY_END;  break;
    default:
      if (!utf8 || !*utf8)
        return FALSE;
      if (!g_unichar_isprint(g_utf8_get_char(utf8)))
        return FALSE;
      key = KP_KEY_CHARACTER;
      break;
  }

  gboolean handled = tool->key(tool, &canvas->ctx, key, utf8);
  if (handled) {
    canvas->caret_on = TRUE;
    gtk_widget_queue_draw(GTK_WIDGET(canvas));
  }
  return handled;
}

gboolean
kp_canvas_has_text(KpCanvas *canvas)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), FALSE);
  return canvas->ctx.text != NULL;
}

void
kp_canvas_commit_text(KpCanvas *canvas)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));

  if (!canvas->ctx.text)
    return;

  /* The box belongs to the text tool; its cancel is what turns it into pixels
   * (and drops it without a trace when it is still empty). */
  if (canvas->tool && canvas->tool->cancel)
    canvas->tool->cancel(canvas->tool, &canvas->ctx);
}

/* ------------------------------------------------------------- gestures */

static gboolean
image_coords(KpCanvas *canvas, double wx, double wy, int *ix, int *iy)
{
  if (!canvas->image)
    return FALSE;
  *ix = (int) floor(wx / canvas->zoom);
  *iy = (int) floor(wy / canvas->zoom);
  return *ix >= 0 && *iy >= 0 && *ix < kp_image_width(canvas->image) &&
         *iy < kp_image_height(canvas->image);
}

/* The tools mutate through the context, so both the image and the history have
 * to be wired in. Forgetting that used to segfault on the first drag; now it
 * fails loudly instead. */
static gboolean
tool_context_ready(KpCanvas *canvas)
{
  if (G_LIKELY(canvas->ctx.image && canvas->ctx.history))
    return TRUE;

  g_warning("KpCanvas: tool context has no image/history - call "
            "kp_canvas_set_image()/kp_canvas_set_history() first");
  return FALSE;
}

/* What letting go of the mouse button does, from image coordinates. Split out
 * because the canvas sometimes has to end a drag that the mouse never
 * finished - see on_cancelled. */
static void
end_drag(KpCanvas *canvas, int ix, int iy)
{
  KpTool *tool = canvas->tool;
  if (!tool || !tool->dragging)
    return;

  if (tool->end)
    tool->end(tool, &canvas->ctx, ix, iy);
  tool->dragging = FALSE;
  canvas->pointer_down = FALSE;
}

void
kp_canvas_press(KpCanvas *canvas, double wx, double wy, guint button)
{
  int ix = (int) floor(wx / canvas->zoom);
  int iy = (int) floor(wy / canvas->zoom);

  /* A canvas-edge handle grabs before any tool sees the press, except
   * where a selection handle already sits on the same square. The grab
   * is pending until the pointer drags: releasing without moving
   * replays the tap to the tool below (see kp_canvas_release). */
  if (canvas->resize_bypass) {
    canvas->resize_bypass = FALSE;
  } else if (canvas->image && !canvas->pointer_down) {
    /* a press on a selection handle, or inside a selection smaller
     * than the whole canvas, belongs to the selection: the canvas
     * handles only win on bare image. (A select-all selection leaves
     * the corners to resize, same as no selection.) */
    KpRect sel = canvas->ctx.selection;
    KpRect full = canvas_full_rect(canvas);
    gboolean inside_selection =
      canvas->ctx.has_selection &&
      ix >= sel.x && iy >= sel.y && ix < sel.x + sel.w && iy < sel.y + sel.h &&
      !(sel.x == full.x && sel.y == full.y && sel.w == full.w && sel.h == full.h);
    gboolean on_selection_handle =
      canvas->ctx.has_selection &&
      kp_selection_handle_at(sel, canvas->zoom, ix, iy) != KP_HANDLE_NONE;
    int handle = (on_selection_handle || inside_selection)
                   ? KP_HANDLE_NONE : canvas_handle_at(canvas, ix, iy);
    if (handle != KP_HANDLE_NONE) {
      canvas->resize_pending = TRUE;
      canvas->resize_handle = handle;
      canvas->resize_button = button;
      canvas->resize_start_wx = wx;
      canvas->resize_start_wy = wy;
      canvas->resize_start_x = ix;
      canvas->resize_start_y = iy;
      canvas->resize_start_w = kp_image_width(canvas->image);
      canvas->resize_start_h = kp_image_height(canvas->image);
      canvas_resize_propose(canvas, ix, iy);
      canvas->pointer_down = TRUE;
      set_cursor(canvas, canvas_handle_cursor_name(handle));
      return;
    }
  }

  if (!image_coords(canvas, wx, wy, &ix, &iy))
    return;

  KpTool *tool = canvas->tool;
  if (!tool || !tool_context_ready(canvas))
    return;

  /* KolourPaint's selection tool pops its right-button menu at the end of
   * a right-button draw (kpAbstractSelectionTool::popupRMBMenu). GTK
   * menus pop on the press, and only inside the selection here, so a
   * right-drag elsewhere - a new band, the polygon tool's finishing
   * click, a secondary-color shape - keeps doing what it did. The
   * window owns the menu; the canvas only says where it was asked. */
  if (button == 3 && g_strcmp0(tool->id, "select") == 0 && canvas->ctx.has_selection) {
    KpRect s = canvas->ctx.selection;
    if (ix >= s.x && iy >= s.y && ix < s.x + s.w && iy < s.y + s.h) {
      g_signal_emit(canvas, signals[SIGNAL_SELECTION_CONTEXT_MENU], 0, wx, wy);
      return;
    }
  }

  if (tool->is_point_tool) {
    if (tool->clicked)
      tool->clicked(tool, &canvas->ctx, ix, iy, button);
    return;
  }

  /* A drag whose release went missing (see on_cancelled) must not bleed into
   * this one: close it where the pointer last was, then start the new stroke. */
  if (tool->dragging)
    end_drag(canvas, tool->cur_x, tool->cur_y);

  canvas->pointer_down = TRUE;
  tool->dragging = TRUE;
  if (tool->begin)
    tool->begin(tool, &canvas->ctx, ix, iy, button);
}

void
kp_canvas_release(KpCanvas *canvas, double wx, double wy)
{
  if (canvas->resize_active) {
    int ix = (int) floor(wx / canvas->zoom);
    int iy = (int) floor(wy / canvas->zoom);
    canvas_resize_propose(canvas, ix, iy);
    canvas->resize_active = FALSE;
    canvas->pointer_down = FALSE;
    if (canvas->resize_ox != 0 || canvas->resize_oy != 0 ||
        canvas->resize_w != canvas->resize_start_w ||
        canvas->resize_h != canvas->resize_start_h)
      g_signal_emit(canvas, signals[SIGNAL_CANVAS_RESIZED], 0,
                    canvas->resize_ox, canvas->resize_oy,
                    canvas->resize_w, canvas->resize_h);
    gtk_widget_queue_draw(GTK_WIDGET(canvas));
    return;
  }

  if (canvas->resize_pending) {
    /* a tap on a handle: hand the press and release to the tool as if
     * the handle were not there, so drawing into a corner still works */
    double sx = canvas->resize_start_wx, sy = canvas->resize_start_wy;
    guint button = canvas->resize_button;
    canvas->resize_pending = FALSE;
    canvas->pointer_down = FALSE;
    canvas->resize_bypass = TRUE;
    kp_canvas_press(canvas, sx, sy, button);
    kp_canvas_release(canvas, sx, sy);
    return;
  }

  KpTool *tool = canvas->tool;
  if (tool && tool->dragging) {
    int ix, iy;
    if (!image_coords(canvas, wx, wy, &ix, &iy)) {
      ix = tool->cur_x;
      iy = tool->cur_y;
    }
    end_drag(canvas, ix, iy);
    return;
  }

  canvas->pointer_down = FALSE;
}

void
kp_canvas_motion(KpCanvas *canvas, double wx, double wy)
{
  if (canvas->resize_pending && !canvas->resize_active) {
    /* the handle only takes the gesture once the pointer really drags;
     * below the threshold the motion is swallowed and a release will
     * replay the tap to the tool instead */
    if (hypot(wx - canvas->resize_start_wx, wy - canvas->resize_start_wy) <= 3.0)
      return;
    canvas->resize_pending = FALSE;
    canvas->resize_active = TRUE;
  }

  if (canvas->resize_active) {
    int ix = (int) floor(wx / canvas->zoom);
    int iy = (int) floor(wy / canvas->zoom);
    canvas_resize_propose(canvas, ix, iy);
    gtk_widget_queue_draw(GTK_WIDGET(canvas));
    return;
  }

  int ix, iy;
  if (!image_coords(canvas, wx, wy, &ix, &iy))
    return;

  g_signal_emit(canvas, signals[SIGNAL_CURSOR_MOVED], 0, ix, iy);

  if (canvas->tool && canvas->tool->dragging && canvas->tool->update &&
      tool_context_ready(canvas))
    canvas->tool->update(canvas->tool, &canvas->ctx, ix, iy);

  /* A canvas handle under the pointer owns the cursor, as a selection
   * handle does through the tool's cursor hook. */
  if (!canvas->pointer_down && canvas->image &&
      !(canvas->ctx.has_selection &&
        kp_selection_handle_at(canvas->ctx.selection, canvas->zoom, ix, iy) != KP_HANDLE_NONE)) {
    int handle = canvas_handle_at(canvas, ix, iy);
    if (handle != KP_HANDLE_NONE) {
      set_cursor(canvas, canvas_handle_cursor_name(handle));
      return;
    }
  }

  /* KolourPaint's hover(): every move asks the tool what a press here would do
   * and puts that on the pointer. While a drag is running the answer is the
   * drag's own - a resize handle keeps its cursor for the whole drag. */
  if (canvas->tool && !canvas->tool->dragging && canvas->tool->cursor)
    set_cursor(canvas, canvas->tool->cursor(canvas->tool, &canvas->ctx, ix, iy));
}

/* Shift/Ctrl as of this event, into the context the tools constrain by.
 * Motion events carry the state too, so pressing or releasing Shift
 * mid-drag takes effect on the next move - which is the next preview. */
static void
sync_modifiers(KpCanvas *canvas, GtkEventController *controller)
{
  GdkModifierType state =
    gtk_event_controller_get_current_event_state(controller);
  canvas->ctx.shift_pressed   = (state & GDK_SHIFT_MASK) != 0;
  canvas->ctx.control_pressed = (state & GDK_CONTROL_MASK) != 0;
}

void
kp_canvas_set_modifiers(KpCanvas *canvas, gboolean shift, gboolean control)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));
  canvas->ctx.shift_pressed = shift;
  canvas->ctx.control_pressed = control;
}

/* Finger contact, as opposed to mouse or stylus: touch motion arrives
 * through drag gestures, not the motion controller, which is why touch
 * strokes used to land as one straight line from press to release. */
static gboolean
current_event_is_touch(GtkEventController *controller)
{
  GdkEvent *event = gtk_event_controller_get_current_event(controller);
  GdkDevice *device = event ? gdk_event_get_device(event) : NULL;
  return device && gdk_device_get_source(device) == GDK_SOURCE_TOUCHSCREEN;
}

static void
on_pressed(GtkGestureClick *press, gint n_press, double x, double y, gpointer user_data)
{
  (void) n_press;
  KpCanvas *canvas = KP_CANVAS(user_data);
  if (current_event_is_touch(GTK_EVENT_CONTROLLER(press)))
    canvas->touch_active = TRUE;
  sync_modifiers(canvas, GTK_EVENT_CONTROLLER(press));
  kp_canvas_press(canvas, x, y,
                  gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(press)));
}


static void
on_touch_drag_begin(GtkGestureDrag *drag, double x, double y, gpointer user_data)
{
  KpCanvas *canvas = KP_CANVAS(user_data);
  sync_modifiers(canvas, GTK_EVENT_CONTROLLER(drag));
  canvas->touch_dragging = TRUE;
  canvas->touch_active = TRUE;

  /* The click gesture already pressed on contact, which starts the
   * stroke at the contact point; only press here when it did not (or
   * was denied the sequence), so a touch never starts two strokes. */
  if (!canvas->pointer_down && canvas->tool && !canvas->tool->is_point_tool) {
    double sx = x, sy = y;
    gtk_gesture_drag_get_start_point(drag, &sx, &sy);
    kp_canvas_press(canvas, sx, sy, 1);
  }

  canvas->pointer_x = x;
  canvas->pointer_y = y;
  kp_canvas_motion(canvas, x, y);
}

static void
on_touch_drag_update(GtkGestureDrag *drag, double offset_x, double offset_y, gpointer user_data)
{
  KpCanvas *canvas = KP_CANVAS(user_data);
  double sx, sy;
  if (!gtk_gesture_drag_get_start_point(drag, &sx, &sy))
    return;

  canvas->pointer_x = sx + offset_x;
  canvas->pointer_y = sy + offset_y;
  kp_canvas_motion(canvas, canvas->pointer_x, canvas->pointer_y);
}

static void
on_touch_drag_end(GtkGestureDrag *drag, double x, double y, gpointer user_data)
{
  (void) x; (void) y;
  KpCanvas *canvas = KP_CANVAS(user_data);
  canvas->touch_dragging = FALSE;
  canvas->touch_active = FALSE;

  double sx, sy, ox = 0.0, oy = 0.0;
  if (gtk_gesture_drag_get_start_point(drag, &sx, &sy) &&
      gtk_gesture_drag_get_offset(drag, &ox, &oy))
    kp_canvas_release(canvas, sx + ox, sy + oy);
  else
    kp_canvas_release(canvas, canvas->pointer_x, canvas->pointer_y);
}

static void
on_released(GtkGestureClick *press, gint n_press, double x, double y, gpointer user_data)
{
  (void) n_press;
  KpCanvas *canvas = KP_CANVAS(user_data);

  /* While a touch drag is feeding the stroke, the drag gesture ends it;
   * this release belongs to the same contact. A tap never starts a
   * drag, so it still lands here and ends normally. */
  if (current_event_is_touch(GTK_EVENT_CONTROLLER(press)) && canvas->touch_dragging)
    return;

  if (current_event_is_touch(GTK_EVENT_CONTROLLER(press)))
    canvas->touch_active = FALSE;

  kp_canvas_release(canvas, x, y);
}

/* A second mouse button, a window manager stealing the grab, a touch that
 * turns into a swipe: GTK cancels the sequence and never emits "released".
 * The tool would then stay mid-drag for the rest of the session - the rubber
 * band follows a bare cursor around the canvas, dragging the selection with
 * it, and the next press starts a second stroke on top of the first. Ending
 * the drag where the pointer was last seen is what letting go would have
 * done. */
static void
on_cancelled(GtkGesture *gesture, GtkEventSequenceState state, gpointer user_data)
{
  (void) state;
  KpCanvas *canvas = KP_CANVAS(user_data);

  /* The click gesture is cancelled when the touch-drag gesture claims
   * the sequence mid-drag. That cancel is not an interruption: the
   * drag gesture owns the contact now and will end the stroke itself.
   * Ending it here lifted the selection and punched its hole partway
   * through the drag, and the remaining updates pressed on bare canvas
   * - the hole stayed behind as if the finger had erased it. (A cancel
   * of the drag gesture itself still ends the stroke, below.) */
  if (gesture == canvas->press_gesture &&
      (canvas->touch_dragging || canvas->touch_active))
    return;

  canvas->touch_dragging = FALSE;
  canvas->touch_active = FALSE;
  if (canvas->resize_active || canvas->resize_pending) {
    /* a cancelled sequence abandons the resize, like Escape - it must
     * not commit the bounds proposed at the interruption point, and a
     * pending tap must not be replayed either */
    canvas->resize_active = FALSE;
    canvas->resize_pending = FALSE;
    canvas->pointer_down = FALSE;
    gtk_widget_queue_draw(GTK_WIDGET(canvas));
    return;
  }
  kp_canvas_release(canvas, canvas->pointer_x, canvas->pointer_y);
}

static void
on_motion(GtkEventControllerMotion *motion, double x, double y, gpointer user_data)
{
  KpCanvas *canvas = KP_CANVAS(user_data);

  canvas->pointer_x = x;
  canvas->pointer_y = y;

  /* Touch motion is fed by the drag gesture instead (and would only
   * duplicate it here); mouse and stylus motion land here as before. */
  if (current_event_is_touch(GTK_EVENT_CONTROLLER(motion)))
    return;

  sync_modifiers(canvas, GTK_EVENT_CONTROLLER(motion));
  kp_canvas_motion(canvas, x, y);
}

static gboolean
on_scroll(GtkEventControllerScroll *scroll, double dx, double dy, gpointer user_data)
{
  KpCanvas *canvas = KP_CANVAS(user_data);
  (void) dx;

  if ((gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(scroll)) &
       GDK_CONTROL_MASK) == 0)
    return FALSE;   /* plain scrolling goes to the scrolled window */

  /* KolourPaint's zoom tool steps the ladder too, and it centers on the cursor
   * (kpToolZoom::zoomIn(true)).  With rungs as far apart as 100% and 200%,
   * zooming to the top-left instead is disorienting. */
  kp_canvas_zoom_at(canvas, canvas->pointer_x, canvas->pointer_y, dy > 0 ? -1 : 1);
  return TRUE;
}

/* ------------------------------------------------------------- lifecycle */

/* Pixels lifted out of the canvas by a drag or a paste, and never put back,
 * belong to the canvas: it has to free them or they outlive the widget. */
static void
kp_canvas_dispose(GObject *object)
{
  KpCanvas *canvas = KP_CANVAS(object);

  if (canvas->caret_timeout) {
    g_source_remove(canvas->caret_timeout);
    canvas->caret_timeout = 0;
  }

  /* An unfinished text box dies with the view. It is owned by the tool, whose
   * static state outlives the widget, so both ends have to be cleared. */
  if (canvas->ctx.text) {
    if (canvas->tool)
      canvas->tool->stroke = NULL;
    g_clear_pointer(&canvas->ctx.text, kp_text_box_free);
  }

  /* The selection context menu is parented to the canvas but not part
   * of its widget tree proper, so the base dispose would otherwise
   * finalize the canvas with it still attached. */
  for (GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(canvas)); child; ) {
    GtkWidget *next = gtk_widget_get_next_sibling(child);
    if (GTK_IS_POPOVER_MENU(child))
      gtk_widget_unparent(child);
    child = next;
  }

  g_clear_pointer(&canvas->ctx.text_family, g_free);
  g_clear_pointer(&canvas->ctx.floating, kp_image_free);
  g_clear_pointer(&canvas->float_name, g_free);
  g_clear_pointer(&canvas->levels, g_array_unref);

  G_OBJECT_CLASS(kp_canvas_parent_class)->dispose(object);
}

static void
kp_canvas_class_init(KpCanvasClass *klass)
{
  G_OBJECT_CLASS(klass)->dispose = kp_canvas_dispose;

  signals[SIGNAL_CURSOR_MOVED] =
    g_signal_new("cursor-moved", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                 NULL, NULL, NULL, G_TYPE_NONE, 2, G_TYPE_INT, G_TYPE_INT);
  signals[SIGNAL_MODIFIED] =
    g_signal_new("modified", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                 NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SIGNAL_SELECTION_CHANGED] =
    g_signal_new("selection-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                 NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SIGNAL_PREVIEW_CHANGED] =
    g_signal_new("preview-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                 NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SIGNAL_COLOR_PICKED] =
    g_signal_new("color-picked", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                 NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SIGNAL_SELECTION_CONTEXT_MENU] =
    g_signal_new("selection-context-menu", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                 NULL, NULL, NULL, G_TYPE_NONE, 2, G_TYPE_DOUBLE, G_TYPE_DOUBLE);
  signals[SIGNAL_CANVAS_RESIZED] =
    g_signal_new("canvas-resized", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                 NULL, NULL, NULL, G_TYPE_NONE, 4, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT);
}

static void
kp_canvas_init(KpCanvas *canvas)
{
  canvas->zoom = 1.0;
  canvas->ctx.zoom = 1.0;
  canvas->preview_kind = KP_PREVIEW_NONE;
  canvas->pointer_x = canvas->pointer_y = -1.0;

  int n_levels = 0;
  const int *ladder = kp_canvas_zoom_ladder(&n_levels);
  canvas->levels = g_array_new(FALSE, FALSE, sizeof(int));
  g_array_append_vals(canvas->levels, ladder, n_levels);

  canvas->ctx.user_data = canvas;
  canvas->ctx.preview = ctx_preview;
  canvas->ctx.changed = ctx_changed;
  canvas->ctx.selection_changed = ctx_selection_changed;
  canvas->ctx.picked = ctx_picked;
  canvas->ctx.merge_floating = ctx_merge_floating;
  canvas->ctx.similarity = 0;
  canvas->ctx.brush_width = 3;
  canvas->ctx.text_family = g_strdup("Sans");
  canvas->ctx.text_size = 12.0;
  canvas->ctx.primary = kp_color_new(0, 0, 0, 255);
  canvas->ctx.secondary = kp_color_new(255, 255, 255, 255);

  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(canvas), kp_canvas_draw, canvas, NULL);
  gtk_widget_set_halign(GTK_WIDGET(canvas), GTK_ALIGN_CENTER);
  gtk_widget_set_valign(GTK_WIDGET(canvas), GTK_ALIGN_CENTER);

  canvas->press_gesture = gtk_gesture_click_new();
  gtk_widget_add_controller(GTK_WIDGET(canvas), GTK_EVENT_CONTROLLER(canvas->press_gesture));
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(canvas->press_gesture), 0);
  g_signal_connect(canvas->press_gesture, "pressed", G_CALLBACK(on_pressed), canvas);
  g_signal_connect(canvas->press_gesture, "released", G_CALLBACK(on_released), canvas);
  g_signal_connect(canvas->press_gesture, "cancel", G_CALLBACK(on_cancelled), canvas);

  /* Touch drags arrive here, not through the motion controller. The
   * gesture is touch-only, so mouse and stylus sequences are never
   * claimed by it and keep the click/motion path above. */
  canvas->touch_gesture = gtk_gesture_drag_new();
  if (g_object_class_find_property(G_OBJECT_GET_CLASS(canvas->touch_gesture), "touch-only"))
    g_object_set(canvas->touch_gesture, "touch-only", TRUE, NULL);
  gtk_widget_add_controller(GTK_WIDGET(canvas), GTK_EVENT_CONTROLLER(canvas->touch_gesture));
  g_signal_connect(canvas->touch_gesture, "drag-begin", G_CALLBACK(on_touch_drag_begin), canvas);
  g_signal_connect(canvas->touch_gesture, "drag-update", G_CALLBACK(on_touch_drag_update), canvas);
  g_signal_connect(canvas->touch_gesture, "drag-end", G_CALLBACK(on_touch_drag_end), canvas);
  g_signal_connect(canvas->touch_gesture, "cancel", G_CALLBACK(on_cancelled), canvas);

  canvas->motion_controller = gtk_event_controller_motion_new();
  g_signal_connect(canvas->motion_controller, "motion", G_CALLBACK(on_motion), canvas);
  gtk_widget_add_controller(GTK_WIDGET(canvas), canvas->motion_controller);

  canvas->scroll_controller = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
  g_signal_connect(canvas->scroll_controller, "scroll", G_CALLBACK(on_scroll), canvas);
  gtk_widget_add_controller(GTK_WIDGET(canvas), canvas->scroll_controller);
}

/* -------------------------------------------------------------- accessors */

GtkWidget *
kp_canvas_new(void)
{
  return g_object_new(KP_TYPE_CANVAS, NULL);
}

void
kp_canvas_set_image(KpCanvas *canvas, KpImage *image)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));
  if (canvas->ctx.floating) {
    kp_image_free(canvas->ctx.floating);      /* a new image replaces the canvas
                                               * the pixels were lifted out of */
    canvas->ctx.floating = NULL;
    g_clear_pointer(&canvas->float_name, g_free);
  }

  canvas->image = image;
  canvas->ctx.image = image;            /* the tools read it through the context */
  kp_canvas_set_preview(canvas, KP_PREVIEW_NONE, kp_rect_empty(), FALSE);

  if (image) {
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(canvas),
                                       (int) lround(kp_image_width(image) * canvas->zoom));
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(canvas),
                                        (int) lround(kp_image_height(image) * canvas->zoom));
  } else {
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(canvas), 0);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(canvas), 0);
  }
  gtk_widget_queue_draw(GTK_WIDGET(canvas));
}

KpImage *kp_canvas_get_image(KpCanvas *canvas) { return canvas->image; }

void
kp_canvas_set_history(KpCanvas *canvas, KpHistory *history)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));
  canvas->ctx.history = history;
}

void
kp_canvas_set_tool(KpCanvas *canvas, KpTool *tool)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));

  if (canvas->tool && canvas->tool != tool) {
    /* Work in progress does not survive a tool change: half a polygon left on
     * the canvas would be drawn by the next tool's preview. */
    if (canvas->tool->cancel)
      canvas->tool->cancel(canvas->tool, &canvas->ctx);

    /* Neither does a drag whose release we never saw. Ending it is not on
     * offer here - ending a polygon drag adds a vertex - but leaving it running
     * is worse: the rubber band would follow a bare cursor under the new tool.
     * Drop the band and the mid-drag flag; the tool's own cancel above is what
     * throws away whatever it was building. */
    canvas->tool->dragging = FALSE;
    kp_canvas_set_preview(canvas, KP_PREVIEW_NONE, kp_rect_empty(), FALSE);
  }

  canvas->tool = tool;
  if (tool)
    set_cursor(canvas, tool->cursor_name);
}

KpTool *kp_canvas_get_tool(KpCanvas *canvas) { return canvas->tool; }

KpToolContext *
kp_canvas_get_context(KpCanvas *canvas)
{
  return &canvas->ctx;
}

void
kp_canvas_set_zoom(KpCanvas *canvas, double zoom)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));
  canvas->zoom = CLAMP(zoom, 0.01, 200.0);   /* 1% .. 20000%, kpView's limits */
  canvas->ctx.zoom = canvas->zoom;           /* the handles are sized in screen px */

  if (canvas->image) {
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(canvas),
                                       (int) lround(kp_image_width(canvas->image) * canvas->zoom));
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(canvas),
                                        (int) lround(kp_image_height(canvas->image) * canvas->zoom));
  }
  gtk_widget_queue_draw(GTK_WIDGET(canvas));
}

const int *
kp_canvas_zoom_ladder(int *count)
{
  /* KolourPaint's d->zoomList, verbatim. */
  static const int levels[] = {
    10, 25, 33, 50, 67, 75, 100, 200, 300, 400, 600, 800, 1000,
    1200, 1600, 2400, 3200, 4000, 5000, 6000, 7000, 10000, 15000, 20000,
  };

  if (count)
    *count = G_N_ELEMENTS(levels);
  return levels;
}

double kp_canvas_get_zoom(KpCanvas *canvas) { return canvas->zoom; }

int
kp_canvas_zoom_percent(KpCanvas *canvas)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), 100);
  return (int) lround(canvas->zoom * 100.0);
}

void
kp_canvas_set_zoom_percent(KpCanvas *canvas, int percent)
{
  kp_canvas_set_zoom(canvas, percent / 100.0);
}

/* KolourPaint's zoomToPre(): a zoom that is not on the ladder - a fit, for
 * instance - joins it, so the next Ctrl++ carries on from where the fit left
 * you rather than snapping to some other rung. */
static void
register_level(KpCanvas *canvas, int percent)
{
  for (guint i = 0; i < canvas->levels->len; i++)
    if (g_array_index(canvas->levels, int, i) == percent)
      return;

  guint at = 0;
  while (at < canvas->levels->len && g_array_index(canvas->levels, int, at) < percent)
    at++;
  g_array_insert_val(canvas->levels, at, percent);
}

void
kp_canvas_zoom_step(KpCanvas *canvas, int direction)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));

  int current = kp_canvas_zoom_percent(canvas);
  int target = 0;

  for (guint i = 0; i < canvas->levels->len; i++) {
    int level = g_array_index(canvas->levels, int, i);
    if (direction > 0 ? level > current : level < current) {
      target = level;
      break;
    }
  }
  if (direction < 0) {
    target = 0;
    for (guint i = canvas->levels->len; i > 0; i--) {
      int level = g_array_index(canvas->levels, int, i - 1);
      if (level < current) { target = level; break; }
    }
  }

  if (target == 0)          /* already at the end of the ladder */
    return;
  kp_canvas_set_zoom_percent(canvas, target);
}

/* Zoom by a ladder step without moving the document point under (wx, wy). */
void
kp_canvas_zoom_at(KpCanvas *canvas, double wx, double wy, int direction)
{
  GtkWidget *scroll = gtk_widget_get_ancestor(GTK_WIDGET(canvas), GTK_TYPE_SCROLLED_WINDOW);
  GtkAdjustment *ha = NULL, *va = NULL;
  double before = canvas->zoom;

  if (scroll) {
    ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroll));
    va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
  }

  /* The canvas is centered in the viewport when the image is smaller than it,
   * in which case the adjustments say nothing about where the image is; only
   * anchor when there is something to scroll. */
  gboolean anchor = ha && va &&
                    gtk_adjustment_get_upper(ha) > gtk_adjustment_get_page_size(ha) &&
                    gtk_adjustment_get_upper(va) > gtk_adjustment_get_page_size(va) &&
                    wx >= 0 && wy >= 0;

  double hx = ha ? gtk_adjustment_get_value(ha) : 0;
  double vy = va ? gtk_adjustment_get_value(va) : 0;

  kp_canvas_zoom_step(canvas, direction);

  if (!anchor || canvas->zoom == before)
    return;

  double ratio = canvas->zoom / before;
  gtk_adjustment_set_value(ha, MAX(0.0, (hx + wx) * ratio - wx));
  gtk_adjustment_set_value(va, MAX(0.0, (vy + wy) * ratio - wy));
}

void
kp_canvas_fit(KpCanvas *canvas, int viewport_w, int viewport_h)
{
  if (!canvas->image || viewport_w < 1 || viewport_h < 1)
    return;

  /* KolourPaint's zoomToRect(): whole percents, rounded down, so the image
   * really does fit and the level is one you can read back. */
  int zx = viewport_w * 100 / kp_image_width(canvas->image);
  int zy = viewport_h * 100 / kp_image_height(canvas->image);
  int percent = CLAMP(MIN(zx, zy), 1, 20000);

  register_level(canvas, percent);
  kp_canvas_set_zoom_percent(canvas, percent);
}

/* The floating selection: pixels held outside the image and drawn at the
 * selection rectangle. The canvas owns them. */
void
kp_canvas_set_floating(KpCanvas *canvas, KpImage *pixels, const char *name)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));

  if (canvas->ctx.floating)
    kp_image_free(canvas->ctx.floating);
  g_clear_pointer(&canvas->float_name, g_free);

  canvas->ctx.floating = pixels;        /* NULL clears */
  if (pixels && name)
    canvas->float_name = g_strdup(name);

  gtk_widget_queue_draw(GTK_WIDGET(canvas));
}

KpImage *
kp_canvas_peek_floating(KpCanvas *canvas)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), NULL);
  return canvas->ctx.floating;
}

KpImage *
kp_canvas_take_floating(KpCanvas *canvas)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), NULL);

  KpImage *f = canvas->ctx.floating;
  canvas->ctx.floating = NULL;
  return f;
}

gboolean
kp_canvas_has_floating(KpCanvas *canvas)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), FALSE);
  return canvas->ctx.floating != NULL;
}

/* Put the floating pixels back into the image as one undoable step. Anything
 * that reads the image wholesale - undo, a crop, an effect, a save - has to go
 * through here first, or it works on a canvas with a hole in it. */
void
kp_canvas_merge_floating(KpCanvas *canvas, const char *name)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));

  KpImage *f = kp_canvas_take_floating(canvas);
  if (!f)
    return;

  KpImage *img = canvas->image;
  if (!img) {
    kp_image_free(f);
    g_clear_pointer(&canvas->float_name, g_free);
    return;
  }

  KpRect at = { canvas->ctx.selection.x, canvas->ctx.selection.y,
                kp_image_width(f), kp_image_height(f) };
  KpRect r = kp_rect_intersect(at, (KpRect){ 0, 0, kp_image_width(img), kp_image_height(img) });

  if (kp_rect_valid(r) && canvas->ctx.history) {
    guint32 *before = kp_image_region_get(img, r);
    kp_image_blit(img, f, at.x, at.y, FALSE);
    guint32 *after = kp_image_region_get(img, r);
    kp_history_push(canvas->ctx.history,
                    kp_command_region_new(name ? name
                                      : (canvas->float_name ? canvas->float_name : "Selection"),
                                          r, before, after));
    g_free(before);
    g_free(after);
  } else {
    kp_image_blit(img, f, at.x, at.y, FALSE);
  }

  kp_image_free(f);
  g_clear_pointer(&canvas->float_name, g_free);

  gtk_widget_queue_draw(GTK_WIDGET(canvas));
  g_signal_emit(canvas, signals[SIGNAL_MODIFIED], 0);
}

void
kp_canvas_set_preview(KpCanvas *canvas, KpPreviewKind kind, KpRect rect, gboolean fill)
{
  gboolean changed = canvas->preview_kind != kind || canvas->preview_fill != fill ||
                     canvas->preview_rect.x != rect.x || canvas->preview_rect.y != rect.y ||
                     canvas->preview_rect.w != rect.w || canvas->preview_rect.h != rect.h;

  canvas->preview_kind = kind;
  canvas->preview_rect = rect;
  canvas->preview_fill = fill;
  gtk_widget_queue_draw(GTK_WIDGET(canvas));

  if (changed)
    g_signal_emit(canvas, signals[SIGNAL_PREVIEW_CHANGED], 0);
}

/* The rubber band currently being dragged. The select tool's band is what the
 * next mouse-up will select, so the status bar reads it to say how big that
 * selection is while it is still in the making. */
void
kp_canvas_get_preview(KpCanvas *canvas, KpPreviewKind *kind, KpRect *rect)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));

  if (kind)
    *kind = canvas->preview_kind;
  if (rect)
    *rect = canvas->preview_kind == KP_PREVIEW_NONE ? kp_rect_empty() : canvas->preview_rect;
}

void
kp_canvas_set_selection(KpCanvas *canvas, KpRect r)
{
  g_return_if_fail(KP_IS_CANVAS(canvas));

  /* Moving the selection rectangle somewhere else strands whatever was
   * floating at the old one. */
  if (canvas->ctx.floating)
    kp_canvas_merge_floating(canvas, NULL);

  canvas->ctx.has_selection = kp_rect_valid(r);
  canvas->ctx.selection = canvas->ctx.has_selection ? r : kp_rect_empty();

  gtk_widget_queue_draw(GTK_WIDGET(canvas));
  g_signal_emit(canvas, signals[SIGNAL_SELECTION_CHANGED], 0);
}

KpRect
kp_canvas_get_selection(KpCanvas *canvas)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), kp_rect_empty());
  return canvas->ctx.selection;
}

gboolean
kp_canvas_has_selection(KpCanvas *canvas)
{
  g_return_val_if_fail(KP_IS_CANVAS(canvas), FALSE);
  return canvas->ctx.has_selection;
}
