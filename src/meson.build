# SPDX-License-Identifier: GPL-3.0-or-later
# The core is deliberately GTK-free: it only needs glib + cairo + gdk-pixbuf,
# so it can be unit tested without a display and reused by a CLI later
# (KolourPaint gets this separation from its imagelib/ layer).
kpcore = static_library(
  'kpcore',
  files(
    'core/kp-color.c',
    'core/kp-image.c',
    'core/kp-effects.c',
    'core/kp-command.c',
    'core/kp-text.c',
    'core/kp-tools.c',
    'core/kp-document.c',
    'core/kp-export.c',
  ),
  dependencies: [glib_dep, gio_dep, gobject_dep, cairo_dep, pango_dep, pixbuf_dep, m_dep],
  include_directories: include_directories('core'),
)

kpcore_dep = declare_dependency(
  link_with: kpcore,
  include_directories: include_directories('core'),
  dependencies: [glib_dep, gio_dep, gobject_dep, cairo_dep, pango_dep, pixbuf_dep, m_dep],
)

# The widget layer is a library too, so the tests can drive the same input path
# the gesture controllers use.
kpui = static_library(
  'kpui',
  files(
    'ui/kp-canvas.c',
    'ui/kp-window.c',
  ),
  c_args: kpaint_c_args,
  dependencies: [gtk_dep, adw_dep, kpcore_dep],
  include_directories: include_directories('ui'),
)

kpui_dep = declare_dependency(
  link_with: kpui,
  include_directories: include_directories('ui'),
  dependencies: [gtk_dep, adw_dep, kpcore_dep],
)

executable(
  'kpaint',
  files('main.c'),
  dependencies: [kpui_dep],
  install: true,
)
