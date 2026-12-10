# SPDX-License-Identifier: GPL-3.0-or-later
app_id = 'org.gmaleksand.kpaint'

# Exec= is filled in with the directory the binary is installed to, because
# gnome-shell resolves a bare `kpaint` against the *session* PATH - which on
# GNOME does not include ~/.local/bin. A bare name therefore shows a launcher in
# the app grid that refuses to start after scripts/install-user.sh.
desktop = configure_file(
  input: app_id + '.desktop',
  output: app_id + '.desktop',
  configuration: {'BINDIR': get_option('prefix') / get_option('bindir')},
  install: true,
  install_dir: get_option('datadir') / 'applications',
)

# A launcher gnome-shell cannot parse is simply missing from the app grid, with
# no error anywhere, so check the generated file when the validator exists.
desktop_file_validate = find_program('desktop-file-validate', required: false)
if desktop_file_validate.found()
  test('desktop-file', desktop_file_validate, args: [desktop])
endif

# The launcher icon has to go into the *system* icon theme: gnome-shell resolves
# the Icon= key through the default theme search path and never looks inside our
# private datadir/kpaint/icons, which only holds the tool palette glyphs the app
# loads itself (see KP_ICON_DIR_* in the top-level meson.build).
install_data('icons/hicolor/scalable/apps/' + app_id + '.svg',
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps')

# The tool palette glyphs. Kept under a hicolor/ tree so the directory we hand
# to gtk_icon_theme_add_search_path() is a real icon theme path.
install_subdir('icons/hicolor',
  install_dir: get_option('datadir') / 'kpaint' / 'icons',
  strip_directory: false)
