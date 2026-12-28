#!/usr/bin/env python3
"""Preview of a raw frame written by the CAMSV driver in 10-bit mode.

The hardware packs 4 pixels into 5 bytes as a little-endian bit stream
(pixel k = bits 10k .. 10k+9), each line padded to bytesperline.
Verified on the OV13B10 colour bar pattern (2026-12-11).

usage: mtk_raw10_preview.py FILE WIDTH HEIGHT BYTESPERLINE OUT.png
                            [--frame N] [--bayer grbg|bggr|rggb|gbrg]
                            [--stretch] [--black 64]
Needs numpy and Pillow.
"""
import argparse
import numpy as np
from PIL import Image

ap = argparse.ArgumentParser()
ap.add_argument("file"); ap.add_argument("width", type=int)
ap.add_argument("height", type=int); ap.add_argument("bpl", type=int)
ap.add_argument("out")
ap.add_argument("--frame", type=int, default=0)
ap.add_argument("--bayer", default="grbg")
ap.add_argument("--stretch", action="store_true",
                help="subtract black, grey-world balance, scale to the 99.5th percentile")
ap.add_argument("--black", type=int, default=64)
a = ap.parse_args()
W, H, BPL = a.width, a.height, a.bpl

d = np.fromfile(a.file, dtype=np.uint8, offset=a.frame * BPL * H,
                count=BPL * H).reshape(H, BPL)
n5 = (W * 10 + 39) // 40
b = d[:, :n5 * 5].astype(np.uint16).reshape(H, n5, 5)
px = np.stack([b[:, :, 0] | ((b[:, :, 1] & 0x03) << 8),
               (b[:, :, 1] >> 2) | ((b[:, :, 2] & 0x0f) << 6),
               (b[:, :, 2] >> 4) | ((b[:, :, 3] & 0x3f) << 4),
               (b[:, :, 3] >> 6) | (b[:, :, 4] << 2)],
              axis=2).reshape(H, n5 * 4)[:, :W].astype(np.float32)
print("pixels: min %d max %d mean %.1f" % (px.min(), px.max(), px.mean()))

pos = {c: [] for c in "rgb"}
for i, c in enumerate(a.bayer):
    pos[c].append((i // 2, i % 2))
plane = lambda yx: px[yx[0]::2, yx[1]::2]
r, bl = plane(pos["r"][0]), plane(pos["b"][0])
g = (plane(pos["g"][0]) + plane(pos["g"][1])) / 2
for name, p in (("R", r), ("G", g), ("B", bl)):
    print("  %s mean %.1f std %.1f" % (name, p.mean(), p.std()))

if a.stretch:
    r, g, bl = (np.clip(p - a.black, 0, None) for p in (r, g, bl))
    r = r * g.mean() / max(r.mean(), 1); bl = bl * g.mean() / max(bl.mean(), 1)
    rgb = np.stack([r, g, bl], axis=2)
    rgb /= max(np.percentile(rgb, 99.5), 1)
else:
    rgb = np.stack([r, g, bl], axis=2) / 1023.0
rgb = (np.clip(rgb, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)
Image.fromarray(rgb).save(a.out)
print("wrote %s (%dx%d)" % (a.out, rgb.shape[1], rgb.shape[0]))
