/* kp-text.c - text box state and Pango rendering.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "kp-text.h"
#include <pango/pangocairo.h>
#include <string.h>

struct _KpTextBox {
  KpRect   rect;
  char    *text;
  int      caret;          /* UTF-8 characters from the start of the text */
  char    *family;
  double   size_pt;
  KpColor  color;
};

/* A layout needs a cairo context; a 1x1 scratch surface is enough because the
 * layout is only measured or drawn into someone else's context afterwards. */
static cairo_t *scratch_cr = NULL;

static PangoLayout *
layout_text_for(const KpTextBox *box, const char *text)
{
  if (!scratch_cr) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    scratch_cr = cairo_create(s);
    cairo_surface_destroy(s);
  }

  PangoLayout *layout = pango_cairo_create_layout(scratch_cr);

  PangoFontDescription *desc = pango_font_description_new();
  pango_font_description_set_family(desc, box->family && *box->family ? box->family : "Sans");
  pango_font_description_set_size(desc, (gint) (box->size_pt * PANGO_SCALE));
  pango_layout_set_font_description(layout, desc);
  pango_font_description_free(desc);

  /* A paint program's text box does not wrap: it grows as you type, and lines
   * break only where the user pressed Enter. */
  pango_layout_set_width(layout, -1);
  pango_layout_set_wrap(layout, PANGO_WRAP_NONE);
  pango_layout_set_text(layout, text ? text : "", -1);
  return layout;
}

static PangoLayout *
layout_for(const KpTextBox *box)
{
  return layout_text_for(box, box->text);
}

/* The box rect is the *border* rect; the text itself is inset by 1px, as in
 * kpTextSelection::textAreaRect(). */
#define TEXT_BORDER 1

static KpRect
text_area(const KpTextBox *box)
{
  KpRect r = { box->rect.x + TEXT_BORDER, box->rect.y + TEXT_BORDER,
               box->rect.w - TEXT_BORDER * 2, box->rect.h - TEXT_BORDER * 2 };
  return kp_rect_valid(r) ? r : kp_rect_empty();
}

static int
byte_index(const KpTextBox *box)
{
  if (!box->text)
    return 0;
  gssize off = g_utf8_offset_to_pointer(box->text, (glong) box->caret) - box->text;
  return (int) off;
}

static int
n_chars(const char *text)
{
  return text ? (int) g_utf8_strlen(text, -1) : 0;
}

/* ------------------------------------------------------------- lifecycle */

KpTextBox *
kp_text_box_new(void)
{
  KpTextBox *box = g_new0(KpTextBox, 1);
  box->text = g_strdup("");
  box->family = g_strdup("Sans");
  box->size_pt = 12.0;
  box->color = kp_color_new(0, 0, 0, 255);
  box->rect = kp_rect_empty();
  return box;
}

void
kp_text_box_free(KpTextBox *box)
{
  if (!box)
    return;
  g_free(box->text);
  g_free(box->family);
  g_free(box);
}

void     kp_text_box_set_rect(KpTextBox *box, KpRect r) { box->rect = r; }
KpRect   kp_text_box_rect(const KpTextBox *box) { return box->rect; }

void
kp_text_box_set_font(KpTextBox *box, const char *family, double size_pt)
{
  if (family && *family) {
    g_free(box->family);
    box->family = g_strdup(family);
  }
  if (size_pt > 0.0)
    box->size_pt = size_pt;
}

const char *kp_text_box_family(const KpTextBox *box) { return box->family; }
double      kp_text_box_font_size(const KpTextBox *box) { return box->size_pt; }

void    kp_text_box_set_color(KpTextBox *box, KpColor c) { box->color = c; }
KpColor kp_text_box_color(const KpTextBox *box) { return box->color; }

/* ---------------------------------------------------------------- editing */

const char *
kp_text_box_text(const KpTextBox *box)
{
  return box->text;
}

void
kp_text_box_set_text(KpTextBox *box, const char *text, int caret_chars)
{
  g_free(box->text);
  box->text = g_strdup(text ? text : "");
  box->caret = CLAMP(caret_chars, 0, n_chars(box->text));
}

int
kp_text_box_caret(const KpTextBox *box)
{
  return box->caret;
}

gboolean
kp_text_box_is_empty(const KpTextBox *box)
{
  return !box->text || !*box->text;
}

void
kp_text_box_insert(KpTextBox *box, const char *utf8)
{
  if (!utf8 || !*utf8)
    return;

  int add = n_chars(utf8);
  int at = byte_index(box);
  char *head = g_strndup(box->text, at);
  char *joined = g_strconcat(head, utf8, box->text + at, NULL);
  g_free(head);
  g_free(box->text);
  box->text = joined;
  box->caret += add;
}

void
kp_text_box_backspace(KpTextBox *box)
{
  if (box->caret <= 0)
    return;

  const char *prev = g_utf8_offset_to_pointer(box->text, (glong) box->caret - 1);
  int bytes = (int) (g_utf8_next_char(prev) - prev);
  int at = (int) (prev - box->text);

  char *end = box->text + at + bytes;
  char *head = g_strndup(box->text, at);
  char *joined = g_strconcat(head, end, NULL);
  g_free(head);
  g_free(box->text);
  box->text = joined;
  box->caret--;
}

void
kp_text_box_delete(KpTextBox *box)
{
  int total = n_chars(box->text);
  if (box->caret >= total)
    return;

  const char *at = g_utf8_offset_to_pointer(box->text, (glong) box->caret);
  int bytes = (int) (g_utf8_next_char(at) - at);

  char *head = g_strndup(box->text, (gint) (at - box->text));
  char *joined = g_strconcat(head, at + bytes, NULL);
  g_free(head);
  g_free(box->text);
  box->text = joined;
}

void
kp_text_box_newline(KpTextBox *box)
{
  kp_text_box_insert(box, "\n");
}

/* Line/column of the caret, for the arrow keys. */
static void
caret_line_col(const KpTextBox *box, int *line, int *col)
{
  int l = 0, c = 0;
  const char *p = box->text;
  for (int i = 0; i < box->caret && *p; i++) {
    if (*p == '\n') { l++; c = 0; }
    else c++;
    p = g_utf8_next_char(p);
  }
  *line = l; *col = c;
}

static void
line_bounds(const char *text, int line, int *start_char, int *len_chars)
{
  int l = 0, start = 0, i = 0;
  const char *p = text;
  while (*p) {
    if (*p == '\n') {
      if (l == line) { *start_char = start; *len_chars = i - start; return; }
      l++;
      start = i + 1;
    }
    i++;
    p = g_utf8_next_char(p);
  }
  *start_char = start;
  *len_chars = i - start;
}

void
kp_text_box_caret_move(KpTextBox *box, KpCaretDir dir)
{
  int total = n_chars(box->text);

  switch (dir) {
    case KP_CARET_LEFT:
      box->caret = MAX(0, box->caret - 1);
      return;
    case KP_CARET_RIGHT:
      box->caret = MIN(total, box->caret + 1);
      return;
    case KP_CARET_HOME:
    case KP_CARET_END:
    case KP_CARET_UP:
    case KP_CARET_DOWN:
      break;
  }

  int line, col;
  caret_line_col(box, &line, &col);

  int target = line;
  if (dir == KP_CARET_UP)
    target = MAX(0, line - 1);
  else if (dir == KP_CARET_DOWN)
    target = line + 1;

  /* Count the lines so DOWN past the last one lands at the end. */
  int n_lines = 1;
  for (const char *p = box->text; *p; p = g_utf8_next_char(p))
    if (*p == '\n')
      n_lines++;

  if (dir == KP_CARET_HOME) {
    int start, len;
    line_bounds(box->text, line, &start, &len);
    box->caret = start;
    return;
  }
  if (dir == KP_CARET_END) {
    int start, len;
    line_bounds(box->text, line, &start, &len);
    box->caret = start + len;
    return;
  }

  if (target >= n_lines) {
    int start, len;
    line_bounds(box->text, n_lines - 1, &start, &len);
    box->caret = start + len;
    return;
  }

  int start, len;
  line_bounds(box->text, target, &start, &len);
  box->caret = start + MIN(col, len);
}

/* --------------------------------------------------------------- metrics */

void
kp_text_box_extent_of(const KpTextBox *box, const char *text, int *w, int *h)
{
  PangoLayout *layout = layout_text_for(box, text);
  int lw = 0, lh = 0;
  pango_layout_get_pixel_size(layout, &lw, &lh);
  g_object_unref(layout);
  if (w) *w = lw;
  if (h) *h = lh;
}

void
kp_text_box_extent(const KpTextBox *box, int *w, int *h)
{
  kp_text_box_extent_of(box, box->text, w, h);
}

int
kp_text_box_line_height(const KpTextBox *box)
{
  /* "Xg" has an ascender and a descender, which is what a line height is. */
  int lh = 0;
  kp_text_box_extent_of(box, "Xg", NULL, &lh);
  return lh;
}

KpRect
kp_text_box_caret_rect(const KpTextBox *box)
{
  PangoLayout *layout = layout_for(box);

  PangoRectangle strong, weak;
  pango_layout_get_cursor_pos(layout, byte_index(box), &strong, &weak);
  g_object_unref(layout);

  KpRect r;
  r.x = text_area(box).x + PANGO_PIXELS(strong.x);
  r.y = text_area(box).y + PANGO_PIXELS(strong.y);
  r.w = 1;
  r.h = MAX(1, PANGO_PIXELS(strong.height));
  return r;
}

/* Caret position for a click at image coordinates (x, y) - Pango picks the
 * nearest text position, which is what makes clicking inside a word land on a
 * character boundary rather than a line. */
void
kp_text_box_caret_at(KpTextBox *box, int x, int y)
{
  PangoLayout *layout = layout_for(box);
  int index = 0, trailing = 0;
  pango_layout_xy_to_index(layout,
                           (x - text_area(box).x) * PANGO_SCALE,
                           (y - text_area(box).y) * PANGO_SCALE,
                           &index, &trailing);
  g_object_unref(layout);

  glong chars = g_utf8_pointer_to_offset(box->text, box->text + index);
  box->caret = (int) chars + (trailing ? 1 : 0);
}

/* -------------------------------------------------------------- rendering */

void
kp_text_box_draw(const KpTextBox *box, cairo_t *cr)
{
  if (kp_text_box_is_empty(box))
    return;

  cairo_save(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
  cairo_set_source_rgba(cr, box->color.r / 255.0, box->color.g / 255.0,
                        box->color.b / 255.0, box->color.a / 255.0);

  /* Clip to the text area: text typed past the edge must not paint over the
   * border or outside the box, and a box dragged off the canvas must not paint
   * outside the canvas either. */
  KpRect area = text_area(box);
  cairo_rectangle(cr, area.x, area.y, area.w, area.h);
  cairo_clip(cr);

  PangoLayout *layout = layout_for(box);
  cairo_move_to(cr, area.x, area.y);
  pango_cairo_show_layout(cr, layout);
  g_object_unref(layout);

  cairo_restore(cr);
}

void
kp_text_box_render(const KpTextBox *box, KpImage *img)
{
  if (kp_text_box_is_empty(box))
    return;

  cairo_surface_t *surface = kp_image_surface(img);
  cairo_t *cr = cairo_create(surface);
  kp_text_box_draw(box, cr);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
}
