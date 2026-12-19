#!/usr/bin/env python3
"""MOTORACER_3DS_SHOT dumps (shot_<ms>_<target>.raw, docs/notes/30-3ds-port.md) -> PNGs as the screens show
them (exact pixels). Usage: shot2png.py <raw>... [--scale N]  (writes <raw minus .raw>.png next to each)."""
import sys
from PIL import Image

args = [a for a in sys.argv[1:] if not a.startswith('--')]
scale = int(sys.argv[sys.argv.index('--scale') + 1]) if '--scale' in sys.argv else 1
args = [a for a in args if not a.isdigit()]
for path in args:
    with open(path, 'rb') as f:
        w, h, bpp = (int(v) for v in f.readline().split())
        data = f.read()
    im = Image.new('RGB', (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            o = (y * w + x) * bpp
            if bpp == 4:   # RGBA8 as stored: A B G R
                px[x, y] = (data[o + 3], data[o + 2], data[o + 1])
            else:
                v = data[o] | data[o + 1] << 8
                px[x, y] = ((v >> 11) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31)
    # portrait buffer (w = screen height): buffer x runs down the screen, buffer y along it
    im = im.transpose(Image.Transpose.TRANSVERSE).transpose(Image.Transpose.FLIP_LEFT_RIGHT)
    if scale > 1:
        im = im.resize((im.width * scale, im.height * scale), Image.NEAREST)
    im.save(path[:-4] + '.png')
