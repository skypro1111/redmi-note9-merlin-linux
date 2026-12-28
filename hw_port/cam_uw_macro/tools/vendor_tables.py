#!/usr/bin/env python3
"""Extract the register tables of the vendor sensor drivers and either print
them as C initialisers or compare them with the tables in our drivers.

  vendor_tables.py print          print the tables (used when writing the drivers)
  vendor_tables.py check          compare drivers/*.c against the vendor files

Vendor files are the copies in ../vendor_ref (from the Docker volume
merlin_kernel_src, drivers/misc/mediatek/imgsensor/src/mt6768/camera_project/k69v1_64/).
Registers that our drivers own through V4L2 controls or the stream functions are
left out of the comparison on purpose; they are listed in DROP below.
"""
import re, sys, os

HERE = os.path.dirname(os.path.abspath(__file__))
REF = os.path.join(HERE, '..', 'vendor_ref')
DRV = os.path.join(HERE, '..', 'drivers')

S5K = os.path.join(REF, 's5k4h7yx_mipi_raw', 's5k4h7yxmipi_Sensor.c')
GC = os.path.join(REF, 'gc02m1_macro_mipi_raw', 'gc02m1_macro_mipiraw_Sensor.c')

# S5K4H7: registers written by the vendor mode functions that the driver sets
# elsewhere: 0x0100 mode select (stream on/off), 0x0340/41 frame length
# (V4L2_CID_VBLANK), 0x0202/03 coarse integration time (V4L2_CID_EXPOSURE).
S5K_DROP = {0x0100, 0x0340, 0x0341, 0x0202, 0x0203}


def s5k_func(name):
    """(first line, last line, [(reg, val)]) of the write_cmos_sensor_8 calls
    in one vendor function, if/else branches for other frame rates skipped."""
    lines = open(S5K).read().split('\n')
    start = next(i for i, l in enumerate(lines) if re.match(r'static void %s\(' % name, l))
    out, first, last, depth, skip = [], None, None, 0, False
    for i in range(start, len(lines)):
        l = lines[i]
        if l.startswith('}'):
            break
        # capture_setting(): keep the 30 fps branch only
        if 'else if (currefps' in l or re.search(r'}\s*else\s*{', l):
            skip = True
        elif skip and l.strip() == '}':
            skip = False
            continue
        m = re.search(r'write_cmos_sensor_8\(\s*(0[xX][0-9a-fA-F]+),\s*(0[xX][0-9a-fA-F]+)\)', l)
        if m and not skip:
            out.append((int(m.group(1), 16), int(m.group(2), 16)))
            first = first or i + 1
            last = i + 1
    return first, last, out


def gc_table(name):
    src = open(GC).read().split('\n')
    start = next(i for i, l in enumerate(src) if name + '[]' in l)
    out = []
    for i in range(start + 1, len(src)):
        l = src[i].replace('GC02M1_MACRO_MIRROR', '0x80')  # header: no mirror, no flip
        if l.startswith('};'):
            return start + 2, i, out
        m = re.match(r'\s*(0[xX][0-9a-fA-F]+),\s*(0[xX][0-9a-fA-F]+),', l)
        if m:
            out.append((int(m.group(1), 16), int(m.group(2), 16)))


def drv_table(path, name, w):
    src = open(path).read()
    body = re.search(r'%s\[\] = \{(.*?)\n\};' % name, src, re.S).group(1)
    return [(int(a, 16), int(b, 16)) for a, b in
            re.findall(r'\{\s*CCI_REG8\((0x[0-9a-fA-F]+)\),\s*(0x[0-9a-fA-F]+)\s*\}', body)]


def emit(regs, w):
    for r, v in regs:
        print('\t{ CCI_REG8(0x%0*x), 0x%02x },' % (w, r, v))


def tables():
    f, l, init = s5k_func('sensor_init')
    yield ('s5k4h7', 's5k4h7_init_regs', 4, 'sensor_init() lines %d-%d' % (f, l),
           [x for x in init if x[0] not in S5K_DROP])
    f, l, cap = s5k_func('capture_setting')
    yield ('s5k4h7', 's5k4h7_3264x2448_regs', 4, 'capture_setting() lines %d-%d, 30 fps branch' % (f, l),
           [x for x in cap if x[0] not in S5K_DROP])
    f, l, init = gc_table('addr_data_pair_init_gc02m1_macro')
    yield ('gc02m1', 'gc02m1_init_regs', 2, 'addr_data_pair_init_gc02m1_macro[] lines %d-%d' % (f, l), init)


if __name__ == '__main__':
    mode = sys.argv[1] if len(sys.argv) > 1 else 'print'
    bad = 0
    for drv, name, w, where, regs in tables():
        if mode == 'print':
            print('/* %s: %s, %d writes */' % (name, where, len(regs)))
            emit(regs, w)
            continue
        ours = drv_table(os.path.join(DRV, drv + '.c'), name, w)
        ok = ours == regs
        bad += not ok
        print('%-24s %3d writes  vendor %-58s %s' % (name, len(ours), where, 'IDENTICAL' if ok else 'DIFFERENT'))
        if not ok:
            for i, (a, b) in enumerate(zip(ours, regs)):
                if a != b:
                    print('   first difference at entry %d: ours %x=%x vendor %x=%x' % (i, a[0], a[1], b[0], b[1]))
                    break
            print('   lengths: ours %d vendor %d' % (len(ours), len(regs)))
    sys.exit(1 if bad else 0)
