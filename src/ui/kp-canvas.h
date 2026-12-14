/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KP_CANVAS_H
#define KP_CANVAS_H

#include <gtk/gtk.h>
#include "kp-image.h"
#include "kp-tool.h"

/* KolourPaint splits this job between kpViewManager (zoom, scroll, multiple
 * views) and the QGraphicsView underneath. One view + one manager is enough
 * for M0, so KpCanvas owns both roles. */

#define KP_TYPE_CANVAS (kp_canvas_get_type())
G_DECLARE_FINAL_TYPE(KpCanvas, kp_canvas, KP, CANVAS, GtkDrawingArea)

GtkWidget   *kp_canvas_new(void);

void         kp_canvas_set_image(KpCanvas *canvas, KpImage *image);  /* not owned */
KpImage     *kp_canvas_get_image(KpCanvas *canvas);
void         kp_canvas_set_history(KpCanvas *canvas, KpHistory *history);  /* not owned */

void         kp_canvas_set_tool(KpCanvas *canvas, KpTool *tool);
KpTool      *kp_canvas_get_tool(KpCanvas *canvas);
KpToolContext *kp_canvas_get_context(KpCanvas *canvas);

void         kp_canvas_set_zoom(KpCanvas *canvas, double zoom);
double       kp_canvas_get_zoom(KpCanvas *canvas);

/* KolourPaint does not multiply the zoom by a factor: Ctrl++ and Ctrl+- walk a
 * fixed ladder (10 25 33 50 67 75 100 200 300 400 600 800 1000 ...), so the
 * levels are round numbers and "back out one step" always returns to where you
 * started.  direction > 0 goes up the ladder.  A zoom that is not on the ladder
 * (a fit, say) steps to the nearest rung above or below it. */
void         kp_canvas_zoom_step(KpCanvas *canvas, int direction);

/* The same step, but keeping the widget point (wx, wy) - where the cursor is -
 * over the same part of the image. */
void         kp_canvas_zoom_at(KpCanvas *canvas, double wx, double wy, int direction);
void         kp_canvas_set_zoom_percent(KpCanvas *canvas, int percent);
int          kp_canvas_zoom_percent(KpCanvas *canvas);

/* The ladder itself, for the zoom menu.  KolourPaint's own list, from
 * kpMainWindow_View_Zoom.cpp. */
const int   *kp_canvas_zoom_ladder(int *count);

void         kp_canvas_fit(KpCanvas *canvas, int viewport_w, int viewport_h);

void         kp_canvas_set_preview(KpCanvas *canvas, KpPreviewKind kind, KpRect rect, gboolean fill);

/* The rubber band in progress. Either out-param may be NULL. The select tool's
 * band (KP_PREVIEW_SELECTION) is the selection the next mouse-up will make. */
void         kp_canvas_get_preview(KpCanvas *canvas, KpPreviewKind *kind, KpRect *rect);

/* The selection lives in the tool context, but the Edit/Image actions want a
 * place to read and write it that also repaints and notifies. An invalid
 * (empty) rect means "no selection". */
void         kp_canvas_set_selection(KpCanvas *canvas, KpRect r);

/* The floating selection (kp-tool.h): pixels lifted out of the image and drawn
 * at the selection rectangle. The canvas owns them. */
void         kp_canvas_set_floating(KpCanvas *canvas, KpImage *pixels, const char *name);
KpImage     *kp_canvas_take_floating(KpCanvas *canvas);
KpImage     *kp_canvas_peek_floating(KpCanvas *canvas);
gboolean     kp_canvas_has_floating(KpCanvas *canvas);
void         kp_canvas_merge_floating(KpCanvas *canvas, const char *name);

/* Render the canvas with the widget's own draw func. For the tests: they check
 * what is on screen, not only what is in the model. */
cairo_surface_t *kp_canvas_render(KpCanvas *canvas, int width, int height);
KpRect       kp_canvas_get_selection(KpCanvas *canvas);
gboolean     kp_canvas_has_selection(KpCanvas *canvas);

/* Input in widget (not image) coordinates. The gesture controllers are thin
 * wrappers over these, which keeps the whole input path testable without a
 * pointer - and that is where the interesting bugs live. */
void         kp_canvas_press   (KpCanvas *canvas, double wx, double wy, guint button);
void         kp_canvas_motion  (KpCanvas *canvas, double wx, double wy);
void         kp_canvas_release (KpCanvas *canvas, double wx, double wy);
/* The Shift/Ctrl state the shape and line tools constrain to. The gesture
 * and motion controllers copy it from each event's modifier state, so a
 * drag picks Shift up and puts it down as the key moves; callers driving
 * press/motion directly set it here instead. */
void         kp_canvas_set_modifiers (KpCanvas *canvas, gboolean shift, gboolean control);
/* Key presses forwarded to the active tool (the polygon and text tools
 * listen). utf8 is the typed text for printable keys, NULL otherwise. Returns
 * TRUE when the tool consumed the key, so the caller can stop propagating. */
gboolean     kp_canvas_key     (KpCanvas *canvas, guint keyval, const char *utf8);

/* The text tool's live box (kp-tool.h): typed but not yet pixels. Committing
 * merges it into the image as one undo step - do it before anything reads the
 * image wholesale, and before the tool changes. */
gboolean     kp_canvas_has_text    (KpCanvas *canvas);
void         kp_canvas_commit_text (KpCanvas *canvas);

/* Emitted signals:
 *   "cursor-moved" (gint x, gint y) - image coordinates under the pointer
 *   "modified"                      - the image or history changed
 *   "selection-changed"             - the selection moved or cleared (not an edit)
 *   "preview-changed"               - the rubber band moved (not an edit)
 *   "color-picked"                  - the picker overwrote the primary or
 *                                     secondary color in the context (not an
 *                                     edit); read them back and show them
 *   "selection-context-menu" (gdouble x, gdouble y) - right button pressed
 *                                     inside the selection under the
 *                                     Selection tool, in widget coordinates;
 *                                     show the selection menu there
 *   "canvas-resized" (gint dx, gint dy, gint w, gint h) - a canvas-edge
 *                                     handle drag ended: place the image
 *                                     at (dx, dy) in a w*h canvas
 */

#endif /* KP_CANVAS_H */
