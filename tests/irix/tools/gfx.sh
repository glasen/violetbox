#!/bin/bash
# gfx.sh SECONDS COMMAND: boots a copy of the IRIX with the graphics driver (onyx65-gfx.img, window system off),
# (NOTRACE=" " leaves the trace out: a 3D scene fills gigabytes.)
# (DISK=FILE: another one, such as work/disk/onyx25.img for "--cpu r10000".)
# ROMS=FOLDER (whole path): with SGI's PROMs.
# logs in and runs COMMAND; SECONDS of machine time in all (login comes at 47). Console: work/run/gfx.out, trace: gfx.err.
repo=$(realpath "$(dirname "$(realpath "$0")")/../../.."); cd "$repo/.." || exit 1
R=onyx/${RUN:-work/run}; mkdir -p $R; cp --sparse=always onyx/${DISK:-work/disk/onyx65-gfx.img} $R/gfx.img; chmod u+w $R/gfx.img; cp onyx/work/disk/onyx65-nvram.bin $R/gfx.nv
ask=(--expect 'to continue' --send '\r'); [ "$ROMS" ] || ask=()  # (only SGI's PROM asks)
timeout ${LIMIT:-170} "${VB_IP19:-$repo/build/vb_ip19}" ${ROMS:+--roms "$ROMS"} --nvram $R/gfx.nv --disk $R/gfx.img \
  --graphics ${BOARD:-re2}${GPU:+,gpu} --screenshot $R/gfx.ppm --net user ${NOTRACE:---debug trace} --seconds "$1" "${ask[@]}" \
  --expect 'console login: ' --send 'root\r' --expect '(vt100) ' --send '\r' --expect '# ' --send "$2\\r" "${@:3}" > $R/gfx.out 2> $R/gfx.err
echo "exit $?"
