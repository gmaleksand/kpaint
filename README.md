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

## Install - and getting it into the app grid

```sh
./scripts/install-user.sh          # per-user, no root: ~/.local
sudo meson install -C _build       # system-wide, whatever prefix _build has
ninja -C _user uninstall           # undo the per-user install
./scripts/uninstall-user.sh        # same, plus cache refresh
```

`scripts/install-user.sh` configures a separate `_user` build dir with
`--prefix=~/.local`, builds, installs and refreshes the caches. `~/.local/share`
is an XDG data dir gnome-shell scans, so the launcher shows up in the overview
without a logout; search for "kpaint".

