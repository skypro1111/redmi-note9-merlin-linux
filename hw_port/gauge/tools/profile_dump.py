#!/usr/bin/env python3
# Dump the battery profile tables of a decompiled stock device tree (dtc -I dtb -O dts) and,
# optionally, compare them with the ocv-capacity-table-0 of a decompiled mainline device tree.
# usage: profile_dump.py stock.dts [mainline.dts]
import re, sys

def cells(txt, name):
    m = re.search(r'\b%s = <([^>]*)>;' % re.escape(name), txt)
    return [int(x, 16) for x in m.group(1).split()] if m else None

def profiles(txt):
    out = {}
    for b in range(4):
        for t in range(10):
            c = cells(txt, 'battery%d_profile_t%d' % (b, t))
            if c:
                # rows of (mAh*10 discharged, OCV in 0.1 mV, resistance in 0.1 mOhm)
                out[(b, t)] = [(c[i] / 10.0, c[i + 1] / 10.0, c[i + 2] / 10.0) for i in range(0, len(c), 3)]
    return out

def mah_at(rows, mv):
    # discharged mAh at which the OCV falls to mv (linear interpolation)
    for (m0, v0, _), (m1, v1, _) in zip(rows, rows[1:]):
        if v0 >= mv >= v1 and v0 != v1:
            return m0 + (m1 - m0) * (v0 - mv) / (v0 - v1)
    return rows[-1][0] if mv < rows[-1][1] else 0.0

if __name__ == '__main__':
    txt = open(sys.argv[1]).read()
    pr = profiles(txt)
    temps = [cells(txt, 'TEMPERATURE_T%d' % t)[0] for t in range(5)]
    temps = [t - (1 << 32) if t & 0x80000000 else t for t in temps]
    print('temperatures', temps)
    for (b, t), rows in sorted(pr.items()):
        print('battery%d t%d (%d C): rows %d, first %.1f mAh %.1f mV %.1f mOhm, last %.1f mAh %.1f mV; '
              'mAh at 3.55 V %.0f, 3.40 V %.0f; OCV 4.10 V at %.0f mAh' % (
              b, t, temps[t], len(rows), rows[0][0], rows[0][1], rows[0][2], rows[-1][0], rows[-1][1],
              mah_at(rows, 3550), mah_at(rows, 3400), mah_at(rows, 4100)))
    if len(sys.argv) > 2:
        m = cells(open(sys.argv[2]).read(), 'ocv-capacity-table-0')
        tab = [(m[i] / 1000.0, m[i + 1]) for i in range(0, len(m), 2)]
        print('mainline table-0: %d points, %s ... %s' % (len(tab), tab[:3], tab[-3:]))
        for b in (0, 1):
            rows = pr[(b, 1)]
            for q0 in (rows[-1][0], mah_at(rows, 3400), mah_at(rows, 3550)):
                err = [abs(mv - next((v0 + (v1 - v0) * ((100 - pc) / 100.0 * q0 - m0) / (m1 - m0)
                       for (m0, v0, _), (m1, v1, _) in zip(rows, rows[1:])
                       if m0 <= (100 - pc) / 100.0 * q0 <= m1), rows[-1][1])) for mv, pc in tab]
                print('  vs battery%d t1 with 0%% at %.0f mAh: max |dV| %.1f mV, mean %.2f mV' % (
                      b, q0, max(err), sum(err) / len(err)))
