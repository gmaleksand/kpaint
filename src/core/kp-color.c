/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kp-color.h"
#include <string.h>
#include <stdlib.h>

KpColor
kp_color_new(guint8 r, guint8 g, guint8 b, guint8 a)
{
  KpColor c = { r, g, b, a };
  return c;
}

guint32
kp_color_to_premul(KpColor c)
{
  guint32 a = c.a;
  guint32 r = (c.r * a + 127) / 255;
  guint32 g = (c.g * a + 127) / 255;
  guint32 b = (c.b * a + 127) / 255;
  return (a << 24) | (r << 16) | (g << 8) | b;   /* native ARGB32 */
}

KpColor
kp_color_from_premul(guint32 px)
{
  guint32 a = (px >> 24) & 0xff;
  guint32 r = (px >> 16) & 0xff;
  guint32 g = (px >> 8) & 0xff;
  guint32 b = px & 0xff;

  if (a == 0)
    return kp_color_new(0, 0, 0, 0);

  /* un-premultiply, clamped */
  guint32 ur = (r * 255 + a / 2) / a;
  guint32 ug = (g * 255 + a / 2) / a;
  guint32 ub = (b * 255 + a / 2) / a;

  return kp_color_new(ur > 255 ? 255 : ur, ug > 255 ? 255 : ug,
                      ub > 255 ? 255 : ub, a);
}

int
kp_color_distance(KpColor a, KpColor b)
{
  int d = abs((int) a.r - (int) b.r);
  int g = abs((int) a.g - (int) b.g);
  int s = abs((int) a.b - (int) b.b);
  int x = abs((int) a.a - (int) b.a);
  if (g > d) d = g;
  if (s > d) d = s;
  if (x > d) d = x;
  return d;
}

gboolean
kp_color_similar(KpColor a, KpColor b, int similarity)
{
  if (similarity <= 0)
    return kp_color_equal(a, b);
  return kp_color_distance(a, b) <= similarity;
}

gboolean
kp_color_equal(KpColor a, KpColor b)
{
  return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static gboolean
parse_hex2(const char *s, guint8 *out)
{
  char buf[3] = { s[0], s[1], '\0' };
  char *end = NULL;
  long v = strtol(buf, &end, 16);
  if (!end || *end != '\0')
    return FALSE;
  *out = (guint8) v;
  return TRUE;
}

gboolean
kp_color_from_string(const char *s, KpColor *out)
{
  if (!s || s[0] != '#')
    return FALSE;

  const char *p = s + 1;
  size_t n = strlen(p);
  if (n != 6 && n != 8)
    return FALSE;

  guint8 r, g, b, a = 255;
  if (!parse_hex2(p, &r) || !parse_hex2(p + 2, &g) || !parse_hex2(p + 4, &b))
    return FALSE;
  if (n == 8 && !parse_hex2(p + 6, &a))
    return FALSE;

  if (out)
    *out = kp_color_new(r, g, b, a);
  return TRUE;
}

char *
kp_color_to_string(KpColor c)
{
  return g_strdup_printf("#%02x%02x%02x", c.r, c.g, c.b);
}
