#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Tries a finished package: the built-in PROM has to come up without a window, and the
# window has to open and stay open. Needs xvfb.
# usage: try.sh PROGRAM
set -eu
work=$(mktemp -d)
"$1" --version
for machine in indy indigo; do
  sleep 15 | timeout 20 "$1" --machine $machine --graphics none --headless --audio off \
    --nvram "$work/$machine.nvram" > "$work/$machine.txt" 2>&1 || true
  cat "$work/$machine.txt"
  grep -q "Command monitor" "$work/$machine.txt"
done
status=0
timeout 10 xvfb-run -a "$1" > "$work/window.txt" 2>&1 || status=$?
cat "$work/window.txt"
[ $status = 124 ]  # still open when the time was up
rm -rf "$work"
echo "$1 works"
