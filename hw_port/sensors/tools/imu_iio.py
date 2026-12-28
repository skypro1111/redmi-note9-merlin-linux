#!/usr/bin/env python3
# Motion sensor through the kernel driver (IIO sysfs), for a tree with out/merlin-imu-*.dtbo and
# the inv-icm42600 modules loaded. Phone lying still for the whole run.
#
#   imu_iio.py [check]    accelerometer, then gyroscope: 4 s each, read from the moment the driver
#                         switches the sensor on. The first 0.3 s and the part after 1 s are
#                         judged apart, so the result says "start-up" (wrong at first, right
#                         later) or "persistent" (wrong all the time: a register setting).
#   imu_iio.py explain    the check, then finds which setting makes the gyroscope wrong. With the
#                         gyroscope running it changes ONE thing, measures 2.5 s, puts it back:
#                           temp   temperature sensor on, by reading in_temp_raw (no register write)
#                           odr    200 Hz through in_anglvel_sampling_frequency
#                           0x4e   PWR_MGMT0: clear bit 5 (temperature sensor disable)
#                           0x4d   INTF_CONFIG1: clear bit 3 (set by the mainline driver only)
#                           0x52   GYRO_ACCEL_CONFIG0: gyro filter code 1 (stock), mainline has 0
#                           0x51   GYRO_CONFIG1 = 0x1a (stock), reset value 0x16
#                           0x54   TMST_CONFIG = 0x23 (reset value), mainline writes 0x31
#                         The register steps write to the sensor through the driver's debugfs file
#                         (/sys/kernel/debug/iio/iio:deviceN/direct_reg_access) and restore the
#                         old value. Nothing else is written. Meant for the modules that show the
#                         fault; on the fixed modules it should report nothing to explain.
#   imu_iio.py --selftest synthetic data (any computer)
#
# Limits, from the user-space test of this very chip (imu_spidev.py gravity, 2026-12-12: gyro
# means under 1 deg/s, noise 0.06 deg/s, |a| 9.925): gyro |mean| <= 3 deg/s and noise <= 0.3 deg/s
# per axis, |a| 9.3..10.3 m/s2, accel noise <= 0.05 m/s2.
# Exit code: 0 pass, 1 fail, 2 could not run.
import glob
import math
import os
import random
import statistics as st
import sys
import time

B = "/sys/bus/iio/devices/"
DBG = "/sys/kernel/debug/iio/"
DPS = 180.0 / math.pi
GYRO_MEAN_MAX, GYRO_SD_MAX = 3.0, 0.3          # deg/s
ACC_MIN, ACC_MAX, ACC_SD_MAX = 9.3, 10.3, 0.05  # m/s2
EARLY_END, LATE_START = 0.3, 1.0               # s after the first read
IDLE = 2.6                                     # s: the driver switches the chip off after 2 s


def rd(p):
    return open(p).read().strip()


def wr(p, v):
    with open(p, "w") as f:
        f.write(str(v))


def find(suffix):
    for d in sorted(glob.glob(B + "iio:device*")):
        try:
            if rd(d + "/name").endswith(suffix):
                return d
        except OSError:
            pass


def series(d, kind, seconds):
    """Rows (t, x, y, z) in raw counts; t = 0 when the first read starts (sensor switched on)."""
    f = [open("%s/in_%s_%s_raw" % (d, kind, a)) for a in "xyz"]
    rows, errors, t0 = [], 0, time.monotonic()
    while True:
        t = time.monotonic() - t0
        if t > seconds:
            break
        try:
            v = []
            for h in f:
                h.seek(0)
                v.append(int(h.read()))
            rows.append((t, v[0], v[1], v[2]))
        except (OSError, ValueError):   # the driver returns EINVAL while the chip says "no data yet"
            errors += 1
            time.sleep(0.002)
    for h in f:
        h.close()
    if errors:
        print("  %s: %d reads refused by the driver (no valid data yet), last row count %d" % (kind, errors, len(rows)))
    return rows


def stats(rows, scale, lo, hi):
    w = [r for r in rows if lo <= r[0] < hi]
    if len(w) < 5:
        return None
    return ([st.mean(r[i] for r in w) * scale for i in (1, 2, 3)],
            [st.pstdev(r[i] for r in w) * scale for i in (1, 2, 3)], len(w))


def gyro_ok(s):
    return s is not None and all(abs(m) <= GYRO_MEAN_MAX for m in s[0]) and all(x <= GYRO_SD_MAX for x in s[1])


def judge_gyro(rows, scale, quiet=False):
    """scale: deg/s per count. Returns 'clean', 'start-up', 'persistent', 'constant' or 'short'."""
    end = rows[-1][0] if rows else 0
    early, late = stats(rows, scale, 0, EARLY_END), stats(rows, scale, LATE_START, end + 1)
    if late is None:
        return "short"
    if not quiet:
        for name, s in (("first %.1f s" % EARLY_END, early), ("after %.1f s" % LATE_START, late)):
            if s:
                print("  gyro %-11s deg/s: %8.3f %8.3f %8.3f   noise sd %.3f %.3f %.3f   (%d rows)"
                      % (name, *s[0], *s[1], s[2]))
    if all(x == 0 for x in late[1]):
        return "constant"
    if not gyro_ok(late):
        return "persistent"
    if early is not None and not gyro_ok(early):
        if not quiet:
            bad = [r[0] for r in rows if any(abs(r[i] * scale) > GYRO_MEAN_MAX + 3 * GYRO_SD_MAX for i in (1, 2, 3))]
            print("  last reading outside the limits at %.0f ms after switch-on" % (1000 * max(bad) if bad else 0))
        return "start-up"
    return "clean"


def judge_accel(rows, scale):
    end = rows[-1][0] if rows else 0
    early, late = stats(rows, scale, 0, EARLY_END), stats(rows, scale, LATE_START, end + 1)
    if late is None:
        return "short", None
    mags = {}
    for name, s in (("first %.1f s" % EARLY_END, early), ("after %.1f s" % LATE_START, late)):
        if s:
            mags[name] = math.sqrt(sum(x * x for x in s[0]))
            print("  accel %-11s m/s2: %7.3f %7.3f %7.3f   noise sd %.3f %.3f %.3f   |a| = %.3f"
                  % (name, *s[0], *s[1], mags[name]))
    mag = math.sqrt(sum(x * x for x in late[0]))
    if all(x == 0 for x in late[1]):
        return "constant", late
    if not ACC_MIN <= mag <= ACC_MAX or any(x > ACC_SD_MAX for x in late[1]):
        return "persistent", late
    if early is not None:
        m0 = math.sqrt(sum(x * x for x in early[0]))
        if abs(m0 - mag) > 0.01 * mag:
            return "start-up", late
    return "clean", late


def mount(d, kind):
    for f in ("in_%s_mount_matrix" % kind, "in_mount_matrix", "mount_matrix"):
        try:
            v = [float(x) for x in rd(d + "/" + f).replace(";", ",").split(",")]
            return [v[0:3], v[3:6], v[6:9]]
        except (OSError, ValueError):
            pass
    return [[1, 0, 0], [0, 1, 0], [0, 0, 1]]


WORDS = {
    "clean": "right from the first reading",
    "start-up": "START-UP: wrong in the first readings, right afterwards (the driver's wait after switch-on is too short)",
    "persistent": "PERSISTENT: wrong all the time, so not a start-up effect: a register setting (run 'explain')",
    "constant": "CONSTANT data: the sensor is not running",
    "short": "too few readings",
}


def check(acc, gyr):
    print("accel %s (%s), gyro %s (%s)" % (acc[len(B):], rd(acc + "/name"), gyr[len(B):], rd(gyr + "/name")))
    a_sc, g_sc = float(rd(acc + "/in_accel_scale")), float(rd(gyr + "/in_anglvel_scale")) * DPS
    print("accel scale %g m/s2 per LSB, gyro scale %g deg/s per LSB (= %g rad/s)" % (a_sc, g_sc, g_sc / DPS))
    time.sleep(IDLE)                       # start from "sensor off"
    va, late = judge_accel(series(acc, "accel", 4.0), a_sc)
    print("  accel: %s" % WORDS[va])
    if late:
        m = mount(acc, "accel")
        dev = [sum(m[r][c] * late[0][c] for c in range(3)) for r in range(3)]
        print("  accel device frame m/s2: %7.3f %7.3f %7.3f   (screen up = 0 0 +9.8; upright, USB port down = 0 +9.8 0)" % tuple(dev))
    time.sleep(IDLE)
    vg = judge_gyro(series(gyr, "anglvel", 4.0), g_sc)
    print("  gyro: %s" % WORDS[vg])
    ok = va in ("clean", "start-up") and vg in ("clean", "start-up")
    if ok and "start-up" in (va, vg):
        print("  note: usable, but the first readings after switch-on must be thrown away")
    print("RESULT: %s (accel %s, gyro %s)" % ("PASS" if ok else "FAIL", va, vg))
    return ok, vg, g_sc


class Reg:
    """One register of the chip through the driver's debugfs file."""

    def __init__(self, gyr):
        self.path = DBG + gyr[len(B):] + "/direct_reg_access"

    def available(self):
        return os.path.exists(self.path)

    def get(self, reg):
        wr(self.path, "0x%x" % reg)
        return int(rd(self.path), 16)

    def put(self, reg, val):
        wr(self.path, "0x%x 0x%x" % (reg, val))


def explain(gyr, g_sc):
    reg = Reg(gyr)
    freq = gyr + "/in_anglvel_sampling_frequency"
    steps = [("temp   temperature sensor on (in_temp_raw)", "temp", None)]
    try:
        old_odr = rd(freq)
        steps.append(("odr    200 Hz instead of %s" % old_odr, "odr", old_odr))
    except OSError:
        pass
    if reg.available():
        steps += [("0x4e   PWR_MGMT0 bit 5 (TEMP_DIS) cleared", 0x4E, lambda v: v & ~0x20),
                  ("0x4d   INTF_CONFIG1 bit 3 cleared", 0x4D, lambda v: v & ~0x08),
                  ("0x52   GYRO_ACCEL_CONFIG0 gyro filter code 1", 0x52, lambda v: (v & 0xF0) | 1),
                  ("0x51   GYRO_CONFIG1 = 0x1a", 0x51, lambda v: 0x1A),
                  ("0x54   TMST_CONFIG = 0x23", 0x54, lambda v: 0x23)]
    else:
        print("  no %s: register steps skipped (mount -t debugfs none /sys/kernel/debug)" % reg.path)
    cured = []
    for label, what, arg in steps:
        time.sleep(IDLE)
        series(gyr, "anglvel", 0.2)            # switch the gyroscope on the driver's way
        note = ""
        try:
            if what == "temp":
                note = "in_temp_raw %s" % rd(gyr + "/in_temp_raw")
            elif what == "odr":
                wr(freq, "200")
            else:
                old = reg.get(what)
                new = arg(old) & 0xFF
                note = "%02x -> %02x" % (old, new)
                if new == old:
                    print("  %-46s already so (%02x): skipped" % (label, old))
                    continue
                reg.put(what, new)
        except OSError as e:
            print("  %-46s cannot do it: %s" % (label, e))
            continue
        time.sleep(0.3)
        rows = series(gyr, "anglvel", 2.5)
        s = stats(rows, g_sc, 0, 99) or ([float("nan")] * 3, [float("nan")] * 3, 0)
        v = "clean" if gyro_ok(s) else "still wrong"
        try:
            if what == "odr":
                wr(freq, arg)
            elif what != "temp":
                reg.put(what, old)
        except OSError as e:
            print("  could not restore %s: %s" % (label, e))
        print("  %-46s %-12s mean %7.2f %7.2f %7.2f  sd %.2f %.2f %.2f deg/s  %s"
              % (label, v, *s[0], *s[1], note))
        if v == "clean":
            cured.append(label.split()[0])
    time.sleep(IDLE)
    if cured:
        print("EXPLAINED: the gyroscope reads right after: %s" % ", ".join(cured))
    else:
        print("NOT EXPLAINED: no single change cures it. Next: tools/imu_spidev.py replay (see NOTES.md 11)")
    return bool(cured)


def selftest():
    random.seed(7)

    def rows(seconds, fz, noise=0.05, sc=1 / 16.4):
        out, t = [], 0.0
        while t < seconds:
            out.append((t, round(random.gauss(0.3, noise) / sc), round(random.gauss(-0.4, noise) / sc),
                        round((fz(t) + random.gauss(0, noise)) / sc)))
            t += 0.012
        return out

    sc = 1 / 16.4
    cases = [("clean", rows(4, lambda t: 0.9)),
             ("persistent", rows(4, lambda t: 20.5, noise=0.05) ),
             ("persistent", rows(4, lambda t: 0.5, noise=2.7)),
             ("start-up", rows(4, lambda t: 0.5 + 300 * math.exp(-t / 0.05))),
             ("constant", [(i * 0.012, 5, 5, 5) for i in range(300)]),
             ("short", rows(0.5, lambda t: 0.9))]
    bad = [want for want, r in cases if judge_gyro(r, sc, quiet=True) != want]
    out = sys.stdout
    sys.stdout = open(os.devnull, "w")
    try:
        g = 9.80665 / 2048

        def arows(mag, seconds=4):
            return [(i * 0.012, round(random.gauss(-0.2, 0.01) / g), round(random.gauss(0.0, 0.01) / g),
                     round(random.gauss(mag, 0.01) / g)) for i in range(int(seconds / 0.012))]
        if judge_accel(arows(9.8), g)[0] != "clean":
            bad.append("accel clean")
        if judge_accel(arows(4.9), g)[0] != "persistent":
            bad.append("accel half scale")
    finally:
        sys.stdout = out
    print("imu_iio.py self-test: %s" % ("FAIL: " + ", ".join(bad) if bad else "ok (8 cases)"))
    return not bad


def main():
    a = sys.argv[1:]
    if a == ["--selftest"]:
        sys.exit(0 if selftest() else 1)
    if a and a[0] not in ("check", "explain"):
        print("usage: imu_iio.py [check | explain | --selftest]   (see the header of this file)")
        sys.exit(2)
    acc, gyr = find("-accel"), find("-gyro")
    if not acc or not gyr:
        print("no IIO device named *-accel / *-gyro: modules loaded? dmesg | grep -i icm")
        sys.exit(2)
    ok, vg, g_sc = check(acc, gyr)
    if a and a[0] == "explain":
        if vg == "persistent":
            print("== explain: one change at a time, gyroscope running, phone at rest")
            explain(gyr, g_sc)
        else:
            print("== explain: nothing to explain, the gyroscope is %s" % vg)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
