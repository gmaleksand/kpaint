# KPaint

A bitmap paint program for GNOME, written in C against GTK 4 / libadwaita,
built as a re-implementation of [KolourPaint](https://apps.kde.org/kolourpaint/)'s design.

## Build

```sh
meson setup _build
ninja -C _build
./_build/src/kpaint

meson test -C _build                 # core suite always runs; ui suite skips itself
xvfb-run -a meson test -C _build     # ...unless you want the ui suite headless

meson setup _asan -Db_sanitize=address,undefined && ninja -C _asan
```

Dependencies (Debian names): `libgtk-4-dev` (>= 4.14), `libadwaita-1-dev`
(>= 1.4), `libgdk-pixbuf-2.0-dev`, `libcairo2-dev`, `libpango1.0-dev`
(>= 1.44), `meson`, `ninja-build`.

Two test suites:

- **`core`** - the engine alone: no display, no widgets. This is the payoff of
  keeping `src/core/` GTK-free.
- **`ui`** - drives `KpCanvas` through `kp_canvas_press/motion/release` (the
  same entry points the gesture controllers call), builds a real `KpWindow`,
  renders the canvas to a surface and asserts on the pixels, and checks the
  accelerator table. Skips itself when there is no display.

`tests/lsan.supp` suppresses fontconfig's own leaks, which are not ours.
