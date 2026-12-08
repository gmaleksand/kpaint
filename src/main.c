/* kpaint - a GNOME-native paint program, modelled on KolourPaint's design.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <adwaita.h>
#include "ui/kp-window.h"

static void
on_activate(GtkApplication *app, gpointer user_data)
{
  (void) user_data;
  GtkWidget *window = kp_window_new(ADW_APPLICATION(app));
  gtk_window_set_title(GTK_WINDOW(window), "KPaint");
  gtk_window_set_default_size(GTK_WINDOW(window), 1100, 760);
  gtk_window_present(GTK_WINDOW(window));
}

static void
on_open(GtkApplication *app, GFile **files, gint n_files, gpointer user_data)
{
  (void) user_data;
  GtkWindow *window = gtk_application_get_active_window(app);
  if (!window) {
    window = GTK_WINDOW(kp_window_new(ADW_APPLICATION(app)));
    gtk_window_set_default_size(window, 1100, 760);
  }

  for (gint i = 0; i < n_files; i++) {
    char *path = g_file_get_path(files[i]);
    if (path) {
      kp_window_open_file(KP_WINDOW(window), path);
      g_free(path);
    }
  }
  gtk_window_present(window);
}

int
main(int argc, char *argv[])
{
  AdwApplication *app = adw_application_new("org.gmaleksand.kpaint", G_APPLICATION_HANDLES_OPEN);

  g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
  g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
  kp_window_set_accels(GTK_APPLICATION(app));

  int status = g_application_run(G_APPLICATION(app), argc, argv);
  g_object_unref(app);
  return status;
}
