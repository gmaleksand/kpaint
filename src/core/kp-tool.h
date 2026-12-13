/* kp-tool.h - the tool state machine.
 *
 * KolourPaint models tools as a hierarchy (tools/kpTool.h ->
 * kpAbstractSelectionTool -> kpAbstractImageSelectionTool) whose event handling
 * is split into Mouse/Keyboard/Other/UserNotifications/Utilities mixins, with
 * started()/updated()/finished() as the core drag lifecycle. We keep the
 * lifecycle and drop the depth: a tool is a struct with begin/update/end
 * (drag tools) or clicked (point tools), plus its own transient state.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef KP_TOOL_H
#define KP_TOOL_H

#include <glib.h>
#include "kp-image.h"
#include "kp-color.h"
#include "kp-command.h"
#include "kp-text.h"

typedef enum {
  KP_PREVIEW_NONE,
  KP_PREVIEW_RECT,
  KP_PREVIEW_ELLIPSE,
  KP_PREVIEW_LINE,
  KP_PREVIEW_POLYGON,
  KP_PREVIEW_CURVE,
  KP_PREVIEW_SELECTION,
} KpPreviewKind;

typedef struct _KpToolContext KpToolContext;

struct _KpToolContext {
  KpImage   *image;
  KpHistory *history;

  /* Tool options - KolourPaint keeps these in per-tool option widgets on the
   * left of the window; the canvas owns the same values here. */
  KpColor primary;
  KpColor secondary;
  int     similarity;    /* 0..255, the kpColor similarity threshold */
  int     brush_width;   /* pixels */
  gboolean fill_shapes;

  /* Keyboard modifiers at the last pointer event - KolourPaint's
   * kpTool::shiftPressed()/controlPressed(). Shift constrains a rectangle
   * or ellipse to a square or circle and a line (or polygon segment) to
   * 0/45/90 degrees; Ctrl draws centred on the start point and constrains
   * a line to 0/30/60/90 degrees. The canvas updates these from the
   * gesture/motion event state; kp_canvas_set_modifiers() does the same
   * for callers that drive the canvas without a pointer. */
  gboolean shift_pressed;
  gboolean control_pressed;

  /* Text tool options - KolourPaint's font family/size selectors, which only
   * show while the text tool is the active one. */
  char   *text_family;
  double  text_size;     /* points */

  /* The text box being typed into, or NULL. Owned by the text tool; the canvas
   * draws it (border, text, caret) and the window commits it before anything
   * reads the image wholesale. KolourPaint's kpToolText::d->text. */
  KpTextBox *text;

  /* The selection in image coordinates - KolourPaint's kpSelection. Empty when
   * nothing is selected. The select tool writes it, the canvas draws the
   * marching ants, and the window's Edit/Image actions read it. */
  KpRect    selection;
  gboolean  has_selection;

  /* The canvas's zoom. The selection's resize handles are a fixed size on
   * screen (kpView::selectionResizeHandleAtomicSize), so telling a tool where
   * its handles are - and where the pointer is relative to them - needs the
   * scale they are being drawn at. */
  double    zoom;

  /* KolourPaint's floating selection: the selected pixels lifted out of the
   * image and held on their own, drawn at `selection` while they are out. The
   * image keeps a hole where they came from, so moving the selection moves
   * only these pixels - it never rubs a new hole into whatever the last
   * position was sitting on. NULL when the selection is just a rectangle. */
  KpImage  *floating;

  /* The polygon and curve tools' rubber bands: the points fixed so far
   * plus the cursor, in image coordinates. Owned by the tool, only valid
   * while the preview kind is KP_PREVIEW_POLYGON or KP_PREVIEW_CURVE
   * (for a curve the points keep kpToolPolygonalBase's order: start,
   * end, control points). */
  const KpPoint *preview_poly;
  int            n_preview_poly;

  /* UI hooks (set by the canvas/window). */
  void     (*preview) (KpToolContext *ctx, KpPreviewKind kind, KpRect rect, gboolean fill);
  void     (*changed) (KpToolContext *ctx);
  void     (*picked)  (KpToolContext *ctx, KpColor c);
  void     (*selection_changed) (KpToolContext *ctx);   /* not a document edit */
  /* Put the floating pixels back into the image, as one undoable step. Called
   * before anything reads the image wholesale - undo, a crop, an effect, a
   * save - or when a new selection replaces the old one. */
  void     (*merge_floating) (KpToolContext *ctx, const char *name);
  gpointer  user_data;
};

/* Key presses the canvas forwards to the active tool, mapped from keyvals so
 * the engine stays GTK-free. The polygon tool listens to the first three; the
 * text tool listens to all of them, and KP_KEY_CHARACTER carries the typed
 * text as UTF-8. */
typedef enum {
  KP_KEY_CONFIRM,        /* Return / Enter - finish the shape, or a new line */
  KP_KEY_CANCEL,         /* Escape - throw it away */
  KP_KEY_UNDO_POINT,     /* Backspace - drop the last vertex / delete a char */
  KP_KEY_DELETE,         /* Delete - forward delete */
  KP_KEY_LEFT,
  KP_KEY_RIGHT,
  KP_KEY_UP,
  KP_KEY_DOWN,
  KP_KEY_HOME,
  KP_KEY_END,
  KP_KEY_CHARACTER,      /* utf8 carries the typed characters */
} KpKey;

typedef struct _KpTool KpTool;

struct _KpTool {
  const char *id;
  const char *label;
  const char *icon_name;
  const char *cursor_name;
  const char *shortcut;        /* accelerator letter, bound as <alt>x */
  gboolean    is_point_tool;   /* clicked() instead of begin/update/end */

  void    (*begin)   (KpTool *tool, KpToolContext *ctx, int x, int y, guint button);
  void    (*update)  (KpTool *tool, KpToolContext *ctx, int x, int y);
  void    (*end)     (KpTool *tool, KpToolContext *ctx, int x, int y);
  void    (*clicked) (KpTool *tool, KpToolContext *ctx, int x, int y, guint button);
  /* The polygon and text tools use this: Enter finishes, Backspace deletes,
   * Escape cancels, and KP_KEY_CHARACTER carries typed text. Returns whether
   * the key was consumed (see kp_canvas_key). */
  gboolean(*key)     (KpTool *tool, KpToolContext *ctx, KpKey key, const char *utf8);
  /* Called when the tool stops being the active one: a tool with work in
   * progress (the polygon's vertices) has to drop it. */
  void    (*cancel)  (KpTool *tool, KpToolContext *ctx);
  /* KolourPaint's kpToolSelection::hover(): the pointer's shape says what a
   * press would do. Returns a named cursor for image point (x, y), or NULL for
   * the tool's own cursor_name. */
  const char *(*cursor) (KpTool *tool, KpToolContext *ctx, int x, int y);

  /* transient per-stroke state, owned by the tool */
  gboolean dragging;
  guint    button;   /* 1 = primary, 3 = secondary */
  int      start_x, start_y, cur_x, cur_y;
  void    *stroke;   /* opaque, kp-stroke.c */
};

const GList *kp_tools(void);            /* GList of KpTool*, in UI order */
KpTool      *kp_tool_find(const char *id);

/* KolourPaint's kpView::Top/Bottom/Left/Right handle flags. A handle is one or
 * two of these: a corner is two, an edge handle is one. */
typedef enum {
  KP_HANDLE_NONE   = 0,
  KP_HANDLE_TOP    = 1 << 0,
  KP_HANDLE_BOTTOM = 1 << 1,
  KP_HANDLE_LEFT   = 1 << 2,
  KP_HANDLE_RIGHT  = 1 << 3,
} KpHandle;

/* The eight grab squares kpView::selectionResizeHandleAtomicSize() puts on a
 * selection. They are a fixed size on screen - 9..13 px - and they shrink away
 * one pixel at a time until the selection is large enough to carry them, and
 * vanish altogether below that; hence the zoom. out[] comes back in the order
 * top-left, top, top-right, left, right, bottom-left, bottom, bottom-right, and
 * the return value is the side in image pixels (0: no handles, and out[] is
 * untouched). */
int kp_selection_handles   (KpRect sel, double zoom, KpRect out[8]);

/* The same rects at the size they are painted, which at 150% zoom and below is
 * one pixel smaller than the area that grabs (kpView's low-zoom hack). The
 * return value is the grab side, as in kp_selection_handles. */
int kp_selection_handles_drawn (KpRect sel, double zoom, KpRect out[8]);

/* Which handle (x, y) is on, as a KpHandle mask; 0 for none. Corners win over
 * the edges they share, the way kpView::mouseOnSelectionResizeHandle() favours
 * them. */
int kp_selection_handle_at (KpRect sel, double zoom, int x, int y);

#endif /* KP_TOOL_H */
