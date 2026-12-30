#!/bin/bash
# run53.sh gltest|igltest|xtest GROUPS [SECONDS]: the same checks on IRIX 5.3 (o32 programs gltest53, igltest53, built with cc -o32 -mips2), with a bare X server.
# RUN=DIR PORT=N for a second one at the same time, GPU=1, TRACE=1 as in tools/gfx53.sh. Output: $RUN/script.out
tools=$(dirname "$(realpath "$0")")/../tools; cd "$tools/../../../../onyx" || exit 1; export RUN=${RUN:-work/run53/gt}; mkdir -p $RUN
python3 - $1 $2 "$tools/../gltest" > $RUN/in.sh <<'P'
import sys, binascii
name, groups, here = sys.argv[1:]; d = open(f'{here}/{name}' + ('' if name == 'xtest' else '53'), 'rb').read()
print("cd /tmp; uudecode << 'UUEND'\nbegin 755 " + name)
for i in range(0, len(d), 45): print(binascii.b2a_uu(d[i:i + 45], backtick=True).decode(), end='')
print(f"`\nend\nUUEND\nchmod 755 {name}; /etc/init.d/xdm stop; killall xdm Xsgi; sleep 3; /usr/gfx/gfxinit\n(/usr/bin/X11/Xsgi -bs -nobitscale -c -pseudomap 4sight :0 > /tmp/x.log 2>&1 &) ; sleep 6\n"
      f"DISPLAY=:0; export DISPLAY; uname -a; ./{name} {groups} 2>&1; echo ENDE")
P
SCRIPT=$RUN/in.sh "$tools/gfx53.sh" "${3:-150}" > /dev/null; cat $RUN/script.out
