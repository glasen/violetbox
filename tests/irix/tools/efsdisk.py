#!/usr/bin/env python3
"""efsdisk.py OUT.img NAME=FOLDER...: a data disk for IRIX holding copies of folders, read-only.

One EFS file system (SGI's older format, which every IRIX from 5.3 to 6.5 and its installer can mount) in partition 7,
as on SGI's CDs. No tool of the host is needed. In IRIX: mount -r -t efs /dev/dsk/dks0dIDs7 /mnt"""
import os, struct, sys, time
B, HDR, CG, CGI, IPB, MAXEXT = 512, 4096, 32768, 64, 4, 248
out, *what = sys.argv[1:]
now = int(time.time())

class Node:
    def __init__(s, src, mode): s.src, s.mode, s.kids, s.size, s.nlink = src, mode, [], 0, 1
nodes = {}  # inode number: node
def add(node):
    n = len(nodes) + 2; nodes[n] = node; return n
def tree(folder, parent):
    d = Node(None, 0o040755); n = add(d); d.nlink = 2; d.kids = [('.', n), ('..', parent or n)]
    for e in sorted(os.scandir(folder), key=lambda e: e.name) if folder else []: enter(d, n, e.name, e.path)
    return n
def enter(d, n, name, path):
    if os.path.isdir(path): d.kids.append((name, tree(path, n))); d.nlink += 1
    elif os.path.isfile(path): f = Node(path, 0o100755 if os.access(path, os.X_OK) else 0o100644); f.size = os.path.getsize(path); d.kids.append((name, add(f)))
root = tree(None, 0); assert root == 2
for w in what:
    name, folder = w.split('=', 1); enter(nodes[2], 2, name, folder)

def dirblocks(kids):
    blocks = []; used, slots = B, []; b = bytearray(B)
    def close():
        struct.pack_into('>HBB', b, 0, 0xBEEF, used >> 1, len(slots)); b[4:4 + len(slots)] = bytes(slots); blocks.append(bytes(b))
    for name, n in kids:
        e = struct.pack('>IB', n, len(name)) + name.encode(); e += bytes(len(e) & 1)
        if used - len(e) < 4 + len(slots) + 1: close(); used, slots, b = B, [], bytearray(B)
        used -= len(e); b[used:used + len(e)] = e; slots.append(used >> 1)
    close(); return b''.join(blocks)
for n in nodes.values():
    if n.kids: n.data = dirblocks(n.kids); n.size = len(n.data)

need = sum((n.size + B - 1) // B + n.size // B // MAXEXT // 64 + 2 for n in nodes.values())
ncg = max(need // (CG - CGI) + 2, len(nodes) // (CGI * IPB) + 2)
bmblocks = (ncg * CG + 65536) // 8 // B + 1; first = 2 + bmblocks; size = first + ncg * CG
assert size < 1 << 24, 'more than 8 GB'
pos = first
def take(count):  # runs of blocks, never across a group's inodes
    global pos
    runs = []
    while count:
        off = (pos - first) % CG
        if off < CGI: pos += CGI - off; off = CGI
        n = min(count, MAXEXT, CG - off); runs.append((pos, n)); pos += n; count -= n
    return runs
def pack(runs):
    r = b''; o = 0
    for bn, n in runs: r += struct.pack('>II', bn, n << 24 | o); o += n
    return r

with open(out, 'wb') as f:
    f.truncate((HDR + size) * B)
    at = lambda b: f.seek((HDR + b) * B)
    for num, n in nodes.items():
        runs = take((n.size + B - 1) // B); ext = pack(runs); count = len(runs)
        if count > 12:  # through blocks of extents; the first one's offset field says how many lead to them
            ind = take((len(ext) + B - 1) // B); assert len(ind) <= 12
            at(ind[0][0])
            for k, (bn, c) in enumerate(ind): at(bn); f.write(ext[sum(x[1] for x in ind[:k]) * B:][:c * B])
            ext = b''.join(struct.pack('>II', bn, c << 24 | (len(ind) if k == 0 else 0)) for k, (bn, c) in enumerate(ind))
        src = open(n.src, 'rb') if n.src else None
        t = int(os.path.getmtime(n.src)) if n.src else now
        for k, (bn, c) in enumerate(runs):
            at(bn); f.write(src.read(c * B) if src else n.data[sum(x[1] for x in runs[:k]) * B:][:c * B])
        if src: src.close()
        g, i = divmod(num, CGI * IPB)
        f.seek((HDR + first + g * CG + i // IPB) * B + i % IPB * 128)
        f.write(struct.pack('>HHHHIIIIIHBB', n.mode, n.nlink, 0, 0, n.size, t, t, t, 0, count, 0, 0) + ext.ljust(96, b'\0'))
    assert pos <= size
    sb = bytearray(struct.pack('>iiihhhhhxxii6s6siiiiii20x', size, first, CG, CGI, 32, 16, ncg, 0, now, 0x072959, b'dist\0\0', b'onyx\0\0', bmblocks * B, 0, 0, 0, 0, 0))
    assert len(sb) == 88
    c = 0
    for h in struct.unpack('>44H', sb):
        c ^= h; c = ((c << 1) | (c >> 31)) & 0xffffffff
    at(1); f.write(sb + struct.pack('>I', c))
    h = bytearray(B); struct.pack_into('>IHH16s', h, 0, 0x0be5a941, 7, 7, b'')
    struct.pack_into('>H', h, 24 + 26, 512)
    for p, n, fb, ty in ((7, size, HDR, 5), (8, HDR, 0, 0), (10, HDR + size, 0, 6)): struct.pack_into('>III', h, 312 + 12 * p, n, fb, ty)
    struct.pack_into('>I', h, 504, -sum(struct.unpack('>128I', h)) & 0xffffffff)
    f.seek(0); f.write(h)
print(f'{out}: {len(nodes)} files and folders, {(HDR + size) * B >> 20} MB')
