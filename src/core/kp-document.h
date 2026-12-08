/* kp-document.h - image + file identity + modified flag.
 *
 * KolourPaint has kpDocument plus a kpDocumentSaveOptions dialog (format,
 * quality, live preview). M0 keeps the document object and picks the format
 * from the extension; the save-options panel is on the roadmap.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef KP_DOCUMENT_H
#define KP_DOCUMENT_H

#include <glib.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include "kp-image.h"

typedef struct _KpDocument KpDocument;

KpDocument *kp_document_new(int width, int height);
KpDocument *kp_document_load(const char *path, GError **error);
gboolean    kp_document_save(KpDocument *doc, const char *path, GError **error);

KpImage    *kp_document_image(KpDocument *doc);
void        kp_document_set_image(KpDocument *doc, KpImage *img);  /* takes ownership, frees the old one */

/* Replace the image without freeing the one being replaced: used by undo/redo
 * of whole-image commands, which have already handed the displaced generation
 * to the history (kp_command_image_new). Freeing it here would be a double free. */
void        kp_document_adopt_image(KpDocument *doc, KpImage *img);

int          kp_document_width(const KpDocument *doc);
int          kp_document_height(const KpDocument *doc);

const char *kp_document_path(KpDocument *doc);
void        kp_document_set_path(KpDocument *doc, const char *path);
const char *kp_document_display_name(KpDocument *doc);
gboolean    kp_document_is_modified(KpDocument *doc);
void        kp_document_set_modified(KpDocument *doc, gboolean modified);

/* Format support comes from gdk-pixbuf: png, bmp, jpeg, tiff, ico. */
const char *kp_document_format_for_path(const char *path);

/* The engine's only gdk-pixbuf boundary, shared by load/save and by the
 * clipboard in the UI. Both calls return a new object the caller owns. */
GdkPixbuf *kp_document_pixbuf_from_region(const KpImage *img, KpRect r);
KpImage   *kp_document_image_from_pixbuf(GdkPixbuf *pb);

void        kp_document_free(KpDocument *doc);

#endif /* KP_DOCUMENT_H */
