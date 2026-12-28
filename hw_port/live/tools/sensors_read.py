#!/usr/bin/env python3
# Read every IIO sensor of the phone 20 times and print mean, spread and scaled values.
# A live chip shows sample-to-sample noise and sane magnitudes; a dead one shows constants.
import time, statistics as st, math, os
B = "/sys/bus/iio/devices/"
def rd(p):
    try: return open(p).read().strip()
    except Exception as e: return "ERR:%s" % e
def dev(name):
    for d in sorted(os.listdir(B)):
        if d.startswith("iio:device") and rd(B + d + "/name") == name: return d
def samp(d, chans, n=20, dt=0.05):
    out = {c: [] for c in chans}
    for i in range(n):
        for c in chans:
            try: out[c].append(float(rd(B + d + "/" + c)))
            except ValueError: out[c].append(float("nan"))
        time.sleep(dt)
    return out
def line(k, v): print("  %-24s mean %9.1f sd %6.2f min %7.0f max %7.0f" % (k, st.mean(v), st.pstdev(v), min(v), max(v)))

d = dev("bmi160")
if d:
    print("== bmi160 (%s)" % d)
    a_sc = rd(B + d + "/in_accel_scale"); g_sc = rd(B + d + "/in_anglvel_scale")
    print("  in_accel_scale: %s, in_anglvel_scale: %s, accel rate: %s" % (a_sc, g_sc, rd(B + d + "/in_accel_sampling_frequency")))
    try: asc = float(a_sc)
    except ValueError: asc = 0.000598; print("  (accel scale unreadable: converting with 0.000598, the 2 g range)")
    try: gsc = float(g_sc)
    except ValueError: gsc = 0.001065
    s = samp(d, ["in_accel_%s_raw" % x for x in "xyz"] + ["in_anglvel_%s_raw" % x for x in "xyz"])
    for k, v in s.items(): line(k, v)
    a = [st.mean(s["in_accel_%s_raw" % x]) * asc for x in "xyz"]
    g = [st.mean(s["in_anglvel_%s_raw" % x]) * gsc for x in "xyz"]
    print("  accel m/s2 %.3f %.3f %.3f, |a| = %.3f (expect 9.8 at rest)" % (a[0], a[1], a[2], math.sqrt(sum(x * x for x in a))))
    print("  gyro rad/s %.5f %.5f %.5f (expect about 0 at rest, with noise)" % tuple(g))
d = dev("1-000c")
if d:
    print("== magnetometer (%s)" % d)
    sc = [float(rd(B + d + "/in_magn_%s_scale" % x)) for x in "xyz"]
    s = samp(d, ["in_magn_%s_raw" % x for x in "xyz"], dt=0.1)
    for k, v in s.items(): line(k, v)
    raw = [st.mean(s["in_magn_%s_raw" % x]) for x in "xyz"]
    print("  driver scale %s G/LSB: |B| = %.1f uT; with 0.15 uT/LSB (AK09918 data sheet): |B| = %.1f uT" % (
        sc[0], 100 * math.sqrt(sum((r * c) ** 2 for r, c in zip(raw, sc))), 0.15 * math.sqrt(sum(r * r for r in raw))))
d = dev("stk3337")
if d:
    print("== stk3337 (%s)" % d)
    print("  illuminance scale %s, proximity scale %s" % (rd(B + d + "/in_illuminance_scale"), rd(B + d + "/in_proximity_scale")))
    for k, v in samp(d, ["in_illuminance_raw", "in_intensity_clear_raw", "in_proximity_raw"], dt=0.1).items(): line(k, v)
d = dev("MT6358")
if d:
    print("== MT6358 auxadc (%s): label raw scale -> mV" % d)
    for i in range(14):
        raw, sc = rd(B + d + "/in_voltage%d_raw" % i), rd(B + d + "/in_voltage%d_scale" % i)
        try: mv = "%.1f" % (float(raw) * float(sc))
        except ValueError: mv = "-"
        print("  ch%-2d %-12s %-40s %-12s %s" % (i, rd(B + d + "/in_voltage%d_label" % i), raw, sc, mv))
d = dev("11001000.adc")
if d:
    print("== SoC auxadc (%s), mV: " % d + " ".join("ch%d=%s" % (i, rd(B + d + "/in_voltage%d_input" % i)) for i in range(16)))
