/* Core unit tests - no display required, which is the point of keeping the
 * engine GTK-free.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <glib.h>
#include <string.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <unistd.h>
#include "kp-color.h"
#include "kp-image.h"
#include "kp-command.h"
#include "kp-tool.h"
#include "kp-document.h"
#include "kp-effects.h"
#include "kp-export.h"
#include <gdk-pixbuf/gdk-pixbuf.h>

/* ------------------------------------------------------------------ color */

static void
test_color(void)
{
  KpColor c = kp_color_new(10, 200, 255, 255);
  g_assert_true(kp_color_equal(c, kp_color_from_premul(kp_color_to_premul(c))));

  /* fully transparent round-trips to transparent */
  KpColor t = kp_color_from_premul(kp_color_to_premul(KP_COLOR_TRANSPARENT));
  g_assert_cmpuint(t.a, ==, 0);

  /* similarity metric: max channel delta */
  KpColor a = kp_color_new(100, 100, 100, 255);
  KpColor b = kp_color_new(104, 98, 100, 255);
  g_assert_cmpint(kp_color_distance(a, b), ==, 4);
  g_assert_false(kp_color_similar(a, b, 3));
  g_assert_true(kp_color_similar(a, b, 4));

  KpColor parsed;
  g_assert_true(kp_color_from_string("#ff8000", &parsed));
  g_assert_cmpuint(parsed.r, ==, 255);
  g_assert_cmpuint(parsed.g, ==, 128);
  g_assert_cmpuint(parsed.b, ==, 0);
  g_assert_cmpuint(parsed.a, ==, 255);
  g_assert_false(kp_color_from_string("nonsense", &parsed));
}

/* ------------------------------------------------------------------ image */

static void
test_image_basics(void)
{
  KpImage *img = kp_image_new(10, 10);
  g_assert_nonnull(img);
  g_assert_cmpint(kp_image_width(img), ==, 10);
  g_assert_cmpint(kp_image_height(img), ==, 10);
  g_assert_cmpuint(kp_image_size_in_bytes(img), >=, 400);

  /* a fresh image is transparent */
  g_assert_cmpuint(kp_image_get_color(img, 0, 0).a, ==, 0);

  kp_image_clear(img, kp_color_new(255, 0, 0, 255));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 9, 9), kp_color_new(255, 0, 0, 255)));

  kp_image_set_color(img, 3, 4, kp_color_new(0, 0, 255, 255));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 3, 4), kp_color_new(0, 0, 255, 255)));

  /* out of bounds writes are ignored, reads are transparent */
  kp_image_set_color(img, -1, 0, kp_color_new(0, 255, 0, 255));
  kp_image_set_color(img, 100, 100, kp_color_new(0, 255, 0, 255));
  g_assert_cmpuint(kp_image_get_color(img, -5, 2).a, ==, 0);

  kp_image_free(img);
}

static void
test_flood_fill(void)
{
  KpImage *img = kp_image_new(10, 10);
  kp_image_fill_rect(img, (KpRect){ 2, 2, 4, 4 }, kp_color_new(255, 0, 0, 255));

  KpRect dirty;
  int changed = kp_image_flood_fill(img, 3, 3, kp_color_new(0, 0, 255, 255), 0, &dirty);
  g_assert_cmpint(changed, ==, 16);
  g_assert_cmpint(dirty.x, ==, 2);
  g_assert_cmpint(dirty.y, ==, 2);
  g_assert_cmpint(dirty.w, ==, 4);
  g_assert_cmpint(dirty.h, ==, 4);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 5, 5), kp_color_new(0, 0, 255, 255)));
  g_assert_cmpuint(kp_image_get_color(img, 0, 0).a, ==, 0);

  /* filling with a similar color must be a no-op, not an infinite loop */
  g_assert_cmpint(kp_image_flood_fill(img, 5, 5, kp_color_new(0, 0, 255, 255), 0, &dirty), ==, 0);

  /* similarity pulls in near-miss pixels */
  KpImage *grad = kp_image_new(8, 1);
  for (int x = 0; x < 8; x++)
    kp_image_set_color(grad, x, 0, kp_color_new(100 + x, 100, 100, 255));
  changed = kp_image_flood_fill(grad, 0, 0, kp_color_new(0, 255, 0, 255), 3, &dirty);
  g_assert_cmpint(changed, ==, 4);          /* 100..103 are within 3 of 100 */
  g_assert_cmpint(kp_image_get_color(grad, 4, 0).g, ==, 100);

  kp_image_free(img);
  kp_image_free(grad);
}

static void
test_transforms(void)
{
  KpImage *img = kp_image_new(2, 1);
  kp_image_set_color(img, 0, 0, kp_color_new(255, 0, 0, 255));
  kp_image_set_color(img, 1, 0, kp_color_new(0, 0, 255, 255));

  kp_image_flip(img, TRUE);
  g_assert_cmpuint(kp_image_get_color(img, 0, 0).b, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 1, 0).r, ==, 255);

  KpImage *big = kp_image_scaled(img, 4, 2, FALSE);
  g_assert_cmpint(kp_image_width(big), ==, 4);
  g_assert_cmpint(kp_image_height(big), ==, 2);
  g_assert_cmpuint(kp_image_get_color(big, 0, 1).b, ==, 255);
  kp_image_free(big);

  /* blit copies the source rectangle only - note img was flipped above, so
   * blue is at (0,0) and red at (1,0) */
  KpImage *dst = kp_image_new(4, 4);
  kp_image_clear(dst, kp_color_new(7, 7, 7, 255));
  kp_image_blit(dst, img, 1, 2, TRUE);
  g_assert_cmpuint(kp_image_get_color(dst, 1, 2).b, ==, 255);
  g_assert_cmpuint(kp_image_get_color(dst, 2, 2).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(dst, 3, 3).r, ==, 7);   /* untouched */
  g_assert_cmpuint(kp_image_get_color(dst, 0, 0).r, ==, 7);
  kp_image_free(dst);

  kp_image_free(img);
}

/* --------------------------------------------------------------- history */

static void
test_history(void)
{
  KpImage *img = kp_image_new(4, 4);
  KpHistory *h = kp_history_new(KP_HISTORY_DEFAULT_BUDGET);
  KpRect r = { 0, 0, 4, 4 };

  g_assert_false(kp_history_can_undo(h));

  guint32 *old = kp_image_region_get(img, r);
  kp_image_clear(img, kp_color_new(1, 2, 3, 255));
  guint32 *new = kp_image_region_get(img, r);
  kp_history_push(h, kp_command_region_new("Clear", r, old, new));
  g_free(old);
  g_free(new);

  g_assert_true(kp_history_can_undo(h));
  g_assert_cmpstr(kp_history_undo_name(h), ==, "Clear");
  g_assert_false(kp_history_can_redo(h));

  kp_history_undo(h, &img);
  g_assert_cmpuint(kp_image_get_color(img, 2, 2).a, ==, 0);
  g_assert_true(kp_history_can_redo(h));

  kp_history_redo(h, &img);
  g_assert_cmpuint(kp_image_get_color(img, 2, 2).r, ==, 1);

  /* redoing the only command empties the redo branch */
  g_assert_false(kp_history_can_redo(h));
  old = kp_image_region_get(img, r);
  kp_image_clear(img, kp_color_new(9, 9, 9, 255));
  new = kp_image_region_get(img, r);
  kp_history_push(h, kp_command_region_new("Clear 2", r, old, new));
  g_free(old);
  g_free(new);
  g_assert_false(kp_history_can_redo(h));
  g_assert_cmpuint(kp_history_undo_depth(h), ==, 2);

  kp_history_free(h);
  kp_image_free(img);
}

static void
test_history_budget(void)
{
  KpImage *img = kp_image_new(32, 32);
  KpHistory *h = kp_history_new(20000);
  KpRect r = { 0, 0, 32, 32 };

  for (int i = 0; i < 40; i++) {
    guint32 *old = kp_image_region_get(img, r);
    kp_image_clear(img, kp_color_new(i, i, i, 255));
    guint32 *new = kp_image_region_get(img, r);
    kp_history_push(h, kp_command_region_new("Clear", r, old, new));
    g_free(old);
    g_free(new);
  }

  /* Each command costs 32*32*2*4 = 8192 bytes of pixel buffers, so a 20000 byte
   * budget keeps a couple of them and drops the rest. The budget is soft: it
   * always keeps at least the newest command. */
  g_assert_cmpuint(kp_history_undo_depth(h), <, 40);
  g_assert_cmpuint(kp_history_undo_depth(h), >, 0);
  g_assert_cmpuint(kp_history_undo_depth(h), <=, 3);
  g_assert_cmpuint(kp_history_memory_used(h), <=, 20000 + 8192);

  /* undoing everything that is left must leave a coherent image */
  while (kp_history_can_undo(h))
    kp_history_undo(h, &img);
  KpColor c = kp_image_get_color(img, 0, 0);
  g_assert_cmpuint(c.a, ==, 255);
  g_assert_true(kp_color_equal(c, kp_image_get_color(img, 31, 31)));

  kp_history_free(h);
  kp_image_free(img);
}

/* ----------------------------------------------------------------- tools */

static int changed_count;
static KpColor picked_color;

static void
ctx_changed(KpToolContext *ctx) { (void) ctx; changed_count++; }

static void
ctx_picked(KpToolContext *ctx, KpColor c) { (void) ctx; picked_color = c; }

static void
test_tools(void)
{
  KpImage *img = kp_image_new(20, 20);
  KpHistory *h = kp_history_new(KP_HISTORY_DEFAULT_BUDGET);

  KpToolContext ctx = { 0 };
  ctx.image = img;
  ctx.history = h;
  ctx.primary = kp_color_new(255, 0, 0, 255);
  ctx.secondary = kp_color_new(0, 0, 255, 255);
  ctx.brush_width = 3;
  ctx.similarity = 0;
  ctx.changed = ctx_changed;
  ctx.picked = ctx_picked;

  g_assert_nonnull(kp_tool_find("pen"));
  g_assert_nonnull(kp_tool_find("fill"));
  g_assert_null(kp_tool_find("nope"));

  /* pen stroke draws and is undoable as one command */
  KpTool *pen = kp_tool_find("pen");
  changed_count = 0;
  pen->begin(pen, &ctx, 5, 5, 1);
  pen->update(pen, &ctx, 10, 5);
  pen->end(pen, &ctx, 14, 5);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 8, 5).r, ==, 255);
  g_assert_cmpuint(kp_history_undo_depth(h), ==, 1);

  kp_history_undo(h, &img);
  /* corners as well as the middle: the command buffer is a packed rectangle,
   * so a wrong row stride shows up only away from the first row */
  g_assert_cmpuint(kp_image_get_color(ctx.image, 4, 4).a, ==, 0);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 15, 6).a, ==, 0);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 8, 5).a, ==, 0);
  kp_history_redo(h, &img);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 4, 4).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 15, 6).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 8, 5).r, ==, 255);

  /* flood fill from a transparent seed */
  KpTool *fill = kp_tool_find("fill");
  fill->clicked(fill, &ctx, 0, 0, 1);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 0, 19).r, ==, 255);
  g_assert_cmpuint(kp_history_undo_depth(h), ==, 2);
  kp_history_undo(h, &img);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 0, 19).a, ==, 0);

  /* right button uses the secondary color */
  fill->clicked(fill, &ctx, 0, 0, 3);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 19, 19).b, ==, 255);

  /* picker reads back into the context */
  KpTool *picker = kp_tool_find("picker");
  picker->clicked(picker, &ctx, 19, 19, 1);
  g_assert_cmpuint(ctx.primary.b, ==, 255);

  /* eraser removes pixels */
  KpTool *eraser = kp_tool_find("eraser");
  eraser->begin(eraser, &ctx, 19, 19, 1);
  eraser->end(eraser, &ctx, 19, 19);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 19, 19).a, ==, 0);

  /* rectangle preview + commit. primary is blue now - the picker above
   * overwrote it - so the filled shape must be blue. */
  KpTool *rect = kp_tool_find("rect");
  ctx.fill_shapes = TRUE;
  rect->begin(rect, &ctx, 2, 2, 1);
  rect->update(rect, &ctx, 8, 8);
  rect->end(rect, &ctx, 8, 8);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 5, 5).b, ==, 255);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 5, 5).r, ==, 0);
  /* undo the rectangle and the pen stroke underneath is back */
  kp_history_undo(h, &img);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 5, 5).r, ==, 255);

  kp_history_free(h);
  kp_image_free(img);
}

/* -------------------------------------------------------------- document */

/* A paste or a dragged selection is laid over the canvas; what shows through
 * its transparent parts has to stay. Putting a background patch back is the
 * opposite: it replaces what is on top of it. */
static void
test_blit_modes(void)
{
  KpColor blue = kp_color_new(0, 0, 255, 255), red = kp_color_new(255, 0, 0, 255);
  KpImage *dst = kp_image_new(4, 4);
  kp_image_fill_rect(dst, (KpRect){ 0, 0, 4, 4 }, blue);

  KpImage *src = kp_image_new(2, 2);            /* empty except one red pixel */
  kp_image_fill_rect(src, (KpRect){ 1, 1, 1, 1 }, red);

  kp_image_blit(dst, src, 1, 1, FALSE);         /* over */
  g_assert_true(kp_color_equal(kp_image_get_color(dst, 2, 2), red));
  g_assert_true(kp_color_equal(kp_image_get_color(dst, 1, 1), blue));   /* not erased */

  kp_image_blit(dst, src, 1, 1, TRUE);          /* replace */
  g_assert_cmpuint(kp_image_get_color(dst, 1, 1).a, ==, 0);
  g_assert_true(kp_color_equal(kp_image_get_color(dst, 2, 2), red));

  kp_image_free(dst);
  kp_image_free(src);
}

static void
test_extended(void)
{
  KpColor red = kp_color_new(255, 0, 0, 255);
  KpImage *img = kp_image_new(4, 4);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 4, 4 }, red);

  KpImage *big = kp_image_extended(img, 6, 5);
  g_assert_cmpint(kp_image_width(big), ==, 6);
  g_assert_cmpint(kp_image_height(big), ==, 5);
  g_assert_true(kp_color_equal(kp_image_get_color(big, 3, 3), red));
  g_assert_cmpuint(kp_image_get_color(big, 4, 0).a, ==, 0);   /* new area is empty */
  g_assert_cmpuint(kp_image_get_color(big, 5, 4).a, ==, 0);

  KpImage *small = kp_image_extended(img, 2, 2);
  g_assert_cmpint(kp_image_width(small), ==, 2);
  g_assert_true(kp_color_equal(kp_image_get_color(small, 1, 1), red));

  g_assert_null(kp_image_extended(img, 0, 4));

  kp_image_free(big);
  kp_image_free(small);
  kp_image_free(img);
}

static void
test_document(void)
{
  char *dir = g_dir_make_tmp("kpaint-test-XXXXXX", NULL);
  g_assert_nonnull(dir);

  KpDocument *doc = kp_document_new(6, 4);
  KpImage *img = kp_document_image(doc);
  kp_image_fill_rect(img, (KpRect){ 0, 0, 3, 4 }, kp_color_new(12, 34, 56, 255));
  kp_image_set_color(img, 5, 3, kp_color_new(200, 100, 50, 128));

  g_assert_cmpstr(kp_document_format_for_path("a.PNG"), ==, "png");
  g_assert_cmpstr(kp_document_format_for_path("a.bmp"), ==, "bmp");
  g_assert_cmpstr(kp_document_format_for_path("a.jpg"), ==, "jpeg");
  g_assert_cmpstr(kp_document_format_for_path("noext"), ==, "png");

  char *png = g_build_filename(dir, "roundtrip.png", NULL);
  GError *error = NULL;
  g_assert_true(kp_document_save(doc, png, &error));
  g_assert_false(kp_document_is_modified(doc));
  g_assert_cmpstr(kp_document_display_name(doc), ==, "roundtrip.png");

  kp_document_free(doc);

  KpDocument *loaded = kp_document_load(png, &error);
  g_assert_nonnull(loaded);
  KpImage *li = kp_document_image(loaded);
  g_assert_cmpint(kp_image_width(li), ==, 6);
  g_assert_cmpint(kp_image_height(li), ==, 4);
  g_assert_true(kp_color_equal(kp_image_get_color(li, 0, 0), kp_color_new(12, 34, 56, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(li, 3, 0), KP_COLOR_TRANSPARENT));
  /* semi-transparent alpha survives, the color itself is quantised */
  g_assert_cmpuint(kp_image_get_color(li, 5, 3).a, ==, 128);
  kp_document_free(loaded);

  char *bmp = g_build_filename(dir, "roundtrip.bmp", NULL);
  doc = kp_document_new(4, 4);
  kp_image_clear(kp_document_image(doc), kp_color_new(1, 2, 3, 255));
  g_assert_true(kp_document_save(doc, bmp, &error));
  loaded = kp_document_load(bmp, &error);
  g_assert_nonnull(loaded);
  g_assert_true(kp_color_equal(kp_image_get_color(kp_document_image(loaded), 2, 2),
                               kp_color_new(1, 2, 3, 255)));
  kp_document_free(loaded);
  kp_document_free(doc);

  /* a bogus path must fail cleanly */
  loaded = kp_document_load("/nonexistent/nope.png", &error);
  g_assert_null(loaded);
  g_clear_error(&error);

  remove(png);
  remove(bmp);
  rmdir(dir);
  g_free(png);
  g_free(bmp);
  g_free(dir);
}

static void
test_document_io(void)
{
  KpDocument *doc = kp_document_new(16, 12);
  KpImage *img = kp_document_image(doc);

  for (int y = 0; y < 12; y++)
    for (int x = 0; x < 16; x++)
      kp_image_set_color(img, x, y, kp_color_new(x * 16, y * 20, 128, 255));

  const char *path = "/tmp/kpaint-io-test.png";
  GError *err = NULL;
  g_assert_true(kp_document_save(doc, path, &err));
  g_assert_nonnull(kp_document_path(doc));
  g_assert_false(kp_document_is_modified(doc));

  /* Ctrl+S on an already-named file saves to kp_document_path(doc)
   * itself. That aliased the string set_path() freed before copying,
   * so the document name came back mangled after every such save. */
  kp_document_set_modified(doc, TRUE);
  g_assert_true(kp_document_save(doc, kp_document_path(doc), &err));
  g_assert_cmpstr(kp_document_path(doc), ==, path);
  g_assert_cmpstr(kp_document_display_name(doc), ==, "kpaint-io-test.png");
  g_assert_false(kp_document_is_modified(doc));
  kp_document_set_path(doc, kp_document_path(doc));
  g_assert_cmpstr(kp_document_path(doc), ==, path);

  KpDocument *back = kp_document_load(path, &err);
  g_assert_nonnull(back);
  g_assert_cmpint(kp_document_width(back), ==, 16);
  g_assert_cmpint(kp_document_height(back), ==, 12);
  g_assert_cmpuint(kp_image_get_color(kp_document_image(back), 3, 4).r, ==, 48);
  g_assert_cmpuint(kp_image_get_color(kp_document_image(back), 3, 4).g, ==, 80);
  g_assert_cmpuint(kp_image_get_color(kp_document_image(back), 15, 11).b, ==, 128);

  g_remove(path);
  kp_document_free(back);
  kp_document_free(doc);
}

/* The GUI differs from test_tools in one important way: it hands the tool a
 * live preview surface and a changed callback, and it drags across a much
 * larger canvas. That is the path that segfaulted for the user. */
static void
test_tools_preview(void)
{
  KpImage *img = kp_image_new(800, 600);
  KpHistory *h = kp_history_new(16 * 1024 * 1024);

  KpToolContext ctx = { 0 };
  ctx.image = img;
  ctx.history = h;
  ctx.primary = kp_color_new(255, 0, 0, 255);
  ctx.secondary = kp_color_new(255, 255, 255, 255);
  ctx.brush_width = 3;
  ctx.similarity = 0;
  ctx.fill_shapes = TRUE;
  ctx.changed = NULL;              /* the GUI wires a queue_draw closure here */

  KpTool *rect = kp_tool_find("rect");

  /* drag down-right, many updates */
  rect->begin(rect, &ctx, 100, 100, 1);
  for (int i = 1; i <= 20; i++)
    rect->update(rect, &ctx, 100 + i * 10, 100 + i * 5);
  rect->end(rect, &ctx, 300, 200);

  g_assert_cmpuint(kp_image_get_color(img, 200, 150).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(img, 50, 50).a, ==, 0);

  /* drag up-left (negative delta) */
  rect->begin(rect, &ctx, 400, 400, 1);
  rect->update(rect, &ctx, 350, 300);
  rect->end(rect, &ctx, 320, 280);
  g_assert_cmpuint(kp_image_get_color(img, 360, 340).r, ==, 255);

  /* a click without a drag */
  rect->begin(rect, &ctx, 500, 500, 1);
  rect->end(rect, &ctx, 500, 500);

  /* drags that run off the canvas edge */
  rect->begin(rect, &ctx, 780, 580, 1);
  rect->update(rect, &ctx, 900, 700);
  rect->end(rect, &ctx, 950, 750);

  /* undo everything, then redo it */
  while (kp_history_can_undo(h))
    kp_history_undo(h, &img);
  g_assert_cmpuint(kp_image_get_color(img, 200, 150).a, ==, 0);
  while (kp_history_can_redo(h))
    kp_history_redo(h, &img);
  g_assert_cmpuint(kp_image_get_color(img, 200, 150).r, ==, 255);

  kp_history_free(h);
  kp_image_free(img);
}

/* The canvas uses the image as a source pattern every frame, and GTK keeps the
 * drawing context (and therefore a cairo snapshot of the surface) alive past
 * the draw call. Writing pixels while that snapshot is live trips
 *   cairo_surface.c:1739: cairo_surface_mark_dirty_rectangle:
 *   Assertion `! _cairo_surface_has_snapshots (surface)' failed
 * which is the abort the user saw on Flood Fill. */
static void
test_pixel_writes_with_live_snapshot(void)
{
  KpImage *img = kp_image_new(8, 8);
  kp_image_clear(img, kp_color_new(255, 0, 0, 255));

  cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
  cairo_t *cr = cairo_create(dst);
  cairo_pattern_t *pat = cairo_pattern_create_for_surface(kp_image_surface(img));
  cairo_set_source(cr, pat);
  cairo_paint(cr);
  /* cr and pat deliberately still alive: the snapshot is live from here on */

  int changed = kp_image_flood_fill(img, 0, 0, kp_color_new(0, 255, 0, 255), 0, NULL);
  g_assert_cmpint(changed, ==, 64);
  g_assert_cmpuint(kp_image_get_color(img, 4, 4).g, ==, 255);

  /* and the other direct-write paths must survive the same situation */
  kp_image_set_color(img, 1, 1, kp_color_new(0, 0, 255, 255));
  KpRect r = { 2, 2, 3, 3 };
  guint32 *block = kp_image_region_get(img, r);
  kp_image_region_put(img, r, block);
  g_free(block);
  kp_image_flip(img, TRUE);
  KpImage *copy = kp_image_copy(img);
  g_assert_cmpuint(kp_image_get_color(copy, 6, 1).b, ==, 255);   /* (1,1) mirrored */
  kp_image_free(copy);

  cairo_pattern_destroy(pat);
  cairo_destroy(cr);
  cairo_surface_destroy(dst);
  kp_image_free(img);
}


/* ------------------------------------------------------- extract / rotate */

static gboolean
rect_eq(KpRect a, KpRect b)
{
  return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}


static void
test_extract_rotate(void)
{
  KpImage *img = kp_image_new(3, 2);
  const KpColor red = kp_color_new(255, 0, 0, 255), green = kp_color_new(0, 255, 0, 255),
              blue = kp_color_new(0, 0, 255, 255), white = kp_color_new(255, 255, 255, 255),
              black = kp_color_new(0, 0, 0, 255), gray = kp_color_new(128, 128, 128, 255);
  kp_image_set_color(img, 0, 0, red);    kp_image_set_color(img, 1, 0, green);
  kp_image_set_color(img, 2, 0, blue);   kp_image_set_color(img, 0, 1, white);
  kp_image_set_color(img, 1, 1, black);  kp_image_set_color(img, 2, 1, gray);

  /* extract: the selection/clipboard primitive */
  KpImage *cut = kp_image_extract(img, (KpRect){ 1, 0, 2, 2 });
  g_assert_nonnull(cut);
  g_assert_cmpint(kp_image_width(cut), ==, 2);
  g_assert_cmpint(kp_image_height(cut), ==, 2);
  g_assert_true(kp_color_equal(kp_image_get_color(cut, 0, 0), green));
  g_assert_true(kp_color_equal(kp_image_get_color(cut, 1, 1), gray));

  /* out-of-bounds edges are clipped rather than rejected */
  KpImage *clipped = kp_image_extract(img, (KpRect){ 2, 1, 10, 10 });
  g_assert_nonnull(clipped);
  g_assert_cmpint(kp_image_width(clipped), ==, 1);
  g_assert_cmpint(kp_image_height(clipped), ==, 1);
  g_assert_true(kp_color_equal(kp_image_get_color(clipped, 0, 0), gray));

  /* fully outside gives NULL, and the source is untouched either way */
  g_assert_null(kp_image_extract(img, (KpRect){ 5, 5, 10, 10 }));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 0), red));

  /* quarter turns. 90 CW: the top-left corner ends up top-right. */
  KpImage *cw = kp_image_rotated(img, 90);
  g_assert_cmpint(kp_image_width(cw), ==, 2);
  g_assert_cmpint(kp_image_height(cw), ==, 3);
  g_assert_true(kp_color_equal(kp_image_get_color(cw, 1, 0), red));
  g_assert_true(kp_color_equal(kp_image_get_color(cw, 0, 0), white));
  g_assert_true(kp_color_equal(kp_image_get_color(cw, 1, 2), blue));

  KpImage *ccw = kp_image_rotated(img, 270);
  g_assert_true(kp_color_equal(kp_image_get_color(ccw, 0, 0), blue));
  g_assert_true(kp_color_equal(kp_image_get_color(ccw, 1, 2), white));

  KpImage *half = kp_image_rotated(img, 180);
  g_assert_cmpint(kp_image_width(half), ==, 3);
  g_assert_cmpint(kp_image_height(half), ==, 2);
  g_assert_true(kp_color_equal(kp_image_get_color(half, 2, 1), red));

  /* four quarter turns is the identity */
  KpImage *full = kp_image_rotated(cw, 270);
  g_assert_true(kp_color_equal(kp_image_get_color(full, 0, 0), red));
  g_assert_true(kp_color_equal(kp_image_get_color(full, 2, 1), gray));

  kp_image_free(full); kp_image_free(half); kp_image_free(ccw);
  kp_image_free(cw); kp_image_free(clipped); kp_image_free(cut); kp_image_free(img);
}

/* Whole-image undo: the command owns the off-screen generation and swaps it
 * with the caller's slot, so the caller's KpImage* changes. */
static void
test_history_image_command(void)
{
  KpImage *img = kp_image_new(10, 10);
  kp_image_clear(img, kp_color_new(1, 2, 3, 255));
  KpHistory *h = kp_history_new(KP_HISTORY_DEFAULT_BUDGET);

  KpImage *cropped = kp_image_extract(img, (KpRect){ 2, 2, 5, 5 });
  KpImage *before = img;                       /* what undo has to give back */
  kp_history_push(h, kp_command_image_new("Crop To Selection", before));
  img = cropped;                               /* the document now shows the crop */

  g_assert_cmpint(kp_image_width(img), ==, 5);
  g_assert_cmpint(kp_history_undo_depth(h), ==, 1);
  /* a whole-image command is charged at the size of the image it holds */
  g_assert_cmpuint(kp_history_memory_used(h), >=, kp_image_size_in_bytes(before));

  g_assert_true(kp_history_undo(h, &img));
  g_assert_true(img == before);                /* the very same generation, no copy */
  g_assert_cmpint(kp_image_width(img), ==, 10);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 9, 9), kp_color_new(1, 2, 3, 255)));

  g_assert_true(kp_history_redo(h, &img));
  g_assert_true(img == cropped);
  g_assert_cmpint(kp_image_width(img), ==, 5);

  /* undo again: back to the full canvas, and the history must not have lost or
   * duplicated the displaced generation */
  g_assert_true(kp_history_undo(h, &img));
  g_assert_true(img == before);

  kp_history_free(h);
  kp_image_free(img);
}

/* ------------------------------------------------------------- selection */

static void
test_tool_select(void)
{
  KpImage *img = kp_image_new(20, 20);
  kp_image_clear(img, kp_color_new(200, 200, 200, 255));
  kp_image_fill_rect(img, (KpRect){ 2, 2, 5, 5 }, kp_color_new(255, 0, 0, 255));

  KpHistory *h = kp_history_new(KP_HISTORY_DEFAULT_BUDGET);
  KpToolContext ctx = { 0 };
  ctx.image = img;
  ctx.history = h;
  ctx.primary = kp_color_new(0, 0, 0, 255);
  ctx.secondary = kp_color_new(255, 255, 255, 255);
  ctx.selection = kp_rect_empty();

  KpTool *sel = kp_tool_find("select");
  g_assert_nonnull(sel);

  /* rubber band */
  sel->begin(sel, &ctx, 1, 1, 1);
  sel->update(sel, &ctx, 8, 8);
  sel->end(sel, &ctx, 8, 8);
  g_assert_true(ctx.has_selection);
  g_assert_true(rect_eq(ctx.selection, (KpRect){ 1, 1, 8, 8 }));
  g_assert_cmpuint(kp_history_undo_depth(h), ==, 0);   /* selecting is not an edit */

  /* a click outside clears it */
  sel->begin(sel, &ctx, 15, 15, 1);
  sel->end(sel, &ctx, 15, 15);
  g_assert_false(ctx.has_selection);

  /* select, then drag the pixels */
  sel->begin(sel, &ctx, 2, 2, 1);
  sel->end(sel, &ctx, 6, 6);
  g_assert_true(rect_eq(ctx.selection, (KpRect){ 2, 2, 5, 5 }));

  sel->begin(sel, &ctx, 3, 3, 1);            /* grab inside the selection */
  sel->update(sel, &ctx, 11, 12);
  sel->end(sel, &ctx, 11, 12);

  /* grabbed at (3,3) inside a selection at (2,2), released at (11,12) */
  g_assert_true(rect_eq(ctx.selection, (KpRect){ 10, 11, 5, 5 }));

  /* The pixels travel as a floating selection: the image keeps only the hole
   * they were lifted out of. That is what stops a drag from rubbing a hole in
   * every place the selection happened to stop. */
  g_assert_nonnull(ctx.floating);
  g_assert_true(kp_color_equal(kp_image_get_color(ctx.floating, 2, 2), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(ctx.image, 12, 13), kp_color_new(200, 200, 200, 255)));
  g_assert_cmpuint(kp_image_get_color(ctx.image, 3, 3).a, ==, 0);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 6, 6).a, ==, 0);   /* whole 5x5 hole */
  g_assert_true(kp_color_equal(kp_image_get_color(ctx.image, 7, 7), kp_color_new(200, 200, 200, 255)));
  /* one command for the whole drag */
  g_assert_cmpuint(kp_history_undo_depth(h), ==, 1);

  /* dragging it a second time moves the float and touches the image not at all */
  sel->begin(sel, &ctx, 11, 12, 1);
  sel->update(sel, &ctx, 14, 14);
  sel->end(sel, &ctx, 14, 14);
  g_assert_true(rect_eq(ctx.selection, (KpRect){ 13, 13, 5, 5 }));
  g_assert_cmpuint(kp_history_undo_depth(h), ==, 1);
  g_assert_true(kp_color_equal(kp_image_get_color(ctx.image, 12, 13), kp_color_new(200, 200, 200, 255)));  /* nothing left at the last stop */
  g_assert_nonnull(ctx.floating);

  kp_image_free(ctx.floating);          /* throw the floating pixels away */
  ctx.floating = NULL;

  kp_history_undo(h, &img);
  ctx.image = img;
  g_assert_true(kp_color_equal(kp_image_get_color(img, 3, 3), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 12, 13), kp_color_new(200, 200, 200, 255)));

  kp_history_redo(h, &img);
  ctx.image = img;
  g_assert_cmpuint(kp_image_get_color(img, 3, 3).a, ==, 0);

  /* dragging off an edge keeps part of the selection on the canvas */
  sel->begin(sel, &ctx, 11, 12, 1);
  sel->update(sel, &ctx, 0, 0);
  sel->end(sel, &ctx, 0, 0);
  g_assert_cmpint(ctx.selection.x, >=, -(ctx.selection.w - 1));
  g_assert_cmpint(ctx.selection.x + ctx.selection.w, >, 0);

  kp_history_free(h);
  kp_image_free(img);
}

static void
test_tool_spray(void)
{
  KpImage *img = kp_image_new(40, 40);
  KpHistory *h = kp_history_new(KP_HISTORY_DEFAULT_BUDGET);

  KpToolContext ctx = { 0 };
  ctx.image = img;
  ctx.history = h;
  ctx.primary = kp_color_new(0, 255, 0, 255);
  ctx.secondary = kp_color_new(0, 0, 0, 255);
  ctx.brush_width = 3;

  KpTool *spray = kp_tool_find("spray");
  g_assert_nonnull(spray);

  spray->begin(spray, &ctx, 20, 20, 1);
  spray->update(spray, &ctx, 22, 21);
  spray->end(spray, &ctx, 24, 22);

  int painted = 0;
  for (int y = 0; y < 40; y++)
    for (int x = 0; x < 40; x++)
      if (kp_color_equal(kp_image_get_color(ctx.image, x, y), kp_color_new(0, 255, 0, 255)))
        painted++;
  g_assert_cmpint(painted, >, 20);

  /* the droplets stay inside the can */
  g_assert_cmpuint(kp_image_get_color(ctx.image, 0, 0).a, ==, 0);
  g_assert_cmpuint(kp_image_get_color(ctx.image, 39, 39).a, ==, 0);

  /* one stroke, one undo */
  g_assert_cmpuint(kp_history_undo_depth(h), ==, 1);
  kp_history_undo(h, &img);
  ctx.image = img;
  painted = 0;
  for (int y = 0; y < 40; y++)
    for (int x = 0; x < 40; x++)
      if (kp_image_get_color(ctx.image, x, y).a != 0)
        painted++;
  g_assert_cmpint(painted, ==, 0);

  kp_history_free(h);
  kp_image_free(img);
}


/* --------------------------------------------------------------- effects */

static KpImage *
gradient_image(int w, int h)
{
  KpImage *img = kp_image_new(w, h);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      guint8 v = (guint8) ((x + y) * 255 / (w + h - 2));
      kp_image_set_color(img, x, y, kp_color_new(v, v, v, 255));
    }
  return img;
}

static void
test_effects_basic(void)
{
  KpImage *img = kp_image_new(4, 4);
  kp_image_clear(img, kp_color_new(255, 0, 0, 255));

  kp_effect_invert(img, (KpRect){ 0, 0, 4, 4 });
  g_assert_true(kp_color_equal(kp_image_get_color(img, 1, 1),
                               kp_color_new(0, 255, 255, 255)));

  kp_image_clear(img, kp_color_new(255, 0, 0, 255));
  kp_effect_grayscale(img, (KpRect){ 0, 0, 4, 4 });
  KpColor g = kp_image_get_color(img, 1, 1);
  g_assert_cmpint(g.r, ==, g.g);
  g_assert_cmpint(g.g, ==, g.b);
  g_assert_cmpint(g.r, ==, 76);              /* 0.299 * 255 */

  /* flatten to two levels pushes the mid grey to an extreme */
  kp_image_clear(img, kp_color_new(100, 100, 100, 255));
  kp_effect_flatten(img, (KpRect){ 0, 0, 4, 4 }, 2);
  g_assert_cmpint(kp_image_get_color(img, 0, 0).r, ==, 0);
  kp_image_clear(img, kp_color_new(200, 200, 200, 255));
  kp_effect_flatten(img, (KpRect){ 0, 0, 4, 4 }, 2);
  g_assert_cmpint(kp_image_get_color(img, 0, 0).r, ==, 255);

  /* flatten to 256 levels must not touch anything */
  kp_image_clear(img, kp_color_new(37, 128, 211, 255));
  kp_effect_flatten(img, (KpRect){ 0, 0, 4, 4 }, 256);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 2, 2),
                               kp_color_new(37, 128, 211, 255)));

  /* hue 120 turns red into green */
  kp_image_clear(img, kp_color_new(255, 0, 0, 255));
  kp_effect_hsv(img, (KpRect){ 0, 0, 4, 4 }, 120, 0, 0);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 2, 2),
                               kp_color_new(0, 255, 0, 255)));

  /* value -50 shifts the value axis by half its range - an absolute shift,
   * the same as KolourPaint's (v += value), so 200/255 becomes 0.284*255 */
  kp_image_clear(img, kp_color_new(200, 200, 200, 255));
  kp_effect_hsv(img, (KpRect){ 0, 0, 4, 4 }, 0, 0, -50);
  KpColor v = kp_image_get_color(img, 2, 2);
  g_assert_cmpint(v.r, ==, v.g);
  g_assert_cmpint(v.r, ==, 73);

  /* A grey has no hue to saturate, so pushing saturation lands it on red -
   * KolourPaint's AdjustHSVInternal does exactly the same (h stays 0). */
  kp_image_clear(img, kp_color_new(200, 200, 200, 255));
  kp_effect_hsv(img, (KpRect){ 0, 0, 4, 4 }, 0, 100, 0);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 2, 2),
                               kp_color_new(200, 0, 0, 255)));

  /* alpha survives every effect */
  kp_image_clear(img, kp_color_new(10, 20, 30, 128));
  kp_effect_invert(img, (KpRect){ 0, 0, 4, 4 });
  g_assert_cmpint(kp_image_get_color(img, 0, 0).a, >=, 127);

  kp_image_free(img);
}

static void
test_effects_scoped(void)
{
  KpImage *img = kp_image_new(10, 10);
  kp_image_clear(img, kp_color_new(255, 0, 0, 255));

  kp_effect_invert(img, (KpRect){ 2, 2, 4, 4 });

  g_assert_true(kp_color_equal(kp_image_get_color(img, 1, 1), kp_color_new(255, 0, 0, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 2, 2), kp_color_new(0, 255, 255, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 5, 5), kp_color_new(0, 255, 255, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 6, 6), kp_color_new(255, 0, 0, 255)));

  /* a rectangle hanging off the canvas is clipped, not fatal */
  kp_effect_grayscale(img, (KpRect){ 8, 8, 100, 100 });
  g_assert_true(kp_color_equal(kp_image_get_color(img, 9, 9), kp_color_new(76, 76, 76, 255)));
  g_assert_true(kp_color_equal(kp_image_get_color(img, 0, 9), kp_color_new(255, 0, 0, 255)));

  /* an empty rectangle changes nothing */
  kp_effect_invert(img, kp_rect_empty());

  kp_image_free(img);
}

static void
test_effects_black_white(void)
{
  KpImage *img = gradient_image(32, 32);
  kp_effect_black_white(img, (KpRect){ 0, 0, 32, 32 });

  int whites = 0;
  for (int y = 0; y < 32; y++)
    for (int x = 0; x < 32; x++) {
      KpColor c = kp_image_get_color(img, x, y);
      g_assert_true(c.r == 0 || c.r == 255);
      g_assert_cmpint(c.r, ==, c.g);
      g_assert_cmpint(c.g, ==, c.b);
      if (c.r == 255) whites++;
    }

  /* Error diffusion has to preserve the average, roughly: a linear grey ramp
   * is half white. Thresholding without diffusion would give a different
   * count, so this is the assertion that distinguishes the two. */
  g_assert_cmpint(whites, >, 32 * 32 / 4);
  g_assert_cmpint(whites, <, 32 * 32 * 3 / 4);

  kp_image_free(img);
}

static void
test_effects_convolve(void)
{
  KpImage *img = kp_image_new(9, 9);
  kp_image_clear(img, kp_color_new(0, 0, 0, 255));
  kp_image_set_color(img, 4, 4, kp_color_new(255, 255, 255, 255));

  kp_effect_blur(img, (KpRect){ 0, 0, 9, 9 }, 1);

  /* the dot spread: its neighbours are lit, the corners are not */
  g_assert_cmpint(kp_image_get_color(img, 4, 4).r, >, 0);
  g_assert_cmpint(kp_image_get_color(img, 4, 4).r, <, 255);
  g_assert_cmpint(kp_image_get_color(img, 4, 3).r, >, 0);
  g_assert_cmpint(kp_image_get_color(img, 0, 0).r, ==, 0);

  /* Sharpening an edge overshoots it on both sides. Measured on two greys
   * rather than black/white, because at a black/white edge the overshoot is
   * already clipped away and the filter looks like a no-op. */
  kp_image_clear(img, kp_color_new(100, 100, 100, 255));
  kp_image_fill_rect(img, (KpRect){ 4, 0, 5, 9 }, kp_color_new(200, 200, 200, 255));
  kp_effect_sharpen(img, (KpRect){ 0, 0, 9, 9 }, 25);
  g_assert_cmpint(kp_image_get_color(img, 3, 4).r, <, 100);  /* dark side darker */
  g_assert_cmpint(kp_image_get_color(img, 4, 4).r, >, 200);  /* bright side brighter */
  g_assert_cmpint(kp_image_get_color(img, 1, 4).r, ==, 100); /* flat stays flat */

  /* emboss keeps a flat field flat-ish and offsets it to mid grey */
  kp_image_clear(img, kp_color_new(128, 128, 128, 255));
  kp_effect_emboss(img, (KpRect){ 1, 1, 7, 7 });
  KpColor e = kp_image_get_color(img, 4, 4);
  g_assert_cmpint(e.r, ==, 128);

  kp_image_free(img);
}

static void
test_effects_color_correction(void)
{
  /* a strongly red image balances back to neutral */
  KpImage *img = kp_image_new(8, 8);
  kp_image_clear(img, kp_color_new(200, 100, 100, 255));
  kp_effect_balance(img, (KpRect){ 0, 0, 8, 8 });
  KpColor c = kp_image_get_color(img, 4, 4);
  g_assert_cmpint(abs(c.r - c.g), <=, 2);
  g_assert_cmpint(abs(c.g - c.b), <=, 2);

  /* a flat image cannot be equalized further, and must not blow out */
  kp_image_clear(img, kp_color_new(128, 128, 128, 255));
  kp_effect_tone_enhance(img, (KpRect){ 0, 0, 8, 8 });
  g_assert_cmpint(kp_image_get_color(img, 4, 4).r, ==, 128);

  /* a clipped histogram does get stretched */
  KpImage *low = gradient_image(16, 16);
  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++) {
      KpColor p = kp_image_get_color(low, x, y);
      kp_image_set_color(low, x, y, kp_color_new(p.r / 4, p.g / 4, p.b / 4, 255));
    }
  kp_effect_tone_enhance(low, (KpRect){ 0, 0, 16, 16 });
  g_assert_cmpint(kp_image_get_color(low, 15, 15).r, >, 200);
  g_assert_cmpint(kp_image_get_color(low, 0, 0).r, <, 30);
  kp_image_free(low);

  kp_image_free(img);
}


static void
test_draw_polygon(void)
{
  KpImage *img = kp_image_new(60, 60);
  KpColor red = kp_color_new(255, 0, 0, 255);
  KpPoint tri[] = { { 10, 10 }, { 50, 10 }, { 30, 50 } };

  kp_image_draw_polygon(img, tri, 3, red, TRUE, 3);
  g_assert_true(kp_color_equal(kp_image_get_color(img, 30, 20), red));    /* inside  */
  g_assert_true(kp_color_equal(kp_image_get_color(img, 30, 10), red));    /* on edge */
  g_assert_cmpuint(kp_image_get_color(img, 12, 45).a, ==, 0);             /* outside */

  /* Outline only: the interior stays empty. */
  KpImage *ring = kp_image_new(60, 60);
  kp_image_draw_polygon(ring, tri, 3, red, FALSE, 3);
  g_assert_cmpuint(kp_image_get_color(ring, 30, 25).a, ==, 0);
  g_assert_true(kp_color_equal(kp_image_get_color(ring, 30, 10), red));

  /* Two points are an open polyline - fill must not close the path. */
  KpImage *line = kp_image_new(30, 30);
  KpPoint seg[] = { { 2, 2 }, { 20, 20 } };
  kp_image_draw_polygon(line, seg, 2, red, TRUE, 3);
  g_assert_true(kp_color_equal(kp_image_get_color(line, 11, 11), red));
  g_assert_cmpuint(kp_image_get_color(line, 18, 4).a, ==, 0);

  kp_image_free(img);
  kp_image_free(ring);
  kp_image_free(line);
}

/* kpToolCurve's DrawCurveShape mapping: [start, end, control1, control2];
 * two points are the straight line, three put both controls on pts[2]. */
static void
test_draw_curve(void)
{
  KpColor red = kp_color_new(255, 0, 0, 255);

  KpImage *line = kp_image_new(40, 30);
  KpPoint seg[] = { { 2, 15 }, { 38, 15 } };
  kp_image_draw_curve(line, seg, 2, red, 3);
  g_assert_true(kp_color_equal(kp_image_get_color(line, 20, 15), red));
  g_assert_cmpuint(kp_image_get_color(line, 20, 5).a, ==, 0);

  /* both controls above the midpoint: the cubic's midpoint is at
   * y = (20 + 3*2 + 3*2 + 20) / 8 = 6.5 for a (2,20)->(38,20) curve */
  KpImage *arc = kp_image_new(40, 30);
  KpPoint one[] = { { 2, 20 }, { 38, 20 }, { 20, 2 } };
  kp_image_draw_curve(arc, one, 3, red, 3);
  g_assert_cmpuint(kp_image_get_color(arc, 20, 7).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(arc, 20, 20).a, ==, 0);   /* the chord stays empty */

  /* two distinct controls bend it sideways as well */
  KpImage *curve = kp_image_new(60, 40);
  KpPoint two[] = { { 4, 30 }, { 56, 30 }, { 10, 2 }, { 50, 2 } };
  kp_image_draw_curve(curve, two, 4, red, 3);
  g_assert_cmpuint(kp_image_get_color(curve, 30, 10).r, ==, 255);
  g_assert_cmpuint(kp_image_get_color(curve, 30, 30).a, ==, 0);

  kp_image_free(line);
  kp_image_free(arc);
  kp_image_free(curve);
}

/* kpPixmapFX::skew convention: (x,y) -> (x + y*tan(h), y + x*tan(v)),
 * re-origined to the bounding box, transparent outside. */
static void
test_skewed(void)
{
  KpImage *img = kp_image_new(2, 2);
  KpColor a = kp_color_new(255, 0, 0, 255), b = kp_color_new(0, 255, 0, 255);
  KpColor cq = kp_color_new(0, 0, 255, 255), d = kp_color_new(255, 255, 0, 255);
  kp_image_set_color(img, 0, 0, a);
  kp_image_set_color(img, 1, 0, b);
  kp_image_set_color(img, 0, 1, cq);
  kp_image_set_color(img, 1, 1, d);

  /* 45 degrees horizontal: tan = 1, so the bottom row shifts a full
   * row-width right and the result is 4 wide, 2 tall */
  KpImage *skewed = kp_image_skewed(img, 45.0, 0.0);
  g_assert_cmpint(kp_image_width(skewed), ==, 4);
  g_assert_cmpint(kp_image_height(skewed), ==, 2);
  g_assert_true(kp_color_equal(kp_image_get_color(skewed, 0, 0), a));
  g_assert_true(kp_color_equal(kp_image_get_color(skewed, 1, 0), b));
  g_assert_true(kp_color_equal(kp_image_get_color(skewed, 1, 1), cq));
  g_assert_cmpuint(kp_image_get_color(skewed, 3, 0).a, ==, 0);   /* empty corner */
  g_assert_cmpuint(kp_image_get_color(skewed, 0, 1).a, ==, 0);

  /* zero angles are the identity */
  KpImage *plain = kp_image_skewed(img, 0.0, 0.0);
  g_assert_cmpint(kp_image_width(plain), ==, 2);
  g_assert_true(kp_color_equal(kp_image_get_color(plain, 1, 1), d));

  kp_image_free(img);
  kp_image_free(skewed);
  kp_image_free(plain);
}

/* Arbitrary-angle rotation (kpPixmapFX::rotate): clockwise about the
 * centre into the bounding box, transparent corners, and quarter turns
 * pixel-identical to the lossless path. */
static void
test_rotated_angle(void)
{
  KpColor red = kp_color_new(255, 0, 0, 255);

  /* a lone top-left pixel turns clockwise: at 45 degrees it lands in the
   * top row, right of centre - counter-clockwise would put it mid-left */
  KpImage *dot = kp_image_new(3, 3);
  kp_image_set_color(dot, 0, 0, red);
  KpImage *turned = kp_image_rotated_angle(dot, 45.0);
  g_assert_cmpint(kp_image_width(turned), ==, 4);
  g_assert_cmpint(kp_image_height(turned), ==, 4);
  g_assert_true(kp_color_equal(kp_image_get_color(turned, 2, 0), red));
  g_assert_cmpuint(kp_image_get_color(turned, 0, 2).a, ==, 0);
  g_assert_cmpuint(kp_image_get_color(turned, 0, 0).a, ==, 0);   /* empty corner */

  /* a solid square stays solid in the middle */
  KpImage *solid = kp_image_new(3, 3);
  kp_image_clear(solid, red);
  KpImage *solid45 = kp_image_rotated_angle(solid, 45.0);
  g_assert_cmpuint(kp_image_get_color(solid45, 2, 2).r, ==, 255);

  /* quarter turns through the angle API are the lossless rotation */
  KpImage *pat = kp_image_new(3, 2);
  for (int y = 0; y < 2; y++)
    for (int x = 0; x < 3; x++)
      kp_image_set_color(pat, x, y, kp_color_new(x * 80 + 10, y * 100 + 20, 128, 255));
  KpImage *via_angle = kp_image_rotated_angle(pat, 90.0);
  KpImage *via_quarter = kp_image_rotated(pat, 90);
  g_assert_cmpint(kp_image_width(via_angle), ==, kp_image_width(via_quarter));
  g_assert_cmpint(kp_image_height(via_angle), ==, kp_image_height(via_quarter));
  for (int y = 0; y < kp_image_height(via_angle); y++)
    for (int x = 0; x < kp_image_width(via_angle); x++)
      g_assert_true(kp_color_equal(kp_image_get_color(via_angle, x, y),
                                   kp_image_get_color(via_quarter, x, y)));

  /* 0 and 360 are the identity, negatives normalise */
  KpImage *same = kp_image_rotated_angle(pat, 360.0);
  g_assert_cmpint(kp_image_width(same), ==, 3);
  g_assert_true(kp_color_equal(kp_image_get_color(same, 2, 1), kp_image_get_color(pat, 2, 1)));
  KpImage *neg = kp_image_rotated_angle(pat, -90.0);
  KpImage *ccw = kp_image_rotated(pat, 270);
  g_assert_true(kp_color_equal(kp_image_get_color(neg, 1, 1), kp_image_get_color(ccw, 1, 1)));

  kp_image_free(dot);
  kp_image_free(turned);
  kp_image_free(solid);
  kp_image_free(solid45);
  kp_image_free(pat);
  kp_image_free(via_angle);
  kp_image_free(via_quarter);
  kp_image_free(same);
  kp_image_free(neg);
  kp_image_free(ccw);
}

static KpImage *
export_gradient(void)
{
  /* a smooth term (what JPEG/WebP quality visibly trades against) plus
   * deterministic noise (what makes lossless PNG and pngquant differ
   * at all - a pure gradient losslessly crushes to a few hundred bytes,
   * smaller than any palette PNG can ever be) */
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
  return img;
}

static GdkPixbuf *
pixbuf_from_bytes(GBytes *bytes)
{
  GInputStream *stream = g_memory_input_stream_new_from_bytes(bytes);
  GdkPixbuf *pb = gdk_pixbuf_new_from_stream(stream, NULL, NULL);
  g_object_unref(stream);
  return pb;
}

/* Lossless PNG round-trips exactly; JPEG/WebP sizes follow the quality
 * slider; pngquant output is smaller than the lossless PNG. */
static void
test_export_formats(void)
{
  KpImage *img = export_gradient();
  GError *error = NULL;

  GBytes *png = NULL;
  g_assert_true(kp_export_encode(img, KP_EXPORT_PNG, 0, &png, &error));
  g_assert_nonnull(png);
  KpImage *roundtrip = kp_document_image_from_pixbuf(pixbuf_from_bytes(png));
  g_assert_nonnull(roundtrip);
  g_assert_true(kp_color_equal(kp_image_get_color(roundtrip, 10, 10),
                               kp_image_get_color(img, 10, 10)));
  kp_image_free(roundtrip);

  /* a lossless PNG has no palette to extract */
  GArray *colors = NULL;
  g_assert_false(kp_export_palette_extract(png, &colors));
  g_assert_null(colors);

  if (kp_export_format_available(KP_EXPORT_JPEG)) {
    GBytes *lo = NULL, *hi = NULL;
    g_assert_true(kp_export_encode(img, KP_EXPORT_JPEG, 10, &lo, &error));
    g_assert_true(kp_export_encode(img, KP_EXPORT_JPEG, 95, &hi, &error));
    g_assert_cmpuint(g_bytes_get_size(hi), >, g_bytes_get_size(lo));
    g_bytes_unref(lo);
    g_bytes_unref(hi);
  }

  if (kp_export_format_available(KP_EXPORT_WEBP)) {
    GBytes *lo = NULL, *hi = NULL;
    g_assert_true(kp_export_encode(img, KP_EXPORT_WEBP, 10, &lo, &error));
    g_assert_true(kp_export_encode(img, KP_EXPORT_WEBP, 95, &hi, &error));
    g_assert_cmpuint(g_bytes_get_size(hi), >, g_bytes_get_size(lo));
    g_bytes_unref(lo);
    g_bytes_unref(hi);
  }

  if (kp_export_format_available(KP_EXPORT_PNGQUANT)) {
    GBytes *quant = NULL;
    g_assert_true(kp_export_encode(img, KP_EXPORT_PNGQUANT, 80, &quant, &error));
    g_assert_cmpuint(g_bytes_get_size(quant), <, g_bytes_get_size(png));
    g_bytes_unref(quant);
  }

  g_bytes_unref(png);
  kp_image_free(img);
}

/* Palette editing patches PLTE in place: same size, same indices, new
 * colour where that palette entry was used. */
static void
test_export_palette(void)
{
  if (!kp_export_format_available(KP_EXPORT_PNGQUANT))
    return;   /* nothing to test without the binary; the UI hides it too */

  KpImage *img = export_gradient();
  GError *error = NULL;
  GBytes *quant = NULL;
  g_assert_true(kp_export_encode(img, KP_EXPORT_PNGQUANT, 80, &quant, &error));

  GArray *colors = NULL;
  g_assert_true(kp_export_palette_extract(quant, &colors));
  g_assert_cmpuint(colors->len, >, 0);
  g_assert_cmpuint(colors->len, <=, 256);

  /* find a palette entry some pixel actually uses */
  GdkPixbuf *before = pixbuf_from_bytes(quant);
  g_assert_nonnull(before);
  int used_index = -1, used_x = 0, used_y = 0;
  for (int y = 0; y < gdk_pixbuf_get_height(before) && used_index < 0; y++)
    for (int x = 0; x < gdk_pixbuf_get_width(before) && used_index < 0; x++) {
      guint8 *p = gdk_pixbuf_get_pixels(before) + y * gdk_pixbuf_get_rowstride(before) +
                  x * gdk_pixbuf_get_n_channels(before);
      for (guint i = 0; i < colors->len; i++) {
        KpColor c = g_array_index(colors, KpColor, i);
        if (p[0] == c.r && p[1] == c.g && p[2] == c.b) {
          used_index = (int) i; used_x = x; used_y = y;
          break;
        }
      }
    }
  g_assert_cmpint(used_index, >=, 0);

  g_array_index(colors, KpColor, used_index) = kp_color_new(255, 0, 255, 255);
  GBytes *patched = NULL;
  g_assert_true(kp_export_palette_patch(quant, colors, &patched));
  g_assert_cmpuint(g_bytes_get_size(patched), ==, g_bytes_get_size(quant));

  GdkPixbuf *after = pixbuf_from_bytes(patched);
  g_assert_nonnull(after);
  guint8 *p = gdk_pixbuf_get_pixels(after) + used_y * gdk_pixbuf_get_rowstride(after) +
              used_x * gdk_pixbuf_get_n_channels(after);
  g_assert_cmpuint(p[0], ==, 255);
  g_assert_cmpuint(p[1], ==, 0);
  g_assert_cmpuint(p[2], ==, 255);

  /* wrong-length palettes are refused, not truncated into a corrupt PNG */
  GBytes *bad = NULL;
  g_array_set_size(colors, colors->len - 1);
  g_assert_false(kp_export_palette_patch(quant, colors, &bad));
  g_assert_null(bad);

  g_array_unref(colors);
  g_object_unref(before);
  g_object_unref(after);
  g_bytes_unref(quant);
  g_bytes_unref(patched);
  kp_image_free(img);
}

/* kp_image_resized_at: the anchored grow/crop behind the canvas edge
 * handles - pixels land at their offset, clipped to the new bounds. */
static void
test_resized_at(void)
{
  KpImage *img = kp_image_new(4, 3);
  for (int y = 0; y < 3; y++)
    for (int x = 0; x < 4; x++)
      kp_image_set_color(img, x, y, kp_color_new((guint8) (x * 50 + 10),
                                                  (guint8) (y * 70 + 20), 0, 255));

  /* grow left and top: the picture shifts right and down intact */
  KpImage *grown = kp_image_resized_at(img, 6, 5, 2, 2);
  g_assert_cmpint(kp_image_width(grown), ==, 6);
  g_assert_cmpint(kp_image_height(grown), ==, 5);
  g_assert_true(kp_color_equal(kp_image_get_color(grown, 2, 2),
                               kp_image_get_color(img, 0, 0)));
  g_assert_true(kp_color_equal(kp_image_get_color(grown, 5, 4),
                               kp_image_get_color(img, 3, 2)));
  g_assert_cmpuint(kp_image_get_color(grown, 0, 0).a, ==, 0);
  g_assert_cmpuint(kp_image_get_color(grown, 1, 4).a, ==, 0);

  /* negative offsets crop the left and top away */
  KpImage *cropped = kp_image_resized_at(img, 2, 2, -2, -1);
  g_assert_true(kp_color_equal(kp_image_get_color(cropped, 0, 0),
                               kp_image_get_color(img, 2, 1)));
  g_assert_true(kp_color_equal(kp_image_get_color(cropped, 1, 1),
                               kp_image_get_color(img, 3, 2)));

  /* positive offsets into a smaller canvas crop the right and bottom */
  KpImage *shifted = kp_image_resized_at(img, 2, 2, 1, 1);
  g_assert_cmpuint(kp_image_get_color(shifted, 0, 0).a, ==, 0);
  g_assert_true(kp_color_equal(kp_image_get_color(shifted, 1, 1),
                               kp_image_get_color(img, 0, 0)));

  kp_image_free(img);
  kp_image_free(grown);
  kp_image_free(cropped);
  kp_image_free(shifted);
}

static void
test_autocrop(void)
{
  KpImage *img = kp_image_new(20, 20);
  kp_image_clear(img, kp_color_new(255, 255, 255, 255));
  kp_image_fill_rect(img, (KpRect){ 4, 6, 5, 3 }, kp_color_new(0, 0, 0, 255));

  KpRect r = kp_image_autocrop_rect(img, kp_color_new(255, 255, 255, 255));
  g_assert_true(kp_rect_valid(r));
  g_assert_cmpint(r.x, ==, 4);
  g_assert_cmpint(r.y, ==, 6);
  g_assert_cmpint(r.w, ==, 5);
  g_assert_cmpint(r.h, ==, 3);

  /* a blank image has nothing to crop to */
  KpImage *blank = kp_image_new(8, 8);
  kp_image_clear(blank, kp_color_new(0, 0, 0, 255));
  g_assert_false(kp_rect_valid(kp_image_autocrop_rect(blank, kp_color_new(0, 0, 0, 255))));

  kp_image_free(blank);
  kp_image_free(img);
}

/* The text box is pure state until it is committed, so it is worth testing on
 * its own: the caret is counted in characters, and Pango does the shaping. */
static void
test_text_editing(void)
{
  KpTextBox *b = kp_text_box_new();
  g_assert_true(kp_text_box_is_empty(b));

  kp_text_box_insert(b, "abc");
  g_assert_cmpstr(kp_text_box_text(b), ==, "abc");
  g_assert_cmpint(kp_text_box_caret(b), ==, 3);

  kp_text_box_backspace(b);
  g_assert_cmpstr(kp_text_box_text(b), ==, "ab");

  /* One backspace removes one character, not one byte. */
  kp_text_box_set_text(b, "caf\xc3\xa9", 4);
  kp_text_box_backspace(b);
  g_assert_cmpstr(kp_text_box_text(b), ==, "caf");

  /* Forward delete. */
  kp_text_box_set_text(b, "abc", 0);
  kp_text_box_delete(b);
  g_assert_cmpstr(kp_text_box_text(b), ==, "bc");
  kp_text_box_delete(b);   /* the caret does not move, so the next char goes too */
  g_assert_cmpstr(kp_text_box_text(b), ==, "c");
  kp_text_box_set_text(b, "ab", 2);
  kp_text_box_delete(b);   /* caret at the end: nothing to delete */
  g_assert_cmpstr(kp_text_box_text(b), ==, "ab");

  /* Inserting mid-string lands at the caret. */
  kp_text_box_set_text(b, "ac", 1);
  kp_text_box_insert(b, "b");
  g_assert_cmpstr(kp_text_box_text(b), ==, "abc");
  g_assert_cmpint(kp_text_box_caret(b), ==, 2);

  kp_text_box_newline(b);
  g_assert_cmpstr(kp_text_box_text(b), ==, "ab\nc");

  /* Caret movement across lines: the column is preserved where the line allows. */
  kp_text_box_set_text(b, "one\ntwo\nthree", 0);
  kp_text_box_caret_move(b, KP_CARET_END);   g_assert_cmpint(kp_text_box_caret(b), ==, 3);
  kp_text_box_caret_move(b, KP_CARET_DOWN);  g_assert_cmpint(kp_text_box_caret(b), ==, 7);
  kp_text_box_caret_move(b, KP_CARET_DOWN);  g_assert_cmpint(kp_text_box_caret(b), ==, 11);
  kp_text_box_caret_move(b, KP_CARET_DOWN);  g_assert_cmpint(kp_text_box_caret(b), ==, 13); /* past the last line: stay at the end */
  kp_text_box_caret_move(b, KP_CARET_UP);    g_assert_cmpint(kp_text_box_caret(b), ==, 7);  /* col 5 clamped to line 1's 3 */
  kp_text_box_caret_move(b, KP_CARET_HOME);  g_assert_cmpint(kp_text_box_caret(b), ==, 4);
  kp_text_box_caret_move(b, KP_CARET_END);   g_assert_cmpint(kp_text_box_caret(b), ==, 7);
  kp_text_box_caret_move(b, KP_CARET_LEFT);  g_assert_cmpint(kp_text_box_caret(b), ==, 6);
  kp_text_box_caret_move(b, KP_CARET_RIGHT); g_assert_cmpint(kp_text_box_caret(b), ==, 7);
  for (int i = 0; i < 4; i++)
    kp_text_box_caret_move(b, KP_CARET_LEFT);   /* back over the newline, to the end of line 0 */
  g_assert_cmpint(kp_text_box_caret(b), ==, 3);
  kp_text_box_caret_move(b, KP_CARET_UP);    g_assert_cmpint(kp_text_box_caret(b), ==, 3);  /* top line: stays */
  kp_text_box_caret_move(b, KP_CARET_RIGHT); g_assert_cmpint(kp_text_box_caret(b), ==, 4);
  kp_text_box_caret_move(b, KP_CARET_HOME);  g_assert_cmpint(kp_text_box_caret(b), ==, 4);
  kp_text_box_caret_move(b, KP_CARET_LEFT);  g_assert_cmpint(kp_text_box_caret(b), ==, 3);

  /* A click lands on the nearest character. */
  kp_text_box_set_font(b, "Monospace", 18.0);
  kp_text_box_set_rect(b, (KpRect){ 10, 10, 200, 60 });
  kp_text_box_set_text(b, "ABCDEF", 0);
  int w = 0, h = 0;
  kp_text_box_extent(b, &w, &h);
  g_assert_cmpint(w, >, 0);
  kp_text_box_caret_at(b, 10 + 1 + w - 1, 10 + 1 + h / 2);   /* right edge of the text */
  g_assert_cmpint(kp_text_box_caret(b), ==, 6);
  kp_text_box_caret_at(b, 11, 11);
  g_assert_cmpint(kp_text_box_caret(b), ==, 0);

  kp_text_box_free(b);
}

static gboolean
is_red(KpColor c)
{
  return c.a > 0 && c.r > 128 && c.g < 128 && c.b < 128;
}

static int
count_red(KpImage *img, KpRect r)
{
  int n = 0;
  for (int y = r.y; y < r.y + r.h; y++)
    for (int x = r.x; x < r.x + r.w; x++)
      if (is_red(kp_image_get_color(img, x, y)))
        n++;
  return n;
}

static void
test_text_render(void)
{
  KpImage *img = kp_image_new(160, 80);
  kp_image_clear(img, kp_color_new(255, 255, 255, 255));

  KpTextBox *b = kp_text_box_new();
  kp_text_box_set_font(b, "Monospace", 18.0);
  kp_text_box_set_color(b, kp_color_new(255, 0, 0, 255));
  kp_text_box_set_rect(b, (KpRect){ 10, 10, 120, 50 });
  kp_text_box_set_text(b, "Hi", 2);

  int w0 = 0, h0 = 0;
  kp_text_box_extent(b, &w0, &h0);
  g_assert_cmpint(w0, >, 0);
  g_assert_cmpint(h0, >, 0);

  kp_text_box_render(b, img);

  /* Ink inside the box, paper outside it. */
  g_assert_cmpint(count_red(img, (KpRect){ 10, 10, 120, 50 }), >, 10);
  g_assert_cmpint(count_red(img, (KpRect){ 0, 0, 160, 10 }), ==, 0);      /* above   */
  g_assert_cmpint(count_red(img, (KpRect){ 0, 60, 160, 20 }), ==, 0);     /* below   */
  g_assert_cmpint(count_red(img, (KpRect){ 0, 0, 10, 80 }), ==, 0);       /* left    */
  g_assert_true(kp_color_equal(kp_image_get_color(img, 150, 40),
                               kp_color_new(255, 255, 255, 255)));

  /* Clipped to the box: text longer than the box stops at its edge. */
  KpImage *clip = kp_image_new(160, 80);
  kp_image_clear(clip, kp_color_new(255, 255, 255, 255));
  kp_text_box_set_text(b, "WWWWWWWWWWWWWWWWWW", 18);
  kp_text_box_render(b, clip);
  g_assert_cmpint(count_red(clip, (KpRect){ 10, 10, 120, 50 }), >, 10);
  g_assert_cmpint(count_red(clip, (KpRect){ 130, 0, 30, 80 }), ==, 0);

  /* The caret starts inside the 1px border and walks right as text is added. */
  kp_text_box_set_text(b, "", 0);
  KpRect c0 = kp_text_box_caret_rect(b);
  g_assert_cmpint(c0.x, ==, 11);                       /* box.x + TEXT_BORDER */
  g_assert_cmpint(c0.y, >=, 11);
  g_assert_cmpint(c0.h, >, 0);

  kp_text_box_set_text(b, "A", 1);
  KpRect c1 = kp_text_box_caret_rect(b);
  g_assert_cmpint(c1.x, >, c0.x);

  kp_text_box_set_text(b, "AAA", 3);
  KpRect c2 = kp_text_box_caret_rect(b);
  g_assert_cmpint(c2.x, >, c1.x);

  /* The text gets wider as it grows - what the tool sizes the box from. */
  int w1 = 0, h1 = 0;
  kp_text_box_extent(b, &w1, &h1);
  g_assert_cmpint(w1, >, w0);
  g_assert_cmpint(kp_text_box_line_height(b), >, 0);

  /* Empty text paints nothing. */
  KpImage *blank = kp_image_new(40, 40);
  kp_image_clear(blank, kp_color_new(0, 0, 0, 255));
  kp_text_box_set_text(b, "", 0);
  kp_text_box_set_rect(b, (KpRect){ 2, 2, 30, 30 });
  kp_text_box_render(b, blank);
  g_assert_cmpint(count_red(blank, (KpRect){ 0, 0, 40, 40 }), ==, 0);

  kp_image_free(blank);
  kp_image_free(clip);
  kp_image_free(img);
  kp_text_box_free(b);
}

/* ------------------------------------------------------------------ icons */

/* Every glyph the app - and gnome-shell's launcher - draws has to be readable by
 * gdk-pixbuf, and that is not a given for SVG: gdk-pixbuf hands the librsvg
 * loader a 256-byte sniff buffer, and a file whose first 256 bytes are still
 * XML comments makes the loader answer "not an image". The failure is silent -
 * a blank tile in the app grid, a missing window icon - so check the tree. */
static void
check_icon_dir(const char *dir)
{
  GError *error = NULL;
  GDir *d = g_dir_open(dir, 0, &error);
  if (!d)
    g_error("cannot open icon dir %s: %s", dir, error ? error->message : "");

  int checked = 0;
  const char *name;
  while ((name = g_dir_read_name(d))) {
    if (!g_str_has_suffix(name, ".svg"))
      continue;

    char *path = g_build_filename(dir, name, NULL);
    GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, &error);
    if (!pb)
      g_error("icon %s does not load: %s", path, error ? error->message : "");
    g_assert_cmpint(gdk_pixbuf_get_width(pb), >, 0);
    g_assert_cmpint(gdk_pixbuf_get_height(pb), >, 0);

    g_clear_object(&pb);
    g_clear_error(&error);
    g_free(path);
    checked++;
  }
  g_dir_close(d);
  g_assert_cmpint(checked, >, 0);
}

static void
test_icons_load(void)
{
  check_icon_dir(KP_ICON_SOURCE_DIR "/scalable/apps");
  check_icon_dir(KP_ICON_SOURCE_DIR "/scalable/actions");
}

int
main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/color", test_color);
  g_test_add_func("/image/basics", test_image_basics);
  g_test_add_func("/image/flood-fill", test_flood_fill);
  g_test_add_func("/image/transforms", test_transforms);
  g_test_add_func("/image/live-snapshot", test_pixel_writes_with_live_snapshot);
  g_test_add_func("/history", test_history);
  g_test_add_func("/history/budget", test_history_budget);
  g_test_add_func("/tools", test_tools);
  g_test_add_func("/tools/preview", test_tools_preview);
  g_test_add_func("/tools/select", test_tool_select);
  g_test_add_func("/tools/spray", test_tool_spray);
  g_test_add_func("/image/extract-rotate", test_extract_rotate);
  g_test_add_func("/history/image-command", test_history_image_command);
  g_test_add_func("/effects/basic", test_effects_basic);
  g_test_add_func("/effects/scoped", test_effects_scoped);
  g_test_add_func("/effects/black-white", test_effects_black_white);
  g_test_add_func("/effects/convolve", test_effects_convolve);
  g_test_add_func("/effects/color-correction", test_effects_color_correction);
  g_test_add_func("/image/autocrop", test_autocrop);
  g_test_add_func("/image/polygon", test_draw_polygon);
  g_test_add_func("/image/curve", test_draw_curve);
  g_test_add_func("/image/skew", test_skewed);
  g_test_add_func("/image/rotate-angle", test_rotated_angle);
  g_test_add_func("/export/formats", test_export_formats);
  g_test_add_func("/export/palette", test_export_palette);
  g_test_add_func("/image/resized-at", test_resized_at);
  g_test_add_func("/image/blit-modes", test_blit_modes);
  g_test_add_func("/image/extended", test_extended);
  g_test_add_func("/text/editing", test_text_editing);
  g_test_add_func("/text/render", test_text_render);
  g_test_add_func("/document", test_document);
  g_test_add_func("/document/io", test_document_io);
  g_test_add_func("/icons/load", test_icons_load);
  return g_test_run();
}
