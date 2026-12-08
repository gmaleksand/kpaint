/* kp-text.h - the text box the text tool types into.
 *
 * KolourPaint's text tool (tools/tool/text/) keeps a kpToolTextInternal state
 * machine with its own cursor, and only turns the string into pixels when the
 * box is finished (kpToolText::addTextToImage). Same split here: the box is
 * live state the canvas draws, and committing renders it through Pango into the
 * image as one undoable region command.
 *
 * Pango is used for shaping and metrics; it is not GTK, so the core stays
 * testable without a display.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef KP_TEXT_H
#define KP_TEXT_H

#include <glib.h>
#include "kp-image.h"
#include "kp-color.h"

typedef struct _KpTextBox KpTextBox;

typedef enum {
  KP_CARET_LEFT,
  KP_CARET_RIGHT,
  KP_CARET_UP,
  KP_CARET_DOWN,
  KP_CARET_HOME,
  KP_CARET_END,
} KpCaretDir;

KpTextBox *kp_text_box_new(void);
void       kp_text_box_free(KpTextBox *box);

/* Where the text sits, in image coordinates. */
void       kp_text_box_set_rect(KpTextBox *box, KpRect r);
KpRect     kp_text_box_rect(const KpTextBox *box);

void       kp_text_box_set_font(KpTextBox *box, const char *family, double size_pt);
const char *kp_text_box_family(const KpTextBox *box);
double     kp_text_box_font_size(const KpTextBox *box);

void       kp_text_box_set_color(KpTextBox *box, KpColor c);
KpColor    kp_text_box_color(const KpTextBox *box);

/* Editing. The caret is a count of UTF-8 characters, not bytes. */
const char *kp_text_box_text(const KpTextBox *box);
void       kp_text_box_set_text(KpTextBox *box, const char *text, int caret_chars);
int        kp_text_box_caret(const KpTextBox *box);
gboolean   kp_text_box_is_empty(const KpTextBox *box);
void       kp_text_box_insert(KpTextBox *box, const char *utf8);
void       kp_text_box_backspace(KpTextBox *box);
void       kp_text_box_delete(KpTextBox *box);
void       kp_text_box_newline(KpTextBox *box);
void       kp_text_box_caret_move(KpTextBox *box, KpCaretDir dir);
/* Move the caret to the text position nearest an image coordinate. */
void       kp_text_box_caret_at(KpTextBox *box, int x, int y);

/* Metrics of the text as it would be drawn, in pixels. */
/* Measure `text` in the box's font - the box's own text by default. */
void       kp_text_box_extent_of(const KpTextBox *box, const char *text, int *w, int *h);
void       kp_text_box_extent(const KpTextBox *box, int *w, int *h);
int        kp_text_box_line_height(const KpTextBox *box);

/* Caret position in image coordinates (1px wide, line tall). */
KpRect     kp_text_box_caret_rect(const KpTextBox *box);

/* Paint the text into an existing cairo context, in image coordinates. */
void       kp_text_box_draw(const KpTextBox *box, cairo_t *cr);

/* Paint the text into img at the box origin, clipped to the box. */
void       kp_text_box_render(const KpTextBox *box, KpImage *img);

#endif /* KP_TEXT_H */
