#!/bin/bash
# gfx.sh SECONDS COMMAND: boots a copy of the IRIX with the graphics driver (onyx65-gfx.img, window system off),
# (NOTRACE=" " leaves the trace out: a 3D scene fills gigabytes.)
# logs in and runs COMMAND; SECONDS of machine time in all (login comes at 47). Console: work/run/gfx.out, trace: gfx.err.
repo=$(realpath "$(dirname "$(realpath "$0")")/../../.."); cd "$repo/.." || exit 1
R=onyx/${RUN:-work/run}; mkdir -p $R; cp --sparse=always onyx/work/disk/onyx65-gfx.img $R/gfx.img; cp onyx/work/disk/onyx65-nvram.bin $R/gfx.nv
timeout ${LIMIT:-170} "${SGBIN:-$repo/build/sg_ip19}" --roms siliconghost-run/roms --nvram $R/gfx.nv --disk $R/gfx.img \
  --graphics re2${GPU:+,gpu} --screenshot $R/gfx.ppm --net user ${NOTRACE:---debug trace} --seconds "$1" --expect 'to continue' --send '\r' \
  --expect 'console login: ' --send 'root\r' --expect '(vt100) ' --send '\r' --expect '# ' --send "$2\\r" "${@:3}" > $R/gfx.out 2> $R/gfx.err
echo "exit $?"
