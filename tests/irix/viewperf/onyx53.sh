#!/bin/bash
# onyx53.sh NAME [SCENE...]: draws Viewperf's scenes (all) on the emulated Onyx with IRIX 5.3 (o32 program: specviewperf/vp53); pictures in work/vp/share/NAME, then compare.py NAME.
# GPU=1: the PC's graphics card draws. SECONDS_=N machine time (default 500), RUN=, PORT= for a second one at the same time. scenes.py has to have run once.
tools=$(dirname "$(realpath "$0")")/../tools; cd "$tools/../../../../onyx" || exit 1; name=$1; shift; share=work/vp/share; export RUN=${RUN:-work/run53/vp}; mkdir -p $RUN $share/$name
all="${*:-$(grep -o '^[a-z]*[0-9]*)' $share/run.sh | tr -d ')' | tr '\n' ' ')}"
# The scenes come on a second disk (EFS), the pictures go to a third without a file system, 4 MB each.
d=work/vp/data53; [ -f $d.img ] || { mkdir -p $d; cp -r $share/{AWadvs-03,DRV-06,DX-05,Light-03,ProCDRS-02,run.sh,viewperf53} $d/; python3 "$tools/efsdisk.py" $d.img vp=$d > /dev/null; rm -r $d; }
rm -f $RUN/out.img; python3 - $RUN/out.img <<'X'
import struct, sys  # a volume header with only the whole disk (partition 10) and the header (8)
h = bytearray(512); struct.pack_into('>I', h, 0, 0x0BE5A941); n = 200 << 11
struct.pack_into('>3I', h, 312 + 12 * 8, 4096, 0, 0); struct.pack_into('>3I', h, 312 + 12 * 10, n, 0, 6)
struct.pack_into('>I', h, 504, -sum(struct.unpack('>128I', h)) & 0xFFFFFFFF); f = open(sys.argv[1], 'wb'); f.write(h); f.truncate(n * 512)
X
cat > $RUN/vp.sh <<X
/etc/init.d/xdm stop; killall xdm Xsgi; sleep 3; /usr/gfx/gfxinit; (/usr/bin/X11/Xsgi -bs -nobitscale -c -pseudomap 4sight :0 > /tmp/x.log 2>&1 &) ; sleep 6
DISPLAY=:0; export DISPLAY; mkdir /mnt53 /tmp/vp; mount -r -t efs /dev/dsk/dks0d2s7 /mnt53; ln -s /mnt53/vp /share; OUT=/tmp/vp; VIEWPERF=/share/viewperf53; export OUT VIEWPERF; k=64
for s in $all; do sh /share/run.sh onyx \$s; dd if=/tmp/vp/\$s.ppm of=/dev/rdsk/dks0d3vol bs=64k seek=\$k conv=sync 2>&1 | grep -v records; rm -f /tmp/vp/\$s.ppm; k=\`expr \$k + 64\`; done; echo ENDE
X
DISKS="--disk $d.img --disk $RUN/out.img" SCRIPT=$RUN/vp.sh LIMIT=${LIMIT:-900} "$tools/gfx53.sh" "${SECONDS_:-500}" > /dev/null
grep 'done [^0]\|rror\|annot' $RUN/script.out; grep -c 'done 0' $RUN/script.out
python3 - $RUN/out.img $share/$name $all <<'X'
import re, sys
f = open(sys.argv[1], 'rb')
for k, n in enumerate(sys.argv[3:]):
    f.seek((k + 1) << 22); d = f.read(1 << 22); m = re.match(rb'P6\s+(?:#[^\n]*\n)*(\d+)\s+(\d+)\s+255\s', d)
    if m: open(f'{sys.argv[2]}/{n}.ppm', 'wb').write(d[:m.end() + 3 * int(m[1]) * int(m[2])])
X
