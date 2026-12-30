#!/usr/bin/env python3
"""fresh.py 53|65 MACHINE BOARD...: installs IRIX over the network on an empty disk with that graphics board, as inst's "standard" selection, through the built-in PROM, or with ROMS=FOLDER SGI's; result: work/fresh/OS-MACHINE-BOARD/{disk.img,nvram,inst.log}. No arguments: lists the pairings. VIOLETBOX=: the emulator. `boards.py fresh/OS-MACHINE-BOARD` tests it."""
import os, re, select, subprocess, sys, time
here = os.path.dirname(os.path.realpath(__file__)); root = os.path.realpath(here + '/../../../..')
IMPACT = ['solid-impact', 'high-impact-1mb', 'high-impact', 'high-impact-aa', 'max-impact-1mb', 'max-impact']
BOARDS = {'indy': ['xl8', 'xl24', 'xz'], 'indigo2': ['xl24', 'xz', 'elan', 'extreme'], 'indigo2-impact': IMPACT, 'indigo2-r10000': IMPACT, 'onyx': ['re2']}
PAIRS = [(v, m, b) for v in ('53', '65') for m in BOARDS for b in BOARDS[m] if (v, m) != ('53', 'indigo2-r10000')]  # (IRIX 6.2 or later)
CPU = {'indy': ['--cpu', 'r4400sc@200', '--ram', '128'], 'indigo2': ['--cpu', 'r4400sc@200', '--ram', '128'], 'indigo2-impact': ['--ram', '256'], 'indigo2-r10000': ['--ram', '256'], 'onyx': ['--ram', '256']}
roms = ['--roms', os.environ['ROMS']] if os.environ.get('ROMS') else []
patches = os.environ.get('PATCHES', '')  # 5.3: numbers with commas, installed after the system; the result's name ends in -p and the first
class Stop(Exception): pass
class Install:
    always = [(r'press <Esc>\s*$', '\x1b'), (r'press any key to continue: $', '\r'), (r'more\? \(h=help\) $', 'q'), (r'Interrupt> $', 'continue\r'),  # (6.5's SNMP package)
              (r'Make new file system on [^\n]*: $', 'yes\r'), (r'Are you sure\? \[y/n\] \(n\): $', 'y\r'),
              (r'512 or 4096 bytes\? $', '4096\r'), (r'[Hh]ostname[^\n]*\? $', 'indy\r'), (r'(network address|IP address)[^\n]*(\? |: ?)$', '10.0.2.15\r'), (r'netmask[^\n]*(\? |: ?)$', '255.255.255.0\r'),
              (r'class default \[[^\]]*\]: $', '255.255.255.0\r'), (r'Restart\? \{[^\n]*\}: $', 'y\r')]
    def __init__(self, v, machine, board):
        self.v, self.name = v, f'{v}-{machine}-{board}' + (f'-p{patches.split(",")[0]}' if patches else ''); self.w = w = f'{root}/onyx/work/fresh/{self.name}/'; os.makedirs(w, exist_ok=True)
        for f in ('disk.img', 'nvram'):
            if os.path.exists(w + f): os.remove(w + f)
        with open(w + 'disk.img', 'wb') as f: f.truncate(4 << 30)
        net = root + '/add/' + ('irix_53_network_install' if v == '53' else 'irix_6522_network_install'); self.log = open(w + 'inst.log', 'wb'); self.buf, self.pos, self.t0 = '', 0, time.time()
        self.base = ('/irix-5.3_I2impact/' if machine == 'indigo2-impact' else '/irix-5.3/') if v == '53' else '/disc1/ovl1/'; self.fx = 'fx.64' if machine == 'indigo2-r10000' else 'fx.ARCS'
        self.p = subprocess.Popen(['nice', '-n', '10', os.environ.get('VIOLETBOX', here + '/../../../build/violetbox'), '--headless', '--machine', machine, '--graphics', board, *CPU[machine], *roms, '--nvram', w + 'nvram',
            '--disk', w + 'disk.img', '--net', 'user', '--netinstall', net, '--console', 'serial', '--timing', 'max', '--audio', 'off', '--log', 'warn'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
    def send(self, s): self.pos = len(self.buf); time.sleep(.3); self.p.stdin.write(s.encode())
    def step(self, s, want, limit=60):
        if s is not None: self.send(s)
        end = time.time() + limit
        while True:
            if select.select([self.p.stdout], [], [], .2)[0]:
                d = os.read(self.p.stdout.fileno(), 65536)
                if not d: raise Stop('the emulator ended')
                self.log.write(d); self.log.flush(); self.buf += d.decode('latin1').replace('\r', '')
            d = self.buf[self.pos:]
            if re.search(want, d): return d
            if re.search(r'nter a choice \[1\]: $', d):  # a menu: go on after an error, else its first line
                go = re.search(r'^\s*(\d)\.\s+[Cc]ontinue', d, re.M); self.send((go[1] if go else '1') + '\r'); continue
            for a, x in self.always:
                if re.search(a, d): time.sleep(.3); self.p.stdin.write(x.encode()); self.buf += '\n \n'; break  # (the text before it still counts)
            if time.time() > end: raise Stop(f'no answer to {s!r}')
    def start_tools(self):  # with SGI's PROM: fx labels the disk, then the menu's Install System
        step, inst = self.step, 'Inst> $'
        step(None, r'Option\? $', 90); step('5\r', '>> $'); step('setenv netaddr 10.0.2.15\r', '>> $')
        step(f'boot -f bootp()10.0.2.2:{self.base}stand/{self.fx} --x\r', r'device-name" = [^\n]*$'); step('\r', r'ctlr# = [^\n]*$'); step('\r', r'drive# = [^\n]*$'); d = step('\r', r'(lun# = [^\n]*|fx> |[yn]\S* *)$')
        if 'lun#' in d: step('\r', r'fx> $')
        step('label/create/all\r', r'fx[^\n]*> $'); step('/repartition/rootdrive\r', r'(Continue\? |type of data partition = [^\n]*)$')
        if 'type of data' in self.buf[self.pos:]: step('\r', r'Continue\? $')
        step('yes\r', r'fx[^\n]*> $'); step('/label/sync\r', r'fx[^\n]*> $'); d = step('/exit\r', r'(>> |Option\? |to continue: )$')
        if not d.endswith('Option? '): step('exit\r' if d.endswith('>> ') else '\r', r'Option\? $')
        d = step('2\r', r'to start: $'); step(re.search(r'(\d)\)\W*Remote Directory', d)[1] + '\r', r'remote host: $'); step('10.0.2.2\r', r'remote directory: $'); step(self.base + 'dist\r', r'to start: $'); step('\r', inst, 300)
    def run(self):
        step, inst = self.step, 'Inst> $'
        if not roms:
            step(None, r'>> $', 90); step('setenv netaddr 10.0.2.15\r', '>> $'); d = step('install\r', rf'>> $|{inst}', 400)
            if d.endswith('>> '): step('install ' + re.search(rf'(\d+)  {self.base}dist\n', d)[1] + '\r', inst, 400)  # (more than one to choose from)
        else: self.start_tools()
        if self.v == '65':
            step('set page_output off\r', inst)
            for i, x in enumerate(('disc1/ovl1', 'disc2/ovl2', 'disc3/ovl3', 'foundation1', 'foundation2', 'apps', 'onc3nfs', 'snmp')): step(('from ' if i == 0 else '') + f'10.0.2.2:/{x}/dist\r', r'Install software from: \[[^\n]*\] $|Inst> $', 200)
            step('done\r', inst, 100); step('keep *\r', inst)
        step('install standard\r', inst)
        for n in range(8):
            d = step('conflicts\r', inst); a = re.findall(r'^\s+(\d+a)\. ', d, re.M)
            if re.search('[Nn]o conflicts', d) or not a: break
            step('conflicts ' + ' '.join(a) + '\r', inst)
        d = step('go\r', inst, 1200)  # (flashio: the Onyx refuses 5.3's older IO4 PROM, no fault)
        if 'uccessful' not in d and 'flashio' not in d: raise Stop('go: ' + re.sub(r' *\d+%', '', d)[-600:])
        if patches:
            kind = '5.3_PI_Indigo_Indigo2_Indy_ChallengeS'; d = step(f'from 10.0.2.2:/irix-5.3_patches_recommended_required_sep97/dist/{kind}\r', inst, 200)
            step('keep *\r', inst); [step(f'install patchSG{int(n):07d}*\r', inst) for n in patches.split(',')]
            for _ in range(6):
                d = step('conflicts\r', inst); a = re.findall(r'^\s+(\d+a)\. ', d, re.M)
                if re.search('[Nn]o conflicts', d): break
                if a: step('conflicts ' + ' '.join(a) + '\r', inst)  # (none: the answer to an earlier line)
            d = step('go\r', inst, 600)
            if 'uccessful' not in d: raise Stop('patches: ' + re.sub(r' *\d+%', '', d)[-600:])
        step('quit\r', 'login: $', 400); step('root\r', r'(TERM = [^\n]*|# )$'); step('\r', '# $'); step('/etc/halt\r', '(can be switched off|powered off|power off|to restart)', 100)
if __name__ == '__main__':
    if len(sys.argv) < 4: sys.exit('\n'.join(' '.join(p) for p in PAIRS))
    for b in sys.argv[3:]:
        i = Install(sys.argv[1], sys.argv[2], b)
        try: i.run(); print(f'{i.name}: installed, {time.time() - i.t0:.0f} s', flush=True)
        except Exception as e: print(f'{i.name}: FAILED after {time.time() - i.t0:.0f} s: {e}\n{i.buf[-1200:]}', flush=True)
        finally: i.p.terminate(); i.p.wait(20)
