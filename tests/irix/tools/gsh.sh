#!/bin/bash
# gsh.sh SECONDS SCRIPT: gfx.sh with a script file of this computer, fetched over the emulated network and run by /bin/sh; prints its output.
# DATA=FILE.tar: that file unpacked in /tmp/v first.
tools=$(dirname "$(realpath "$0")"); cd "$tools/../../../../onyx" || exit 1; export RUN=${RUN:-work/run}
P=${PORT:-18099}
python3 -c "
import socket, sys, threading, time
def serve(port, d, wait):
    s = socket.create_server(('127.0.0.1', port))
    while True:
        c, _ = s.accept(); c.sendall(d); time.sleep(wait); c.close()
script = open(sys.argv[1], 'rb').read()
if len(sys.argv) > 2:
    script = b'''mkdir /tmp/v; (cd /tmp/v; perl -e 'use Socket;socket(S,2,SOCK_STREAM,6);connect(S,sockaddr_in(%d,inet_aton(\"10.0.2.2\")))||die;
print while read(S,\$_,65536)' | tar xf -)
''' % ($P + 1) + script
    threading.Thread(target=serve, args=($P + 1, open(sys.argv[2], 'rb').read(), 0), daemon=True).start()
serve($P, script.replace(b'\n', b'\r\n'), 1)" "$2" $DATA & H=$!; trap 'kill $H' EXIT
LIMIT=${LIMIT:-900} "$tools/gfx.sh" "$1" "sleep 3 | telnet 10.0.2.2 $P | tr -d '\\015' | sed '1,/^Escape/d' > /tmp/s; /bin/sh /tmp/s" "${@:3}"
tr -d '\r' < $RUN/gfx.out | sed -n '/IRIS 1#/,$p'
