# SPDX-License-Identifier: GPL-3.0-or-later
project('kpaint', 'c',
  version: '0.1.0',
  license: 'GPL-3.0-or-later',
  meson_version: '>= 0.60',
  default_options: ['c_std=c11', 'warning_level=2', 'buildtype=debugoptimized'])

gtk_dep    = dependency('gtk4', version: '>= 4.14')
adw_dep    = dependency('libadwaita-1', version: '>= 1.4')
pixbuf_dep = dependency('gdk-pixbuf-2.0')
cairo_dep  = dependency('cairo')
pango_dep  = dependency('pangocairo', version: '>= 1.44')
glib_dep   = dependency('glib-2.0')
gio_dep    = dependency('gio-2.0')
gobject_dep = dependency('gobject-2.0')

cc = meson.get_compiler('c')
m_dep = cc.find_library('m', required: false)

# Our tool icons live in data/icons/hicolor/symbolic/actions. The app adds two
# icon-theme search paths at startup: the installed one, and the source tree one
# so `ninja -C _build && _build/src/kpaint` works without installing.
kpaint_c_args = [
  '-DKP_ICON_DIR_BUILD="@0@"'.format(meson.current_source_dir() / 'data' / 'icons'),
  '-DKP_ICON_DIR_INSTALL="@0@"'.format(get_option('datadir') / 'kpaint' / 'icons'),
]

subdir('src')
subdir('tests')
subdir('data')
