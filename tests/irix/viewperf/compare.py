#!/usr/bin/env python3
"""compare.py BOARD [REFERENCE]: how far the board's Viewperf pictures are from the reference's (default pc). For each scene: pixels lit in one only, pixels that differ by more than 40 also against the eight around them, and the mean difference where both are lit. Writes work/vp/BOARD.png: board, reference, difference."""
import glob, os, re, sys
import numpy as np
from PIL import Image, ImageDraw
work = os.path.realpath(os.path.dirname(os.path.realpath(__file__)) + '/../../../../onyx') + '/work/vp/'; name = sys.argv[1]; ref = sys.argv[2] if len(sys.argv) > 2 else 'pc'
where = lambda n: work + ('pc/' if n == 'pc' else f'share/{n}/')
def load(p): return np.asarray(Image.open(p).convert('RGB')).astype(int)
order = lambda n: (re.sub(r'\d', '', n), int(re.search(r'\d+', n)[0])); names = sorted((os.path.basename(p)[:-4] for p in glob.glob(where(name) + '*.ppm')), key=order)
def near(a, b):  # the least difference of each pixel of a to b's nine around it
    best = np.full(a.shape[:2], 999); p = np.pad(b, ((1, 1), (1, 1), (0, 0)), mode='edge')
    for y in range(3):
        for x in range(3): best = np.minimum(best, abs(a - p[y:y + a.shape[0], x:x + a.shape[1]]).max(2))
    return best
if not names: sys.exit(f'{name}: no pictures')
W = 300; sheet = Image.new('RGB', (W * 6, W * ((len(names) + 1) // 2))); d = ImageDraw.Draw(sheet)
for i, n in enumerate(names):
    try: a, b = load(where(name) + n + '.ppm'), load(where(ref) + n + '.ppm')
    except Exception as e: print(n, 'unreadable', e); continue
    if a.shape != b.shape: print(n, 'sizes differ', a.shape, b.shape); continue
    la, lb = a.max(2) > 12, b.max(2) > 12; both = la & lb; far = np.maximum(near(a, b), near(b, a)) > 40; lit = max(1, (la | lb).sum())
    print(f'{n:8} lit {la.sum():7} / {lb.sum():7}  far {far.sum():6} = {100 * far.sum() / lit:5.1f} %  mean {abs(a - b).max(2)[both].mean() if both.any() else 0:5.1f}  bias', *(f'{v:+.1f}' for v in ((a - b)[both].mean(0) if both.any() else [0, 0, 0])))
    for k, im in enumerate((a, b, np.minimum(255, abs(a - b) * 2))):
        t = Image.fromarray(im.astype('uint8')); t.thumbnail((W - 4, W - 4)); sheet.paste(t, ((i % 2 * 3 + k) * W, i // 2 * W))
    d.text((i % 2 * 3 * W + 4, i // 2 * W + 2), n, fill=(255, 255, 0))
sheet.save(work + name + '.png')
