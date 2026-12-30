#!/usr/bin/env python3
"""boards.py NAME...: runs xtest and gltest on the Indy and Indigo2 with a graphics board, on a copy of the disk; no NAME: lists them. Two boards at once: two calls.
X=GROUPS, GL=GROUPS, IRIS=GROUPS: the groups of xtest, gltest, igltest (empty: not run). VP="SCENE..." or all: Viewperf's scenes, pictures in work/vp/share/NAME (see viewperf/scenes.py). KEEP=1 keeps the copy, MORE: further options of the emulator, ROMS=FOLDER: SGI's PROM. LOOK=1: also pictures of the login screen after a plain start and of guest's desktop at the end (login.png, desktop.png). NAME fresh/OS-MACHINE-BOARD: a disk fresh.py installed. Output: work/boards/NAME/out, a line per board here."""
import binascii, os, re, shutil, signal, socket, struct, subprocess, sys, threading, time
here = os.path.dirname(os.path.realpath(__file__)); root = os.path.realpath(here + '/../../../..'); run = root + '/violetbox-run/'

class Console:
    """The serial console: the emulator's own input and output."""
    def __init__(self, p): self.p, self.data, self.all = p, b'', b''; os.set_blocking(p.stdout.fileno(), False)
    def send(self, text): self.p.stdin.write(text.encode('latin-1')); self.p.stdin.flush()
    def until(self, what, limit):
        end = time.time() + limit
        while True:
            at = re.search(what, self.data)
            if at: before = self.data[:at.start()]; self.last, self.data = at.group(), self.data[at.end():]; return before
            if time.time() > end or self.p.poll() is not None: raise TimeoutError(f'waiting for {what!r}, got {self.data[-300:]!r}')
            new = self.p.stdout.read(65536)
            if new: self.data += new; self.all += new
            else: time.sleep(.05)
    def login(self, limit):
        self.until(rb'login: ', limit); time.sleep(1); self.send('root\r'); self.until(rb'TERM = \([^)]*\) ?|[%#] $', 60)
        if self.last.startswith(b'TERM'): self.send('\r'); self.until(rb'[%#] $', 60)
        self.send('exec /bin/sh\r'); time.sleep(2); self.send("stty -echo; PS1='@''@@'; PS2=\r"); self.until(b'@@@', 60)
    def run(self, command, limit): self.send(command + '\r'); return self.until(b'@@@', limit).decode('latin-1').replace('\r', '')
def serve(port, files):
    """Gives each file as text to IRIX's telnet: one connection, one file, named by the port."""
    def one(port, text):
        s = socket.create_server(('127.0.0.1', port))
        while True: c, _ = s.accept(); c.sendall(text); time.sleep(3); c.close()
    for i, (name, path) in enumerate(files):
        d = open(path, 'rb').read(); text = b'begin 755 ' + name.encode() + b'\r\n' + b''.join(binascii.b2a_uu(d[k:k + 45], backtick=True).strip(b'\n') + b'\r\n' for k in range(0, len(d), 45)) + b'`\r\nend\r\n'
        threading.Thread(target=one, args=(port + i, text), daemon=True).start()
r4, r10 = ['--cpu', 'r4400sc@200', '--ram', '128'], ['--ram', '256']
B = {}  # name: disk, machine, board, options
for name, disk, machine, board, more in (
        ('indy-xl8', '65', 'indy', 'xl8', r4), ('indy-xl24', '65', 'indy', 'xl24', r4), ('indy-xz', '65-xz', 'indy', 'xz', r4),
        ('indigo2-xl24', '65', 'indigo2', 'xl24', r4), ('indigo2-xz', '65-extreme', 'indigo2', 'xz', r4), ('indigo2-elan', '65-extreme', 'indigo2', 'elan', r4), ('indigo2-extreme', '65-extreme', 'indigo2', 'extreme', r4),
        ('solid', '65-r10000', 'indigo2-r10000', 'solid-impact', r10), ('high', '65-r10000', 'indigo2-r10000', 'high-impact', r10), ('high-aa', '65-r10000', 'indigo2-r10000', 'high-impact-aa', r10),
        ('max-cpu', '65-r10000', 'indigo2-r10000', 'max-impact,cpu', r10),
        ('max', '65-r10000', 'indigo2-r10000', 'max-impact', r10), ('max-r4400', '65-impact', 'indigo2-impact', 'max-impact', []),
        ('53-indy-xl8', '53', 'indy', 'xl8', r4), ('53-indy-xl24', '53-max', 'indy', 'xl24', r4), ('53-indy-xz', '53-xz', 'indy', 'xz', r4), ('53-indy-xl24-plain', '53', 'indy', 'xl24', r4),
        ('53-max', '53-impact', 'indigo2-impact', 'max-impact', [])):
    B[name] = disk, machine, board, more
def one(name):
    if name.startswith('fresh/'):  # port numbers: of their own
        disk = '../onyx/work/' + name; v, machine, board = re.fullmatch(r'fresh/(\d+)-(indy|indigo2-impact|indigo2-r10000|indigo2)-(.+?)(?:-p\d+)?', name).groups(); old = v == '53'
        src = run + disk + '/disk.img'; more = r4 if machine in ('indy', 'indigo2') else r10; port = 7500 + 4 * (binascii.crc32(name.encode()) % 1009)
    else: disk, machine, board, more = B[name]; old = disk.startswith('53'); src = run + disk + ('/irix53.img' if old else '/irix65.img'); port = 7300 + 4 * list(B).index(name)
    w = f'{root}/onyx/work/boards/{name}/'
    os.makedirs(w, exist_ok=True); subprocess.run(['cp', '--sparse=always', src, w + 'disk.img'], check=True)
    if os.path.exists(run + disk + '/nvram'): shutil.copy(run + disk + '/nvram', w + 'nvram')
    progs = [('xtest', os.environ.get('X', 'btpcs')), ('gltest', os.environ.get('GL', 'rdctsamxE')), ('igltest', os.environ.get('IRIS', ''))]; progs = [(p, g) for p, g in progs if g]
    vp = os.environ.get('VP', ''); share = f'{root}/onyx/work/vp/share/'
    if vp:
        shutil.rmtree(share + name, ignore_errors=True) if vp == 'all' else None; os.makedirs(share + name, exist_ok=True); os.chmod(share + name, 0o777); cd = old or disk in ('65', '65-impact', '65-xz'); more = more + (['--cdrom', f'{root}/onyx/work/vp/' + ('data53.img' if old else 'share.iso')] if cd else ['--share', share])  # (data53.img: see viewperf/onyx53.sh)
        if cd and not old: pictures = socket.create_server(('127.0.0.1', port + 3))  # (their NFS is too old for the share)
        if vp == 'all': vp = ' '.join(re.findall(r'^(\w+)\) d=', open(share + 'run.sh').read(), re.M))
    serve(port, [(p, f'{here}/{p}' + ('53' if old and p != 'xtest' else '')) for p, g in progs])
    log = open(w + 'log', 'w'); t0 = time.time(); out = ''; t = None; look = os.environ.get('LOOK')
    def start(picture): return subprocess.Popen(['nice', '-n', '10', os.environ.get('VIOLETBOX', here + '/../../../build/violetbox'), '--headless', *(['--roms', os.environ['ROMS']] if os.environ.get('ROMS') else []), '--nvram', w + 'nvram', '--disk', w + 'disk.img', '--machine', machine, '--graphics', board, '--timing', 'max', '--audio', 'off', '--log', 'info',
                          '--screenshot', w + picture] + more + os.environ.get('MORE', '').split(), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log)
    def stop():
        p.send_signal(signal.SIGTERM)
        try: p.wait(20)
        except Exception: p.kill()
    def png(f): subprocess.run([sys.executable, here + '/../tools/ppm.py', w + f + '.ppm', w + f + '.png'], check=True); os.remove(w + f + '.ppm')
    if look:  # as after switching on: nobody touches it
        p = start('login.ppm'); t = Console(p)
        try: t.until(rb'login: ', 170); time.sleep(25)
        except Exception as e: out += f'\nFAILED {e!r}'[:900]
        stop(); png('login'); subprocess.run(['cp', '--sparse=always', src, w + 'disk.img'], check=True); t0 = time.time()
    p = start('desktop.ppm' if look else 'end.ppm')
    try:
        t = Console(p); t.login(170); boot = time.time() - t0
        out += t.run('uname -R; hinv | egrep -i "graphics|mhz|memory size"; /usr/gfx/gfxinfo | head -12', 40)
        out += t.run('IF=`netstat -in | sed -n "s/^\\(e[ct][0-9]\\).*/\\1/p" | head -1`; IF=${IF:-ec0}; OWN=`ifconfig $IF 2>/dev/null | sed -n "s/.*inet \\([0-9.]*\\).*/\\1/p"`; ifconfig $IF inet 10.0.2.15 netmask 0xffffff00 up; netstat -in | grep 10.0; cd /tmp', 40)
        for i, (prog, g) in enumerate(progs): out += t.run(f"sleep 4 | telnet 10.0.2.2 {port + i} 2>/dev/null | tr -d '\\015' | sed -n '/^begin/,/^end/p' > {prog}.uu; uudecode {prog}.uu; chmod 755 {prog}; ls -l {prog}", 60)
        t.run('/etc/init.d/xdm stop; killall xdm Xsgi; sleep 3; /usr/gfx/gfxinit; (/usr/bin/X11/Xsgi -bs -nobitscale -c -pseudomap 4sight :0 </dev/null >/tmp/x.log 2>&1 &) ; sleep 6; DISPLAY=:0; export DISPLAY', 60)
        t.run('(/usr/bin/X11/xclock -geometry 1x1+1279+1023 >/dev/null 2>&1 &) ; sleep 2', 60)  # (a client that stays: without one the X server resets itself after each program, and 5.3's IMPACT driver then never answers the next)
        out += t.run('cat /tmp/x.log', 20)
        for prog, g in progs: out += f'\n### {prog}\n' + t.run(f'/tmp/{prog} {g} 2>&1', 400)
        if vp:
            out += '\n### viewperf\n' + t.run('mkdir -p /share /tmp/vp /usr/tmp/vp; ' + (('' if old else 'killall mediad; sleep 1; hinv | grep -i cd; ls /dev/scsi /CDROM; ') + ('n=0; while [ ! -d /CDROM/vp -a $n -lt 30 ]; do sleep 1; n=`expr $n + 1`; done; rmdir /share; ln -s /CDROM/vp /share; swap -l; swap -d /dev/swap; swap -l' if old else 'for d in `ls /dev/scsi/sc0d[2-7]l0 /dev/rdsk/dks0d[2-7]vol 2>/dev/null`; do mount -t iso9660 -o ro,setx,notranslate $d /share 2>/dev/null && break; done') if cd else 'mount 10.0.2.2:/share /share') + '; ls /share', 60)
            at, where = 0, {}  # 5.3: the pictures go to the swap space, compressed
            for s in vp.split():
                out += t.run(('OUT=/usr/tmp/vp VIEWPERF=/share/viewperf53 ' if old else 'OUT=/tmp/vp ' if cd else '') + f'sh /share/run.sh {name} {s} 2>&1', 300)
                if old:
                    size = re.search(r'SIZE *(\d+)', t.run(f'cd /usr/tmp/vp; compress -f {s}.ppm; dd if={s}.ppm.Z of=/dev/rdsk/dks0d1s1 bs=64k seek={at} conv=sync 2>&1 | grep -v records; echo SIZE `wc -c < {s}.ppm.Z`; rm -f {s}.ppm*', 60))
                    where[s] = at, int(size[1]) if size else 0; at += where[s][1] + 65535 >> 16
                    if not where[s][1] or at > 480: raise RuntimeError(f'{s}: no picture or no more swap space ({at})')
                elif cd:
                    t.send(f'/usr/etc/ttcp -t -l65536 -p{port + 3} 10.0.2.2 < /tmp/vp/{s}.ppm; rm /tmp/vp/{s}.ppm\r'); pictures.settimeout(20); c = pictures.accept()[0]; c.settimeout(30)
                    with open(share + f'{name}/{s}.ppm', 'wb') as f: f.writelines(iter(lambda: c.recv(1 << 20), b''))
                    c.close(); t.until(b'@@@', 60)
        # (its own address back first: the file manager finds the object server by the host's name)
        if look: t.run('[ "$OWN" ] && ifconfig $IF inet $OWN; killall -TERM Xsgi; while ps -e | grep Xsgi >/dev/null; do sleep 1; done; sleep 3; echo guest > /etc/autologin; touch /etc/autologin.on; chkconfig windowsystem on; /etc/init.d/xdm start </dev/null >/dev/null 2>&1', 60); time.sleep(60); out += t.run('ps -ef | grep guest | grep -v grep', 40)
    except Exception as e: out += f'\nFAILED {e!r}'[:900]; boot = 0
    finally:
        stop()
        if look: png('desktop')
        open(w + 'out', 'w').write(out); open(w + 'console', 'wb').write(t.all if t else b'')
        if vp and old:
            with open(w + 'disk.img', 'rb') as f:
                start = struct.unpack_from('>III', f.read(512), 312 + 12)[1] * 512
                for s, (k, n) in where.items():
                    f.seek(start + (k << 16)); d = subprocess.run(['gzip', '-dc'], input=f.read(n), capture_output=True).stdout
                    if d: open(share + f'{name}/{s}.ppm', 'wb').write(d)
        if not os.environ.get('KEEP'): os.remove(w + 'disk.img')
    print(f'{name}: {boot:.0f} + {time.time() - t0 - boot:.0f} s;', '; '.join(re.findall(r'### \w+|\d+ good, \d+ bad|\w+ done [1-9]\d*|FAILED.{0,160}', out)), flush=True)
if len(sys.argv) < 2: print('\n'.join(f'{n}: {b[1]} {b[2]}, disk {b[0]}' for n, b in B.items()))
for n in sys.argv[1:]: one(n)
