# SPDX-License-Identifier: GPL-3.0-or-later
test_core = executable('test-core', files('test-core.c'),
  dependencies: [kpcore_dep],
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
