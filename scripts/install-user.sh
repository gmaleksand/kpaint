#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Install KPaint for the current user only - no root, no sudo. Everything lands
# under $HOME/.local, which is an XDG data dir that gnome-shell scans:
#
#   ~/.local/bin/kpaint                                  the binary (on $PATH)
#   ~/.local/share/applications/org.gmaleksand.kpaint.desktop   the launcher
#   ~/.local/share/icons/hicolor/scalable/apps/          the app-grid icon
#
# A system-wide install is the same thing with a /usr/local prefix:
#   meson setup _build --prefix=/usr/local && ninja -C _build && sudo meson install -C _build
set -eu

src=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
prefix=${KP_PREFIX:-$HOME/.local}
build=$src/_user

# A separate build dir: the development _build is usually configured with a
# prefix nobody can write to, and reconfiguring it would surprise the next
# `ninja -C _build && _build/src/kpaint`.
if [ -d "$build" ]; then
  meson setup --reconfigure "$build" --prefix="$prefix" >/dev/null
else
  meson setup "$build" --prefix="$prefix" -Dbuildtype=release
fi

ninja -C "$build"
meson install -C "$build"

# Caches are optional - GTK and gnome-shell both fall back to reading the theme
# directory - but a stale one shows a stale icon. gtk-update-icon-cache refuses
# to write anything for a theme without index.theme, which ~/.local/share/icons
# normally is, so only run it when there is a real theme to refresh.
icons=$prefix/share/icons/hicolor
apps=$prefix/share/applications
if [ -f "$icons/index.theme" ] && command -v gtk-update-icon-cache >/dev/null 2>&1; then
  gtk-update-icon-cache -q -t -f "$icons" || true
fi
if [ -d "$apps" ] && command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database "$apps" || true
fi

echo
echo "KPaint is installed under $prefix - search for 'kpaint' in the overview."
echo "Launcher: $apps/org.gmaleksand.kpaint.desktop"
echo "Remove it again with: $src/scripts/uninstall-user.sh"
