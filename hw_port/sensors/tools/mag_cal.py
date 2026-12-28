#!/usr/bin/env python3
# Magnetometer (AK09918 on i2c1, 0x0c) check for the Redmi Note 9 (merlin), through IIO sysfs.
#
#   mag_cal.py rotate [seconds]   (default 40 s) THE USER turns the phone slowly through every
#                                 orientation (all six faces up, figure of eight). Fits the
#                                 constant offset of the phone's own magnets, then checks that the
#                                 remaining field is 25..65 uT and the same in every orientation.
#                                 Saves the offset to /var/tmp/mag_cal.json (or MAG_CAL=path).
#   mag_cal.py flat               phone flat on its back, away from steel and from the charger.
#                                 Uses the saved offset; tells which mount matrix has Z right.
#   mag_cal.py raw                one reading, raw and in uT, nothing else (no user needed)
#   mag_cal.py --selftest         synthetic data (any computer)
#
# Why a rotation is needed: the raw vector is about 225 uT and points the same way whatever the
# Earth's field does. That is the hard-iron offset of the speaker, earpiece and camera magnets
# next to the chip. Only the part that changes with orientation is the Earth's field.
#
# Scale: this tool uses 0.15 uT per LSB, the AK09918 data sheet value, and ignores
# in_magn_*_scale. The kernel driver reports 0.002244 G/LSB (= 0.2244 uT), 1.496 times too much,
# until patches/0001-*.patch is in the kernel; then it reports 0.0015 and both agree.
#
# Exit code: 0 pass, 1 fail, 2 could not run, 3 not enough rotation (repeat).
import glob
import json
import math
import os
import random
import statistics as st
import sys
import time

UT_PER_LSB = 0.15
B = "/sys/bus/iio/devices/"
CAL = os.environ.get("MAG_CAL", "/var/tmp/mag_cal.json")
# device = M * chip
MOUNT_STOCK = ((-1, 0, 0), (0, -1, 0), (0, 0, 1))   # stock firmware, direction 2
MOUNT_BASE = ((-1, 0, 0), (0, 1, 0), (0, 0, -1))    # mt6768-xiaomi-merlin.dts today


def rd(p):
    return open(p).read().strip()


def find():
    for d in sorted(glob.glob(B + "iio:device*")):
        try:
            n = rd(d + "/name")
        except OSError:
            continue
        if os.path.exists(d + "/in_magn_x_raw") and ("ak09" in n or n.endswith("-000c") or "ak8" in n):
            return d
    return None


def read_ut(d):
    return [int(rd("%s/in_magn_%s_raw" % (d, a))) * UT_PER_LSB for a in "xyz"]


def solve(a, b):
    """Gaussian elimination with pivoting, a is n x n, b length n."""
    n = len(b)
    m = [row[:] + [b[i]] for i, row in enumerate(a)]
    for c in range(n):
        p = max(range(c, n), key=lambda r: abs(m[r][c]))
        if abs(m[p][c]) < 1e-12:
            raise ValueError("singular")
        m[c], m[p] = m[p], m[c]
        for r in range(c + 1, n):
            f = m[r][c] / m[c][c]
            for k in range(c, n + 1):
                m[r][k] -= f * m[c][k]
    x = [0.0] * n
    for r in range(n - 1, -1, -1):
        x[r] = (m[r][n] - sum(m[r][k] * x[k] for k in range(r + 1, n))) / m[r][r]
    return x


def lstsq(rows, rhs):
    n = len(rows[0])
    ata = [[sum(r[i] * r[j] for r in rows) for j in range(n)] for i in range(n)]
    atb = [sum(r[i] * y for r, y in zip(rows, rhs)) for i in range(n)]
    return solve(ata, atb)


def fit_sphere(pts):
    """|p - c|^2 = r^2  ->  2 c.p + (r^2 - |c|^2) = |p|^2, linear in c and the constant."""
    x = lstsq([[2 * p[0], 2 * p[1], 2 * p[2], 1.0] for p in pts], [sum(v * v for v in p) for p in pts])
    c = x[:3]
    return c, math.sqrt(max(x[3] + sum(v * v for v in c), 0.0))


def fit_ellipsoid_axes(pts, c):
    """Axis-aligned radii around the sphere centre: a rough measure of soft-iron distortion."""
    try:
        x = lstsq([[(p[i] - c[i]) ** 2 for i in range(3)] for p in pts], [1.0] * len(pts))
        return [1 / math.sqrt(v) if v > 0 else float("nan") for v in x]
    except ValueError:
        return [float("nan")] * 3


def judge(pts):
    """Returns (exit code, centre, radius)."""
    try:
        c, r = fit_sphere(pts)
    except ValueError:
        print("RESULT: not enough rotation: the points do not span a sphere. Repeat and turn the phone more")
        return 3, None, None
    d = sorted(math.sqrt(sum((p[i] - c[i]) ** 2 for i in range(3))) for p in pts)
    span = [max(p[i] for p in pts) - min(p[i] for p in pts) for i in range(3)]
    lo, hi = d[int(0.025 * len(d))], d[int(0.975 * len(d)) - 1]
    rms = math.sqrt(st.mean((x - r) ** 2 for x in d))
    radii = fit_ellipsoid_axes(pts, c)
    raw_mag = st.mean(math.sqrt(sum(v * v for v in p)) for p in pts)
    print("  %d points; mean raw |B| = %.1f uT (offset included)" % (len(pts), raw_mag))
    print("  offset (hard iron), chip frame uT : %8.1f %8.1f %8.1f   |offset| = %.1f"
          % (c[0], c[1], c[2], math.sqrt(sum(v * v for v in c))))
    print("  field magnitude after offset       : %.1f uT   (Earth: 25..65; Kyiv about 50)" % r)
    print("  spread over the rotation           : %.1f .. %.1f uT (95 %% of points), rms %.1f uT = %.0f %%"
          % (lo, hi, rms, 100 * rms / r if r else 0))
    print("  per-axis radii x y z               : %.1f %.1f %.1f uT (equal = no soft-iron distortion)" % tuple(radii))
    print("  range covered per axis             : %.0f %.0f %.0f uT (needs about %.0f each)" % (*span, 1.2 * r))
    if r <= 0 or min(span) < 1.2 * r:
        print("RESULT: not enough rotation: every axis must see both signs of the field. Repeat")
        return 3, c, r
    ok = True
    if not 25 <= r <= 65:
        print("FAIL: field magnitude %.1f uT is outside 25..65 uT (wrong scale, or a magnet / steel nearby)" % r)
        ok = False
    if lo < 0.85 * r or hi > 1.15 * r:
        print("FAIL: magnitude changes by more than 15 % with orientation (soft iron, moving magnet, or motion near steel)")
        ok = False
    print("RESULT: %s" % ("PASS" if ok else "FAIL"))
    return (0 if ok else 1), c, r


def apply(m, v):
    return [sum(m[r][c] * v[c] for c in range(3)) for r in range(3)]


def cmd_rotate(d, seconds):
    print("Turn the phone slowly through every orientation for %d s (all six faces up, twist while turning)." % seconds)
    pts, t0, last = [], time.time(), -1
    while time.time() - t0 < seconds:
        pts.append(read_ut(d))
        left = int(seconds - (time.time() - t0))
        if left != last and left % 5 == 0:
            print("  %2d s left, %d points" % (left, len(pts)), flush=True)
            last = left
        time.sleep(0.03)
    rc, c, r = judge(pts)
    if c is not None and rc in (0, 1):
        json.dump({"offset_ut_chip": c, "radius_ut": r, "ut_per_lsb": UT_PER_LSB, "time": time.time()}, open(CAL, "w"))
        print("offset saved to %s" % CAL)
    return rc


def cmd_flat(d):
    try:
        cal = json.load(open(CAL))
    except (OSError, ValueError):
        print("no calibration in %s: run 'mag_cal.py rotate' first" % CAL)
        return 2
    c, r = cal["offset_ut_chip"], cal["radius_ut"]
    pts = []
    for _ in range(40):
        pts.append(read_ut(d))
        time.sleep(0.05)
    v = [st.mean(p[i] for p in pts) - c[i] for i in range(3)]
    mag = math.sqrt(sum(x * x for x in v))
    print("  field, chip frame uT (offset removed): %7.1f %7.1f %7.1f   |B| = %.1f (rotation fit: %.1f)" % (*v, mag, r))
    for name, m in (("stock firmware matrix (out/merlin-mag-ak09918.dtbo)", MOUNT_STOCK), ("base tree matrix", MOUNT_BASE)):
        dv = apply(m, v)
        print("  device frame, %-52s: X %6.1f  Y %6.1f  Z %6.1f" % (name, *dv))
    z_stock = apply(MOUNT_STOCK, v)[2]
    print("  North of the magnetic equator the field points into the ground: with the phone on its back,")
    print("  device Z (out of the screen) must be negative, about -46 uT in Kyiv; horizontal part about 20 uT.")
    if abs(z_stock) < 0.5 * mag:
        print("RESULT: not conclusive: the vertical part is small. Is the phone flat, and far from steel?")
        return 3
    if z_stock < 0:
        print("RESULT: PASS: Z is right with the stock firmware matrix. X/Y: point the top edge north, Y must be positive, X near 0")
        return 0
    print("RESULT: FAIL for the stock firmware matrix: Z has the wrong sign; the base tree's Z = -chipZ fits instead")
    return 1


def selftest():
    random.seed(3)

    def cloud(n, field=50.0, off=(-33.4, 25.3, -221.1), soft=(1, 1, 1), noise=0.6, zmin=-1.0):
        pts = []
        while len(pts) < n:
            u = [random.gauss(0, 1) for _ in range(3)]
            k = math.sqrt(sum(x * x for x in u))
            u = [x / k for x in u]
            if u[2] < zmin:
                continue
            pts.append([off[i] + field * soft[i] * u[i] + random.gauss(0, noise) for i in range(3)])
        return pts

    out = sys.stdout
    sys.stdout = open(os.devnull, "w")
    bad = []
    try:
        rc, c, r = judge(cloud(600))
        if rc != 0 or abs(r - 50) > 1 or abs(c[2] + 221.1) > 1:
            bad.append("clean sphere")
        if judge(cloud(600, field=50 * 1.496))[0] != 1:
            bad.append("wrong scale not caught")
        if judge(cloud(600, soft=(1.0, 1.0, 1.5)))[0] != 1:
            bad.append("soft iron not caught")
        if judge(cloud(600, zmin=0.6))[0] != 3:
            bad.append("poor rotation not caught")
        if judge([[1.0, 2.0, 3.0]] * 50)[0] != 3:
            bad.append("no rotation not caught")
    finally:
        sys.stdout = out
    print("mag_cal.py self-test: %s" % ("FAIL: " + ", ".join(bad) if bad else "ok (5 cases)"))
    return not bad


def main():
    a = sys.argv[1:]
    if a == ["--selftest"]:
        sys.exit(0 if selftest() else 1)
    if not a or a[0] not in ("rotate", "flat", "raw"):
        print("usage: mag_cal.py rotate [seconds] | flat | raw | --selftest   (see the header of this file)")
        sys.exit(2)
    d = find()
    if not d:
        print("no magnetometer among the IIO devices")
        sys.exit(2)
    print("== magnetometer %s (%s), driver scale %s G/LSB, this tool: %.2f uT/LSB"
          % (d[len(B):], rd(d + "/name"), rd(d + "/in_magn_x_scale"), UT_PER_LSB))
    if a[0] == "raw":
        v = read_ut(d)
        print("  raw LSB %s, uT %.1f %.1f %.1f, |B| = %.1f uT (offset of the phone's magnets included)"
              % ([round(x / UT_PER_LSB) for x in v], *v, math.sqrt(sum(x * x for x in v))))
        sys.exit(0)
    sys.exit(cmd_rotate(d, int(a[1]) if len(a) > 1 else 40) if a[0] == "rotate" else cmd_flat(d))


if __name__ == "__main__":
    main()
