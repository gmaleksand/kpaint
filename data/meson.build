# SPDX-License-Identifier: GPL-3.0-or-later
install_data('org.gmaleksand.kpaint.desktop',
  install_dir: get_option('datadir') / 'applications')

# The tool palette glyphs. Kept under a hicolor/ tree so the directory we hand
# to gtk_icon_theme_add_search_path() is a real icon theme path.
install_subdir('icons/hicolor',
  install_dir: get_option('datadir') / 'kpaint' / 'icons',
  strip_directory: false)
