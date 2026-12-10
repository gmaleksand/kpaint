# SPDX-License-Identifier: GPL-3.0-or-later
test_core = executable('test-core', files('test-core.c'),
  dependencies: [kpcore_dep],
  # The icon test reads the source tree: the icons are installed, but a broken
  # one should fail the build, not show up as a blank launcher.
  c_args: ['-DKP_ICON_SOURCE_DIR="@0@"'.format(
    meson.project_source_root() / 'data' / 'icons' / 'hicolor')],
)
test('core', test_core)

# Drives the canvas input path (press/motion/release) - needs a display, and
# skips itself when there is none. Run headless with: xvfb-run meson test
test_ui = executable('test-ui', files('test-ui.c'),
  dependencies: [kpui_dep],
)
test('ui', test_ui,
  env: ['ASAN_OPTIONS=detect_leaks=1',
        'LSAN_OPTIONS=suppressions=' + meson.current_source_dir() / 'lsan.supp'])
