/* kp-effects.h - the Image/Colors menu, i.e. KolourPaint's imagelib/effects/.
 *
 * KolourPaint models each effect as a kpAbstractEffect subclass with a widget
 * and an applyEffect(), all driven by one dialog (kpEffectsDialog) that previews
 * the result on the canvas before committing a command. We keep the shape:
 * these are pure functions over a rectangle, and the window owns the dialog,
 * the preview and the undo command.
 *
 * Every effect takes a KpRect because the menu items act on the selection when
 * there is one ("Invert Colors" in KolourPaint inverts the selection only). The
 * rectangle is clipped to the image, so passing the whole image is always safe.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef KP_EFFECTS_H
#define KP_EFFECTS_H

#include "kp-image.h"

/* One-pixel-wide helpers are deliberately absent: an effect either works on a
 * rect or it is a tool. */

void kp_effect_invert(KpImage *img, KpRect r);
void kp_effect_grayscale(KpImage *img, KpRect r);

/* KolourPaint's "Convert to Black And White": monochrome with error diffusion,
 * which is what makes it look like a photocopy rather than a threshold mess. */
void kp_effect_black_white(KpImage *img, KpRect r);

/* Posterize: quantize each channel to `levels` steps (2..255). KolourPaint's
 * Flatten effect. */
void kp_effect_flatten(KpImage *img, KpRect r, int levels);

/* Softening and sharpening: the two halves of "Soften & Sharpen". */
void kp_effect_blur(KpImage *img, KpRect r, int radius);
void kp_effect_sharpen(KpImage *img, KpRect r, int amount);   /* 1..100 */

/* Convolution filters, kept separate from the sliders above because the kernel
 * is fixed. */
void kp_effect_emboss(KpImage *img, KpRect r);

/* Colour corrections. */
void kp_effect_balance(KpImage *img, KpRect r);          /* gray-world balance */
void kp_effect_tone_enhance(KpImage *img, KpRect r);     /* histogram equalizer */
void kp_effect_hsv(KpImage *img, KpRect r,
                   int hue_deg, int saturation_pct, int value_pct);

/* Image transforms that need the whole image (kpTransform*). */
KpRect kp_image_autocrop_rect(const KpImage *img, KpColor background);

#endif /* KP_EFFECTS_H */
