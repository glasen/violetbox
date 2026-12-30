#!/bin/bash
# run.sh gltest|igltest|xtest GROUPS [SECONDS]: runs a test program on the emulated Onyx with IRIX 6.5 (bare X server); 5.3: run53.sh.
# EXTRA="--cpus 2": more options for the emulator. RUN=DIR PORT=N for a second one at the same time; NOTRACE=" " without trace; GPU=1: the PC's graphics card draws. Output: $RUN/PROGRAM.out
tools=$(dirname "$(realpath "$0")")/../tools; cd "$tools/../../../../onyx" || exit 1; export RUN=${RUN:-work/run}; mkdir -p $RUN
tar --format=v7 -cf $RUN/$1.tar -C "$tools/../gltest" $1 || exit 1
cat > $RUN/$1.sh <<X
/etc/init.d/xdm stop; killall xdm Xsgi; sleep 3; /usr/gfx/gfxinit; (/usr/bin/X11/Xsgi -bs -nobitscale -c -pseudomap 4sight :0 > /tmp/x.log 2>&1 &) ; sleep 5
DISPLAY=:0; export DISPLAY
/tmp/v/$1 $2 2>&1; echo ENDE
X
DATA=$RUN/$1.tar "$tools/gsh.sh" "${3:-75}" $RUN/$1.sh $EXTRA > $RUN/$1.out; python3 "$tools/ppm.py" $RUN/gfx.ppm $RUN/gfx.png
sed -n '/^\(ok\|BAD\|- \)/,$p' $RUN/$1.out | grep -v '^IRI[SX]'
