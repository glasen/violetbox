#!/usr/bin/env python3
"""scenes.py: prepares work/vp/share (data, program, the scripts IRIX runs) and draws the reference pictures on the PC, work/vp/pc/NAME.ppm. PC=PROGRAM is viewperf-pc, built from pcwindow.c and the object files of specviewperf/vp611-unix/linux."""
import os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
here = os.path.dirname(os.path.realpath(__file__)); root = os.path.realpath(here + '/../../../..'); src = root + '/specviewperf/vp611-unix/linux/'; work = root + '/onyx/work/vp/'; share = work + 'share/'
SETS = {'aw': 'AWadvs-03', 'drv': 'DRV-06', 'dx': 'DX-05', 'light': 'Light-03', 'pro': 'ProCDRS-02'}
def scenes():
    for key, folder in SETS.items():
        text = open(f'{src}{folder}/{folder}.csh', encoding='latin-1').read(); var = dict(re.findall(r'^\s*set\s+(\w+)\s*=\s*(\S+)', text, re.M))
        for n, a in enumerate(re.findall(r'^\s*\$viewperf (.*)$', text, re.M), 1):
            a = re.sub(r'\$(\w+)', lambda m: var[m[1]], a).split(); i = a.index('-grab'); a = a[:i] + a[i + 2:]
            size = [a[a.index(o) + 1] if o in a else '700' for o in ('-xws', '-yws')]
            if key == 'drv' and n in (2, 4, 5): a.remove('-wt')  # their walkthrough file is missing from the archive
            yield f'{key}{n}', folder, a + ['-go'], size
if __name__ == '__main__':
    for f in SETS.values():
        if not os.path.exists(share + f): shutil.copytree(src + f, share + f, symlinks=False, ignore=shutil.ignore_patterns('grabs', '*.scr', '*.csh', '*.rdm', '*.RDM', '*.jpg'))
    shutil.copy(root + '/specviewperf/built/viewperf611-mips3', share + 'viewperf'); os.makedirs(work + 'pc', exist_ok=True)
    # advs2.mtv is missing too: 64x64, every texel different, so a turned or shifted picture shows.
    open(share + 'AWadvs-03/advs2.mtv', 'wb').write(b'64 64\n' + bytes(v for y in range(64) for x in range(64) for v in ((x * 4, y * 4, 255 if (x // 8 + y // 8) % 2 else 40))))
    def pc(s):
        name, folder, a, size = s; g = f'{work}pc/{name}.scr'; open(g, 'w').write(f'{work}pc/{name}.ppm 1 0 0 {size[0]} {size[1]}\n')
        r = subprocess.run([os.environ['PC'], *a, '-grab', g], cwd=share + folder, env={**os.environ, 'LIBGL_ALWAYS_SOFTWARE': '1', 'LP_NUM_THREADS': '1'}, capture_output=True, text=True, errors='replace'); os.remove(g)
        if r.returncode or 'WARNING' in r.stdout or not os.path.exists(f'{work}pc/{name}.ppm'): print(name, 'failed:', r.returncode, (r.stdout + r.stderr)[-300:])
    with ThreadPoolExecutor(4) as pool: list(pool.map(pc, scenes()))
    with open(share + 'run.sh', 'w') as f:
        f.write('#!/bin/sh\n# run.sh BOARD SCENE...: draws the scenes, pictures in BOARD/ or $OUT\nb=$1; shift; for s in $*; do case $s in\n')
        for name, folder, a, size in scenes(): f.write(f'{name}) d={folder}; g="{size[0]} {size[1]}"; a="{" ".join(a)}";;\n')
        f.write('esac; cd /share/$d; echo "${OUT:-/share/$b}/$s.ppm 1 0 0 $g" > /tmp/$s.scr; ${VIEWPERF:-/share/viewperf} $a -grab /tmp/$s.scr > /tmp/$s.out 2>&1; r=$?; egrep "WARNING|rror" /tmp/$s.out; echo "$s done $r"; done\n')
    # The same as a CD, for disks whose NFS is too old for the emulator's.
    subprocess.run(['xorriso', '-as', 'mkisofs', '-quiet', '-R', '-graft-points', '-o', work + 'share.iso', *(f'{n}={share}{n}' for n in (*SETS.values(), 'viewperf', 'run.sh'))], check=True)
    print(' '.join(s[0] for s in scenes()))
