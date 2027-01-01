#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Makes the AppImage, with Qt and the other libraries in it, from a finished build. To be run
# on the oldest Ubuntu it shall work on.
# usage: appimage.sh BUILD-FOLDER OUTPUT-FILE
set -eu
deploy=1-alpha-20251107-1
deploy_sum=c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
qt=1-alpha-20250213-1
qt_sum=15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724
work=$(mktemp -d)
fetch() {  # URL FILE SUM
  curl -fsSL -o "$2" "$1"
  echo "$3  $2" | sha256sum -c
  chmod +x "$2"
}
github=https://github.com/linuxdeploy
fetch $github/linuxdeploy/releases/download/$deploy/linuxdeploy-x86_64.AppImage \
  "$work/linuxdeploy-x86_64.AppImage" $deploy_sum
fetch $github/linuxdeploy-plugin-qt/releases/download/$qt/linuxdeploy-plugin-qt-x86_64.AppImage \
  "$work/linuxdeploy-plugin-qt-x86_64.AppImage" $qt_sum
DESTDIR="$work/AppDir" cmake --install "$1" --prefix /usr --strip
export APPIMAGE_EXTRACT_AND_RUN=1  # needs no FUSE
export QMAKE=/usr/bin/qmake6
# The window under Wayland as well as X11
export EXTRA_PLATFORM_PLUGINS="libqwayland-generic.so;libqwayland-egl.so"
export EXTRA_QT_MODULES="waylandcompositor"
export LDAI_OUTPUT="$2"
"$work/linuxdeploy-x86_64.AppImage" --appdir "$work/AppDir" --plugin qt --output appimage
rm -rf "$work"
