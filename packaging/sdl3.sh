#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds SDL 3 for Ubuntu 24.04, which has no package of it: as a static library that goes
# into the program, and with sound only, as Violetbox uses nothing else of it.
# usage: sdl3.sh INSTALL-FOLDER
set -eu
version=3.4.22
sum=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
work=$(mktemp -d)
curl -fsSL -o "$work/sdl.tar.gz" \
  "https://github.com/libsdl-org/SDL/releases/download/release-$version/SDL3-$version.tar.gz"
echo "$sum  $work/sdl.tar.gz" | sha256sum -c
tar -xf "$work/sdl.tar.gz" -C "$work"
cmake -S "$work/SDL3-$version" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$1" -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_UNIX_CONSOLE_BUILD=ON \
  -DSDL_VIDEO=OFF -DSDL_RENDER=OFF -DSDL_GPU=OFF -DSDL_CAMERA=OFF \
  -DSDL_JOYSTICK=OFF -DSDL_HAPTIC=OFF -DSDL_HIDAPI=OFF -DSDL_SENSOR=OFF
cmake --build "$work/build"
cmake --install "$work/build"
rm -rf "$work"
