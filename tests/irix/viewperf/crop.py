#!/usr/bin/env python3
"""crop.py OUT.png SCENE:X:Y:W:H... BOARD...: the same piece of scenes from several boards ("pc" too), four times enlarged, a row a scene (Y from the top)."""
import os, sys
from PIL import Image, ImageDraw
work = os.path.realpath(os.path.dirname(os.path.realpath(__file__)) + '/../../../../onyx') + '/work/vp/'; pieces = [a for a in sys.argv[2:] if ':' in a]; boards = [a for a in sys.argv[2:] if ':' not in a]
row = []
for p in pieces:
    n, *b = p.split(':'); x, y, w, h = map(int, b); r = Image.new('RGB', (len(boards) * (4 * w + 6), 4 * h + 14)); d = ImageDraw.Draw(r)
    for i, k in enumerate(boards):
        r.paste(Image.open(work + ('pc/' if k == 'pc' else f'share/{k}/') + n + '.ppm').convert('RGB').crop((x, y, x + w, y + h)).resize((4 * w, 4 * h), 0), (i * (4 * w + 6), 14)); d.text((i * (4 * w + 6), 1), f'{k} {n}', fill=(255, 255, 0))
    row.append(r)
o = Image.new('RGB', (max(r.width for r in row), sum(r.height for r in row))); y = 0
for r in row: o.paste(r, (0, y)); y += r.height
o.save(sys.argv[1])
