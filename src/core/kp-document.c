/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kp-document.h"
#include "kp-color.h"
#include "kp-export.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <string.h>

#ifndef _
#define _(s) (s)
#endif

/* NOTE: kp_color_to_premul()/from_premul() assume cairo's native ARGB32 layout
 * (0xAARRGGBB in a guint32), which is what CAIRO_FORMAT_ARGB32 means on
 * little-endian machines. This whole codebase currently targets that. */

struct _KpDocument {
  KpImage *image;
  char    *path;
  char    *display_name;
  gboolean modified;
};

KpDocument *
kp_document_new(int width, int height)
{
  KpDocument *doc = g_new0(KpDocument, 1);
  doc->image = kp_image_new(width, height);
  doc->display_name = g_strdup(_("Untitled"));
  return doc;
}

void
kp_document_free(KpDocument *doc)
{
  if (!doc)
    return;
  kp_image_free(doc->image);
  g_free(doc->path);
  g_free(doc->display_name);
  g_free(doc);
}

KpImage *
kp_document_image(KpDocument *doc)
{
  return doc->image;
}

void
kp_document_set_image(KpDocument *doc, KpImage *img)
{
  if (doc->image != img)
    kp_image_free(doc->image);
  doc->image = img;
  kp_document_set_modified(doc, TRUE);
}

void
kp_document_adopt_image(KpDocument *doc, KpImage *img)
{
  if (doc->image == img)
    return;
  doc->image = img;          /* the displaced one is owned by the history now */
  kp_document_set_modified(doc, TRUE);
}

int
kp_document_width(const KpDocument *doc)
{
  return kp_image_width(doc->image);
}

int
kp_document_height(const KpDocument *doc)
{
  return kp_image_height(doc->image);
}

const char *
kp_document_path(KpDocument *doc)
{
  return doc->path;
}

void
kp_document_set_path(KpDocument *doc, const char *path)
{
  /* Duplicate first, free second: kp_document_save() is routinely handed
   * kp_document_path(doc) itself (Ctrl+S on an already-named file), so
   * freeing doc->path before copying it read freed memory and handed
   * back a mangled name - the title bar then disagreed with the file on
   * disk, and the next save wrote to the mangled name. */
  char *new_path = g_strdup(path);
  char *new_name = path ? g_path_get_basename(path) : g_strdup(_("Untitled"));

  g_free(doc->path);
  doc->path = new_path;
  g_free(doc->display_name);
  doc->display_name = new_name;
}

const char *
kp_document_display_name(KpDocument *doc)
{
  return doc->display_name;
}

gboolean kp_document_is_modified(KpDocument *doc) { return doc->modified; }
void     kp_document_set_modified(KpDocument *doc, gboolean modified) { doc->modified = modified; }

const char *
kp_document_format_for_path(const char *path)
{
  if (!path)
    return "png";

  const char *dot = strrchr(path, '.');
  if (!dot)
    return "png";

  static const struct { const char *ext; const char *fmt; } map[] = {
    { "png",  "png"  }, { "bmp",  "bmp"  }, { "jpg",  "jpeg" },
    { "jpeg", "jpeg" }, { "tif",  "tiff" }, { "tiff", "tiff" },
    { "ico",  "ico"  }, { NULL, NULL },
  };

  char *ext = g_ascii_strdown(dot + 1, -1);
  const char *fmt = "png";
  for (int i = 0; map[i].ext; i++)
    if (g_strcmp0(ext, map[i].ext) == 0) { fmt = map[i].fmt; break; }
  g_free(ext);
  return fmt;
}

/* --------------------------------------------------------------- I/O */

/* The only place the engine meets gdk-pixbuf. Kept here so the clipboard in
 * kp-window.c can reuse it instead of repeating the conversion. */

KpImage *
kp_document_image_from_pixbuf(GdkPixbuf *pb)
{
  g_return_val_if_fail(GDK_IS_PIXBUF(pb), NULL);

  GdkPixbuf *rgba = gdk_pixbuf_add_alpha(pb, FALSE, 0, 0, 0);
  if (!rgba)
    return NULL;

  int w = gdk_pixbuf_get_width(rgba), h = gdk_pixbuf_get_height(rgba);
  KpImage *img = kp_image_new(w, h);
  if (!img) {
    g_object_unref(rgba);
    return NULL;
  }

  const guchar *src = gdk_pixbuf_get_pixels(rgba);
  int rowstride = gdk_pixbuf_get_rowstride(rgba);
  int nchan = gdk_pixbuf_get_n_channels(rgba);

  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const guchar *p = src + (gsize) y * rowstride + (gsize) x * nchan;
      kp_image_set_color(img, x, y, kp_color_new(p[0], p[1], p[2], nchan == 4 ? p[3] : 255));
    }

  g_object_unref(rgba);
  return img;
}

GdkPixbuf *
kp_document_pixbuf_from_region(const KpImage *img, KpRect r)
{
  g_return_val_if_fail(img != NULL, NULL);

  r = kp_rect_intersect(r, (KpRect){ 0, 0, kp_image_width(img), kp_image_height(img) });
  if (!kp_rect_valid(r))
    return NULL;

  GdkPixbuf *pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, r.w, r.h);
  if (!pb)
    return NULL;

  guchar *dst = gdk_pixbuf_get_pixels(pb);
  int rowstride = gdk_pixbuf_get_rowstride(pb);

  for (int y = 0; y < r.h; y++)
    for (int x = 0; x < r.w; x++) {
      KpColor c = kp_image_get_color(img, r.x + x, r.y + y);
      guchar *p = dst + (gsize) y * rowstride + (gsize) x * 4;
      p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = c.a;
    }

  return pb;
}

KpDocument *
kp_document_load(const char *path, GError **error)
{
  GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, error);
  if (!pb)
    return NULL;

  KpImage *img = kp_document_image_from_pixbuf(pb);
  g_object_unref(pb);

  if (!img) {
    g_set_error(error, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_INSUFFICIENT_MEMORY, "Could not allocate image");
    return NULL;
  }

  KpDocument *doc = g_new0(KpDocument, 1);
  doc->image = img;
  kp_document_set_path(doc, path);
  doc->modified = FALSE;
  return doc;
}

gboolean
kp_document_save(KpDocument *doc, const char *path, GError **error)
{
  /* PNG/JPEG/WebP go through the export encoder at its default quality
   * (the window passes the user's choice when it saves directly);
   * everything else keeps the plain pixbuf-by-extension path. */
  KpExportFormat format;
  if (kp_export_format_for_path(path, &format) && format != KP_EXPORT_PNGQUANT &&
      kp_export_format_available(format)) {
    GBytes *bytes = NULL;
    if (!kp_export_encode(doc->image, format, 90, &bytes, error))
      return FALSE;
    gsize len = 0;
    const void *data = g_bytes_get_data(bytes, &len);
    gboolean ok = g_file_set_contents(path, data, (gssize) len, error);
    g_bytes_unref(bytes);
    if (ok) {
      kp_document_set_path(doc, path);
      kp_document_set_modified(doc, FALSE);
    }
    return ok;
  }

  GdkPixbuf *pb = kp_document_pixbuf_from_region(doc->image,
                                                 (KpRect){ 0, 0, kp_image_width(doc->image),
                                                           kp_image_height(doc->image) });
  if (!pb) {
    g_set_error(error, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_INSUFFICIENT_MEMORY, "Could not allocate pixbuf");
    return FALSE;
  }

  gboolean ok = gdk_pixbuf_save(pb, path, kp_document_format_for_path(path), error, NULL);
  g_object_unref(pb);

  if (ok) {
    kp_document_set_path(doc, path);
    kp_document_set_modified(doc, FALSE);
  }
  return ok;
}
