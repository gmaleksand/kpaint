#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Undo scripts/install-user.sh: remove the per-user install from the
# prefix it recorded in the _user build dir ($HOME/.local by default,
# or $KP_PREFIX). Meson has no `uninstall` subcommand - the uninstall
# target lives in the build dir itself, hence `ninja -C ... uninstall`.
set -eu

src=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
prefix=${KP_PREFIX:-$HOME/.local}
build=$src/_user

if [ ! -f "$build/build.ninja" ]; then
  echo "No _user build dir under $src - nothing to uninstall." >&2
  echo "Configured another prefix? Run: ninja -C <builddir> uninstall" >&2
  exit 1
fi

ninja -C "$build" uninstall

# Same cache refresh as the install, for the same reason: a stale icon
# cache would keep showing a launcher that no longer exists.
icons=$prefix/share/icons/hicolor
apps=$prefix/share/applications
if [ -f "$icons/index.theme" ] && command -v gtk-update-icon-cache >/dev/null 2>&1; then
  gtk-update-icon-cache -q -t -f "$icons" || true
fi
if [ -d "$apps" ] && command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database "$apps" || true
fi

echo
echo "KPaint is removed from $prefix."
