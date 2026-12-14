/* UI tests: drive the canvas input path exactly the way the gesture
 * controllers do. This is the layer that segfaulted on a rectangle drag, and
 * the core tests could not see it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include "kp-canvas.h"
#include "kp-tool.h"
#include "kp-image.h"
#include "kp-window.h"
#include "kp-document.h"
#include "kp-export.h"

/* One history shared by the canvas tests: the canvas refuses to run tools
 * without an image *and* a history, exactly as the window wires them up. */
static KpHistory *hist;

static KpCanvas *
make_canvas(KpImage *img, const char *tool_id)
{
  KpCanvas *c = KP_CANVAS(kp_canvas_new());
  g_object_ref_sink(c);                  /* widgets arrive with a floating ref */
  kp_canvas_set_image(c, img);
  kp_canvas_set_tool(c, kp_tool_find(tool_id));

  KpToolContext *ctx = kp_canvas_get_context(c);
  kp_history_clear(hist);
  ctx->history = hist;
  ctx->primary = kp_color_new(255, 0, 0, 255);
  ctx->secondary = kp_color_new(0, 0, 255, 255);
  ctx->brush_width = 3;
  ctx->similarity = 0;
  return c;
}

/* a rectangle drag: press, several motions, release */
static void
test_rect_drag(void)
{
  KpImage *img = kp_image_new(200, 150);
  KpCanvas *c = make_canvas(img, "rect");
  kp_canvas_get_context(c)->fill_shapes = TRUE;

  kp_canvas_press(c, 20, 20, 1);
  kp_canvas_motion(c, 60, 50);
  kp_canvas_motion(c, 100, 80);
  kp_canvas_release(c, 100, 80);

  g_assert_cmpuint(kp_image_get_color(img, 60, 50).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 21, 21).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 5, 5).a, ==, 0);

  /* right-click uses the secondary color */
  kp_canvas_press(c, 120, 20, 3);
  kp_canvas_motion(c, 160, 60);
  kp_canvas_release(c, 160, 60);
  g_assert_cmpuint(kp_image_get_color(img, 140, 40).b, ==, 255);

  g_object_unref(c);
  kp_image_free(img);
}

/* drags that start or end outside the image must not crash or corrupt */
static void
test_rect_off_image(void)
{
  KpImage *img = kp_image_new(64, 64);
  KpCanvas *c = make_canvas(img, "rect");
  kp_canvas_get_context(c)->fill_shapes = FALSE;

  kp_canvas_press(c, 60, 60, 1);
  kp_canvas_motion(c, 200, 200);          /* outside: motion is ignored */
  kp_canvas_release(c, 200, 200);         /* outside: falls back to last point */

  /* press outside: nothing at all should happen */
  kp_canvas_press(c, 500, 500, 1);
  kp_canvas_motion(c, 510, 510);
  kp_canvas_release(c, 510, 510);

  /* release / motion without a preceding press */
  kp_canvas_release(c, 10, 10);
  kp_canvas_motion(c, 10, 10);

  g_object_unref(c);
  kp_image_free(img);
}

/* a single click with a shape tool - zero-size drag */
static void
test_rect_click(void)
{
  KpImage *img = kp_image_new(32, 32);
  KpCanvas *c = make_canvas(img, "rect");
  kp_canvas_get_context(c)->fill_shapes = TRUE;

  kp_canvas_press(c, 16, 16, 1);
  kp_canvas_release(c, 16, 16);

  g_assert_cmpuint(kp_image_get_color(img, 16, 16).r, ==, 255);
  g_object_unref(c);
  kp_image_free(img);
}

/* pen through the canvas, then undo via the history in the context */
static void
test_pen_drag_and_undo(void)
{
  KpImage *img = kp_image_new(100, 100);
  KpHistory *h = kp_history_new(1024 * 1024);
  KpCanvas *c = KP_CANVAS(kp_canvas_new());
  g_object_ref_sink(c);                  /* widgets arrive with a floating ref */
  kp_canvas_set_image(c, img);
  kp_canvas_set_tool(c, kp_tool_find("pen"));
  KpToolContext *ctx = kp_canvas_get_context(c);
  ctx->primary = kp_color_new(0, 255, 0, 255);
  ctx->brush_width = 3;
  ctx->history = h;

  kp_canvas_press(c, 10, 10, 1);
  for (int x = 12; x <= 60; x += 4)
    kp_canvas_motion(c, x, 10);
  kp_canvas_release(c, 60, 10);

  g_assert_cmpuint(kp_image_get_color(img, 30, 10).g, ==, 255);
  g_assert_cmpuint(kp_history_undo_depth(h), ==, 1);

  kp_history_undo(h, &img);
  g_assert_cmpuint(kp_image_get_color(img, 30, 10).a, ==, 0);
  kp_history_redo(h, &img);
  g_assert_cmpuint(kp_image_get_color(img, 30, 10).g, ==, 255);

  kp_history_free(h);
  g_object_unref(c);
  kp_image_free(img);
}

/* widget coordinates must be divided by the zoom before reaching the tool */
static void
test_zoomed_coordinates(void)
{
  KpImage *img = kp_image_new(50, 50);
  KpCanvas *c = make_canvas(img, "rect");
  kp_canvas_get_context(c)->fill_shapes = TRUE;
  kp_canvas_set_zoom(c, 4.0);

  kp_canvas_press(c, 80, 80, 1);          /* -> image (20,20) */
  kp_canvas_motion(c, 160, 160);          /* -> image (40,40) */
  kp_canvas_release(c, 160, 160);

  g_assert_cmpuint(kp_image_get_color(img, 30, 30).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 5, 5).a, ==, 0);

  g_object_unref(c);
  kp_image_free(img);
}

/* point tools must not leave a drag in progress */
static void
test_picker_is_a_point_tool(void)
{
  KpImage *img = kp_image_new(16, 16);
  kp_image_set_color(img, 4, 4, kp_color_new(9, 199, 7, 255));

  KpCanvas *c = make_canvas(img, "picker");

  kp_canvas_press(c, 4, 4, 1);
  kp_canvas_release(c, 4, 4);
  kp_canvas_motion(c, 8, 8);              /* must not touch the image */

  g_assert_cmpuint(kp_image_get_color(img, 8, 8).a, ==, 0);
  g_object_unref(c);
  kp_image_free(img);
}

/* Build the real window and drive a drag through it. The segfault the user hit
 * was a wiring bug (the canvas never received the image/history), and no amount
 * of core testing could see it. */
static void
test_window_end_to_end(void)
{
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test",
                                            G_APPLICATION_NON_UNIQUE);
  GError *err = NULL;
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, &err));

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  g_assert_nonnull(c);
  g_assert_nonnull(doc);

  /* the window must have handed the canvas everything a tool needs */
  KpToolContext *ctx = kp_canvas_get_context(c);
  g_assert_nonnull(ctx->image);
  g_assert_nonnull(ctx->history);

  kp_canvas_set_tool(c, kp_tool_find("rect"));
  ctx->fill_shapes = TRUE;
  ctx->primary = kp_color_new(255, 0, 0, 255);

  kp_canvas_press(c, 30, 30, 1);
  kp_canvas_motion(c, 90, 70);
  kp_canvas_release(c, 90, 70);

  KpImage *img = kp_document_image(doc);
  g_assert_cmpuint(kp_image_get_color(img, 60, 50).r, ==, 255);
  g_assert_true(kp_document_is_modified(doc));

  /* undo / redo through the window actions, the way the buttons do it */
  GAction *undo = g_action_map_lookup_action(G_ACTION_MAP(win), "undo");
  GAction *redo = g_action_map_lookup_action(G_ACTION_MAP(win), "redo");
  g_assert_nonnull(undo);
  g_assert_nonnull(redo);

  g_action_activate(undo, NULL);
  g_assert_cmpuint(kp_image_get_color(img, 60, 50).a, ==, 0);
  g_action_activate(redo, NULL);
  g_assert_cmpuint(kp_image_get_color(img, 60, 50).r, ==, 255);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* walking the tree is the only way to see what the user sees: the palette
 * buttons are the widgets, and the bug was that clicking one left the others
 * pressed as well. */
static void
collect_tool_buttons(GtkWidget *w, GPtrArray *out)
{
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
    if (GTK_IS_TOGGLE_BUTTON(c) &&
        g_strcmp0(gtk_actionable_get_action_name(GTK_ACTIONABLE(c)), "win.tool") == 0)
      g_ptr_array_add(out, c);
    collect_tool_buttons(c, out);
  }
}

static void
test_tool_palette_is_exclusive(void)
{
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.palette", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  GPtrArray *buttons = g_ptr_array_new();
  collect_tool_buttons(GTK_WIDGET(win), buttons);
  g_assert_cmpuint(buttons->len, ==, g_list_length((GList *) kp_tools()));

  GActionGroup *group = G_ACTION_GROUP(win);   /* GtkApplicationWindow is "win" */
  g_assert_nonnull(group);

  const char *ids[] = { "rect", "fill", "pen", NULL };
  for (int i = 0; ids[i]; i++)
    g_action_group_activate_action(group, "tool", g_variant_new_string(ids[i]));

  int active = 0;
  for (guint i = 0; i < buttons->len; i++)
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g_ptr_array_index(buttons, i))))
      active++;
  g_assert_cmpint(active, ==, 1);

  GVariant *state = g_action_group_get_action_state(group, "tool");
  g_assert_cmpstr(g_variant_get_string(state, NULL), ==, "pen");
  g_variant_unref(state);
  g_assert_cmpstr(kp_canvas_get_tool(kp_window_get_canvas(win))->id, ==, "pen");

  g_ptr_array_free(buttons, TRUE);
  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Structural proof of the layout: names, allocations, and whether the header
 * bar actually kept its zoom buttons (it warned "GtkWindowControls reported min
 * width -92", which is what a squeezed header looks like). */
/* Structural proof of the layout: names, css classes, action bindings and
 * allocations. Note: gtk_widget_get_tooltip_text() is deliberately not used -
 * under gtk4 4.18 the string it hands back is also freed by GTK itself, so
 * freeing it here is a double-free (ASan caught it). */
static void
dump_tree(GtkWidget *w, int depth)
{
  /* gtk_widget_get_allocation() is deprecated in GTK 4: the bounds are the
   * same numbers, without the parent-relative bookkeeping. */
  int width = 0, height = 0;
  graphene_rect_t bounds;
  if (gtk_widget_compute_bounds(w, w, &bounds)) {
    width = (int) bounds.size.width;
    height = (int) bounds.size.height;
  }

  const char *label = "";
  if (GTK_IS_BUTTON(w)) {
    GtkWidget *child = gtk_button_get_child(GTK_BUTTON(w));
    if (GTK_IS_LABEL(child))
      label = gtk_label_get_text(GTK_LABEL(child));
  }

  GString *classes = g_string_new("");
  for (char *const *c = gtk_widget_get_css_classes(w); c && *c; c++) {
    g_string_append(classes, ".");
    g_string_append(classes, *c);
  }

  char *action = NULL;
  if (GTK_IS_ACTIONABLE(w)) {
    const char *name = gtk_actionable_get_action_name(GTK_ACTIONABLE(w));
    if (name) {
      GVariant *target = gtk_actionable_get_action_target_value(GTK_ACTIONABLE(w));
      /* transfer-none: do not unref */
      action = target ? g_strdup_printf("%s target=%s", name,
                                        g_variant_is_of_type(target, G_VARIANT_TYPE_STRING)
                                          ? g_variant_get_string(target, NULL) : "?")
                      : g_strdup(name);
    }
  }

  g_print("%*s%s [%s]%s%s%s alloc=%dx%d\n", depth * 2, "", gtk_widget_get_name(w),
          label, classes->len ? classes->str : "", action ? " action=" : "",
          action ? action : "", width, height);

  g_string_free(classes, TRUE);
  g_free(action);

  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
    dump_tree(c, depth + 1);
}

static void pump(int iterations)
{
  for (int i = 0; i < iterations; i++)
    while (g_main_context_pending(NULL))
      g_main_context_iteration(NULL, FALSE);
  g_usleep(20 * 1000);
}

/* A paste comes back through the clipboard asynchronously, and under a loaded
 * machine the read can take a while to be served. Wait on the result, not on a
 * fixed number of iterations. */
static void wait_for_floating(KpCanvas *c)
{
  for (int i = 0; i < 400 && !kp_canvas_has_floating(c); i++) {
    pump(2);
    g_usleep(2000);
  }
}


/* Rendering a real frame trips a pre-existing GTK warning under a window
 * manager-less Xvfb ("GtkWindowControls reported min width -92"); g_test turns
 * warnings into aborts, which would hide the thing this test is actually
 * checking. Criticals stay fatal. */
static void
test_layout_and_fill_after_frame(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.layout", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));

  pump(200);                       /* at least one real frame must have rendered */

  KpCanvas *c = kp_window_get_canvas(win);
  g_assert_cmpint(gtk_widget_get_width(GTK_WIDGET(c)), >, 0);

  if (g_getenv("KPAINT_DUMP_TREE"))
    dump_tree(GTK_WIDGET(win), 0);

  /* the flood fill that aborted in cairo_surface_mark_dirty_rectangle: the
   * frame above is what puts a live snapshot on the image surface */
  GActionGroup *group = G_ACTION_GROUP(win);
  g_action_group_activate_action(group, "tool", g_variant_new_string("fill"));
  kp_canvas_get_context(c)->primary = kp_color_new(0, 0, 255, 255);
  kp_canvas_press(c, 100, 100, 1);

  KpImage *img = kp_document_image(kp_window_get_document(win));
  g_assert_cmpuint(kp_image_get_color(img, 100, 100).b, ==, 255);

  /* and the palette must still be exclusive after all that */
  int active = 0;
  GPtrArray *buttons = g_ptr_array_new();
  collect_tool_buttons(GTK_WIDGET(win), buttons);
  for (guint i = 0; i < buttons->len; i++) {
    GtkWidget *b = g_ptr_array_index(buttons, i);
    GVariant *target = gtk_actionable_get_action_target_value(GTK_ACTIONABLE(b));
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b)))
      active++;
    if (g_getenv("KPAINT_DUMP_TREE"))
      g_print("button action=%s target=%s active=%d\n",
              gtk_actionable_get_action_name(GTK_ACTIONABLE(b)),
              target ? g_variant_get_string(target, NULL) : "(none)",
              gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(b)));
    /* transfer-none: do not unref */
  }
  GVariant *st = g_action_group_get_action_state(group, "tool");
  g_print("action state after fill: %s\n", st ? g_variant_get_string(st, NULL) : "(none)");
  g_clear_pointer(&st, g_variant_unref);
  g_assert_cmpint(active, ==, 1);
  g_ptr_array_free(buttons, TRUE);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

static GtkWidget *
find_header_bar(GtkWidget *w)
{
  if (ADW_IS_HEADER_BAR(w))
    return w;
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
    GtkWidget *found = find_header_bar(c);
    if (found)
      return found;
  }
  return NULL;
}

/* The header title was blank in the screenshot: check the widget actually
 * carries the document name, so we know whether the bug is ours or the
 * headless environment failing to render it. */
static void
test_header_title(void)
{
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test2",
                                            G_APPLICATION_NON_UNIQUE);
  GError *err = NULL;
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, &err));

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  GtkWidget *bar = find_header_bar(GTK_WIDGET(win));
  g_assert_nonnull(bar);
  GtkWidget *title = adw_header_bar_get_title_widget(ADW_HEADER_BAR(bar));

  g_assert_true(ADW_IS_WINDOW_TITLE(title));
  /* A headless screenshot shows no title text (Xvfb does not paint
   * AdwWindowTitle), so assert on the model instead of the pixels. */
  g_assert_cmpstr(adw_window_title_get_title(ADW_WINDOW_TITLE(title)), ==, "Untitled");
  g_assert_cmpstr(adw_window_title_get_subtitle(ADW_WINDOW_TITLE(title)), ==, "Unsaved");
  g_assert_true(gtk_widget_get_visible(title));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}


/* ------------------------------------------------- window image actions */

static KpWindow *
make_test_window(AdwApplication *app)
{
  return KP_WINDOW(kp_window_new(app));
}

static GAction *
win_action(GtkWidget *win, const char *name)
{
  GAction *a = g_action_map_lookup_action(G_ACTION_MAP(win), name);
  g_assert_nonnull(a);
  return a;
}

static GtkWidget *find_descendant(GtkWidget *root, GType type, const char *text);

/* Widgets the tests need to read are given CSS names in the app itself, which
 * is also where a theme would hook them. */
static GtkWidget *
find_by_name(GtkWidget *root, const char *name)
{
  for (GtkWidget *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w)) {
    if (!g_strcmp0(gtk_widget_get_name(w), name))
      return w;
    GtkWidget *hit = find_by_name(w, name);
    if (hit)
      return hit;
  }
  return NULL;
}

static void
test_image_actions(void)
{
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.actions",
                                            G_APPLICATION_NON_UNIQUE);
  GError *err = NULL;
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, &err));

  KpWindow *win = make_test_window(app);
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  /* a red block in the top-left corner to follow through the transforms */
  KpImage *img = kp_document_image(doc);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 40, 40 }, kp_color_new(255, 0, 0, 255));

  /* select all covers the canvas */
  g_action_activate(win_action(w, "select-all"), NULL);
  g_assert_true(kp_canvas_has_selection(c));
  g_assert_cmpint(kp_canvas_get_selection(c).w, ==, kp_document_width(doc));

  /* a hand-set selection, then crop: the canvas shrinks and the selection goes */
  kp_canvas_set_selection(c, (KpRect){ 10, 20, 100, 50 });
  g_action_activate(win_action(w, "crop"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 100);
  g_assert_cmpint(kp_document_height(doc), ==, 50);
  g_assert_false(kp_canvas_has_selection(c));

  /* the status bar says what undo will take off - a bare count is no use */
  GtkWidget *hist_w = find_by_name(w, "kp-history");
  g_assert_nonnull(hist_w);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(hist_w)), ==, "Undo Crop To Selection");
  g_assert_cmpstr(gtk_widget_get_tooltip_text(find_by_name(w, "kp-undo")), ==,
                  "Undo Crop To Selection");

  /* undo has to swap the whole image, and the canvas follows the document */
  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 800);
  g_assert_true(kp_canvas_get_image(c) == kp_document_image(doc));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(hist_w)), ==, "Nothing to undo");
  g_assert_true(kp_color_equal(kp_image_get_color(kp_document_image(doc), 10, 20),
                               kp_color_new(255, 0, 0, 255)));

  g_action_activate(win_action(w, "redo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 100);
  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 800);

  /* rotate a quarter turn: dimensions swap, undo puts them back */
  g_action_activate(win_action(w, "rotate"), g_variant_new_int32(90));
  g_assert_cmpint(kp_document_width(doc), ==, 600);
  g_assert_cmpint(kp_document_height(doc), ==, 800);
  g_assert_true(kp_canvas_get_image(c) == kp_document_image(doc));
  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 800);

  /* flip mirrors the block to the right edge */
  g_action_activate(win_action(w, "flip"), g_variant_new_string("h"));
  img = kp_document_image(doc);
  g_assert_true(kp_color_equal(kp_image_get_color(img, kp_document_width(doc) - 5, 5),
                               kp_color_new(255, 0, 0, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 5, 5).a, ==, 0);
  g_action_activate(win_action(w, "undo"), NULL);
  img = kp_document_image(doc);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 5, 5), kp_color_new(255, 0, 0, 255)));

  /* delete-selection punches a hole, undo fills it back in */
  kp_canvas_set_selection(c, (KpRect){ 0, 0, 10, 10 });
  g_action_activate(win_action(w, "delete-selection"), NULL);
  img = kp_document_image(doc);
  g_assert_cmpuint(kp_image_get_color(img, 5, 5).a, ==, 0);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 15, 15), kp_color_new(255, 0, 0, 255)));
  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(kp_document_image(doc), 5, 5),
                               kp_color_new(255, 0, 0, 255)));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Copy hands the clipboard PNG bytes; paste reads them back asynchronously, so
 * the test pumps the main context until the pixels land (or gives up). */
static void
test_clipboard_roundtrip(void)
{
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.clipboard",
                                            G_APPLICATION_NON_UNIQUE);
  GError *err = NULL;
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, &err));

  KpWindow *win = make_test_window(app);
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  /* Presenting an Adwaita header bar warns during the measure pass
   * ("GtkWindowControls reported min width -92") - reproduced with a bare
   * AdwHeaderBar and six buttons, so it is upstream noise, not ours. Warnings
   * are fatal under g_test, so drop them the way the layout test does. */
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  /* the clipboard belongs to a mapped window: without a real frame GDK never
   * owns the selection and the read below would wait forever */
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpImage *img = kp_document_image(doc);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 10, 10 }, kp_color_new(0, 255, 0, 255));

  kp_canvas_set_selection(c, (KpRect){ 0, 0, 10, 10 });
  g_action_activate(win_action(w, "copy"), NULL);

  /* punch a hole where it came from, so a successful paste is unambiguous */
  g_action_activate(win_action(w, "delete-selection"), NULL);
  g_assert_cmpuint(kp_image_get_color(kp_document_image(doc), 5, 5).a, ==, 0);

  /* KolourPaint drops a paste at the top-left of the part of the canvas you
   * are looking at, not always at the corner of the image. Zoom in so the
   * view can scroll, then scroll it. The scrolled window only re-ranges its
   * adjustments when it next allocates, so the value has to be re-applied
   * until it sticks. */
  kp_canvas_set_zoom(c, 2.0);

  /* The canvas's own scrolled window - not the first one in the tree: the
   * font GtkDropDown carries an internal one of its own. */
  GtkWidget *view = gtk_widget_get_ancestor(GTK_WIDGET(c), GTK_TYPE_SCROLLED_WINDOW);
  g_assert_nonnull(view);
  GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(view));
  GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(view));

for (int i = 0; i < 10 && gtk_adjustment_get_value(ha) < 199.0; i++) {
    gtk_adjustment_set_value(ha, 200);
    gtk_adjustment_set_value(va, 200);
    pump(5);
  }
  g_assert_cmpint((int) lround(gtk_adjustment_get_value(ha)), ==, 200);
  g_assert_cmpint((int) lround(gtk_adjustment_get_value(va)), ==, 200);

  g_action_activate(win_action(w, "paste"), NULL);

  /* the paste arrives through the clipboard, i.e. asynchronously - and lands as
   * a floating selection above the canvas rather than in the image */
  wait_for_floating(c);

  g_assert_true(kp_canvas_has_floating(c));

  /* the pasted pixels are the selection straight away, and the tool switches
   * to Select so the outline can actually be dragged */
  g_assert_cmpstr(kp_canvas_get_tool(c)->id, ==, "select");
  g_assert_true(kp_canvas_has_selection(c));
  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 100);
  g_assert_cmpint(sel.y, ==, 100);
  g_assert_cmpint(sel.w, ==, 10);
  g_assert_cmpint(sel.h, ==, 10);

  /* deselecting puts them on the canvas, and that is one undoable step */
  g_action_activate(win_action(w, "deselect"), NULL);
  pump(5);
  g_assert_true(kp_color_equal(kp_image_get_color(kp_document_image(doc), 105, 105),
                               kp_color_new(0, 255, 0, 255)));
  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpuint(kp_image_get_color(kp_document_image(doc), 105, 105).a, ==, 0);
  g_assert_false(kp_canvas_has_selection(c));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}


/* walk the dialog's widget tree - AdwDialog hides the child from the window,
 * but the test still has to reach the dropdown and the Apply button */
static GtkWidget *
find_descendant(GtkWidget *root, GType type, const char *text)
{
  for (GtkWidget *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w)) {
    if (g_type_is_a(G_OBJECT_TYPE(w), type) &&
        (!text || (GTK_IS_BUTTON(w) &&
                   gtk_button_get_child(GTK_BUTTON(w)) &&
                   GTK_IS_LABEL(gtk_button_get_child(GTK_BUTTON(w))) &&
                   !g_strcmp0(gtk_label_get_text(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(w)))), text))))
      return w;
    GtkWidget *hit = find_descendant(w, type, text);
    if (hit)
      return hit;
  }
  return NULL;
}

/* A clipboard image bigger than the canvas used to be sliced at the edge.
 * KolourPaint grows the canvas to fit instead, as its own undoable step. */
/* Dragging a selection used to stamp it into the canvas at every stop, so each
 * drag rubbed a hole in whatever the previous position had been sitting on.
 * KolourPaint lifts the pixels out once and moves them as a floating
 * selection: the canvas underneath is only ever touched where they came from. */
static void
test_drag_twice_leaves_one_hole(void)
{
  AdwApplication *app = g_object_new(adw_application_get_type(),
                                     "application-id", "org.kpaint.TestDragTwice",
                                     "flags", G_APPLICATION_NON_UNIQUE, NULL);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);

  KpColor blue = kp_color_new(0, 0, 255, 255), red = kp_color_new(255, 0, 0, 255);
  KpImage *img = kp_image_new(24, 16);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 24, 16 }, blue);
  kp_image_fill_rect(img, (KpRect){ 2, 2, 4, 4 }, red);
  /* set_image, not adopt: nothing else owns the window's default canvas here,
   * so adopting would strand it. */
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_selection(c, (KpRect){ 2, 2, 4, 4 });

  kp_canvas_press(c, 3, 3, 1);
  kp_canvas_motion(c, 11, 7);
  kp_canvas_release(c, 11, 7);
  g_assert_true(kp_canvas_has_floating(c));
  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 10);
  g_assert_cmpint(sel.y, ==, 6);

  KpImage *image = kp_document_image(doc);
  g_assert_cmpint(kp_image_get_color(image, 2, 2).a, ==, 0);   /* the one hole */
  g_assert_true(kp_color_equal(kp_image_get_color(image, 10, 6), blue));

  kp_canvas_press(c, 11, 7, 1);
  kp_canvas_motion(c, 23, 7);
  kp_canvas_release(c, 23, 7);
  g_assert_true(kp_color_equal(kp_image_get_color(image, 10, 6), blue));
  g_assert_cmpint(kp_image_get_color(image, 2, 2).a, ==, 0);
  g_assert_true(kp_canvas_has_floating(c));

  /* Deselecting is what puts the pixels down, as one undoable step. */
  g_action_activate(win_action(GTK_WIDGET(win), "deselect"), NULL);
  pump(5);
  g_assert_false(kp_canvas_has_floating(c));
  g_assert_true(kp_color_equal(kp_image_get_color(image, 22, 6), red));
  g_assert_true(kp_color_equal(kp_image_get_color(image, 10, 6), blue));
  g_assert_cmpint(kp_image_get_color(image, 2, 2).a, ==, 0);

  g_action_activate(win_action(GTK_WIDGET(win), "undo"), NULL);   /* takes them back off */
  g_assert_true(kp_color_equal(kp_image_get_color(image, 22, 6), blue));
  g_action_activate(win_action(GTK_WIDGET(win), "undo"), NULL);   /* takes the move back */
  g_assert_true(kp_color_equal(kp_image_get_color(image, 2, 2), red));
  g_assert_true(kp_color_equal(kp_image_get_color(image, 5, 5), red));
  g_assert_true(kp_color_equal(kp_image_get_color(image, 10, 6), blue));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Undo with a floating selection has to put it down, not throw it away: the
 * first undo lands the paste, the next one takes it back off the canvas. */
static void
test_paste_undo_lands_it(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.pasteundo",
                                            G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpImage *img = kp_document_image(doc);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 10, 10 }, kp_color_new(255, 0, 0, 255));

  kp_canvas_set_selection(c, (KpRect){ 0, 0, 10, 10 });
  g_action_activate(win_action(w, "copy"), NULL);

  /* scroll away so the paste has somewhere to land that is not the source */
  kp_canvas_set_zoom(c, 2.0);
  /* The canvas's own scrolled window - not the first one in the tree: the
   * font GtkDropDown carries an internal one of its own. */
  GtkWidget *view = gtk_widget_get_ancestor(GTK_WIDGET(c), GTK_TYPE_SCROLLED_WINDOW);
  g_assert_nonnull(view);
  GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(view));
  GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(view));
  for (int i = 0; i < 10 && gtk_adjustment_get_value(ha) < 299.0; i++) {
    gtk_adjustment_set_value(ha, 300);
    gtk_adjustment_set_value(va, 300);
    pump(5);
  }

  g_action_activate(win_action(w, "paste"), NULL);
  wait_for_floating(c);
  g_assert_true(kp_canvas_has_floating(c));
  g_assert_true(kp_color_equal(kp_image_get_color(kp_canvas_peek_floating(c), 5, 5),
                               kp_color_new(255, 0, 0, 255)));

  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, >, 10);                 /* not on top of the source */

  /* the pixels are floating: the canvas under them is still empty */
  g_assert_cmpint(kp_image_get_color(img, sel.x + 5, sel.y + 5).a, ==, 0);

  /* copying a floating selection copies the pixels, not the hole they left */
  g_action_activate(win_action(w, "copy"), NULL);
  g_action_activate(win_action(w, "paste"), NULL);
  wait_for_floating(c);
  KpImage *float2 = kp_canvas_peek_floating(c);
  g_assert_nonnull(float2);
  g_assert_true(kp_color_equal(kp_image_get_color(float2, 5, 5), kp_color_new(255, 0, 0, 255)));

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_false(kp_canvas_has_floating(c));
  g_assert_true(kp_color_equal(kp_image_get_color(img, sel.x + 5, sel.y + 5),
                               kp_color_new(255, 0, 0, 255)));
  g_assert_false(kp_canvas_has_selection(c));

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_image_get_color(img, sel.x + 5, sel.y + 5).a, ==, 0);
  /* the source is untouched by any of this */
  g_assert_true(kp_color_equal(kp_image_get_color(img, 5, 5), kp_color_new(255, 0, 0, 255)));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* The floating pixels are a surface pattern, and a pattern is anchored at its
 * own origin: painting the selection rectangle without moving the pattern drew
 * the dragged block in the top-left corner of the canvas, wherever the cursor
 * was. This looks at the rendered canvas, not at the model. */
static void
argb_pixel(cairo_surface_t *s, int x, int y, int *r, int *g, int *b)
{
  unsigned char *data = cairo_image_surface_get_data(s);
  int stride = cairo_image_surface_get_stride(s);
  const unsigned char *p = data + (size_t)y * stride + (size_t)x * 4;   /* BGRA on little endian */
  *b = p[0]; *g = p[1]; *r = p[2];
}

static void
test_drag_renders_at_the_cursor(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.render",
                                            G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);

  KpColor blue = kp_color_new(0, 0, 255, 255), red = kp_color_new(255, 0, 0, 255);
  KpImage *img = kp_image_new(60, 40);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 60, 40 }, blue);
  kp_image_fill_rect(img, (KpRect){ 40, 20, 10, 10 }, red);   /* away from the corner */
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_selection(c, (KpRect){ 40, 20, 10, 10 });

  /* before the drag: the block is where it was drawn */
  cairo_surface_t *shot = kp_canvas_render(c, 60, 40);
  cairo_surface_flush(shot);
  int r, g, b;
  argb_pixel(shot, 45, 25, &r, &g, &b);
  g_assert_cmpint(r, ==, 255);
  cairo_surface_destroy(shot);

  kp_canvas_press(c, 45, 25, 1);
  kp_canvas_motion(c, 15, 15);
  g_assert_true(kp_canvas_has_floating(c));
  g_assert_true(kp_color_equal(kp_image_get_color(kp_canvas_peek_floating(c), 5, 5), red));

  shot = kp_canvas_render(c, 60, 40);
  cairo_surface_flush(shot);

  argb_pixel(shot, 15, 15, &r, &g, &b);          /* where the block is being dragged to */
  g_assert_cmpint(r, ==, 255);
  g_assert_cmpint(g, ==, 0);
  g_assert_cmpint(b, ==, 0);

  /* and not parked in the corner: (15,2) is beside the NW canvas
   * resize handle, which paints (2,2) white now */
  argb_pixel(shot, 15, 2, &r, &g, &b);
  g_assert_cmpint(r, ==, 0);
  g_assert_cmpint(b, ==, 255);

  argb_pixel(shot, 45, 25, &r, &g, &b);          /* the hole it was dragged out of:
                                                  * checkerboard grey, not blue */
  g_assert_cmpint(b - r, <, 50);

  cairo_surface_destroy(shot);
  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

static GtkWidget *
widget_named(GtkWidget *w, const char *name)
{
  if (g_strcmp0(gtk_widget_get_name(w), name) == 0)
    return w;
  for (GtkWidget *ch = gtk_widget_get_first_child(w); ch; ch = gtk_widget_get_next_sibling(ch)) {
    GtkWidget *found = widget_named(ch, name);
    if (found)
      return found;
  }
  return NULL;
}

/* Blue dashes and the yellow underlay showing through the gaps - the two colors
 * KolourPaint's selection border is made of. */
static void
count_ants(cairo_surface_t *s, int x0, int y0, int x1, int y1, int *blue, int *yellow)
{
  int r, g, b;

  *blue = *yellow = 0;
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++) {
      argb_pixel(s, x, y, &r, &g, &b);
      if (b > 128 && r < 128 && g < 128)
        (*blue)++;
      else if (r > 128 && g > 128 && b < 128)
        (*yellow)++;
    }
}

/* The same, but not counting the pixels the selection's resize handles cover:
 * they are drawn on top of the border, exactly as they are in KolourPaint, and
 * on a small selection they cover most of it. */
static void
count_ants_outside(cairo_surface_t *s, KpRect sel, double zoom, int *blue, int *yellow,
                   int *cyan)
{
  KpRect h[8];
  int n = kp_selection_handles(sel, zoom, h);
  int r, g, b;

  int sw = cairo_image_surface_get_width(s), sh = cairo_image_surface_get_height(s);
  int x0 = MAX((int) floor((sel.x - 2) * zoom), 0);
  int y0 = MAX((int) floor((sel.y - 2) * zoom), 0);
  int x1 = MIN((int) ceil((sel.x + sel.w + 1) * zoom), sw - 1);
  int y1 = MIN((int) ceil((sel.y + sel.h + 1) * zoom), sh - 1);

  /* device pixels, because that is what the border is drawn in: at 400% zoom a
   * single image pixel covers four of them, and sampling the image grid would
   * miss three quarters of what is on the screen */
  *blue = *yellow = *cyan = 0;
  for (int sy = y0; sy <= y1; sy++)
    for (int sx = x0; sx <= x1; sx++) {
      int ix = (int) (sx / zoom), iy = (int) (sy / zoom);
      gboolean handle = FALSE;
      for (int i = 0; i < n; i++)
        if (ix >= h[i].x && iy >= h[i].y && ix < h[i].x + h[i].w && iy < h[i].y + h[i].h)
          handle = TRUE;
      argb_pixel(s, sx, sy, &r, &g, &b);
      if (handle) {
        if (g > 128 && b > 128 && r < 128)
          (*cyan)++;
        continue;
      }
      if (b > 128 && r < 128 && g < 128)
        (*blue)++;
      else if (r > 128 && g > 128 && b < 128)
        (*yellow)++;
    }
}

/* The rubber band used to be a hairline in the primary color - black by default,
 * over a canvas that can be any color at all, which is to say invisible. The
 * finished selection's border was two passes, but only one of them ever reached
 * the screen: the second stroked a path cairo had already consumed. KolourPaint
 * drags the band out in the selection's own border (kpPixmapFX::drawStippleRect:
 * blue dashes over a yellow underlay) and says its size in the status bar while
 * it moves. */
static void
test_rubber_band_is_visible(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.band",
                                            G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);

  KpImage *img = kp_image_new(80, 60);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 80, 60 }, kp_color_new(40, 40, 40, 255));
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_tool(c, kp_tool_find("select"));

  kp_canvas_press(c, 10, 10, 1);
  kp_canvas_motion(c, 40, 30);
  g_assert_false(kp_canvas_has_selection(c));      /* still in the making */

  int blue, yellow, r, g, b;

  cairo_surface_t *shot = kp_canvas_render(c, 80, 60);
  cairo_surface_flush(shot);
  count_ants(shot, 8, 8, 42, 32, &blue, &yellow);

  argb_pixel(shot, 25, 20, &r, &g, &b);            /* inside the band: untouched */
  g_assert_cmpint(r, ==, 40);
  g_assert_cmpint(g, ==, 40);
  g_assert_cmpint(b, ==, 40);
  cairo_surface_destroy(shot);

  /* A 31 x 21 band has a ~100 pixel border: half blue dashes, half the yellow
   * underlay showing through the gaps. */
  g_assert_cmpint(blue, >, 20);
  g_assert_cmpint(yellow, >, 20);

  /* And the status bar says how big the band is while it is still moving -
   * KolourPaint's setStatusBarShapeSize. */
  GtkWidget *size = widget_named(GTK_WIDGET(win), "kp-size");
  g_assert_nonnull(size);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(size)), ==, "80 × 60, selection 31 × 21");

  /* Letting go makes it the selection, and the border does not move: band and
   * selection are drawn by the same code, which is the whole point. */
  kp_canvas_release(c, 40, 30);
  g_assert_true(kp_canvas_has_selection(c));
  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 10);
  g_assert_cmpint(sel.w, ==, 31);
  g_assert_cmpint(sel.h, ==, 21);

  shot = kp_canvas_render(c, 80, 60);
  cairo_surface_flush(shot);
  int cyan;
  count_ants_outside(shot, sel, 1.0, &blue, &yellow, &cyan);
  cairo_surface_destroy(shot);

  /* The border is still blue over yellow, and the eight grab squares are on
   * top of it - cyan with a black outline, kpView's handles. They cover a good
   * part of a 31 x 21 selection's border, which is what they do in
   * KolourPaint too; what is left between them has to be enough to see. */
  g_assert_cmpint(blue, >, 15);
  g_assert_cmpint(yellow, >, 15);
  g_assert_cmpint(cyan, >, 30);

  /* Zoomed in, the border stays one device pixel of alternating dashes rather
   * than turning into a blue bar: the ants are sized in screen pixels, and the
   * half-pixel offset that keeps them on the selection's own edge is scaled by
   * the zoom too. */
  kp_canvas_set_zoom(c, 4.0);
  shot = kp_canvas_render(c, 320, 240);
  cairo_surface_flush(shot);
  count_ants_outside(shot, sel, 4.0, &blue, &yellow, &cyan);
  cairo_surface_destroy(shot);
  g_assert_cmpint(blue, >, 100);
  g_assert_cmpint(yellow, >, 100);
  g_assert_cmpint(cyan, >, 100);

  /* And at a fractional zoom - what "Fit" lands on - the pair still reaches
   * the screen instead of being antialiased into a grey smear. */
  kp_canvas_set_zoom(c, 0.67);
  shot = kp_canvas_render(c, 54, 41);
  cairo_surface_flush(shot);
  count_ants_outside(shot, sel, 0.67, &blue, &yellow, &cyan);
  cairo_surface_destroy(shot);
  g_assert_cmpint(blue, >, 10);
  g_assert_cmpint(yellow, >, 10);
  g_assert_cmpint(cyan, >, 5);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

static void
test_paste_grows_canvas(void)
{
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.grow",
                                            G_APPLICATION_NON_UNIQUE);
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));

  KpWindow *win = make_test_window(app);
  KpCanvas *c = kp_window_get_canvas(win);
  GtkWidget *w = GTK_WIDGET(win);
  gtk_window_present(GTK_WINDOW(win));
  pump(100);

  KpImage *img = kp_document_image(kp_window_get_document(win));
  kp_image_fill_rect(img, (KpRect){ 0, 0, 10, 10 }, kp_color_new(0, 0, 255, 255));

  kp_canvas_set_selection(c, (KpRect){ 0, 0, 10, 10 });
  g_action_activate(win_action(w, "copy"), NULL);

  /* shrink the canvas under the copy */
  kp_canvas_set_selection(c, (KpRect){ 0, 0, 5, 5 });
  g_action_activate(win_action(w, "crop"), NULL);
  g_assert_cmpint(kp_document_width(kp_window_get_document(win)), ==, 5);

  g_action_activate(win_action(w, "paste"), NULL);
  wait_for_floating(c);

  KpDocument *doc = kp_window_get_document(win);
  g_assert_cmpint(kp_document_width(doc), ==, 10);
  g_assert_cmpint(kp_document_height(doc), ==, 10);
  g_assert_true(kp_canvas_has_floating(c));
  g_assert_cmpint(kp_image_get_color(kp_canvas_peek_floating(c), 5, 5).a, >, 0);

  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.w, ==, 10);
  g_assert_cmpint(sel.h, ==, 10);

  /* deselecting is what puts the paste on the grown canvas */
  g_action_activate(win_action(w, "deselect"), NULL);
  pump(5);
  g_assert_true(kp_color_equal(kp_image_get_color(kp_document_image(doc), 9, 9),
                               kp_color_new(0, 0, 255, 255)));

  /* undo takes the paste off, then the canvas growth, then the crop */
  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpuint(kp_image_get_color(kp_document_image(doc), 9, 9).a, ==, 0);
  g_assert_cmpint(kp_document_width(doc), ==, 10);   /* still grown */

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 5);
  g_assert_true(kp_color_equal(kp_image_get_color(kp_document_image(doc), 4, 4),
                               kp_color_new(0, 0, 255, 255)));

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 800);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

static void
test_effects(void)
{
  /* header bars measure negative during the first pass (upstream noise, see
   * test_clipboard_roundtrip); criticals stay fatal */
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.effects",
                                            G_APPLICATION_NON_UNIQUE);
  GError *err = NULL;
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, &err));

  KpWindow *win = make_test_window(app);
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);
  KpImage *img = kp_document_image(doc);

  kp_image_fill_rect(img, (KpRect){ 0, 0, 40, 40 }, kp_color_new(255, 0, 0, 255));

  g_action_activate(win_action(w, "invert"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(0, 255, 255, 255)));
  /* inverting nothing is still nothing: the alpha survives */
  g_assert_cmpuint(kp_image_get_color(img, 100, 100).a, ==, 0);

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(255, 0, 0, 255)));

  g_action_activate(win_action(w, "grayscale"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(76, 76, 76, 255)));
  g_action_activate(win_action(w, "undo"), NULL);

  /* with a selection the effect is scoped to it, like KolourPaint's menu */
  kp_canvas_set_selection(c, (KpRect){ 0, 0, 10, 10 });
  g_action_activate(win_action(w, "invert"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(0, 255, 255, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 20, 20), kp_color_new(255, 0, 0, 255)));
  g_action_activate(win_action(w, "undo"), NULL);
  kp_canvas_set_selection(c, kp_rect_empty());

  /* Clear paints the background colour */
  kp_canvas_get_context(c)->secondary = kp_color_new(0, 255, 0, 255);
  g_action_activate(win_action(w, "clear"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(0, 255, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 500, 500), kp_color_new(0, 255, 0, 255)));

  /* Auto Crop trims the background away */
  kp_image_fill_rect(img, (KpRect){ 30, 40, 20, 10 }, kp_color_new(255, 0, 0, 255));
  g_action_activate(win_action(w, "auto-crop"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 20);
  g_assert_cmpint(kp_document_height(doc), ==, 10);
  g_assert_true(kp_color_equal(kp_image_get_color(kp_document_image(doc), 0, 0),
                               kp_color_new(255, 0, 0, 255)));

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 800);

  gtk_window_destroy(GTK_WINDOW(win));
  pump(5);
  g_object_unref(app);
}

static void
test_effects_dialog(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.fxdialog",
                                            G_APPLICATION_NON_UNIQUE);
  GError *err = NULL;
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, &err));

  KpWindow *win = make_test_window(app);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);
  KpImage *img = kp_document_image(doc);

  kp_image_fill_rect(img, (KpRect){ 0, 0, 40, 40 }, kp_color_new(255, 0, 0, 255));

  g_action_activate(win_action(w, "more-effects"), NULL);
  AdwDialog *dialog = kp_window_get_effects_dialog(win);
  g_assert_nonnull(dialog);

  GtkWidget *dropdown = find_descendant(GTK_WIDGET(dialog), GTK_TYPE_DROP_DOWN, NULL);
  g_assert_nonnull(dropdown);

  /* "Invert" is index 5; the preview lands on the canvas without a command */
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dropdown), 5);
  pump(5);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(0, 255, 255, 255)));

  /* closing without applying puts the pixels back */
  adw_dialog_close(dialog);
  for (int i = 0; i < 300 && kp_window_get_effects_dialog(win); i++)
    pump(1);
  g_assert_null(kp_window_get_effects_dialog(win));

  /* Apply commits one undo step */
  g_action_activate(win_action(w, "more-effects"), NULL);
  dialog = kp_window_get_effects_dialog(win);
  g_assert_nonnull(dialog);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(find_descendant(GTK_WIDGET(dialog), GTK_TYPE_DROP_DOWN, NULL)), 5);

  GtkWidget *apply = find_descendant(GTK_WIDGET(dialog), GTK_TYPE_BUTTON, "Apply");
  g_assert_nonnull(apply);
  g_signal_emit_by_name(apply, "clicked");   /* what a real click ends up doing */

  for (int i = 0; i < 300 && kp_window_get_effects_dialog(win); i++)
    pump(1);
  g_assert_null(kp_window_get_effects_dialog(win));

  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(0, 255, 255, 255)));

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(255, 0, 0, 255)));

  gtk_window_destroy(GTK_WINDOW(win));
  pump(5);
  g_object_unref(app);
}


/* The polygon is the one tool that spans several clicks and needs the
 * keyboard, so it exercises key() and cancel() as well. */
static void
test_polygon_tool(void)
{
  KpImage *img = kp_image_new(200, 150);
  KpCanvas *c = make_canvas(img, "polygon");
  kp_canvas_get_context(c)->fill_shapes = TRUE;

  kp_canvas_press(c, 20, 20, 1);   kp_canvas_release(c, 20, 20);
  kp_canvas_press(c, 120, 20, 1);  kp_canvas_release(c, 120, 20);
  kp_canvas_press(c, 70, 100, 1);  kp_canvas_release(c, 70, 100);

  /* vertices are only a rubber band until the shape is closed */
  g_assert_cmpuint(kp_image_get_color(img, 70, 40).a, ==, 0);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 0);

  g_assert_true(kp_canvas_key(c, GDK_KEY_Return, NULL));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 70, 40), kp_color_new(255, 0, 0, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 5, 140).a, ==, 0);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 1);

  kp_history_undo(hist, &img);
  g_assert_cmpuint(kp_image_get_color(img, 70, 40).a, ==, 0);
  kp_history_redo(hist, &img);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 70, 40), kp_color_new(255, 0, 0, 255)));

  /* Escape drops the shape; a key with nothing in progress is not consumed */
  kp_canvas_press(c, 10, 10, 1);  kp_canvas_release(c, 10, 10);
  kp_canvas_press(c, 60, 10, 1);  kp_canvas_release(c, 60, 10);
  g_assert_true(kp_canvas_key(c, GDK_KEY_Escape, NULL));
  g_assert_false(kp_canvas_key(c, GDK_KEY_Return, NULL));

  /* Backspace removes the last vertex: the quad becomes a triangle */
  kp_canvas_press(c, 150, 10, 1);  kp_canvas_release(c, 150, 10);
  kp_canvas_press(c, 190, 10, 1);  kp_canvas_release(c, 190, 10);
  kp_canvas_press(c, 170, 60, 1);  kp_canvas_release(c, 170, 60);
  kp_canvas_press(c, 150, 60, 1);  kp_canvas_release(c, 150, 60);
  g_assert_true(kp_canvas_key(c, GDK_KEY_BackSpace, NULL));
  g_assert_true(kp_canvas_key(c, GDK_KEY_Return, NULL));

  g_assert_true(kp_color_equal(kp_image_get_color(img, 170, 30), kp_color_new(255, 0, 0, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 153, 55).a, ==, 0);   /* only the 4th vertex would cover this */

  /* changing tools throws the half-finished shape away */
  kp_canvas_press(c, 20, 120, 1);  kp_canvas_release(c, 20, 120);
  kp_canvas_press(c, 60, 120, 1);  kp_canvas_release(c, 60, 120);
  kp_canvas_set_tool(c, kp_tool_find("pen"));
  g_assert_false(kp_canvas_key(c, GDK_KEY_Return, NULL));
  g_assert_cmpuint(kp_image_get_color(img, 40, 120).a, ==, 0);

  g_object_unref(c);
  kp_image_free(img);
}


/* KolourPaint finishes a polygon with a click of the other mouse button,
 * not only with Return or an exact hit on the first vertex - the two ways
 * that used to be the only ones here, so a right-click just dropped
 * another vertex and the shape could never be closed by mouse. */
static void
test_polygon_finish_other_button(void)
{
  KpImage *img = kp_image_new(200, 150);
  KpCanvas *c = make_canvas(img, "polygon");
  kp_canvas_get_context(c)->fill_shapes = TRUE;

  kp_canvas_press(c, 20, 20, 1);   kp_canvas_release(c, 20, 20);
  kp_canvas_press(c, 120, 20, 1);  kp_canvas_release(c, 120, 20);
  kp_canvas_press(c, 70, 100, 1);  kp_canvas_release(c, 70, 100);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 0);

  /* right-click anywhere finishes it, as a line with the secondary color
   * would start a new shape - here it must not add a vertex */
  kp_canvas_press(c, 70, 100, 3);  kp_canvas_release(c, 70, 100);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 1);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 70, 40), kp_color_new(255, 0, 0, 255)));
  g_assert_false(kp_canvas_key(c, GDK_KEY_Return, NULL));   /* nothing left open */

  /* and clicking back on the first vertex still closes it */
  kp_canvas_press(c, 20, 120, 1);  kp_canvas_release(c, 20, 120);
  kp_canvas_press(c, 80, 120, 1);  kp_canvas_release(c, 80, 120);
  kp_canvas_press(c, 50, 140, 1);  kp_canvas_release(c, 50, 140);
  kp_canvas_press(c, 20, 120, 1);  kp_canvas_release(c, 20, 120);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 2);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 50, 126), kp_color_new(255, 0, 0, 255)));

  g_object_unref(c);
  kp_image_free(img);
}

/* Shift squeezes a rectangle/ellipse to a square/circle anchored at the
 * drag start (kpToolRectangularBase::applyModifiers), Ctrl centres it on
 * the start, and Shift clamps a line to 0/45/90 degrees
 * (kpToolPolygonalBase::applyModifiers) - in the preview and, because the
 * same helpers run at mouse-up, in the pixels that land. */
static void
test_shift_constraints(void)
{
  /* rectangle: a wide drag becomes a square on the smaller side */
  KpImage *img = kp_image_new(200, 150);
  KpCanvas *c = make_canvas(img, "rect");
  kp_canvas_get_context(c)->fill_shapes = TRUE;
  kp_canvas_set_modifiers(c, TRUE, FALSE);
  kp_canvas_press(c, 20, 20, 1);
  kp_canvas_motion(c, 100, 60);
  kp_canvas_release(c, 100, 60);
  kp_canvas_set_modifiers(c, FALSE, FALSE);
  g_assert_cmpuint(kp_image_get_color(img, 50, 50).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 80, 40).a, ==, 0);   /* past the square */
  g_assert_cmpuint(kp_image_get_color(img, 30, 65).a, ==, 0);
  g_object_unref(c);
  kp_image_free(img);

  /* ellipse: same square bounding box, centred on the corner it grew to */
  img = kp_image_new(200, 150);
  c = make_canvas(img, "ellipse");
  kp_canvas_get_context(c)->fill_shapes = TRUE;
  kp_canvas_set_modifiers(c, TRUE, FALSE);
  kp_canvas_press(c, 20, 90, 1);
  kp_canvas_motion(c, 100, 120);
  kp_canvas_release(c, 100, 120);
  kp_canvas_set_modifiers(c, FALSE, FALSE);
  g_assert_cmpuint(kp_image_get_color(img, 35, 105).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 90, 105).a, ==, 0);
  g_object_unref(c);
  kp_image_free(img);

  /* Ctrl: centred on the start point, so a (50,50)->(80,70) drag covers
   * (20,30)-(80,70) instead of (50,50)-(80,70) */
  img = kp_image_new(200, 150);
  c = make_canvas(img, "rect");
  kp_canvas_get_context(c)->fill_shapes = TRUE;
  kp_canvas_set_modifiers(c, FALSE, TRUE);
  kp_canvas_press(c, 50, 50, 1);
  kp_canvas_motion(c, 80, 70);
  kp_canvas_release(c, 80, 70);
  kp_canvas_set_modifiers(c, FALSE, FALSE);
  g_assert_cmpuint(kp_image_get_color(img, 25, 35).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 85, 50).a, ==, 0);
  g_object_unref(c);
  kp_image_free(img);

  /* line: Shift snaps (10,10)->(100,60) to 45 degrees at the same
   * distance, ending at (83,83), and a shallow drag snaps horizontal */
  img = kp_image_new(200, 150);
  c = make_canvas(img, "line");
  kp_canvas_set_modifiers(c, TRUE, FALSE);
  kp_canvas_press(c, 10, 10, 1);
  kp_canvas_motion(c, 100, 60);
  kp_canvas_release(c, 100, 60);
  g_assert_cmpuint(kp_image_get_color(img, 70, 70).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 90, 54).a, ==, 0);   /* the unclamped line */
  kp_canvas_press(c, 10, 120, 1);
  kp_canvas_motion(c, 100, 135);
  kp_canvas_release(c, 100, 135);
  kp_canvas_set_modifiers(c, FALSE, FALSE);
  g_assert_cmpuint(kp_image_get_color(img, 90, 120).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 90, 135).a, ==, 0);
  g_object_unref(c);
  kp_image_free(img);

  /* polygon segment: Shift clamps the first segment to 45 degrees, so
   * (20,20)->(100,60) lands on (83,83); (60,50) is inside that triangle
   * and outside the unclamped one. Right-click then finishes it. */
  img = kp_image_new(200, 150);
  c = make_canvas(img, "polygon");
  kp_canvas_get_context(c)->fill_shapes = TRUE;
  kp_canvas_set_modifiers(c, TRUE, FALSE);
  kp_canvas_press(c, 20, 20, 1);   kp_canvas_release(c, 20, 20);
  kp_canvas_press(c, 100, 60, 1);  kp_canvas_release(c, 100, 60);
  kp_canvas_set_modifiers(c, FALSE, FALSE);
  kp_canvas_press(c, 110, 20, 1);  kp_canvas_release(c, 110, 20);
  kp_canvas_press(c, 110, 20, 3);  kp_canvas_release(c, 110, 20);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 1);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 60, 50), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 71, 41), kp_color_new(255, 0, 0, 255)));
  g_object_unref(c);
  kp_image_free(img);
}

/* The rubber band is the figure: solid, at the brush width, in the color
 * and fill the commit will use (rendered, not just modelled). The old
 * preview was a dashed 1px line at 85% opacity, and for a line it joined
 * the normalized rect's corners - the wrong diagonal on an up-drag. */
static void
test_shape_preview_matches_commit(void)
{
  KpImage *img = kp_image_new(200, 150);
  KpCanvas *c = make_canvas(img, "rect");
  kp_canvas_get_context(c)->fill_shapes = FALSE;

  kp_canvas_press(c, 20, 20, 1);
  kp_canvas_motion(c, 100, 80);

  cairo_surface_t *shot = kp_canvas_render(c, 200, 150);
  cairo_surface_flush(shot);
  int r, g, b;
  argb_pixel(shot, 60, 21, &r, &g, &b);          /* on the top edge, width 3 */
  g_assert_cmpint(r, ==, 255);
  g_assert_cmpint(g, ==, 0);
  g_assert_cmpint(b, ==, 0);
  argb_pixel(shot, 60, 50, &r, &g, &b);          /* interior: checkerboard, untouched */
  g_assert_cmpint(r, ==, g);
  g_assert_cmpint(g, ==, b);
  cairo_surface_destroy(shot);

  kp_canvas_release(c, 100, 80);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 60, 21), kp_color_new(255, 0, 0, 255)));

  /* filled: the preview interior is already solid primary, not an
   * 85%-opacity wash over the checkerboard */
  kp_canvas_get_context(c)->fill_shapes = TRUE;
  kp_canvas_press(c, 120, 20, 1);
  kp_canvas_motion(c, 170, 70);
  shot = kp_canvas_render(c, 200, 150);
  cairo_surface_flush(shot);
  argb_pixel(shot, 145, 45, &r, &g, &b);
  g_assert_cmpint(r, ==, 255);
  g_assert_cmpint(g, ==, 0);
  g_assert_cmpint(b, ==, 0);
  cairo_surface_destroy(shot);
  kp_canvas_release(c, 170, 70);

  /* line up-and-to-the-right: the preview follows (10,130)->(60,90), not
   * the rect's (10,90)->(60,130) diagonal */
  kp_canvas_set_tool(c, kp_tool_find("line"));
  kp_canvas_press(c, 10, 130, 1);
  kp_canvas_motion(c, 60, 90);
  shot = kp_canvas_render(c, 200, 150);
  cairo_surface_flush(shot);
  argb_pixel(shot, 35, 110, &r, &g, &b);
  g_assert_cmpint(r, ==, 255);
  g_assert_cmpint(g, ==, 0);
  argb_pixel(shot, 10, 90, &r, &g, &b);          /* the wrong diagonal's corner */
  g_assert_cmpint(r, ==, g);
  cairo_surface_destroy(shot);
  kp_canvas_release(c, 60, 90);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 35, 110), kp_color_new(255, 0, 0, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 10, 90).a, ==, 0);

  g_object_unref(c);
  kp_image_free(img);
}

/* The curve tool (kpToolCurve): drag the start and end, drag two control
 * points, and the fourth point landing finishes it; the other mouse
 * button finishes early. The cubic's midpoint here is fixed by the
 * Bezier weights: (20,120),(100,120) with controls (60,130),(80,90)
 * passes through (67.5, 112.5) at t = 0.5. */
static void
test_curve_tool(void)
{
  KpImage *img = kp_image_new(200, 150);
  KpCanvas *c = make_canvas(img, "curve");

  kp_canvas_press(c, 20, 120, 1);
  kp_canvas_motion(c, 100, 120);

  /* still the initial line: the preview is the straight segment */
  cairo_surface_t *shot = kp_canvas_render(c, 200, 150);
  cairo_surface_flush(shot);
  int r, g, b;
  argb_pixel(shot, 60, 120, &r, &g, &b);
  g_assert_cmpint(r, ==, 255);
  g_assert_cmpint(g, ==, 0);
  cairo_surface_destroy(shot);

  kp_canvas_release(c, 100, 120);
  kp_canvas_press(c, 60, 130, 1);  kp_canvas_release(c, 60, 130);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 0);   /* still only a rubber band */

  kp_canvas_press(c, 80, 90, 1);
  kp_canvas_motion(c, 80, 90);
  kp_canvas_release(c, 80, 90);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 1);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 67, 112), kp_color_new(255, 0, 0, 255)));

  kp_history_undo(hist, &img);
  g_assert_cmpuint(kp_image_get_color(img, 67, 112).a, ==, 0);
  kp_history_redo(hist, &img);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 67, 112), kp_color_new(255, 0, 0, 255)));

  g_object_unref(c);
  kp_image_free(img);

  /* other-button click finishes early with the straight line */
  img = kp_image_new(200, 150);
  c = make_canvas(img, "curve");
  kp_canvas_press(c, 20, 20, 1);
  kp_canvas_motion(c, 100, 20);
  kp_canvas_release(c, 100, 20);
  kp_canvas_press(c, 60, 60, 3);
  kp_canvas_release(c, 60, 60);
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 1);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 60, 20), kp_color_new(255, 0, 0, 255)));

  /* Escape throws a curve away */
  kp_canvas_press(c, 20, 100, 1);
  kp_canvas_motion(c, 100, 100);
  kp_canvas_release(c, 100, 100);
  g_assert_true(kp_canvas_key(c, GDK_KEY_Escape, NULL));
  g_assert_cmpuint(kp_history_undo_depth(hist), ==, 1);
  g_assert_cmpuint(kp_image_get_color(img, 60, 100).a, ==, 0);

  g_object_unref(c);
  kp_image_free(img);
}

/* Flip, rotate and invert act on the selection when there is one
 * (kpTransformFlip/RotateCommand). Flip and rotate transform the
 * selection's own pixmap, held floating above an untouched surround:
 * the image under the new rect keeps its pixels until the selection
 * lands, and dragging the transformed selection away leaves the
 * surround standing. (Baking the result into the image deleted the
 * old rect and acquired the surrounding pixels inside the new one.) */
static void
test_selection_transforms(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.selxform", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  KpImage *img = kp_image_new(100, 80);
  kp_image_clear(img, kp_color_new(255, 255, 255, 255));   /* the surround */
  kp_image_fill_rect(img, (KpRect){ 10, 10, 20, 20 }, kp_color_new(255, 0, 0, 255));
  kp_image_fill_rect(img, (KpRect){ 30, 10, 20, 20 }, kp_color_new(0, 0, 255, 255));
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 40, 20 });

  /* flip: the pixmap floats flipped over the hole, surround intact */
  g_action_activate(win_action(w, "flip"), g_variant_new_string("h"));
  g_assert_true(kp_canvas_has_floating(c));
  KpImage *float_px = kp_canvas_peek_floating(c);
  g_assert_true(kp_color_equal(kp_image_get_color(float_px, 5, 5), kp_color_new(0, 0, 255, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(float_px, 35, 5), kp_color_new(255, 0, 0, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 15, 15).a, ==, 0);   /* the hole */
  g_assert_true(kp_color_equal(kp_image_get_color(img, 5, 15), kp_color_new(255, 255, 255, 255)));
  g_assert_cmpuint(kp_document_width(doc), ==, 100);

  /* transforming the floating pixmap again replaces it in place, hole
   * and all: invert the flipped pixmap, then flip it back */
  g_action_activate(win_action(w, "invert"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(float_px, 5, 5), kp_color_new(255, 255, 0, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 15, 15).a, ==, 0);   /* hole still just a hole */
  g_action_activate(win_action(w, "flip"), g_variant_new_string("h"));
  float_px = kp_canvas_peek_floating(c);   /* the old pixmap was replaced */
  g_assert_true(kp_color_equal(kp_image_get_color(float_px, 5, 5), kp_color_new(0, 255, 255, 255)));

  /* landing it puts the transformed pixmap where the hole is */
  g_action_activate(win_action(w, "deselect"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 15, 15), kp_color_new(0, 255, 255, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 45, 15), kp_color_new(255, 255, 0, 255)));

  /* undo: unland, then unflip */
  g_action_activate(win_action(w, "undo"), NULL);
  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 15, 15), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 5, 15), kp_color_new(255, 255, 255, 255)));

  /* rotate 90 CW about the centre: (10,10,40,20) -> (20,0,20,40), red
   * half on top in the pixmap; the image under the new rect is still
   * the untouched surround until the selection lands */
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 40, 20 });
  g_action_activate(win_action(w, "rotate"), g_variant_new_int32(90));
  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 20);
  g_assert_cmpint(sel.y, ==, 0);
  g_assert_cmpint(sel.w, ==, 20);
  g_assert_cmpint(sel.h, ==, 40);
  g_assert_true(kp_canvas_has_floating(c));
  float_px = kp_canvas_peek_floating(c);
  g_assert_true(kp_color_equal(kp_image_get_color(float_px, 5, 5), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(float_px, 5, 35), kp_color_new(0, 0, 255, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 30, 5), kp_color_new(255, 255, 255, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 12, 12).a, ==, 0);   /* old corner: the hole */

  /* dragging the rotated selection away leaves the surround standing -
   * it was never part of the pixmap */
  kp_canvas_press(c, 30, 12, 1);
  kp_canvas_motion(c, 90, 12);
  kp_canvas_release(c, 90, 12);
  g_assert_cmpint(kp_canvas_get_selection(c).x, ==, 80);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 30, 5), kp_color_new(255, 255, 255, 255)));

  g_action_activate(win_action(w, "deselect"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 85, 5), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 30, 5), kp_color_new(255, 255, 255, 255)));

  g_action_activate(win_action(w, "undo"), NULL);   /* unland */
  g_action_activate(win_action(w, "undo"), NULL);   /* unrotate */
  g_assert_true(kp_color_equal(kp_image_get_color(img, 15, 15), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 45, 15), kp_color_new(0, 0, 255, 255)));

  /* invert inside the selection only */
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 40, 20 });
  g_action_activate(win_action(w, "invert"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 15, 15), kp_color_new(0, 255, 255, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 5, 15), kp_color_new(255, 255, 255, 255)));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Skew acts on the selection through its dialog: -45 degrees in the
 * dialog is +45 for kpPixmapFX, so the bottom row shifts a full
 * selection-height to the right, about the selection's centre. */
static void
test_selection_skew(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.selskew", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  KpImage *img = kp_image_new(100, 80);
  kp_image_clear(img, kp_color_new(255, 255, 255, 255));   /* the surround */
  kp_image_fill_rect(img, (KpRect){ 10, 10, 20, 20 }, kp_color_new(255, 0, 0, 255));
  kp_image_fill_rect(img, (KpRect){ 30, 10, 20, 20 }, kp_color_new(0, 0, 255, 255));
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 40, 20 });

  g_action_activate(win_action(w, "skew"), NULL);
  pump(50);
  GtkWidget *h_spin = widget_named(w, "kp-skew-h");
  GtkWidget *apply = widget_named(w, "kp-skew-apply");
  g_assert_nonnull(h_spin);
  g_assert_nonnull(apply);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(h_spin), -45);
  g_signal_emit_by_name(apply, "clicked");
  pump(50);

  /* 40x20 sheared by tan(45)=1 is 60x20, centred on (30,20): (0,10).
   * The skewed pixmap floats there; the image under it - surround and
   * hole alike - is untouched until it lands. In particular the
   * pixmap's transparent top-right corner does not acquire the white
   * surround, and that surround is not deleted either. */
  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 0);
  g_assert_cmpint(sel.y, ==, 10);
  g_assert_cmpint(sel.w, ==, 60);
  g_assert_cmpint(sel.h, ==, 20);
  g_assert_true(kp_canvas_has_floating(c));
  KpImage *float_px = kp_canvas_peek_floating(c);
  g_assert_true(kp_color_equal(kp_image_get_color(float_px, 0, 0), kp_color_new(255, 0, 0, 255)));
  g_assert_cmpuint(kp_image_get_color(float_px, 59, 0).a, ==, 0);   /* transparent corner */
  g_assert_true(kp_color_equal(kp_image_get_color(img, 59, 10), kp_color_new(255, 255, 255, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 49, 10).a, ==, 0);   /* old top-right: the hole */
  g_assert_cmpuint(kp_document_width(doc), ==, 100);

  /* landing composites the pixmap over the surround, corners included */
  g_action_activate(win_action(w, "deselect"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 10), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 59, 10), kp_color_new(255, 255, 255, 255)));

  g_action_activate(win_action(w, "undo"), NULL);   /* unland */
  g_action_activate(win_action(w, "undo"), NULL);   /* unskew */
  g_assert_true(kp_color_equal(kp_image_get_color(img, 15, 15), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 45, 15), kp_color_new(0, 0, 255, 255)));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Find a widget by the text of a label inside it and climb to the
 * clickable ancestor (a menu item or a button). */
static GtkWidget *
find_by_label(GtkWidget *root, const char *text)
{
  if (GTK_IS_LABEL(root) && g_strcmp0(gtk_label_get_text(GTK_LABEL(root)), text) == 0)
    return root;
  for (GtkWidget *ch = gtk_widget_get_first_child(root); ch; ch = gtk_widget_get_next_sibling(ch)) {
    GtkWidget *hit = find_by_label(ch, text);
    if (hit)
      return hit;
  }
  return NULL;
}

static GtkWidget *
clickable_for_label(GtkWidget *root, const char *text)
{
  GtkWidget *label = find_by_label(root, text);
  if (!label)
    return NULL;
  for (GtkWidget *w = label; w; w = gtk_widget_get_parent(w)) {
    if (GTK_IS_ACTIONABLE(w))
      return w;
  }
  return label;
}

static void
click_widget(GtkWidget *w)
{
  if (GTK_IS_BUTTON(w))
    g_signal_emit_by_name(w, "clicked");
  else
    gtk_widget_activate(w);
}

/* The Rotate entries in the menus used to be detailed actions
 * (win.rotate::90) whose string target GLib rejected against the
 * action's int32 parameter, so the items came up insensitive and dead.
 * Activating the action with a typed int32 in a test never showed that;
 * clicking the real menu item does. */
static void
test_rotate_menu_click(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.rotatemenu", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  KpImage *img = kp_image_new(40, 30);
  kp_image_set_color(img, 0, 0, kp_color_new(255, 0, 0, 255));
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);

  /* the header-bar menu button is the one with the open-menu icon */
  GtkWidget *menu_button = NULL;
  /* (submenu items may already be in the tree, hidden, so only the
   * click below proves anything) */

  /* find every GtkMenuButton and pick the open-menu one */
  GPtrArray *buttons = g_ptr_array_new();
  GtkWidget *stack[64];
  int sp = 0;
  stack[sp++] = w;
  while (sp > 0) {
    GtkWidget *cur = stack[--sp];
    if (GTK_IS_MENU_BUTTON(cur))
      g_ptr_array_add(buttons, cur);
    for (GtkWidget *ch = gtk_widget_get_first_child(cur); ch && sp < 64; ch = gtk_widget_get_next_sibling(ch))
      stack[sp++] = ch;
  }
  for (guint i = 0; i < buttons->len; i++) {
    GtkWidget *b = g_ptr_array_index(buttons, i);
    if (g_strcmp0(gtk_menu_button_get_icon_name(GTK_MENU_BUTTON(b)), "open-menu-symbolic") == 0)
      menu_button = b;
  }
  g_ptr_array_free(buttons, TRUE);
  g_assert_nonnull(menu_button);

  gtk_menu_button_popup(GTK_MENU_BUTTON(menu_button));
  pump(50);

  GtkWidget *item = clickable_for_label(w, "Rotate 90°");
  g_assert_nonnull(item);
  /* the reported bug: the item came up insensitive and dead */
  g_assert_true(gtk_widget_get_sensitive(item));
  click_widget(item);
  pump(50);

  g_assert_cmpint(kp_document_width(doc), ==, 30);
  g_assert_cmpint(kp_document_height(doc), ==, 40);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Rotate... rotates by an arbitrary angle (kpTransformRotateDialog):
 * direction plus preset or custom degrees, whole image here and undoable. */
static void
test_rotate_dialog(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.rotatedialog", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  KpImage *img = kp_image_new(40, 30);
  kp_image_clear(img, kp_color_new(255, 0, 0, 255));
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);

  /* custom 45 degrees clockwise: 40x30 -> 49x49 ((40+30)/sqrt(2)) */
  g_action_activate(win_action(w, "rotate-dialog"), NULL);
  pump(50);
  GtkWidget *custom = widget_named(w, "kp-rotate-custom");
  GtkWidget *spin = widget_named(w, "kp-rotate-angle");
  GtkWidget *apply = widget_named(w, "kp-rotate-apply");
  g_assert_nonnull(custom);
  g_assert_nonnull(spin);
  g_assert_nonnull(apply);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(custom), TRUE);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), 45);
  g_signal_emit_by_name(apply, "clicked");
  pump(50);

  g_assert_cmpint(kp_document_width(doc), ==, 49);
  g_assert_cmpint(kp_document_height(doc), ==, 49);
  img = kp_document_image(doc);
  g_assert_cmpuint(kp_image_get_color(img, 0, 0).a, ==, 0);      /* empty corner */
  g_assert_cmpuint(kp_image_get_color(img, 24, 24).r, ==, 255);  /* centre stays */

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 40);
  g_assert_cmpint(kp_document_height(doc), ==, 30);

  /* counterclockwise preset 90 is the 270-degree turn: dimensions swap */
  g_action_activate(win_action(w, "rotate-dialog"), NULL);
  pump(50);
  GtkWidget *ccw = widget_named(w, "kp-rotate-ccw");
  GtkWidget *r90 = widget_named(w, "kp-rotate-90");
  apply = widget_named(w, "kp-rotate-apply");
  g_assert_nonnull(ccw);
  g_assert_nonnull(r90);
  g_assert_nonnull(apply);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(ccw), TRUE);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(r90), TRUE);
  g_signal_emit_by_name(apply, "clicked");
  pump(50);
  g_assert_cmpint(kp_document_width(doc), ==, 30);
  g_assert_cmpint(kp_document_height(doc), ==, 40);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Touch input wiring: touch drags reach the canvas through a
 * touch-only GtkGestureDrag (the motion controller never sees finger
 * motion, which is why touch strokes landed as one straight line),
 * and the scrolled window's kinetic touch panning is off, because its
 * gesture stole the sequence from the canvas when zoomed in. The
 * touch-only flag is what keeps mouse and stylus on their existing
 * click/motion path, claimed by nobody else. */
static void
test_touch_wiring(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.touch", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);

  gboolean found_touch_drag = FALSE;
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(c));
  guint n = g_list_model_get_n_items(controllers);
  for (guint i = 0; i < n; i++) {
    gpointer item = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_DRAG(item)) {
      gboolean touch_only = FALSE;
      g_object_get(item, "touch-only", &touch_only, NULL);
      if (touch_only)
        found_touch_drag = TRUE;
    }
    g_object_unref(item);
  }
  g_object_unref(controllers);
  g_assert_true(found_touch_drag);

  GtkWidget *scrolled = NULL;
  for (GtkWidget *w = gtk_widget_get_parent(GTK_WIDGET(c)); w; w = gtk_widget_get_parent(w)) {
    if (GTK_IS_SCROLLED_WINDOW(w)) {
      scrolled = w;
      break;
    }
  }
  g_assert_nonnull(scrolled);
  g_assert_false(gtk_scrolled_window_get_kinetic_scrolling(GTK_SCROLLED_WINDOW(scrolled)));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* A touchscreen selection drag must survive the click gesture being
 * cancelled when the touch-drag gesture claims the sequence: that
 * cancel used to end the drag where the finger was - hole punched,
 * selection stranded partway - and the rest of the drag pressed on
 * bare canvas, leaving the hole behind like an erasure. The gestures
 * are driven through their own signals, the way GTK drives them. */
static void
test_touch_select_drag(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.touchsel", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);

  KpColor blue = kp_color_new(0, 0, 255, 255), red = kp_color_new(255, 0, 0, 255);
  KpImage *img = kp_image_new(60, 40);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 60, 40 }, blue);
  kp_image_fill_rect(img, (KpRect){ 40, 20, 10, 10 }, red);
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_selection(c, (KpRect){ 40, 20, 10, 10 });

  GtkGesture *press = NULL, *drag = NULL;
  GtkEventController *motion = NULL;
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(c));
  guint n = g_list_model_get_n_items(controllers);
  for (guint i = 0; i < n; i++) {
    gpointer item = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(item))
      press = GTK_GESTURE(item);
    else if (GTK_IS_GESTURE_DRAG(item))
      drag = GTK_GESTURE(item);
    else if (GTK_IS_EVENT_CONTROLLER_MOTION(item))
      motion = GTK_EVENT_CONTROLLER(item);
    else
      g_object_unref(item);
  }
  g_object_unref(controllers);
  g_assert_nonnull(press);
  g_assert_nonnull(drag);
  g_assert_nonnull(motion);

  /* finger down inside the selection, drag begins, finger moves */
  kp_canvas_press(c, 45, 25, 1);
  g_signal_emit_by_name(drag, "drag-begin", 45.0, 25.0);
  kp_canvas_motion(c, 25, 15);
  g_assert_true(kp_canvas_has_floating(c));

  /* the claim cancels the click gesture: the drag must not end here */
  g_signal_emit_by_name(press, "cancel", GTK_EVENT_SEQUENCE_DENIED);
  g_assert_true(kp_canvas_get_tool(c)->dragging);

  /* finger keeps going, then lifts: the selection followed all the way */
  kp_canvas_motion(c, 15, 5);
  g_signal_emit_by_name(motion, "motion", 15.0, 5.0);   /* where the finger is now */
  g_signal_emit_by_name(drag, "drag-end", 15.0, 5.0);

  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 10);
  g_assert_cmpint(sel.y, ==, 0);
  g_assert_true(kp_canvas_has_floating(c));
  g_assert_true(kp_color_equal(kp_image_get_color(kp_canvas_peek_floating(c), 5, 5), red));

  KpImage *image = kp_document_image(doc);
  g_assert_cmpint(kp_image_get_color(image, 45, 25).a, ==, 0);   /* the one hole */
  g_assert_true(kp_color_equal(kp_image_get_color(image, 25, 15), blue));  /* not erased mid-drag */
  g_assert_true(kp_color_equal(kp_image_get_color(image, 15, 5), blue));

  g_object_unref(press);
  g_object_unref(drag);
  g_object_unref(motion);
  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

static void
wait_for_size_change(GtkWidget *win, const char *before)
{
  for (int i = 0; i < 200; i++) {
    GtkWidget *label = widget_named(win, "kp-export-size");
    if (label && g_strcmp0(gtk_label_get_text(GTK_LABEL(label)), before) != 0)
      return;
    pump(10);
  }
  g_assert_not_reached();
}

static int
palette_child_count(GtkWidget *flow)
{
  int n = 0;
  for (GtkWidget *ch = gtk_widget_get_first_child(flow); ch; ch = gtk_widget_get_next_sibling(ch))
    n++;
  return n;
}

/* Save As is an export dialog: JPEG at two qualities gives two preview
 * sizes, pngquant shows an editable palette whose edit keeps the size
 * text (and the bytes' length) identical, and Save writes the previewed
 * bytes to the chosen path. */
static void
test_export_dialog(void)
{
  if (!kp_export_format_available(KP_EXPORT_PNGQUANT) ||
      !kp_export_format_available(KP_EXPORT_JPEG))
    return;   /* the dialog hides what the system cannot encode */

  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  char *dir = g_build_filename(g_get_tmp_dir(), "kpaint-export-test", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *doc_path = g_build_filename(dir, "image.png", NULL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.export", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  KpImage *img = kp_image_new(64, 48);
  for (int y = 0; y < 48; y++)
    for (int x = 0; x < 64; x++) {
      guint32 h = (guint32) x * 374761393u + (guint32) y * 668265263u;
      h = (h ^ (h >> 13)) * 1274126177u;
      int noise = (int) ((h >> 24) & 63) - 32;
      kp_image_set_color(img, x, y,
                         kp_color_new((guint8) CLAMP(x * 4 + noise, 0, 255),
                                      (guint8) CLAMP(y * 5 + noise, 0, 255),
                                      (guint8) CLAMP((x + y) * 2 + noise, 0, 255), 255));
    }
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);
  kp_document_set_path(doc, doc_path);   /* the dialog starts in this folder */
  kp_document_set_modified(doc, TRUE);

  g_action_activate(win_action(w, "save-as"), NULL);
  pump(50);

  GtkWidget *filename = widget_named(w, "kp-export-filename");
  GtkWidget *dropdown = widget_named(w, "kp-export-format");
  GtkWidget *quality = widget_named(w, "kp-export-quality");
  GtkWidget *preview = widget_named(w, "kp-export-preview");
  GtkWidget *size_label = widget_named(w, "kp-export-size");
  GtkWidget *save = widget_named(w, "kp-export-save");
  g_assert_nonnull(filename);
  g_assert_nonnull(dropdown);
  g_assert_nonnull(quality);
  g_assert_nonnull(preview);
  g_assert_nonnull(size_label);
  g_assert_nonnull(save);
  g_assert_cmpuint(gtk_drop_down_get_selected(GTK_DROP_DOWN(dropdown)), ==, 0); /* PNG */
  g_assert_nonnull(gtk_picture_get_paintable(GTK_PICTURE(preview)));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(size_label)), !=, "");

  /* JPEG: quality 10 previews smaller than quality 95 */
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dropdown), 1);
  pump(20);
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(filename)), ==, "image.jpg");
  char *before = g_strdup(gtk_label_get_text(GTK_LABEL(size_label)));
  wait_for_size_change(w, before);
  g_free(before);
  gtk_range_set_value(GTK_RANGE(quality), 10);
  before = g_strdup(gtk_label_get_text(GTK_LABEL(size_label)));
  wait_for_size_change(w, before);
  g_free(before);
  char *size_lo = g_strdup(gtk_label_get_text(GTK_LABEL(size_label)));
  gtk_range_set_value(GTK_RANGE(quality), 95);
  wait_for_size_change(w, size_lo);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(size_label)), !=, size_lo);
  g_free(size_lo);

  /* pngquant: a palette appears and it is editable at the same size */
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dropdown), 3);
  pump(20);
  GtkWidget *flow = widget_named(w, "kp-export-palette");
  g_assert_nonnull(flow);
  for (int i = 0; i < 300 && palette_child_count(flow) == 0; i++)
    pump(10);
  g_assert_cmpint(palette_child_count(flow), >, 0);
  char *size_before = g_strdup(gtk_label_get_text(GTK_LABEL(size_label)));

  GtkWidget *swatch = find_descendant(flow, GTK_TYPE_COLOR_DIALOG_BUTTON, NULL);
  g_assert_nonnull(swatch);
  GdkRGBA magenta = { 1.0, 0.0, 1.0, 1.0 };
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(swatch), &magenta);
  pump(50);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(size_label)), ==, size_before);
  g_free(size_before);

  /* Save writes the previewed bytes under the adjusted name */
  gtk_editable_set_text(GTK_EDITABLE(filename), "exported");
  g_signal_emit_by_name(save, "clicked");
  pump(100);

  char *saved_path = g_build_filename(dir, "exported.png", NULL);
  g_assert_true(g_file_test(saved_path, G_FILE_TEST_IS_REGULAR));
  g_assert_cmpstr(kp_document_path(doc), ==, saved_path);
  g_assert_false(kp_document_is_modified(doc));

  GBytes *saved = NULL;
  gsize saved_len = 0;
  char *contents = NULL;
  g_assert_true(g_file_get_contents(saved_path, &contents, &saved_len, NULL));
  saved = g_bytes_new(contents, saved_len);
  GArray *colors = NULL;
  g_assert_true(kp_export_palette_extract(saved, &colors));
  g_assert_cmpuint(colors->len, >, 0);
  g_array_unref(colors);
  g_bytes_unref(saved);
  g_free(contents);

  g_unlink(saved_path);
  g_free(saved_path);
  g_free(doc_path);
  g_rmdir(dir);
  g_free(dir);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Two KPaints can run side by side: the application is non-unique, so
 * GIO never forwards a second launch to the first instance to be
 * focused there, and opening files lands each in its own window
 * instead of replacing the active window's document. */
static void
test_app_instances(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  char *dir = g_build_filename(g_get_tmp_dir(), "kpaint-app-test", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path_a = g_build_filename(dir, "a.png", NULL);
  char *path_b = g_build_filename(dir, "b.png", NULL);

  const char *paths[2] = { path_a, path_b };
  for (int i = 0; i < 2; i++) {
    KpImage *img = kp_image_new(8, 8);
    kp_image_clear(img, i == 0 ? kp_color_new(255, 0, 0, 255)
                               : kp_color_new(0, 0, 255, 255));
    GBytes *bytes = NULL;
    GError *error = NULL;
    g_assert_true(kp_export_encode(img, KP_EXPORT_PNG, 0, &bytes, &error));
    gsize len = 0;
    const void *data = g_bytes_get_data(bytes, &len);
    g_assert_true(g_file_set_contents(paths[i], data, (gssize) len, &error));
    g_bytes_unref(bytes);
    kp_image_free(img);
  }

  AdwApplication *app = kp_app_new();
  GApplicationFlags flags = 0;
  g_object_get(app, "flags", &flags, NULL);
  g_assert_true((flags & G_APPLICATION_NON_UNIQUE) != 0);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  g_signal_emit_by_name(app, "activate");
  pump(50);
  g_signal_emit_by_name(app, "activate");
  pump(50);
  g_assert_cmpuint(g_list_length(gtk_application_get_windows(GTK_APPLICATION(app))), ==, 2);

  GFile *files[2] = { g_file_new_for_path(path_a), g_file_new_for_path(path_b) };
  g_application_open(G_APPLICATION(app), files, 2, NULL);
  pump(50);
  g_object_unref(files[0]);
  g_object_unref(files[1]);

  GList *windows = gtk_application_get_windows(GTK_APPLICATION(app));
  g_assert_cmpuint(g_list_length(windows), ==, 4);
  gboolean saw_a = FALSE, saw_b = FALSE;
  for (GList *l = windows; l; l = l->next) {
    const char *p = kp_document_path(kp_window_get_document(KP_WINDOW(l->data)));
    if (g_strcmp0(p, path_a) == 0)
      saw_a = TRUE;
    if (g_strcmp0(p, path_b) == 0)
      saw_b = TRUE;
  }
  g_assert_true(saw_a);
  g_assert_true(saw_b);

  GList *copy = g_list_copy(windows);
  for (GList *l = copy; l; l = l->next)
    gtk_window_destroy(GTK_WINDOW(l->data));
  g_list_free(copy);

  g_object_unref(app);
  g_unlink(path_a);
  g_unlink(path_b);
  g_free(path_a);
  g_free(path_b);
  g_rmdir(dir);
  g_free(dir);
}

/* At 400% the stipple border sits flush inside the selection's sides:
 * the selection (10,10,20,20) spans device pixels 40..119, and each
 * line is on its own side's outermost device row or column - left at
 * 40, right at 119, top at 40, bottom at 119 - not through the edge
 * pixels' centres (117, 41) and not one pixel outside (120, 39). */
static void
test_stipple_at_zoom(void)
{
  KpImage *img = kp_image_new(50, 40);
  KpCanvas *c = make_canvas(img, "select");
  kp_canvas_set_zoom(c, 4.0);
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 20, 20 });

  cairo_surface_t *shot = kp_canvas_render(c, 200, 200);
  cairo_surface_flush(shot);

  int r, g, b;
  argb_pixel(shot, 119, 62, &r, &g, &b);   /* right edge, middle */
  g_assert_true((r == 0 && g == 0 && b == 255) || (r == 255 && g == 255 && b == 0));
  argb_pixel(shot, 62, 119, &r, &g, &b);   /* bottom edge, middle */
  g_assert_true((r == 0 && g == 0 && b == 255) || (r == 255 && g == 255 && b == 0));
  argb_pixel(shot, 40, 62, &r, &g, &b);    /* left edge, middle */
  g_assert_true((r == 0 && g == 0 && b == 255) || (r == 255 && g == 255 && b == 0));
  argb_pixel(shot, 62, 40, &r, &g, &b);    /* top edge, middle */
  g_assert_true((r == 0 && g == 0 && b == 255) || (r == 255 && g == 255 && b == 0));

  /* one device pixel in from the right line, and one outside it:
   * neither carries the ants */
  argb_pixel(shot, 118, 62, &r, &g, &b);
  g_assert_false((r == 0 && g == 0 && b == 255) || (r == 255 && g == 255 && b == 0));
  argb_pixel(shot, 120, 62, &r, &g, &b);
  g_assert_false((r == 0 && g == 0 && b == 255) || (r == 255 && g == 255 && b == 0));
  argb_pixel(shot, 39, 62, &r, &g, &b);
  g_assert_false((r == 0 && g == 0 && b == 255) || (r == 255 && g == 255 && b == 0));

  cairo_surface_destroy(shot);
  g_object_unref(c);
  kp_image_free(img);
}

/* Canvas edge handles: dragging the right handle grows the canvas
 * anchored left, dragging the left handle grows it anchored right
 * (the picture shifts), Escape cancels, and each landed resize is one
 * undo step. Handles are kp_selection_handles' squares for the
 * full-image rect: at 100% on a 100x80 image the right-middle square
 * is (91,35,9,9) and the left-middle is (0,35,9,9). */
static void
test_canvas_resize_handles(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.canvashandles", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  KpImage *img = kp_image_new(100, 80);
  kp_image_set_color(img, 0, 0, kp_color_new(255, 0, 0, 255));
  kp_image_set_color(img, 99, 79, kp_color_new(0, 0, 255, 255));
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_tool(c, kp_tool_find("pen"));

  /* right edge out by 20: anchored left, new area transparent */
  kp_canvas_press(c, 95, 39, 1);
  kp_canvas_motion(c, 115, 39);
  kp_canvas_release(c, 115, 39);
  g_assert_cmpint(kp_document_width(doc), ==, 120);
  g_assert_cmpint(kp_document_height(doc), ==, 80);
  img = kp_document_image(doc);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 99, 79), kp_color_new(0, 0, 255, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 110, 40).a, ==, 0);

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 100);

  /* left edge out by 20: anchored right, the picture shifts right */
  kp_canvas_press(c, 4, 39, 1);
  kp_canvas_motion(c, -16, 39);
  kp_canvas_release(c, -16, 39);
  g_assert_cmpint(kp_document_width(doc), ==, 120);
  img = kp_document_image(doc);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 20, 0), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 119, 79), kp_color_new(0, 0, 255, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 0, 0).a, ==, 0);

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 100);

  /* Escape mid-drag cancels: nothing is committed on release */
  kp_canvas_press(c, 95, 39, 1);
  kp_canvas_motion(c, 130, 39);
  g_assert_true(kp_canvas_key(c, GDK_KEY_Escape, NULL));
  kp_canvas_release(c, 130, 39);
  g_assert_cmpint(kp_document_width(doc), ==, 100);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

static int context_menu_count;

static void
count_context_menu(KpCanvas *canvas, double x, double y, gpointer user_data)
{
  (void) canvas; (void) x; (void) y; (void) user_data;
  context_menu_count++;
}

/* Right-click inside a selection (Selection tool) pops its menu instead
 * of starting the right-button drag: KolourPaint's selectionToolRMBMenu.
 * A right press outside the selection still starts a new band. */
static void
test_selection_context_menu(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.selmenu", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);

  KpImage *img = kp_image_new(100, 80);
  kp_image_fill_rect(img, (KpRect){ 20, 20, 30, 40 }, kp_color_new(255, 0, 0, 255));
  kp_image_fill_rect(img, (KpRect){ 50, 20, 30, 40 }, kp_color_new(0, 0, 255, 255));
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_selection(c, (KpRect){ 20, 20, 60, 40 });

  context_menu_count = 0;
  g_signal_connect(c, "selection-context-menu", G_CALLBACK(count_context_menu), NULL);

  kp_canvas_press(c, 40, 40, 3);
  kp_canvas_release(c, 40, 40);
  pump(50);
  g_assert_cmpint(context_menu_count, ==, 1);
  g_assert_true(kp_canvas_has_selection(c));
  g_assert_false(kp_canvas_get_tool(c)->dragging);

  GtkWidget *pop = find_descendant(GTK_WIDGET(win), GTK_TYPE_POPOVER_MENU, NULL);
  g_assert_nonnull(pop);
  g_assert_true(gtk_widget_get_visible(pop));
  gtk_popover_popdown(GTK_POPOVER(pop));

  /* the menu's Flip entry is the same win.flip action: the pixmap
   * floats flipped, and landing it puts it in the image */
  g_action_activate(win_action(GTK_WIDGET(win), "flip"), g_variant_new_string("h"));
  g_assert_true(kp_canvas_has_floating(c));
  g_assert_true(kp_color_equal(kp_image_get_color(kp_canvas_peek_floating(c), 5, 20),
                               kp_color_new(0, 0, 255, 255)));
  g_action_activate(win_action(GTK_WIDGET(win), "deselect"), NULL);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 25, 40), kp_color_new(0, 0, 255, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 75, 40), kp_color_new(255, 0, 0, 255)));

  /* right press outside the selection: no menu, a new band starts.
   * (5,5) sits on the canvas NW resize handle, so the press is pending
   * there until release replays it to the tool as a tap; use a point
   * off the handles to see the band start immediately. */
  kp_canvas_press(c, 10, 70, 3);
  g_assert_cmpint(context_menu_count, ==, 1);
  g_assert_true(kp_canvas_get_tool(c)->dragging);
  kp_canvas_release(c, 10, 70);

  kp_canvas_press(c, 5, 5, 3);
  g_assert_cmpint(context_menu_count, ==, 1);
  g_assert_false(kp_canvas_get_tool(c)->dragging);
  kp_canvas_release(c, 5, 5);
  g_assert_false(kp_canvas_get_tool(c)->dragging);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* Resize / Scale: Resize changes the canvas size and leaves the pixels
 * where they are (new area transparent, picture cut at the new edge);
 * Scale stretches the pixels to the new size. Both are one undo step,
 * and Keep aspect ratio fits height to width. */
static void
test_resize_dialog(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.resize", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  KpImage *img = kp_image_new(40, 30);
  kp_image_set_color(img, 0, 0, kp_color_new(255, 0, 0, 255));
  kp_image_set_color(img, 39, 29, kp_color_new(0, 0, 255, 255));
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);

  g_action_activate(win_action(w, "resize"), NULL);
  pump(50);

  GtkWidget *width = widget_named(w, "kp-resize-width");
  GtkWidget *height = widget_named(w, "kp-resize-height");
  GtkWidget *keep = widget_named(w, "kp-resize-keep-aspect");
  GtkWidget *apply = widget_named(w, "kp-resize-apply");
  g_assert_nonnull(width);
  g_assert_nonnull(height);
  g_assert_nonnull(keep);
  g_assert_nonnull(apply);

  gtk_check_button_set_active(GTK_CHECK_BUTTON(keep), TRUE);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(width), 80);
  pump(1);
  g_assert_cmpint((int) gtk_spin_button_get_value(GTK_SPIN_BUTTON(height)), ==, 60);

  g_signal_emit_by_name(apply, "clicked");
  pump(50);
  g_assert_cmpint(kp_document_width(doc), ==, 80);
  g_assert_cmpint(kp_document_height(doc), ==, 60);
  img = kp_document_image(doc);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 39, 29), kp_color_new(0, 0, 255, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 60, 45).a, ==, 0);   /* new transparent area */

  g_action_activate(win_action(w, "undo"), NULL);
  g_assert_cmpint(kp_document_width(doc), ==, 40);

  /* Scale stretches the corner pixel to the new corner */
  g_action_activate(win_action(w, "resize"), NULL);
  pump(50);
  width = widget_named(w, "kp-resize-width");
  height = widget_named(w, "kp-resize-height");
  apply = widget_named(w, "kp-resize-apply");
  GtkWidget *scale = widget_named(w, "kp-resize-op-scale");
  g_assert_nonnull(width);
  g_assert_nonnull(apply);
  g_assert_nonnull(scale);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(width), 80);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(height), 60);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(scale), TRUE);
  g_signal_emit_by_name(apply, "clicked");
  pump(50);
  img = kp_document_image(doc);
  g_assert_cmpint(kp_document_width(doc), ==, 80);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 79, 59), kp_color_new(0, 0, 255, 255)));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* New / Open stop dead at the unsaved-changes prompt, and only the prompt's
 * answer decides whether the document is thrown away. */
static void
close_confirm(KpWindow *win, const char *response)
{
  AdwDialog *confirm = kp_window_get_confirm_dialog(win);
  g_assert_nonnull(confirm);

  GtkWidget *button = find_descendant(GTK_WIDGET(confirm), GTK_TYPE_BUTTON, response);
  g_assert_nonnull(button);
  g_signal_emit_by_name(button, "clicked");

  for (int i = 0; i < 300 && kp_window_get_confirm_dialog(win); i++)
    pump(1);
  g_assert_null(kp_window_get_confirm_dialog(win));
}

static void
test_unsaved_changes(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.unsaved",
                                            G_APPLICATION_NON_UNIQUE);
  GError *err = NULL;
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, &err));

  KpWindow *win = make_test_window(app);
  GtkWidget *w = GTK_WIDGET(win);

  /* an untouched document: New goes straight through, no prompt.
   * doc is only valid until the next New - set_document() frees the old one. */
  g_assert_false(kp_document_is_modified(kp_window_get_document(win)));
  g_action_activate(win_action(w, "new"), NULL);
  g_assert_null(kp_window_get_confirm_dialog(win));

  KpImage *img = kp_document_image(kp_window_get_document(win));
  kp_image_fill_rect(img, (KpRect){ 0, 0, 20, 20 }, kp_color_new(255, 0, 0, 255));
  kp_document_set_modified(kp_window_get_document(win), TRUE);

  /* Cancel keeps the document */
  g_action_activate(win_action(w, "new"), NULL);
  g_assert_nonnull(kp_window_get_confirm_dialog(win));
  g_assert_true(kp_document_image(kp_window_get_document(win)) == img);  /* nothing replaced yet */
  close_confirm(win, "Cancel");
  g_assert_true(kp_document_image(kp_window_get_document(win)) == img);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 5, 5), kp_color_new(255, 0, 0, 255)));

  /* Discard replaces it */
  g_action_activate(win_action(w, "new"), NULL);
  close_confirm(win, "Discard");
  g_assert_false(kp_document_image(kp_window_get_document(win)) == img);
  g_assert_cmpuint(kp_image_get_color(kp_document_image(kp_window_get_document(win)), 5, 5).a, ==, 0);
  g_assert_false(kp_document_is_modified(kp_window_get_document(win)));

  gtk_window_destroy(GTK_WINDOW(win));
  pump(5);
  g_object_unref(app);
}


/* Dragging a selection used to leave two marks behind: the marching ants
 * stayed on the old rectangle, and every place the cursor paused kept a copy
 * of the pixels. Both are visible as a trace of the selection's edge. */
static int
opaque_pixels_in_row_band(KpImage *img, int y0, int y1, int x0, int x1)
{
  int n = 0;
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++)
      if (kp_image_get_color(img, x, y).a > 0)
        n++;
  return n;
}

/* Regression: the color buttons used to be built with
 * gtk_color_dialog_button_new(NULL), i.e. with no dialog to present, so every
 * click answered with "assertion 'GTK_IS_COLOR_DIALOG (...)' failed". Check
 * that both buttons carry a real (opaque) dialog and that picking a color
 * reaches the tool context the drawing tools read from. */
static void
collect_color_buttons(GtkWidget *w, GPtrArray *out)
{
  if (GTK_IS_COLOR_DIALOG_BUTTON(w))
    g_ptr_array_add(out, w);
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
    collect_color_buttons(c, out);
}

static void
test_color_buttons(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.colors", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  GPtrArray *buttons = g_ptr_array_new();
  collect_color_buttons(GTK_WIDGET(win), buttons);
  g_assert_cmpuint(buttons->len, ==, 2);

  GtkWidget *primary = NULL, *secondary = NULL;
  for (guint i = 0; i < buttons->len; i++) {
    GtkWidget *b = g_ptr_array_index(buttons, i);
    GtkColorDialog *dialog = gtk_color_dialog_button_get_dialog(GTK_COLOR_DIALOG_BUTTON(b));
    g_assert_nonnull(dialog);
    /* KolourPaint has no translucent colors, so the picker must not offer alpha */
    g_assert_false(gtk_color_dialog_get_with_alpha(dialog));

    const GdkRGBA *rgba = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(b));
    g_assert_nonnull(rgba);
    if (rgba->red < 0.5)
      primary = b;          /* starts black */
    else
      secondary = b;        /* starts white */
  }
  g_assert_nonnull(primary);
  g_assert_nonnull(secondary);
  g_assert_true(primary != secondary);

  GdkRGBA red = { 1.0, 0.0, 0.0, 1.0 };
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(primary), &red);
  GdkRGBA blue = { 0.0, 0.0, 1.0, 1.0 };
  gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(secondary), &blue);
  pump(50);

  KpCanvas *canvas = kp_window_get_canvas(win);
  KpToolContext *ctx = kp_canvas_get_context(canvas);
  g_assert_cmpuint(ctx->primary.r, ==, 255);
  g_assert_cmpuint(ctx->primary.g, ==, 0);
  g_assert_cmpuint(ctx->primary.b, ==, 0);
  g_assert_cmpuint(ctx->secondary.r, ==, 0);
  g_assert_cmpuint(ctx->secondary.b, ==, 255);

  /* and the picked color is what the next stroke actually lays down */
  kp_canvas_press(canvas, 5, 5, 1);
  kp_canvas_release(canvas, 5, 5);
  KpImage *img = kp_document_image(kp_window_get_document(win));
  g_assert_cmpuint(kp_image_get_color(img, 5, 5).r, ==, 255);

  g_ptr_array_free(buttons, TRUE);
  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* The picker writes the tool context directly, so its color has to be
 * pushed back into the primary/secondary buttons or the boxes keep
 * showing the old colors while the tools paint with the picked one.
 * Left button picks primary, right button secondary. */
static void
test_picker_updates_color_buttons(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.pickerbuttons", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);

  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  GPtrArray *buttons = g_ptr_array_new();
  collect_color_buttons(GTK_WIDGET(win), buttons);
  g_assert_cmpuint(buttons->len, ==, 2);

  GtkWidget *primary = NULL, *secondary = NULL;
  for (guint i = 0; i < buttons->len; i++) {
    GtkWidget *b = g_ptr_array_index(buttons, i);
    const GdkRGBA *rgba = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(b));
    if (rgba->red < 0.5)
      primary = b;          /* starts black */
    else
      secondary = b;        /* starts white */
  }
  g_assert_nonnull(primary);
  g_assert_nonnull(secondary);

  KpCanvas *canvas = kp_window_get_canvas(win);
  KpImage *img = kp_document_image(kp_window_get_document(win));
  kp_image_fill_rect(img, (KpRect){ 10, 10, 20, 20 }, kp_color_new(0, 200, 0, 255));
  kp_image_fill_rect(img, (KpRect){ 40, 10, 20, 20 }, kp_color_new(200, 0, 200, 255));
  kp_canvas_set_tool(canvas, kp_tool_find("picker"));

  kp_canvas_press(canvas, 15, 15, 1);
  kp_canvas_release(canvas, 15, 15);
  pump(50);

  const GdkRGBA *p = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(primary));
  const GdkRGBA *s = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(secondary));
  g_assert_cmpfloat(p->green, >, 0.7);
  g_assert_cmpfloat(p->red, <, 0.1);
  g_assert_cmpfloat(s->red, >, 0.9);            /* secondary untouched */
  g_assert_cmpuint(kp_canvas_get_context(canvas)->primary.g, ==, 200);

  kp_canvas_press(canvas, 45, 15, 3);
  kp_canvas_release(canvas, 45, 15);
  pump(50);

  p = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(primary));
  s = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(secondary));
  g_assert_cmpfloat(s->red, >, 0.7);
  g_assert_cmpfloat(s->blue, >, 0.7);
  g_assert_cmpfloat(p->green, >, 0.7);          /* primary untouched */
  g_assert_cmpuint(kp_canvas_get_context(canvas)->secondary.r, ==, 200);

  g_ptr_array_free(buttons, TRUE);
  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

static void
test_select_drag_leaves_no_trace(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.drag", G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);

  KpCanvas *c = kp_window_get_canvas(win);
  kp_canvas_set_zoom(c, 1.0);
  KpImage *img = kp_document_image(kp_window_get_document(win));

  kp_image_fill_rect(img, (KpRect){ 10, 10, 30, 20 }, kp_color_new(255, 0, 0, 255));
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 30, 20 });

  kp_canvas_press(c, 20, 20, 1);          /* grab inside the selection */
  kp_canvas_motion(c, 60, 20);            /* one stop well clear of the hole */

  KpRect mid = kp_canvas_get_selection(c);
  g_assert_cmpint(mid.x, ==, 50);         /* the ants follow the pixels */
  g_assert_cmpint(mid.y, ==, 10);
  g_assert_true(kp_canvas_has_floating(c));
  g_assert_cmpuint(kp_image_get_color(img, 20, 20).a, ==, 0);   /* the hole */
  g_assert_cmpuint(kp_image_get_color(img, 60, 20).a, ==, 0);   /* not stamped */

  kp_canvas_motion(c, 200, 20);           /* past the previous stop */
  g_assert_cmpuint(kp_image_get_color(img, 60, 20).a, ==, 0);   /* nothing left there */
  g_assert_cmpuint(kp_image_get_color(img, 210, 20).a, ==, 0);

  kp_canvas_release(c, 200, 20);

  /* The image holds only the hole the pixels were lifted out of; the block
   * itself is floating, which is why no stop of the drag damages anything. */
  g_assert_cmpint(opaque_pixels_in_row_band(img, 0, 39, 0, 299), ==, 0);
  g_assert_true(kp_canvas_has_floating(c));

  KpRect after = kp_canvas_get_selection(c);
  g_assert_cmpint(after.x, ==, 190);
  g_assert_cmpint(after.w, ==, 30);

  /* Deselecting puts the block down where it was dragged to. */
  g_action_group_activate_action(G_ACTION_GROUP(win), "deselect", NULL);
  pump(5);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 219, 29), kp_color_new(255, 0, 0, 255)));
  g_assert_cmpint(opaque_pixels_in_row_band(img, 0, 39, 0, 299), ==, 30 * 20);

  /* undo takes it back off, undo again puts the block back where it started. */
  g_action_group_activate_action(G_ACTION_GROUP(win), "undo", NULL);
  g_assert_cmpint(opaque_pixels_in_row_band(img, 0, 39, 0, 299), ==, 0);
  g_action_group_activate_action(G_ACTION_GROUP(win), "undo", NULL);
  g_assert_cmpint(opaque_pixels_in_row_band(img, 0, 39, 0, 299), ==, 30 * 20);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 10, 10), kp_color_new(255, 0, 0, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 200, 20).a, ==, 0);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* The text tool end to end: click makes a box, typing stays out of the image
 * until the box is finished, and finishing it is one undoable step. */
static void
test_text_tool(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.text",
                                            G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);
  KpImage *img = kp_document_image(doc);

  gtk_window_set_default_size(GTK_WINDOW(win), 1100, 760);
  gtk_window_present(GTK_WINDOW(win));
  pump(200);
  GtkWidget *view = gtk_widget_get_ancestor(GTK_WIDGET(c), GTK_TYPE_SCROLLED_WINDOW);
  int canvas_w = gtk_widget_get_width(view);
  g_assert_cmpint(canvas_w, >, 800);

  /* KolourPaint shows the font selectors only while the text tool is active. */
  GtkWidget *dropdown = find_by_name(w, "kp-font-family");
  g_assert_nonnull(dropdown);
  /* The box the controls live in is what gets hidden - a child's own visible
   * flag stays set even when an ancestor hides it. */
  GtkWidget *font_box = gtk_widget_get_parent(dropdown);
  g_assert_false(gtk_widget_get_visible(font_box));

  g_action_activate(win_action(w, "tool"), g_variant_new_string("text"));
  g_assert_cmpstr(kp_canvas_get_tool(c)->id, ==, "text");
  g_assert_true(gtk_widget_get_visible(dropdown));

  /* A list of every font family on the system must not let the sidebar eat the
   * canvas: the tool column stays a fixed width. */
  pump(100);
  g_assert_cmpint(gtk_widget_get_width(view), ==, canvas_w);

  /* A click makes a box of KolourPaint's preferred size, not a 1px dot. */
  kp_canvas_press(c, 20, 20, 1);
  kp_canvas_release(c, 20, 20);
  g_assert_true(kp_canvas_has_text(c));

  KpToolContext *ctx = kp_canvas_get_context(c);
  g_assert_nonnull(ctx->text);
  KpRect box = kp_text_box_rect(ctx->text);
  g_assert_cmpint(box.x, ==, 20);
  g_assert_cmpint(box.y, ==, 20);
  g_assert_cmpint(box.w, >=, 100);
  g_assert_cmpint(box.h, >=, 10);

  KpColor paper = kp_image_get_color(img, 40, 30);

  /* Typing lands in the box, not in the image. */
  g_assert_true(kp_canvas_key(c, GDK_KEY_H, "H"));
  g_assert_true(kp_canvas_key(c, GDK_KEY_i, "i"));
  g_assert_cmpstr(kp_text_box_text(ctx->text), ==, "Hi");
  g_assert_true(kp_color_equal(kp_image_get_color(img, 40, 30), paper));

  /* But it is on screen: the canvas draws the live box. */
  cairo_surface_t *shot = kp_canvas_render(c, 400, 300);
  cairo_surface_flush(shot);
  int ink = 0, r, g, b;
  for (int y = box.y; y < box.y + box.h; y++)
    for (int x = box.x; x < box.x + box.w; x++) {
      argb_pixel(shot, x, y, &r, &g, &b);
      if (r != paper.r || g != paper.g || b != paper.b)
        ink++;
    }
  cairo_surface_destroy(shot);
  g_assert_cmpint(ink, >, 5);

  /* Typing past the box grows it, as kpTextSelection does. */
  for (int i = 0; i < 40; i++)
    kp_canvas_key(c, GDK_KEY_M, "M");
  g_assert_cmpint(kp_text_box_rect(ctx->text).w, >, box.w);

  /* Escape finishes the text: one undo step, and the pixels are in the image. */
  g_assert_true(kp_canvas_key(c, GDK_KEY_Escape, NULL));
  g_assert_false(kp_canvas_has_text(c));

  int in_image = 0;
  for (int y = box.y; y < box.y + box.h; y++)
    for (int x = box.x; x < box.x + box.w; x++)
      if (!kp_color_equal(kp_image_get_color(img, x, y), paper))
        in_image++;
  g_assert_cmpint(in_image, >, 5);

  /* Undo takes the whole text out again. */
  g_action_activate(win_action(w, "undo"), NULL);
  int left = 0;
  for (int y = box.y; y < box.y + box.h; y++)
    for (int x = box.x; x < box.x + box.w; x++)
      if (!kp_color_equal(kp_image_get_color(img, x, y), paper))
        left++;
  g_assert_cmpint(left, ==, 0);

  /* Switching tools commits an open box too - the text must not be stranded
   * when the next tool starts drawing over it. */
  kp_canvas_press(c, 60, 60, 1);
  kp_canvas_release(c, 60, 60);
  g_assert_true(kp_canvas_has_text(c));
  kp_canvas_key(c, GDK_KEY_Z, "Z");

  g_action_activate(win_action(w, "tool"), g_variant_new_string("pen"));
  g_assert_false(kp_canvas_has_text(c));
  g_assert_false(gtk_widget_get_visible(font_box));

  int committed = 0;
  for (int y = 60; y < 100; y++)
    for (int x = 60; x < 160; x++)
      if (!kp_color_equal(kp_image_get_color(img, x, y), paper))
        committed++;
  g_assert_cmpint(committed, >, 0);

  /* An empty box is thrown away rather than pushed onto the history. */
  g_action_activate(win_action(w, "tool"), g_variant_new_string("text"));
  kp_canvas_press(c, 200, 200, 1);
  kp_canvas_release(c, 200, 200);
  g_assert_true(kp_canvas_has_text(c));
  g_assert_true(kp_canvas_key(c, GDK_KEY_Escape, NULL));
  g_assert_false(kp_canvas_has_text(c));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}



/* The option widgets and the tool context have to stay in step. A handler
 * connected to the wrong kind of widget compiles (G_CALLBACK casts) and only
 * fails at runtime: the brush width was read with gtk_range_get_value() off a
 * GtkSpinButton, which is not a GtkRange in GTK4, so every change landed as 0
 * and the brush snapped to 1px. */
static void
test_options_drive_the_tool(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.options",
                                            G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);
  GtkWidget *w = GTK_WIDGET(win);
  KpToolContext *ctx = kp_canvas_get_context(c);

  GtkWidget *brush = find_by_name(w, "kp-brush-width");
  g_assert_nonnull(brush);
  g_assert_cmpint(ctx->brush_width, ==, 3);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(brush), 9);
  g_assert_cmpint(ctx->brush_width, ==, 9);

  /* A wide brush really does paint wider. */
  KpImage *img = kp_document_image(kp_window_get_document(win));
  kp_image_clear(img, kp_color_new(255, 255, 255, 255));
  kp_canvas_set_tool(c, kp_tool_find("pen"));
  kp_canvas_press(c, 50, 50, 1);
  kp_canvas_release(c, 50, 50);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 50, 54), ctx->primary));
  g_assert_false(kp_color_equal(kp_image_get_color(img, 50, 59), ctx->primary));

  GtkWidget *sim = find_by_name(w, "kp-similarity");
  g_assert_nonnull(sim);
  gtk_range_set_value(GTK_RANGE(sim), 40);
  g_assert_cmpint(ctx->similarity, ==, 40);

  GtkWidget *fill = find_by_name(w, "kp-fill-shapes");
  g_assert_nonnull(fill);
  g_assert_false(ctx->fill_shapes);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(fill), TRUE);
  g_assert_true(ctx->fill_shapes);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(fill), FALSE);
  g_assert_false(ctx->fill_shapes);

  /* Font size feeds the context and any box that is already open. */
  g_action_activate(win_action(w, "tool"), g_variant_new_string("text"));
  kp_canvas_press(c, 30, 30, 1);
  kp_canvas_release(c, 30, 30);
  g_assert_nonnull(ctx->text);

  GtkWidget *size = find_by_name(w, "kp-font-size");
  g_assert_nonnull(size);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(size), 28);
  g_assert_cmpint((int) ctx->text_size, ==, 28);

  int small_w = 0, small_h = 0;
  kp_text_box_extent(ctx->text, &small_w, &small_h);
  kp_text_box_insert(ctx->text, "Mm");
  int w28 = 0, h28 = 0;
  kp_text_box_extent(ctx->text, &w28, &h28);

  gtk_spin_button_set_value(GTK_SPIN_BUTTON(size), 8);
  g_assert_cmpint((int) ctx->text_size, ==, 8);

  int w8 = 0, h8 = 0;
  kp_text_box_extent(ctx->text, &w8, &h8);
  g_assert_cmpint(w8, <, w28);
  g_assert_cmpint(h8, <, h28);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}


/* A clipboard manager can take the selection over the moment we copy, and GDK
 * then drops our local content - the paste would find nothing. The window keeps
 * what it last copied, so Ctrl+V still repeats Ctrl+C. */
static void
test_paste_falls_back_to_our_own_copy(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.fallback",
                                            G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);
  GtkWidget *w = GTK_WIDGET(win);

  KpImage *img = kp_document_image(doc);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 10, 10 }, kp_color_new(255, 0, 0, 255));
  kp_canvas_set_selection(c, (KpRect){ 0, 0, 10, 10 });

  g_action_activate(win_action(w, "copy"), NULL);

  /* Somebody else now owns the selection, and they only have text. */
  GdkClipboard *cb = gtk_widget_get_clipboard(GTK_WIDGET(c));
  GBytes *text = g_bytes_new_static("not an image", 12);
  GdkContentProvider *steal = gdk_content_provider_new_for_bytes("text/plain", text);
  gdk_clipboard_set_content(cb, steal);
  g_object_unref(steal);
  g_bytes_unref(text);
  pump(10);

  g_action_activate(win_action(w, "paste"), NULL);
  wait_for_floating(c);

  g_assert_true(kp_canvas_has_floating(c));
  g_assert_true(kp_color_equal(kp_image_get_color(kp_canvas_peek_floating(c), 5, 5),
                               kp_color_new(255, 0, 0, 255)));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}


/* ------------------------------------------------------------- zoom */

/* Ctrl++ used to multiply by 1.25: 100% became 125%, 156%, 195% - numbers no
 * one asks for, and one step back did not return to where you started.
 * KolourPaint walks a fixed ladder instead. */
static void
test_zoom_ladder(void)
{
  KpImage *img = kp_image_new(100, 100);
  KpCanvas *c = make_canvas(img, "pen");

  kp_canvas_set_zoom_percent(c, 100);
  kp_canvas_zoom_step(c, +1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 200);
  kp_canvas_zoom_step(c, +1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 300);
  kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 200);
  kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 100);
  kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 75);
  kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 67);
  kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 50);

  for (int i = 0; i < 40; i++)
    kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 10);
  kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 10);      /* bottom rung */

  for (int i = 0; i < 60; i++)
    kp_canvas_zoom_step(c, +1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 20000);   /* kpView's maximum */

  /* the drawing area has to grow with it, or the scrollbars lie */
  g_assert_cmpint(gtk_drawing_area_get_content_width(GTK_DRAWING_AREA(c)), ==, 20000);

  g_object_unref(c);
  kp_image_free(img);
}

/* KolourPaint's zoomToRect(): whole percents, rounded down so the image really
 * fits - and the level joins the ladder, so the next Ctrl++ carries on from
 * there instead of snapping to some other rung. */
static void
test_zoom_fit_joins_the_ladder(void)
{
  KpImage *img = kp_image_new(300, 200);
  KpCanvas *c = make_canvas(img, "pen");

  kp_canvas_fit(c, 137, 137);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 45);
  g_assert_cmpint(gtk_drawing_area_get_content_width(GTK_DRAWING_AREA(c)), ==, 135);

  kp_canvas_zoom_step(c, +1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 50);
  kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 45);
  kp_canvas_zoom_step(c, -1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 33);

  g_object_unref(c);
  kp_image_free(img);
}

/* With rungs as far apart as 100% and 200%, zooming to the top-left of the
 * viewport throws the part you were looking at off screen. */
static void
test_zoom_keeps_the_point_under_the_cursor(void)
{
  /* A bare 200x200 GtkWindow warns about its own header bar under Xvfb; that
   * is GTK's business, not ours. */
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  KpImage *img = kp_image_new(400, 400);
  KpCanvas *c = make_canvas(img, "pen");

  GtkWidget *win = gtk_window_new();
  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(c));
  gtk_window_set_child(GTK_WINDOW(win), scroll);
  gtk_window_set_default_size(GTK_WINDOW(win), 200, 200);
  gtk_window_present(GTK_WINDOW(win));
  pump(20);

  GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroll));
  GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
  gtk_adjustment_set_value(ha, 40);
  gtk_adjustment_set_value(va, 30);

  /* the cursor sits at widget (10,10), over image (50,40) */
  kp_canvas_zoom_at(c, 10, 10, +1);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 200);
  g_assert_cmpint((int) gtk_adjustment_get_value(ha), ==, 90);
  g_assert_cmpint((int) gtk_adjustment_get_value(va), ==, 70);

  gtk_window_destroy(GTK_WINDOW(win));
  kp_image_free(img);
}

/* The keys themselves.  "Ctrl++" is Ctrl+= on the layouts where + needs no
 * Shift, and the keyval is then "equal", not "plus" - bind only "plus" and the
 * shortcut is dead on most keyboards. */
static void
test_accelerators(void)
{
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.accels",
                                            G_APPLICATION_NON_UNIQUE);
  kp_window_set_accels(GTK_APPLICATION(app));

  gboolean has_plus = FALSE, has_equal = FALSE;
  char **accels = gtk_application_get_accels_for_action(GTK_APPLICATION(app), "win.zoom-in");
  for (char **l = accels; *l; l++) {
    if (g_strcmp0(*l, "<Control>plus") == 0)
      has_plus = TRUE;
    if (g_strcmp0(*l, "<Control>equal") == 0)
      has_equal = TRUE;
  }
  g_strfreev(accels);
  g_assert_true(has_plus);
  g_assert_true(has_equal);

  accels = gtk_application_get_accels_for_action(GTK_APPLICATION(app), "win.zoom-actual");
  g_assert_nonnull(accels);
  g_assert_cmpstr(accels[0], ==, "<Control>0");   /* GTK normalizes <primary> */
  g_strfreev(accels);

  accels = gtk_application_get_accels_for_action(GTK_APPLICATION(app), "win.zoom-fit");
  g_assert_nonnull(accels);
  g_assert_cmpstr(accels[0], !=, "<Control>0");
  g_strfreev(accels);

  /* no two actions may claim the same key */
  static const char *fixed[] = {
    "win.new", "win.open", "win.save", "win.save-as", "win.undo", "win.redo",
    "win.zoom-in", "win.zoom-out", "win.zoom-actual", "win.zoom-fit",
    "win.select-all", "win.deselect", "win.cut", "win.copy", "win.paste",
    "win.delete-selection", "win.crop", "win.auto-crop", "win.resize",
    "win.flip::v", "win.rotate-90", "win.rotate-270", "win.rotate-dialog", "win.invert",
    "win.clear", "win.more-effects",
  };

  GPtrArray *names = g_ptr_array_new();
  for (guint i = 0; i < G_N_ELEMENTS(fixed); i++)
    g_ptr_array_add(names, (gpointer) fixed[i]);
  for (const GList *l = kp_tools(); l; l = l->next)
    g_ptr_array_add(names, g_strdup_printf("win.tool::%s", ((KpTool *) l->data)->id));

  for (guint i = 0; i < names->len; i++) {
    char **a = gtk_application_get_accels_for_action(GTK_APPLICATION(app), (char *) names->pdata[i]);
    for (guint j = i + 1; j < names->len; j++) {
      char **b = gtk_application_get_accels_for_action(GTK_APPLICATION(app), (char *) names->pdata[j]);
      for (char **x = a; *x; x++)
        for (char **y = b; *y; y++)
          g_assert_cmpstr(*x, !=, *y);
      g_strfreev(b);
    }
    g_strfreev(a);
  }

  for (guint i = G_N_ELEMENTS(fixed); i < names->len; i++)
    g_free(names->pdata[i]);
  g_ptr_array_free(names, TRUE);
  g_object_unref(app);
}


/* The zoom button in the status bar is the only way to the ladder, so its menu
 * has to name the actions that exist - a typo there is an item that does
 * nothing. */
static void
test_zoom_menu_offers_the_ladder(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.zoommenu",
                                            G_APPLICATION_NON_UNIQUE);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = KP_WINDOW(kp_window_new(app));
  KpCanvas *c = kp_window_get_canvas(win);

  GtkWidget *button = kp_window_get_zoom_menu(win);
  g_assert_nonnull(button);
  GMenuModel *model = gtk_menu_button_get_menu_model(GTK_MENU_BUTTON(button));
  g_assert_nonnull(model);

  int levels = 0, found_actual = 0, found_fit = 0;

  /* sections are nested, so walk the whole thing */
  GQueue *todo = g_queue_new();
  g_queue_push_tail(todo, g_object_ref(model));
  while (!g_queue_is_empty(todo)) {
    GMenuModel *m = g_queue_pop_head(todo);

    for (gint i = 0; i < g_menu_model_get_n_items(m); i++) {
      char *action = NULL;
      if (!g_menu_model_get_item_attribute(m, i, G_MENU_ATTRIBUTE_ACTION, "s", &action)) {
        const char *links[] = { G_MENU_LINK_SUBMENU, "section", NULL };
        for (int l = 0; links[l]; l++) {
          GMenuModel *sub = g_menu_model_get_item_link(m, i, links[l]);
          if (sub)
            g_queue_push_tail(todo, sub);
        }
        continue;
      }

      if (g_strcmp0(action, "win.zoom-to") == 0) {
        GVariant *target = g_menu_model_get_item_attribute_value(
            m, i, G_MENU_ATTRIBUTE_TARGET, NULL);
        g_assert_nonnull(target);
        levels++;
        if (g_variant_get_int64(target) == 600) {
          g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(win), "zoom-to"),
                            g_variant_new_int64(600));
          g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 600);
        }
        g_variant_unref(target);
      } else if (g_strcmp0(action, "win.zoom-actual") == 0) {
        found_actual++;
      } else if (g_strcmp0(action, "win.zoom-fit") == 0) {
        found_fit++;
      }
      g_free(action);
    }

    g_object_unref(m);
  }
  g_queue_free(todo);

  g_assert_cmpint(levels, >, 8);          /* 10% .. 1600% */
  g_assert_cmpint(found_actual, ==, 1);
  g_assert_cmpint(found_fit, ==, 1);

  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(win), "zoom-actual"), NULL);
  g_assert_cmpint(kp_canvas_zoom_percent(c), ==, 100);

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}


/* GTK cancels a drag sequence without ever emitting "released": a second mouse
 * button joins in (the right-click for a context menu that is not there), the
 * window manager takes the grab, a touch turns into a swipe. The canvas only
 * listened for "released", so the tool stayed mid-drag for the rest of the
 * session - the rubber band followed a bare cursor around the canvas, dragging
 * the selection along with it. That is what "I'm stuck with the selection"
 * looks like from the outside. */
static void
test_drag_that_never_ended(void)
{
  KpImage *img = kp_image_new(80, 60);
  KpCanvas *c = make_canvas(img, "select");

  kp_canvas_press(c, 10, 10, 1);
  kp_canvas_motion(c, 40, 30);            /* band out; the release never comes */

  KpPreviewKind kind;
  KpRect band;
  kp_canvas_get_preview(c, &kind, &band);
  g_assert_cmpint(kind, ==, KP_PREVIEW_SELECTION);

  /* The mouse never let go, so the way out is the tool palette. Picking
   * another tool has to drop the band and stop the old tool's drag. */
  kp_canvas_set_tool(c, kp_tool_find("pen"));
  kp_canvas_get_preview(c, &kind, &band);
  g_assert_cmpint(kind, ==, KP_PREVIEW_NONE);
  g_assert_false(kp_tool_find("select")->dragging);

  /* Moving the pointer with no button held must not drag anything around. */
  kp_canvas_motion(c, 60, 50);
  kp_canvas_motion(c, 20, 20);
  g_assert_false(kp_canvas_has_selection(c));
  g_assert_false(kp_tool_find("pen")->dragging);

  /* Back to the select tool. A press that lands while a drag is still open
   * closes that one first, at the point the pointer last reached, so two
   * strokes never share one half-built state. */
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_press(c, 5, 5, 1);
  kp_canvas_motion(c, 25, 15);            /* never released */
  kp_canvas_press(c, 50, 40, 1);          /* arrives mid-drag */
  g_assert_true(kp_canvas_has_selection(c));
  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 5);
  g_assert_cmpint(sel.y, ==, 5);
  g_assert_cmpint(sel.w, ==, 21);
  g_assert_cmpint(sel.h, ==, 11);

  /* and the new drag owns the selection from here on */
  kp_canvas_motion(c, 70, 50);
  kp_canvas_release(c, 70, 50);
  sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 50);
  g_assert_cmpint(sel.y, ==, 40);
  g_assert_cmpint(sel.w, ==, 21);
  g_assert_cmpint(sel.h, ==, 11);
  g_assert_false(kp_tool_find("select")->dragging);

  g_object_unref(c);
  kp_image_free(img);
}

/* KolourPaint's grab squares are a screen measure, not an image one, and a
 * selection has to be big enough to carry them. */
static void
test_select_handle_sizes(void)
{
  KpRect g[8], p[8];

  /* 9 px at 100% zoom */
  g_assert_cmpint(kp_selection_handles((KpRect){ 0, 0, 100, 100 }, 1.0, g), ==, 9);
  /* a 44 px selection cannot carry five 9 px handles, so they shrink one at a
   * time until it can */
  g_assert_cmpint(kp_selection_handles((KpRect){ 0, 0, 44, 44 }, 1.0, g), ==, 8);
  /* and below one pixel per five of handle there are none at all, which is what
   * keeps a tiny selection movable */
  g_assert_cmpint(kp_selection_handles((KpRect){ 0, 0, 4, 4 }, 1.0, g), ==, 0);
  /* the side stays 9 screen px when you zoom in - 3 image px at 400% */
  g_assert_cmpint(kp_selection_handles((KpRect){ 0, 0, 100, 100 }, 4.0, g), ==, 3);

  /* painted a pixel smaller than the area that grabs at 150% and below */
  g_assert_cmpint(kp_selection_handles_drawn((KpRect){ 0, 0, 100, 100 }, 1.0, p), ==, 9);
  g_assert_cmpint(p[0].w, ==, 8);
  g_assert_cmpint(p[0].h, ==, 8);
  g_assert_cmpint(kp_selection_handles_drawn((KpRect){ 0, 0, 100, 100 }, 2.0, p), ==, 5);
  g_assert_cmpint(p[0].w, ==, 5);

  /* the corners take precedence where the squares overlap */
  KpRect sel = { 0, 0, 20, 20 };
  g_assert_cmpint(kp_selection_handles(sel, 1.0, g), ==, 4);
  g_assert_cmpint(kp_selection_handle_at(sel, 1.0, g[7].x, g[7].y),
                  ==, KP_HANDLE_BOTTOM | KP_HANDLE_RIGHT);
  g_assert_cmpint(kp_selection_handle_at(sel, 1.0, g[7].x + 1, g[7].y + 1),
                  ==, KP_HANDLE_BOTTOM | KP_HANDLE_RIGHT);
  g_assert_cmpint(kp_selection_handle_at(sel, 1.0, 10, 0), ==, KP_HANDLE_TOP);
  g_assert_cmpint(kp_selection_handle_at(sel, 1.0, 100, 100), ==, KP_HANDLE_NONE);

  /* A thin selection: its corner and edge squares overlap, and the corner wins
   * - "Favour the bottom & right and the corners". */
  KpRect thin = { 0, 0, 6, 100 };
  g_assert_cmpint(kp_selection_handles(thin, 1.0, g), ==, 9);
  g_assert_cmpint(kp_selection_handle_at(thin, 1.0, 5, 0),
                  ==, KP_HANDLE_TOP | KP_HANDLE_RIGHT);
}

/* KolourPaint's selection is not just a border: it has eight grab squares you
 * can drag (kpView::selectionResizeHandlesViewRegion), the pointer changes
 * shape over each of them (setCursorResizeScale), over the selection itself
 * (Qt::SizeAllCursor), and nowhere else (crosshair). */
static void
test_select_handles_resize(void)
{
  KpImage *img = kp_image_new(100, 80);
  KpCanvas *c = make_canvas(img, "select");
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 40, 30 });

  KpRect h[8];
  int a = kp_selection_handles(kp_canvas_get_selection(c), 1.0, h);
  g_assert_cmpint(a, >, 0);                  /* 40 x 30 is large enough */

  /* The pointer says what a press would do. */
  kp_canvas_motion(c, h[7].x + a / 2, h[7].y + a / 2);      /* bottom right */
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(c))),
                  ==, "nwse-resize");
  kp_canvas_motion(c, h[2].x + a / 2, h[2].y + a / 2);      /* top right    */
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(c))),
                  ==, "nesw-resize");
  kp_canvas_motion(c, h[6].x + a / 2, h[6].y + a / 2);      /* bottom       */
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(c))),
                  ==, "ns-resize");
  kp_canvas_motion(c, h[4].x + a / 2, h[4].y + a / 2);      /* right        */
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(c))),
                  ==, "ew-resize");
  kp_canvas_motion(c, 30, 25);                              /* inside       */
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(c))),
                  ==, "move");
  kp_canvas_motion(c, 90, 70);                              /* outside      */
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(c))),
                  ==, "crosshair");

  /* The bottom-right handle: the opposite corner stays where it was. */
  int hx = h[7].x + a / 2, hy = h[7].y + a / 2;
  kp_canvas_press(c, hx, hy, 1);
  kp_canvas_motion(c, hx + 10, hy + 5);
  kp_canvas_release(c, hx + 10, hy + 5);

  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 10);
  g_assert_cmpint(sel.y, ==, 10);
  g_assert_cmpint(sel.w, ==, 50);
  g_assert_cmpint(sel.h, ==, 35);

  /* The top-left handle: this time the origin moves and the far corner does
   * not. */
  kp_selection_handles(sel, 1.0, h);
  kp_canvas_press(c, h[0].x + a / 2, h[0].y + a / 2, 1);
  kp_canvas_motion(c, h[0].x + a / 2 + 5, h[0].y + a / 2 + 5);
  kp_canvas_release(c, h[0].x + a / 2 + 5, h[0].y + a / 2 + 5);

  sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 15);
  g_assert_cmpint(sel.y, ==, 15);
  g_assert_cmpint(sel.w, ==, 45);
  g_assert_cmpint(sel.h, ==, 30);

  /* A handle cannot be dragged past the corner it is facing, and not off the
   * canvas either. */
  kp_selection_handles(sel, 1.0, h);
  kp_canvas_press(c, h[7].x + a / 2, h[7].y + a / 2, 1);
  kp_canvas_motion(c, 0, 0);
  kp_canvas_release(c, 0, 0);
  sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.w, ==, 1);
  g_assert_cmpint(sel.h, ==, 1);

  kp_canvas_set_selection(c, (KpRect){ 90, 60, 10, 20 });
  kp_selection_handles(kp_canvas_get_selection(c), 1.0, h);
  kp_canvas_press(c, h[7].x + a / 2, h[7].y + a / 2, 1);
  kp_canvas_motion(c, 200, 200);
  kp_canvas_release(c, 200, 200);
  sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x + sel.w, <=, 100);
  g_assert_cmpint(sel.y + sel.h, <=, 80);

  /* A press inside the selection, away from any handle, still moves it. */
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 40, 30 });
  kp_canvas_press(c, 30, 25, 1);
  kp_canvas_motion(c, 40, 35);
  kp_canvas_release(c, 40, 35);
  sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 20);
  g_assert_cmpint(sel.y, ==, 20);
  g_assert_cmpint(sel.w, ==, 40);
  g_assert_cmpint(sel.h, ==, 30);

  /* A selection too small for handles stays movable. */
  kp_canvas_set_selection(c, (KpRect){ 10, 10, 4, 4 });
  g_assert_cmpint(kp_selection_handles(kp_canvas_get_selection(c), 1.0, h), ==, 0);
  kp_canvas_press(c, 11, 11, 1);
  kp_canvas_motion(c, 21, 21);
  kp_canvas_release(c, 21, 21);
  g_assert_cmpint(kp_canvas_get_selection(c).x, ==, 20);

  g_object_unref(c);
  kp_image_free(img);
}

/* Resizing a selection that has pixels - a floating one - resizes the pixels
 * with it, which is kpToolSelectionResizeScaleCommand::resizeAndMoveTo(). */
static void
test_select_resize_scales_the_pixels(void)
{
  KpImage *img = kp_image_new(60, 40);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 20, 10 }, kp_color_new(255, 0, 0, 255));
  KpCanvas *c = make_canvas(img, "select");
  kp_canvas_set_zoom(c, 1.0);

  kp_canvas_set_selection(c, (KpRect){ 0, 0, 20, 10 });
  kp_canvas_press(c, 10, 5, 1);              /* lift the pixels */
  kp_canvas_motion(c, 30, 25);
  kp_canvas_release(c, 30, 25);
  g_assert_true(kp_canvas_has_floating(c));

  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 20);
  g_assert_cmpint(sel.y, ==, 20);

  KpRect h[8];
  int a = kp_selection_handles(sel, 1.0, h);
  g_assert_cmpint(a, >, 0);

  kp_canvas_press(c, h[7].x + a / 2, h[7].y + a / 2, 1);
  kp_canvas_motion(c, h[7].x + a / 2 + 20, h[7].y + a / 2 + 10);
  kp_canvas_release(c, h[7].x + a / 2 + 20, h[7].y + a / 2 + 10);

  sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.w, ==, 40);
  g_assert_cmpint(sel.h, ==, 20);

  KpImage *float_img = kp_canvas_peek_floating(c);
  g_assert_nonnull(float_img);
  g_assert_cmpint(kp_image_width(float_img), ==, 40);
  g_assert_cmpint(kp_image_height(float_img), ==, 20);

  g_object_unref(c);
  kp_image_free(img);
}

/* Escape with a selection up and nothing being dragged deselects -
 * kpAbstractSelectionTool::keyPressEvent() - and the arrow keys nudge the
 * selection a pixel at a time. */
static void
test_select_escape_and_arrows(void)
{
  KpImage *img = kp_image_new(60, 40);
  KpCanvas *c = make_canvas(img, "select");
  kp_canvas_set_zoom(c, 1.0);

  kp_canvas_set_selection(c, (KpRect){ 5, 5, 20, 20 });

  g_assert_true(kp_canvas_key(c, GDK_KEY_Right, NULL));
  g_assert_true(kp_canvas_key(c, GDK_KEY_Down, NULL));
  KpRect sel = kp_canvas_get_selection(c);
  g_assert_cmpint(sel.x, ==, 6);
  g_assert_cmpint(sel.y, ==, 6);
  g_assert_cmpint(sel.w, ==, 20);
  g_assert_cmpint(sel.h, ==, 20);

  g_assert_true(kp_canvas_key(c, GDK_KEY_Escape, NULL));
  g_assert_false(kp_canvas_has_selection(c));

  /* Escape with nothing selected is not the select tool's to answer. */
  g_assert_false(kp_canvas_key(c, GDK_KEY_Escape, NULL));

  /* Escape in the middle of a drag leaves the drag alone. (The band
   * starts at (15,5): (5,5) is on the canvas NW resize handle now, and
   * Escape during a resize drag abandons it instead - see
   * /ui/canvas-resize-handles.) */
  kp_canvas_press(c, 15, 5, 1);
  kp_canvas_motion(c, 25, 25);
  g_assert_false(kp_canvas_key(c, GDK_KEY_Escape, NULL));
  kp_canvas_release(c, 25, 25);
  g_assert_true(kp_canvas_has_selection(c));

  g_object_unref(c);
  kp_image_free(img);
}

/* Delete and Cut destroy the selection: afterwards there is nothing selected,
 * the ants are gone, and the Edit items that need a selection are greyed out
 * again. */
static void
test_delete_drops_the_selection(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint.test.drop",
                                            G_APPLICATION_NON_UNIQUE);
  g_assert_true(g_application_register(G_APPLICATION(app), NULL, NULL));

  KpWindow *win = make_test_window(app);
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);

  KpImage *img = kp_document_image(doc);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 40, 30 }, kp_color_new(255, 0, 0, 255));
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_zoom(c, 1.0);
  kp_canvas_set_selection(c, (KpRect){ 5, 5, 20, 20 });

  g_action_activate(win_action(GTK_WIDGET(win), "delete-selection"), NULL);

  g_assert_false(kp_canvas_has_selection(c));
  g_assert_cmpuint(kp_image_get_color(img, 10, 10).a, ==, 0);

  /* no ants left on the canvas */
  cairo_surface_t *shot = kp_canvas_render(c, 40, 30);
  cairo_surface_flush(shot);
  int blue, yellow;
  count_ants(shot, 0, 0, 39, 29, &blue, &yellow);
  cairo_surface_destroy(shot);
  g_assert_cmpint(blue, ==, 0);
  g_assert_cmpint(yellow, ==, 0);

  /* and Cut does the same, after copying */
  kp_canvas_set_selection(c, (KpRect){ 0, 0, 10, 10 });
  g_action_activate(win_action(GTK_WIDGET(win), "cut"), NULL);
  g_assert_false(kp_canvas_has_selection(c));

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

/* The selection belongs to the Selection tool. Ctrl+A lands in that tool, and
 * picking any other tool drops the selection - as it does in KolourPaint, where
 * kpAbstractSelectionTool::end() calls deselectSelection() on the way out - with
 * floating pixels landing on the canvas rather than vanishing with it. */
static void
test_selection_follows_the_tool(void)
{
  g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL);

  AdwApplication *app = g_object_new(adw_application_get_type(),
                                     "application-id", "org.kpaint.TestSelFollowsTool",
                                     "flags", G_APPLICATION_NON_UNIQUE, NULL);
  g_application_register(G_APPLICATION(app), NULL, NULL);
  KpWindow *win = make_test_window(app);
  KpCanvas *c = kp_window_get_canvas(win);
  KpDocument *doc = kp_window_get_document(win);

  KpColor white = kp_color_new(255, 255, 255, 255), red = kp_color_new(255, 0, 0, 255);
  KpImage *img = kp_image_new(40, 30);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 40, 30 }, white);
  kp_image_fill_rect(img, (KpRect){ 2, 2, 4, 4 }, red);
  kp_document_set_image(doc, img);
  kp_canvas_set_image(c, img);
  kp_canvas_set_zoom(c, 1.0);

  /* Start in the pen. Ctrl+A selects the whole image and switches to the tool
   * that can move, resize and drop what was just selected. */
  kp_canvas_set_tool(c, kp_tool_find("pen"));
  g_action_activate(win_action(GTK_WIDGET(win), "select-all"), NULL);
  g_assert_true(kp_canvas_has_selection(c));
  g_assert_cmpstr(kp_canvas_get_tool(c)->id, ==, "select");

  /* Pick the pen back up and the selection is gone - no border left sitting
   * over a tool that will not do anything with it. */
  g_action_activate(win_action(GTK_WIDGET(win), "tool"), g_variant_new_string("pen"));
  g_assert_cmpstr(kp_canvas_get_tool(c)->id, ==, "pen");
  g_assert_false(kp_canvas_has_selection(c));

  cairo_surface_t *shot = kp_canvas_render(c, 40, 30);
  cairo_surface_flush(shot);
  int ants_blue, ants_yellow;
  count_ants(shot, 0, 0, 39, 29, &ants_blue, &ants_yellow);
  cairo_surface_destroy(shot);
  g_assert_cmpint(ants_blue, ==, 0);
  g_assert_cmpint(ants_yellow, ==, 0);

  /* A selection that was dragged around is floating. Switching tools puts
   * those pixels down where they were dragged to; it does not throw them away. */
  kp_canvas_set_tool(c, kp_tool_find("select"));
  kp_canvas_set_selection(c, (KpRect){ 2, 2, 4, 4 });
  kp_canvas_press(c, 3, 3, 1);
  kp_canvas_motion(c, 13, 13);
  kp_canvas_release(c, 13, 13);
  g_assert_true(kp_canvas_has_floating(c));

  g_action_activate(win_action(GTK_WIDGET(win), "tool"), g_variant_new_string("pen"));
  g_assert_false(kp_canvas_has_floating(c));
  g_assert_false(kp_canvas_has_selection(c));

  KpImage *image = kp_document_image(doc);
  g_assert_true(kp_color_equal(kp_image_get_color(image, 12, 12), red));
  g_assert_cmpint(kp_image_get_color(image, 2, 2).a, ==, 0);   /* the hole it left */

  /* It is the selection appearing that switches, not the shortcut: any
   * selection put on the canvas asks for the tool that can use it, the way
   * kpDocument::setSelection() asks kpDocumentEnvironment::switchToCompatibleTool(). */
  kp_canvas_set_tool(c, kp_tool_find("pen"));
  kp_canvas_set_selection(c, (KpRect){ 0, 0, 10, 10 });
  g_assert_cmpstr(kp_canvas_get_tool(c)->id, ==, "select");

  gtk_window_destroy(GTK_WINDOW(win));
  g_object_unref(app);
}

int
main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);

  /* gtk_init() aborts without a display; gtk_init_check() lets us skip. */
  if (!gtk_init_check()) {
    g_print("1..0 # SKIP no display available\n");
    return 0;
  }

  hist = kp_history_new(4 * 1024 * 1024);

  g_test_add_func("/ui/rect/drag", test_rect_drag);
  g_test_add_func("/ui/rect/off-image", test_rect_off_image);
  g_test_add_func("/ui/rect/click", test_rect_click);
  g_test_add_func("/ui/pen/undo", test_pen_drag_and_undo);
  g_test_add_func("/ui/polygon", test_polygon_tool);
  g_test_add_func("/ui/polygon/finish-other-button", test_polygon_finish_other_button);
  g_test_add_func("/ui/curve", test_curve_tool);
  g_test_add_func("/ui/select/transforms", test_selection_transforms);
  g_test_add_func("/ui/select/skew", test_selection_skew);
  g_test_add_func("/ui/rotate/menu-click", test_rotate_menu_click);
  g_test_add_func("/ui/rotate/dialog", test_rotate_dialog);
  g_test_add_func("/ui/touch-wiring", test_touch_wiring);
  g_test_add_func("/ui/touch/select-drag", test_touch_select_drag);
  g_test_add_func("/ui/export-dialog", test_export_dialog);
  g_test_add_func("/ui/app-instances", test_app_instances);
  g_test_add_func("/ui/select/stipple-zoom", test_stipple_at_zoom);
  g_test_add_func("/ui/canvas-resize-handles", test_canvas_resize_handles);
  g_test_add_func("/ui/select/context-menu", test_selection_context_menu);
  g_test_add_func("/ui/resize-dialog", test_resize_dialog);
  g_test_add_func("/ui/shift-constraints", test_shift_constraints);
  g_test_add_func("/ui/shape-preview", test_shape_preview_matches_commit);
  g_test_add_func("/ui/select/drag-trace", test_select_drag_leaves_no_trace);
  g_test_add_func("/ui/unsaved-changes", test_unsaved_changes);
  g_test_add_func("/ui/zoomed-coordinates", test_zoomed_coordinates);
  g_test_add_func("/ui/picker", test_picker_is_a_point_tool);
  g_test_add_func("/ui/window", test_window_end_to_end);
  g_test_add_func("/ui/tool-palette-exclusive", test_tool_palette_is_exclusive);
  g_test_add_func("/ui/layout-and-fill", test_layout_and_fill_after_frame);
  g_test_add_func("/ui/header-title", test_header_title);
  g_test_add_func("/ui/image-actions", test_image_actions);
  g_test_add_func("/ui/clipboard", test_clipboard_roundtrip);
  g_test_add_func("/ui/select/drag-twice", test_drag_twice_leaves_one_hole);
  g_test_add_func("/ui/paste/undo-lands", test_paste_undo_lands_it);
  g_test_add_func("/ui/drag/rendered", test_drag_renders_at_the_cursor);
  g_test_add_func("/ui/select/rubber-band", test_rubber_band_is_visible);
  g_test_add_func("/ui/select/lost-release", test_drag_that_never_ended);
  g_test_add_func("/ui/select/handles", test_select_handles_resize);
  g_test_add_func("/ui/select/handle-sizes", test_select_handle_sizes);
  g_test_add_func("/ui/select/resize-pixels", test_select_resize_scales_the_pixels);
  g_test_add_func("/ui/select/escape", test_select_escape_and_arrows);
  g_test_add_func("/ui/select/delete-drops", test_delete_drops_the_selection);
  g_test_add_func("/ui/select/follows-tool", test_selection_follows_the_tool);
  g_test_add_func("/ui/paste/grows-canvas", test_paste_grows_canvas);
  g_test_add_func("/ui/effects", test_effects);
  g_test_add_func("/ui/effects-dialog", test_effects_dialog);
  g_test_add_func("/ui/color-buttons", test_color_buttons);
  g_test_add_func("/ui/picker/color-buttons", test_picker_updates_color_buttons);
  g_test_add_func("/ui/text", test_text_tool);
  g_test_add_func("/ui/options", test_options_drive_the_tool);
  g_test_add_func("/ui/paste/fallback", test_paste_falls_back_to_our_own_copy);
  g_test_add_func("/ui/zoom-ladder", test_zoom_ladder);
  g_test_add_func("/ui/zoom/fit-joins-ladder", test_zoom_fit_joins_the_ladder);
  g_test_add_func("/ui/zoom/under-cursor", test_zoom_keeps_the_point_under_the_cursor);
  g_test_add_func("/ui/accelerators", test_accelerators);
  g_test_add_func("/ui/zoom/menu", test_zoom_menu_offers_the_ladder);

  int status = g_test_run();
  kp_history_free(hist);
  return status;
}

