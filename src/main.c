/* kpaint - a GNOME-native paint program, modelled on KolourPaint's design.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <adwaita.h>
#include "ui/kp-window.h"

int
main(int argc, char *argv[])
{
  AdwApplication *app = kp_app_new();

  int status = g_application_run(G_APPLICATION(app), argc, argv);
  g_object_unref(app);
  return status;
}
