#!/bin/bash
# gfx53.sh "SECONDS..." [--at SECONDS ACTION]...: starts a copy of the installed IRIX 5.3 (onyx53-clean.img) with the graphical console, without a serial
# login; pictures at SECONDS go to $RUN/pSECONDS.ppm ($RUN: work/run53), all of them to $RUN/sheet.png. TRACE=1: the trace in $RUN/gfx.err.
# SCRIPT=FILE: a sh script of this computer that root runs in IRIX from second 41 on (PORT: a free port here); its output: $RUN/script.out.
# DISKS="--disk FILE ...": more disks. BOARD=re2-rm5: with more texture memory. GPU=1: this computer's graphics card draws.
# ROMS=FOLDER (whole path): with SGI's PROMs. PROM=3.14 NV=work/disk/onyx53-nvram-g.bin: with the IO4 PROM of IRIX 5.3 and its settings.
repo=$(realpath "$(dirname "$(realpath "$0")")/../../.."); cd "$repo/../onyx" || exit 1; R=$PWD/${RUN:-work/run53}; mkdir -p "$R"; rm -f "$R"/p*.ppm; T=($1); shift
cp --reflink=auto --sparse=always "${DISK:-work/disk/onyx53-clean.img}" "$R/gfx.img"; chmod u+w "$R/gfx.img"; cp "${NV:-work/disk/onyx65-nvram-g.bin}" "$R/gfx.nv"
a=(); for t in "${T[@]}"; do a+=(--at "$t" "picture $R/p$t.ppm"); done
mapfile -d '' -t a < <(python3 -c "
import sys; x = sys.argv[1:]
for t, what in sorted(((float(x[i + 1]), x[i + 2]) for i in range(0, len(x), 3)), key=lambda e: e[0]): print('--at', t, what, sep='\0', end='\0')" "${a[@]}" "$@")
x=()
if [ "$SCRIPT" ]; then
  P=${PORT:-18153}; python3 -c "
import socket, sys, time
d = open(sys.argv[2], 'rb').read().replace(b'\n', b'\r\n'); s = socket.create_server(('127.0.0.1', int(sys.argv[1])))
while True: c, _ = s.accept(); c.sendall(d); time.sleep(1); c.close()" $P "$SCRIPT" & H=$!; trap 'kill $H' EXIT
  x=(--expect 'onyx login: ' --send 'root\r' --expect '(vt100) ' --send '\r' --expect '# '
     --send "sleep 3 | telnet 10.0.2.2 $P | tr -d '\\015' | sed '1,/^Escape/d' > /tmp/s; sh /tmp/s\\r")
fi
timeout ${LIMIT:-170} "${VB_IP19:-$repo/build/vb_ip19}" ${EXTRA:-} ${ROMS:+--roms "$ROMS" --io4-prom "${PROM:-4.21}"} --nvram "$R/gfx.nv" --disk "$R/gfx.img" ${DISKS:-} \
  --graphics ${BOARD:-re2}${GPU:+,gpu} --net user ${TRACE:+--debug trace} --seconds "$((${T[-1]%.*} + 1))" "${x[@]}" "${a[@]}" > "$R/gfx.out" 2> "$R/gfx.err"; echo "exit $?"; tr -d '\r' < "$R/gfx.out" | sed -n '/ 1#/,$p' > "$R/script.out"
python3 - "$R" "${T[@]}" <<'P'
import sys
from PIL import Image
r, *t = sys.argv[1:]; n = min(3, len(t)); o = Image.new('RGB', (640 * n, 512 * ((len(t) + n - 1) // n)))
for i, x in enumerate(t):
    try: o.paste(Image.open(f'{r}/p{x}.ppm').convert('RGB').resize((638, 510)), (i % n * 640, i // n * 512))
    except OSError as e: print(e)
o.save(r + '/sheet.png')
P
