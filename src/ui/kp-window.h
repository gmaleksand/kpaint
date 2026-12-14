/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KP_WINDOW_H
#define KP_WINDOW_H

#include <adwaita.h>
#include "kp-canvas.h"
#include "kp-document.h"

#define KP_TYPE_WINDOW (kp_window_get_type())
G_DECLARE_FINAL_TYPE(KpWindow, kp_window, KP, WINDOW, AdwApplicationWindow)

/* The application, deliberately non-unique (see kp_app_new in kp-window.c):
 * every launch is its own instance, so two KPaints can run side by side. */
AdwApplication *kp_app_new(void);

GtkWidget *kp_window_new(AdwApplication *app);
void       kp_window_set_accels(GtkApplication *app);
void       kp_window_open_file(KpWindow *window, const char *path);

/* The window's whole job is wiring the document, the history and the canvas
 * together, so the tests assert that wiring directly. */
/* The More Effects dialog while it is open, NULL otherwise. AdwDialog lives in
 * the window's native overlay rather than in the widget tree, and its preview
 * behaviour (apply vs cancel) is worth testing directly. */
AdwDialog *kp_window_get_effects_dialog(KpWindow *window);

/* The unsaved-changes prompt while it is up, NULL otherwise. */
AdwDialog *kp_window_get_confirm_dialog(KpWindow *window);

/* The zoom menu button in the status bar, while the window is up. */
GtkWidget *kp_window_get_zoom_menu(KpWindow *window);

KpCanvas  *kp_window_get_canvas(KpWindow *window);
KpDocument *kp_window_get_document(KpWindow *window);

#endif /* KP_WINDOW_H */
