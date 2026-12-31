#!/bin/bash
# onyx.sh NAME [SCENE...]: draws Viewperf's scenes (all) on the emulated Onyx with IRIX 6.5; pictures in work/vp/share/NAME, then compare.py NAME. GPU=1: the PC's graphics card draws.
# SECONDS_=N machine time (default 600), RUN=, PORT= for a second one at the same time. scenes.py has to have run once.
tools=$(dirname "$(realpath "$0")")/../tools; cd "$tools/../../../../onyx" || exit 1; name=$1; shift; share=work/vp/share; export RUN=${RUN:-work/run/vp} NOTRACE=" "; P=${PORT:-18111}
mkdir -p $RUN $share/$name; [ -f work/vp/onyx.tar ] || tar --format=v7 -cf work/vp/onyx.tar -C $share AWadvs-03 DRV-06 DX-05 Light-03 ProCDRS-02 viewperf run.sh
cat > $RUN/vp.sh <<X
/etc/init.d/xdm stop; killall xdm Xsgi; sleep 3; /usr/gfx/gfxinit; (/usr/bin/X11/Xsgi -bs -nobitscale -c -pseudomap 4sight :0 > /tmp/x.log 2>&1 &) ; sleep 5
DISPLAY=:0; export DISPLAY; ln -s /tmp/v /share; OUT=/tmp/vp; export OUT; mkdir /tmp/vp
for s in ${*:-$(grep -o '^[a-z]*[0-9]*)' $share/run.sh | tr -d ')' | tr '\n' ' ')}; do sh /share/run.sh onyx \$s; (echo \$s; cat /tmp/vp/\$s.ppm) | perl -e 'use Socket;socket(S,2,SOCK_STREAM,6);connect(S,sockaddr_in($((P + 5)),inet_aton("10.0.2.2")))||die;while(read(STDIN,\$b,65536)){syswrite(S,\$b,length(\$b))}'; rm -f /tmp/vp/\$s.ppm; done; echo ENDE
X
python3 - $((P + 5)) $share/$name <<'X' &
import re, socket, sys
s = socket.create_server(('127.0.0.1', int(sys.argv[1])))
while True:
    c, _ = s.accept(); d = b''.join(iter(lambda: c.recv(1 << 20), b'')); n, _, p = d.partition(b'\n')
    if re.fullmatch(rb'[a-z]+\d+', n) and p: open(f'{sys.argv[2]}/{n.decode()}.ppm', 'wb').write(p)
X
H=$!; trap 'kill $H' EXIT
LIMIT=${LIMIT:-1500} PORT=$P DATA=work/vp/onyx.tar "$tools/gsh.sh" ${SECONDS_:-600} $RUN/vp.sh > $RUN/vp.out; grep 'done\|rror\|WARN' $RUN/vp.out | grep -v 'done 0'; grep -c 'done 0' $RUN/vp.out
