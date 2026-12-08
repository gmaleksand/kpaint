/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kp-effects.h"
#include "kp-color.h"
#include <math.h>
#include <string.h>

/* All of these walk the buffer directly rather than going through cairo: an
 * effect is a per-pixel mapping or a small convolution, and cairo has neither.
 * The one rule from kp-image.h still applies - flush before touching pixels,
 * mark dirty afterwards, because the canvas keeps a snapshot of this surface
 * alive between frames. */

static KpRect
clip_to_image(KpImage *img, KpRect r)
{
  return kp_rect_intersect(r, (KpRect){ 0, 0, kp_image_width(img), kp_image_height(img) });
}

/* Row pointer for a raw walk. Call kp_image_data() once per effect, not per
 * pixel: it releases cairo's snapshots, which is not cheap. */
#define ROW(p, stride, y) ((guint32 *) ((char *) (p) + (gsize) (y) * (stride)))

static inline guint8
clamp8(double v)
{
  return (guint8) (v < 0 ? 0 : (v > 255 ? 255 : v + 0.5));
}

static inline double
luminance(KpColor c)
{
  /* Rec. 601, the same weighting Qt's toGray() uses. */
  return 0.299 * c.r + 0.587 * c.g + 0.114 * c.b;
}

/* ---------------------------------------------------------------- invert */

void
kp_effect_invert(KpImage *img, KpRect r)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *row = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      KpColor c = kp_color_from_premul(row[x]);
      row[x] = kp_color_to_premul(kp_color_new(255 - c.r, 255 - c.g, 255 - c.b, c.a));
    }
  }
  cairo_surface_mark_dirty(kp_image_surface(img));
}

/* ------------------------------------------------------------- grayscale */

void
kp_effect_grayscale(KpImage *img, KpRect r)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *row = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      KpColor c = kp_color_from_premul(row[x]);
      guint8 g = clamp8(luminance(c));
      row[x] = kp_color_to_premul(kp_color_new(g, g, g, c.a));
    }
  }
  cairo_surface_mark_dirty(kp_image_surface(img));
}

/* ----------------------------------------------------- flatten / mono */

void
kp_effect_flatten(KpImage *img, KpRect r, int levels)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;
  if (levels < 2)
    levels = 2;
  if (levels > 256)
    levels = 256;

  /* A lookup table beats doing the division per pixel, and it makes the
   * "levels == 256 is a no-op" case obvious. */
  guint8 lut[256];
  for (int v = 0; v < 256; v++) {
    int step = levels - 1;
    int q = (v * step + 127) / 255;          /* nearest level */
    lut[v] = (guint8) (q * 255 / step);
  }

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *row = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      KpColor c = kp_color_from_premul(row[x]);
      row[x] = kp_color_to_premul(kp_color_new(lut[c.r], lut[c.g], lut[c.b], c.a));
    }
  }
  cairo_surface_mark_dirty(kp_image_surface(img));
}

void
kp_effect_black_white(KpImage *img, KpRect r)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;

  /* Floyd-Steinberg over the luminance channel. The error buffer is one row
   * wide plus the current pixel, which is all the diffusion ever reaches. */
  KpImage *before = kp_image_copy(img);
  guint32 *src = kp_image_data(before);
  int src_stride = kp_image_stride(before);

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  /* Two rows: the one being read into and the one being written for the row
   * below. A single array is the usual shortcut and it is easy to get wrong. */
  double *here = g_new0(double, (gsize) r.w);
  double *below = g_new0(double, (gsize) r.w);

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *srow = ROW(src, src_stride, y);
    guint32 *drow = ROW(px, stride, y);

    memset(below, 0, sizeof(double) * (gsize) r.w);

    for (int x = 0; x < r.w; x++) {
      KpColor c = kp_color_from_premul(srow[r.x + x]);
      double old = luminance(c) + here[x];
      double newv = old < 128 ? 0 : 255;
      double diff = old - newv;

      drow[r.x + x] = kp_color_to_premul(kp_color_new((guint8) newv, (guint8) newv,
                                                      (guint8) newv, c.a));

      if (x + 1 < r.w) here[x + 1]  += diff * 7.0 / 16.0;
      if (x > 0)       below[x - 1] += diff * 3.0 / 16.0;
      below[x]         += diff * 5.0 / 16.0;
      here[x] = 0;
    }

    double *swap = here; here = below; below = swap;
  }

  g_free(here);
  g_free(below);
  kp_image_free(before);
  cairo_surface_mark_dirty(kp_image_surface(img));
}

/* ------------------------------------------------------- convolutions */

typedef struct { int w, h; double k[5][5]; double divisor, bias; } KpKernel;

static void
convolve(KpImage *img, KpRect r, const KpKernel *k)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;

  KpImage *before = kp_image_copy(img);
  guint32 *src = kp_image_data(before);
  int src_stride = kp_image_stride(before);

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  int half_w = k->w / 2, half_h = k->h / 2;
  double div = k->divisor != 0 ? k->divisor : 1.0;

  for (int y = r.y; y < r.y + r.h; y++) {
    for (int x = r.x; x < r.x + r.w; x++) {
      double acc[3] = { 0, 0, 0 };

      for (int ky = 0; ky < k->h; ky++) {
        int sy = y + ky - half_h;
        if (sy < 0 || sy >= kp_image_height(img))
          continue;
        guint32 *srow = ROW(src, src_stride, sy);

        for (int kx = 0; kx < k->w; kx++) {
          int sx = x + kx - half_w;
          if (sx < 0 || sx >= kp_image_width(img))
            continue;
          double w = k->k[ky][kx];
          if (w == 0)
            continue;
          KpColor c = kp_color_from_premul(srow[sx]);
          acc[0] += c.r * w; acc[1] += c.g * w; acc[2] += c.b * w;
        }
      }

      KpColor self = kp_color_from_premul(ROW(src, src_stride, y)[x]);
      guint32 *drow = ROW(px, stride, y);
      drow[x] = kp_color_to_premul(kp_color_new(clamp8(acc[0] / div + k->bias),
                                                clamp8(acc[1] / div + k->bias),
                                                clamp8(acc[2] / div + k->bias),
                                                self.a));
    }
  }

  kp_image_free(before);
  cairo_surface_mark_dirty(kp_image_surface(img));
}

void
kp_effect_blur(KpImage *img, KpRect r, int radius)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;
  if (radius < 1)
    radius = 1;
  if (radius > 8)
    radius = 8;

  /* Separable box blur: two passes of a 1D average instead of a (2r+1)^2
   * kernel. The intermediate copy is per-row only. */
  KpImage *tmp = kp_image_copy(img);
  guint32 *src = kp_image_data(tmp);
  int src_stride = kp_image_stride(tmp);

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *srow = ROW(src, src_stride, y);
    guint32 *drow = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      double a[4] = { 0, 0, 0, 0 };
      int n = 0;
      for (int k = -radius; k <= radius; k++) {
        int sx = x + k;
        if (sx < 0 || sx >= kp_image_width(img))
          continue;
        KpColor c = kp_color_from_premul(srow[sx]);
        a[0] += c.r; a[1] += c.g; a[2] += c.b; a[3] += c.a; n++;
      }
      drow[x] = kp_color_to_premul(kp_color_new(clamp8(a[0] / n), clamp8(a[1] / n),
                                                clamp8(a[2] / n), clamp8(a[3] / n)));
    }
  }

  /* second pass, vertically, reading back from the image we just wrote */
  cairo_surface_mark_dirty(kp_image_surface(img));
  KpImage *vert = kp_image_copy(img);
  guint32 *vsrc = kp_image_data(vert);
  int vsrc_stride = kp_image_stride(vert);

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *drow = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      double a[4] = { 0, 0, 0, 0 };
      int n = 0;
      for (int k = -radius; k <= radius; k++) {
        int sy = y + k;
        if (sy < 0 || sy >= kp_image_height(img))
          continue;
        KpColor c = kp_color_from_premul(ROW(vsrc, vsrc_stride, sy)[x]);
        a[0] += c.r; a[1] += c.g; a[2] += c.b; a[3] += c.a; n++;
      }
      drow[x] = kp_color_to_premul(kp_color_new(clamp8(a[0] / n), clamp8(a[1] / n),
                                                clamp8(a[2] / n), clamp8(a[3] / n)));
    }
  }

  kp_image_free(tmp);
  kp_image_free(vert);
  cairo_surface_mark_dirty(kp_image_surface(img));
}

void
kp_effect_sharpen(KpImage *img, KpRect r, int amount)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;
  if (amount < 1)
    amount = 1;
  if (amount > 100)
    amount = 100;

  /* Unsharp mask expressed as a kernel: center 1 + a, neighbours -a/4. */
  KpKernel k = { .w = 3, .h = 3, .divisor = 1.0, .bias = 0 };
  double a = amount / 100.0 * 2.0;
  k.k[1][1] = 1 + 4 * a;
  k.k[0][1] = k.k[2][1] = k.k[1][0] = k.k[1][2] = -a;

  convolve(img, r, &k);
}

void
kp_effect_emboss(KpImage *img, KpRect r)
{
  /* Sum zero, so a flat area becomes mid grey rather than white; the relief
   * comes from the gradient. */
  KpKernel k = { .w = 3, .h = 3, .divisor = 1.0, .bias = 128 };
  static const double emboss[3][3] = { { -2, -1, 0 }, { -1, 0, 1 }, { 0, 1, 2 } };
  for (int y = 0; y < 3; y++)
    for (int x = 0; x < 3; x++)
      k.k[y][x] = emboss[y][x];

  convolve(img, r, &k);
}

/* ------------------------------------------------------ color corrections */

void
kp_effect_balance(KpImage *img, KpRect r)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  double mean[3] = { 0, 0, 0 };
  long n = 0;

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *row = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      KpColor c = kp_color_from_premul(row[x]);
      mean[0] += c.r; mean[1] += c.g; mean[2] += c.b; n++;
    }
  }
  if (!n)
    return;

  /* Gray world: scale each channel so its mean matches the overall mean. */
  double gray = (mean[0] + mean[1] + mean[2]) / 3.0;
  double gain[3];
  for (int i = 0; i < 3; i++)
    gain[i] = mean[i] > 1 ? gray / mean[i] : 1.0;

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *row = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      KpColor c = kp_color_from_premul(row[x]);
      row[x] = kp_color_to_premul(kp_color_new(clamp8(c.r * gain[0]),
                                               clamp8(c.g * gain[1]),
                                               clamp8(c.b * gain[2]), c.a));
    }
  }
  cairo_surface_mark_dirty(kp_image_surface(img));
}

void
kp_effect_tone_enhance(KpImage *img, KpRect r)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  /* Global histogram equalization per channel - KolourPaint's "Histogram
   * Equalizer". Its Tone Enhance is CLAHE (local, tiled); that is a different
   * effect and can come later without changing this API. */
  long hist[3][256] = { { 0 } };
  long n = 0;

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *row = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      KpColor c = kp_color_from_premul(row[x]);
      hist[0][c.r]++; hist[1][c.g]++; hist[2][c.b]++; n++;
    }
  }
  if (n < 2)
    return;

  guint8 lut[3][256];
  for (int ch = 0; ch < 3; ch++) {
    /* Textbook equalization maps the CDF onto 0..255, which turns a flat image
     * into a white one: if every pixel is the same value, that value is the
     * whole range. KolourPaint's tone enhance is local (CLAHE) and does not
     * have this problem, so the flat case is left alone here. */
    int vmin = 0, vmax = 255;
    while (vmin <= 255 && hist[ch][vmin] == 0) vmin++;
    while (vmax >= 0 && hist[ch][vmax] == 0) vmax--;
    if (vmin > vmax || vmin == vmax) {
      for (int v = 0; v < 256; v++) lut[ch][v] = (guint8) v;
      continue;
    }

    long cum = 0, floor = hist[ch][vmin];
    for (int v = 0; v < vmin; v++) lut[ch][v] = (guint8) vmin;
    for (int v = vmin; v <= vmax; v++) {
      cum += hist[ch][v];
      lut[ch][v] = (guint8) ((cum - floor) * 255 / (n - floor));
    }
    for (int v = vmax + 1; v < 256; v++) lut[ch][v] = 255;
  }

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *row = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      KpColor c = kp_color_from_premul(row[x]);
      row[x] = kp_color_to_premul(kp_color_new(lut[0][c.r], lut[1][c.g], lut[2][c.b], c.a));
    }
  }
  cairo_surface_mark_dirty(kp_image_surface(img));
}

void
kp_effect_hsv(KpImage *img, KpRect r, int hue_deg, int saturation_pct, int value_pct)
{
  r = clip_to_image(img, r);
  if (!kp_rect_valid(r))
    return;

  double dh = (hue_deg % 360) / 360.0;
  double ds = saturation_pct / 100.0;
  double dv = value_pct / 100.0;
  if (dh == 0 && ds == 0 && dv == 0)
    return;

  guint32 *px = kp_image_data(img);
  int stride = kp_image_stride(img);

  for (int y = r.y; y < r.y + r.h; y++) {
    guint32 *row = ROW(px, stride, y);
    for (int x = r.x; x < r.x + r.w; x++) {
      KpColor c = kp_color_from_premul(row[x]);

      double R = c.r / 255.0, G = c.g / 255.0, B = c.b / 255.0;
      double mx = fmax(R, fmax(G, B)), mn = fmin(R, fmin(G, B));
      double v = mx;
      double d = mx - mn;
      double s = mx > 0 ? d / mx : 0;
      double h;

      if (d == 0)
        h = 0;
      else if (mx == R)
        h = fmod((G - B) / d + (G < B ? 6 : 0), 6.0) / 6.0;
      else if (mx == G)
        h = ((B - R) / d + 2) / 6.0;
      else
        h = ((R - G) / d + 4) / 6.0;

      h = fmod(h + dh, 1.0); if (h < 0) h += 1.0;
      s = fmin(1.0, fmax(0.0, s + ds));
      v = fmin(1.0, fmax(0.0, v + dv));

      double rr, gg, bb;
      if (s == 0) {
        rr = gg = bb = v;
      } else {
        double hh = h * 6.0;
        int i = (int) hh;
        double f = hh - i;
        double p = v * (1 - s);
        double q = v * (1 - s * f);
        double t = v * (1 - s * (1 - f));
        switch (i) {
          case 0:  rr = v; gg = t; bb = p; break;
          case 1:  rr = q; gg = v; bb = p; break;
          case 2:  rr = p; gg = v; bb = t; break;
          case 3:  rr = p; gg = q; bb = v; break;
          case 4:  rr = t; gg = p; bb = v; break;
          default: rr = v; gg = p; bb = q; break;
        }
      }

      row[x] = kp_color_to_premul(kp_color_new(clamp8(rr * 255), clamp8(gg * 255),
                                               clamp8(bb * 255), c.a));
    }
  }
  cairo_surface_mark_dirty(kp_image_surface(img));
}

/* ------------------------------------------------------------- autocrop */

KpRect
kp_image_autocrop_rect(const KpImage *img, KpColor background)
{
  int w = kp_image_width(img), h = kp_image_height(img);
  int top = h, bottom = -1, left = w, right = -1;

  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      if (kp_color_equal(kp_image_get_color(img, x, y), background))
        continue;
      if (y < top) top = y;
      if (y > bottom) bottom = y;
      if (x < left) left = x;
      if (x > right) right = x;
    }
  }

  if (bottom < top)                       /* nothing but background */
    return kp_rect_empty();
  return (KpRect){ left, top, right - left + 1, bottom - top + 1 };
}
