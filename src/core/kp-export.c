/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kp-export.h"

#include "kp-document.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <string.h>

static gboolean
pixbuf_format_available(const char *name)
{
  GSList *formats = gdk_pixbuf_get_formats();
  gboolean found = FALSE;
  for (GSList *l = formats; l && !found; l = l->next) {
    GdkPixbufFormat *f = (GdkPixbufFormat *) l->data;
    found = g_strcmp0(gdk_pixbuf_format_get_name(f), name) == 0 &&
            gdk_pixbuf_format_is_writable(f);
  }
  g_slist_free(formats);   /* the formats themselves are library-owned */
  return found;
}

gboolean
kp_export_format_available(KpExportFormat format)
{
  switch (format) {
    case KP_EXPORT_PNG:      return pixbuf_format_available("png");
    case KP_EXPORT_JPEG:     return pixbuf_format_available("jpeg");
    case KP_EXPORT_WEBP:     return pixbuf_format_available("webp");
    case KP_EXPORT_PNGQUANT: return g_find_program_in_path("pngquant") != NULL;
  }
  return FALSE;
}

const char *
kp_export_format_extension(KpExportFormat format)
{
  switch (format) {
    case KP_EXPORT_JPEG:                     return "jpg";
    case KP_EXPORT_WEBP:                     return "webp";
    case KP_EXPORT_PNG:
    case KP_EXPORT_PNGQUANT:                 return "png";
  }
  return "png";
}

gboolean
kp_export_format_for_path(const char *path, KpExportFormat *out)
{
  if (!path)
    return FALSE;

  const char *dot = strrchr(path, '.');
  const char *slash = strrchr(path, '/');
  if (!dot || (slash && dot < slash) || !dot[1])
    return FALSE;

  if (g_ascii_strcasecmp(dot, ".png") == 0)
    *out = KP_EXPORT_PNG;
  else if (g_ascii_strcasecmp(dot, ".jpg") == 0 || g_ascii_strcasecmp(dot, ".jpeg") == 0)
    *out = KP_EXPORT_JPEG;
  else if (g_ascii_strcasecmp(dot, ".webp") == 0)
    *out = KP_EXPORT_WEBP;
  else
    return FALSE;
  return TRUE;
}

/* ------------------------------------------------------------ encoding */

static gboolean
encode_lossless_png(const KpImage *img, GBytes **out, GError **error)
{
  GdkPixbuf *pb = kp_document_pixbuf_from_region(
    img, (KpRect){ 0, 0, kp_image_width(img), kp_image_height(img) });
  if (!pb) {
    g_set_error(error, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_INSUFFICIENT_MEMORY,
                "Could not allocate pixbuf");
    return FALSE;
  }

  gchar *raw = NULL;
  gsize raw_len = 0;
  gboolean ok = gdk_pixbuf_save_to_bufferv(pb, &raw, &raw_len, "png", NULL, NULL, error);
  g_object_unref(pb);
  if (!ok)
    return FALSE;

  *out = g_bytes_new_with_free_func(raw, raw_len, (GDestroyNotify) g_free, NULL);
  return TRUE;
}

static gboolean
encode_quality_png(const KpImage *img, const char *type, int quality, GBytes **out, GError **error)
{
  GdkPixbuf *pb = kp_document_pixbuf_from_region(
    img, (KpRect){ 0, 0, kp_image_width(img), kp_image_height(img) });
  if (!pb) {
    g_set_error(error, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_INSUFFICIENT_MEMORY,
                "Could not allocate pixbuf");
    return FALSE;
  }

  gchar *quality_str = g_strdup_printf("%d", CLAMP(quality, 0, 100));
  gchar *raw = NULL;
  gsize raw_len = 0;
  gboolean ok = gdk_pixbuf_save_to_bufferv(pb, &raw, &raw_len, type,
                                           (gchar *[]) { "quality", NULL },
                                           (gchar *[]) { quality_str, NULL }, error);
  g_free(quality_str);
  g_object_unref(pb);
  if (!ok)
    return FALSE;

  *out = g_bytes_new_with_free_func(raw, raw_len, (GDestroyNotify) g_free, NULL);
  return TRUE;
}

static gboolean
encode_pngquant(GBytes *png, int quality, GBytes **out, GError **error)
{
  char *quality_arg = g_strdup_printf("--quality=0-%d", CLAMP(quality, 0, 100));

  GSubprocess *sub = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                      G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                      G_SUBPROCESS_FLAGS_STDERR_PIPE,
                                      error, "pngquant", quality_arg, "--speed", "4", "-", NULL);
  g_free(quality_arg);
  if (!sub)
    return FALSE;

  GBytes *stdout_bytes = NULL;
  GBytes *stderr_bytes = NULL;
  gboolean ok = g_subprocess_communicate(sub, png, NULL, &stdout_bytes, &stderr_bytes, error);
  gboolean clean = ok && g_subprocess_wait_check(sub, NULL, NULL);
  g_object_unref(sub);

  if (!clean) {
    if (error && !*error)
      g_set_error(error, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_FAILED,
                  "pngquant failed: %s",
                  stderr_bytes ? (const char *) g_bytes_get_data(stderr_bytes, NULL) : "");
    g_clear_pointer(&stdout_bytes, g_bytes_unref);
    g_clear_pointer(&stderr_bytes, g_bytes_unref);
    return FALSE;
  }

  g_clear_pointer(&stderr_bytes, g_bytes_unref);
  *out = stdout_bytes;
  return TRUE;
}

gboolean
kp_export_encode(const KpImage *img, KpExportFormat format, int quality,
                 GBytes **out, GError **error)
{
  g_return_val_if_fail(img != NULL && out != NULL, FALSE);
  *out = NULL;

  switch (format) {
    case KP_EXPORT_PNG:
      return encode_lossless_png(img, out, error);
    case KP_EXPORT_JPEG:
      return encode_quality_png(img, "jpeg", quality, out, error);
    case KP_EXPORT_WEBP:
      return encode_quality_png(img, "webp", quality, out, error);
    case KP_EXPORT_PNGQUANT: {
      GBytes *png = NULL;
      if (!encode_lossless_png(img, &png, error))
        return FALSE;
      gboolean ok = encode_pngquant(png, quality, out, error);
      g_bytes_unref(png);
      return ok;
    }
  }
  return FALSE;
}

/* ------------------------------------------------------------- palette */

typedef struct {
  gsize plte_data;      /* offset of the PLTE chunk data */
  gsize plte_len;
  gsize trns_data;      /* offset of the tRNS chunk data, 0 when absent */
  gsize trns_len;
  guint n_colors;
} PaletteLayout;

static guint32
png_crc32(const guint8 *data, gsize len)
{
  static guint32 table[256];
  static gboolean ready = FALSE;
  if (!ready) {
    for (guint32 n = 0; n < 256; n++) {
      guint32 c = n;
      for (int k = 0; k < 8; k++)
        c = (c & 1) ? 0xedb88320U ^ (c >> 1) : c >> 1;
      table[n] = c;
    }
    ready = TRUE;
  }

  guint32 crc = 0xffffffffU;
  for (gsize i = 0; i < len; i++)
    crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
  return crc ^ 0xffffffffU;
}

/* Walk the chunk table once. The PNG signature is 8 bytes, then each
 * chunk is length(4) + type(4) + data(length) + crc(4). */
static gboolean
palette_layout(GBytes *png, PaletteLayout *out)
{
  static const guint8 signature[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
  gsize len = g_bytes_get_size(png);
  const guint8 *data = g_bytes_get_data(png, NULL);
  if (len < 8 || memcmp(data, signature, 8) != 0)
    return FALSE;

  memset(out, 0, sizeof(*out));
  for (gsize off = 8; off + 12 <= len; ) {
    guint32 chunk_len = (guint32) data[off] << 24 | (guint32) data[off + 1] << 16 |
                        (guint32) data[off + 2] << 8 | data[off + 3];
    const guint8 *type = data + off + 4;
    if (off + 12 + (gsize) chunk_len > len)
      return FALSE;

    if (memcmp(type, "PLTE", 4) == 0) {
      out->plte_data = off + 8;
      out->plte_len = chunk_len;
      out->n_colors = chunk_len / 3;
    } else if (memcmp(type, "tRNS", 4) == 0) {
      out->trns_data = off + 8;
      out->trns_len = chunk_len;
    } else if (memcmp(type, "IEND", 4) == 0) {
      break;
    }
    off += 12 + (gsize) chunk_len;
  }

  return out->plte_len >= 3 && out->plte_len % 3 == 0;
}

gboolean
kp_export_palette_extract(GBytes *png, GArray **out_colors)
{
  PaletteLayout layout;
  if (!png || !palette_layout(png, &layout))
    return FALSE;

  const guint8 *data = g_bytes_get_data(png, NULL);
  GArray *colors = g_array_sized_new(FALSE, FALSE, sizeof(KpColor), layout.n_colors);
  for (guint i = 0; i < layout.n_colors; i++) {
    const guint8 *rgb = data + layout.plte_data + i * 3;
    guint8 alpha = (layout.trns_data && i < layout.trns_len)
                     ? data[layout.trns_data + i] : 255;
    KpColor c = { rgb[0], rgb[1], rgb[2], alpha };
    g_array_append_val(colors, c);
  }

  *out_colors = colors;
  return TRUE;
}

gboolean
kp_export_palette_patch(GBytes *png, const GArray *colors, GBytes **out)
{
  PaletteLayout layout;
  if (!png || !colors || !palette_layout(png, &layout))
    return FALSE;
  if (colors->len != layout.n_colors)
    return FALSE;

  /* Same length in, same length out: only PLTE/tRNS payload bytes and
   * their CRCs change, so IDAT - the compressed bulk - is untouched. */
  guint8 *copy = g_memdup2(g_bytes_get_data(png, NULL), g_bytes_get_size(png));

  for (guint i = 0; i < layout.n_colors; i++) {
    KpColor c = g_array_index(colors, KpColor, i);
    guint8 *rgb = copy + layout.plte_data + i * 3;
    rgb[0] = c.r; rgb[1] = c.g; rgb[2] = c.b;
    if (layout.trns_data && i < layout.trns_len)
      copy[layout.trns_data + i] = c.a;
  }

  /* CRCs cover type + data; both patched chunks need theirs rewritten. */
  const gsize offsets[] = { layout.plte_data, layout.trns_data };
  const gsize lengths[] = { layout.plte_len, layout.trns_len };
  for (int k = 0; k < 2; k++) {
    if (!offsets[k])
      continue;
    guint32 crc = png_crc32(copy + offsets[k] - 4, 4 + lengths[k]);
    guint8 *crc_at = copy + offsets[k] + lengths[k];
    crc_at[0] = (crc >> 24) & 0xff;
    crc_at[1] = (crc >> 16) & 0xff;
    crc_at[2] = (crc >> 8) & 0xff;
    crc_at[3] = crc & 0xff;
  }

  *out = g_bytes_new_with_free_func(copy, g_bytes_get_size(png),
                                    (GDestroyNotify) g_free, NULL);
  return TRUE;
}
