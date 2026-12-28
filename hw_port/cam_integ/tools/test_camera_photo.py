#!/usr/bin/env python3
"""Offline test of camera-photo: no phone, no V4L2.

Builds a synthetic scene for each camera (the eight colour bars of the sensors' test patterns,
white yellow cyan green magenta red blue black, plus three grey patches), turns it into the
raw frame the CAMSV would deliver (Bayer order, black level, 8-bit or packed 10-bit lines of
the driver's bytes per line), runs it through unpack / measure / develop of camera-photo and
checks the colour of every patch. Also: the packing round trip on random data, the exposure
split against the driver limits, the line thinning, the sharpness measure, and three negative
checks (wrong Bayer order, MIPI CSI-2 RAW10 byte order, wrong black level must all be noticed).

usage: python3 test_camera_photo.py [path of camera-photo]      exit code 0 = all passed
Needs numpy and Pillow (as the tool does).
"""
import importlib.machinery
import importlib.util
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "camera-photo")
loader = importlib.machinery.SourceFileLoader("camera_photo", TOOL)
spec = importlib.util.spec_from_loader("camera_photo", loader)
cp = importlib.util.module_from_spec(spec)
loader.exec_module(cp)

# what the drivers report (TEST_LOG.md, camera_port/NOTES.md): size, bytes per line at 10 bit
EXPECT = {"front": ((4208, 3120), 5264, "grbg"), "depth": ((1600, 1200), 2000, "bggr"),
          "main": ((4000, 3000), 5000, "grbg"), "macro": ((1600, 1200), 2000, "rggb"),
          "uw": ((3264, 2448), 4080, "grbg")}
BARS = [(1, 1, 1), (1, 1, 0), (0, 1, 1), (0, 1, 0), (1, 0, 1), (1, 0, 0), (0, 0, 1), (0, 0, 0)]
GREYS = [0.05, 0.18, 0.45]
LEVEL = 0.8                      # bar level, below saturation so that white balance sees them
CAST = (0.55, 1.0, 0.70)         # sensor response of R, G, B to white (removed by grey-world)
fails = 0


def check(ok, text):
    global fails
    print("%s  %s" % ("PASS" if ok else "FAIL", text))
    if not ok:
        fails += 1


def bpl_of(w, bits):
    """mtk_camsv_video.c: width x bits / 8, rounded up to a multiple of 8"""
    return (w * bits // 8 + 7) // 8 * 8


def scene(w, h):
    """linear RGB 0..1 at sensor resolution: bars on the upper 3/4, grey patches below"""
    rgb = np.zeros((h, w, 3), dtype=np.float32)
    for i, col in enumerate(BARS):
        rgb[:3 * h // 4, i * w // 8:(i + 1) * w // 8] = np.array(col) * LEVEL
    for i, v in enumerate(GREYS):
        rgb[3 * h // 4:, i * w // 3:(i + 1) * w // 3] = v
    return rgb


def mosaic(rgb, bayer, black, cast=CAST):
    """what the sensor would output: one colour per pixel, 10 bit, black level added"""
    h, w, _ = rgb.shape
    px = np.zeros((h, w), dtype=np.float32)
    for i, ch in enumerate(bayer):
        k = "rgb".index(ch)
        px[i // 2::2, i % 2::2] = rgb[i // 2::2, i % 2::2, k] * cast[k]
    return np.clip(np.rint(px * (1023 - black) + black), 0, 1023).astype(np.uint16)


def pack(px, bits, bpl):
    """the CAMSV memory layout (camera_port/NOTES.md sections 11 and 15)"""
    h, w = px.shape
    buf = np.zeros((h, bpl), dtype=np.uint8)
    if bits == 8:
        buf[:, :w] = np.minimum((px + 2) >> 2, 255)
        return buf
    n5 = (w + 3) // 4
    p = np.zeros((h, n5 * 4), dtype=np.uint64)
    p[:, :w] = px
    p = p.reshape(h, n5, 4)
    word = p[:, :, 0] | (p[:, :, 1] << 10) | (p[:, :, 2] << 20) | (p[:, :, 3] << 30)
    for k in range(5):
        buf[:, k:n5 * 5:5] = (word >> (8 * k)) & 0xff
    return buf


def pack_mipi(px, bpl):
    """MIPI CSI-2 RAW10 byte order (four bytes of top bits, then one of low bits): NOT ours"""
    h, w = px.shape
    buf = np.zeros((h, bpl), dtype=np.uint8)
    p = px.reshape(h, w // 4, 4)
    for k in range(4):
        buf[:, k:w // 4 * 5:5] = p[:, :, k] >> 2
    buf[:, 4:w // 4 * 5:5] = (p[:, :, 0] & 3) | ((p[:, :, 1] & 3) << 2) | \
                             ((p[:, :, 2] & 3) << 4) | ((p[:, :, 3] & 3) << 6)
    return buf


def srgb(v):
    v = np.clip(np.asarray(v, dtype=np.float64), 0, 1)
    return np.where(v <= 0.0031308, v * 12.92, 1.055 * np.power(v, 1 / 2.4) - 0.055) * 255


def patches(img):
    """mean colour of the middle of each bar and grey patch of a developed picture"""
    h, w, _ = img.shape
    out = []
    for i in range(8):
        x0, x1 = i * w // 8, (i + 1) * w // 8
        out.append(img[h // 8:5 * h // 8, x0 + (x1 - x0) // 4:x1 - (x1 - x0) // 4].mean(axis=(0, 1)))
    for i in range(3):
        x0, x1 = i * w // 3, (i + 1) * w // 3
        out.append(img[13 * h // 16:15 * h // 16, x0 + (x1 - x0) // 4:x1 - (x1 - x0) // 4].mean(axis=(0, 1)))
    return np.array(out)


WANT = np.array([srgb(np.array(b) * LEVEL) for b in BARS] + [srgb([v, v, v]) for v in GREYS])


def worst(c, buf, bits):
    img, kr, kb = cp.develop(c, cp.unpack(c, buf, bits))
    return float(np.abs(patches(img) - WANT).max()), kr, kb, img


print("camera-photo under test: %s" % TOOL)
rng = np.random.default_rng(1)
for name in ("front", "depth", "main", "macro", "uw"):
    c = cp.CAMS[name]
    (w, h), bpl10, bayer = EXPECT[name]
    check(tuple(c["size"]) == (w, h) and c["bayer"] == bayer and bpl_of(w, 10) == bpl10,
          "%s: table says %dx%d %s, %d bytes per line at 10 bit" % (name, w, h, bayer, bpl10))
    px = mosaic(scene(w, h), c["bayer"], c["black"])

    # packing round trip on random data: every bit position
    rnd = rng.integers(0, 1024, size=(16, w), dtype=np.uint16)
    check(np.array_equal(cp.unpack(c, pack(rnd, 10, bpl10), 10), rnd),
          "%s: 10-bit unpack returns the %d random pixels of each line exactly" % (name, w))
    check(np.array_equal(cp.unpack(c, pack(rnd, 8, bpl_of(w, 8)), 8),
                         np.minimum((rnd + 2) >> 2, 255) << 2),
          "%s: 8-bit unpack = top 8 bits on the 10-bit scale" % name)

    for bits in (10, 8):
        buf = pack(px, bits, bpl_of(w, bits))
        err, kr, kb, img = worst(c, buf, bits)
        check(err <= (2.0 if bits == 10 else 4.0),
              "%s %2d bit: 8 bars + 3 greys within %.1f of 255 of the scene (white balance R x%.2f "
              "B x%.2f, expected x%.2f x%.2f)" % (name, bits, err, kr, kb, 1 / CAST[0], 1 / CAST[2]))
        check(img.shape == (h // 2, w // 2, 3), "%s %2d bit: picture is %dx%d" % (name, bits, w // 2, h // 2))
        full = cp.measure(c, cp.unpack(c, buf, bits))[0]
        part = cp.measure(c, cp.unpack(c, cp.thin(buf), bits))[0]
        check(abs(full - part) < 0.03 * full,
              "%s %2d bit: brightness of the thinned frame %.1f = of the whole frame %.1f" % (name, bits, part, full))

    # negative checks: each of these mistakes must be visible in the patch colours
    buf = pack(px, 10, bpl10)
    for wrong in ("rggb", "bggr", "gbrg", "grbg"):
        if wrong != c["bayer"]:
            err = worst(dict(c, bayer=wrong), buf, 10)[0]
            check(err > 60, "%s: decoded as %s the patches are off by %.0f (noticed)" % (name, wrong, err))
    err = worst(c, pack_mipi(px, bpl10), 10)[0]
    check(err > 3, "%s: a MIPI CSI-2 RAW10 byte order gives an error of %.0f (noticed)" % (name, err))
    err = worst(dict(c, black=0), buf, 10)[0]
    check(err > 6, "%s: black level 0 instead of %d gives an error of %.0f (noticed)" % (name, c["black"], err))

    # exposure split: always inside the limits of the sensor driver
    hh = c["size"][1]
    lps = (hh + c["vblank_def"]) * 30.0
    ok = True
    for mft in (0.1, 0.5, 2.0):
        mvb = min(max(int(mft * lps) - hh, c["vblank_def"]), c["vblank_max"])
        last = 0
        for total in np.geomspace(1, 5e6, 200):
            vb, ex, g = cp.split(c, float(total), mvb)
            ok &= c["vblank_def"] <= vb <= mvb and c["exp_min"] <= ex <= hh + vb - c["exp_margin"]
            ok &= c["gain_unit"] <= g <= c["gain_max"]
            ok &= ex * g >= last
            last = ex * g
    check(ok, "%s: exposure split stays inside exposure %d..height+vblank-%d, gain %d..%d, vblank %d..%d "
          "and never decreases" % (name, c["exp_min"], c["exp_margin"], c["gain_unit"], c["gain_max"],
                                   c["vblank_def"], c["vblank_max"]))

# sharpness: a fine checkerboard against the same picture blurred, same brightness
c = cp.CAMS["main"]
w, h = c["size"]
yy, xx = np.mgrid[0:h, 0:w]
fine = (((xx // 4) + (yy // 4)) % 2).astype(np.float32) * 0.5 + 0.2
rgb = np.repeat(fine[:, :, None], 3, axis=2)
sharp = cp.sharpness(c, mosaic(rgb, c["bayer"], c["black"], (1, 1, 1)))
k = np.ones(9, dtype=np.float32) / 9
soft = np.apply_along_axis(lambda r: np.convolve(r, k, "same"), 1, fine)
soft = np.apply_along_axis(lambda r: np.convolve(r, k, "same"), 0, soft)
blur = cp.sharpness(c, mosaic(np.repeat(soft[:, :, None], 3, axis=2), c["bayer"], c["black"], (1, 1, 1)))
half = cp.sharpness(c, mosaic(rgb * 0.5, c["bayer"], c["black"], (1, 1, 1)))
check(sharp > 5 * blur, "sharpness: sharp pattern %.4f, blurred %.4f" % (sharp, blur))
check(abs(half - sharp) < 0.05 * sharp, "sharpness: same pattern at half the brightness %.4f (normalised)" % half)

print("%s" % ("ALL PASSED" if not fails else "%d FAILED" % fails))
sys.exit(1 if fails else 0)
