#!/usr/bin/env python3
# Dump what the stock sensor hub firmware (scp1 partition) says about the board's sensors.
#   python3 -I scp_cust.py <scp1.img>      (needs nothing but Python; reads the file, writes nothing)
# Output kept in ref/scp_cust_tables.txt. Layout facts used:
#  - scp1.img is a chain of MediaTek image headers (magic 0x58881688, 0x200 bytes each); the part
#    named "tinysys-scp-CM4_A" is the firmware, linked to run at 0x800 (the loader sits below it).
#  - the customisation tables are arrays of structs whose first word points at the driver name.
#  - drivers that are chosen by auto-detection live in an overlay area linked at another address
#    (file offset - 0x4cf16 for the ICM driver); tools/dis2.py disassembles with any base.
import struct
import sys

d = open(sys.argv[1], "rb").read()
off, parts = 0, {}
while off < len(d) - 0x200:
    magic, size = struct.unpack_from("<II", d, off)
    if magic != 0x58881688:
        break
    name = d[off + 8:off + 40].split(b"\0")[0].decode()
    hdrsz, _, _, _, align = struct.unpack_from("<5I", d, off + 52)
    parts.setdefault(name, (off + hdrsz, size))
    print("part %-24s at 0x%06x, 0x%x bytes" % (name, off + hdrsz, size))
    nxt = off + hdrsz + size
    off = (nxt + align - 1) // align * align if align else nxt
fo, fs = parts["tinysys-scp-CM4_A"]
fw = d[fo:fo + fs]
BASE = 0x800
print("firmware: image offset 0x%x, initial SP 0x%x, reset vector 0x%x, run base 0x%x" % (fo, *struct.unpack_from("<II", fw, 0), BASE))


def word(o):
    return struct.unpack_from("<I", fw, o)[0]


def find_struct(name):
    """Firmware offset of the table entry whose first word points at this name. The name is also
    referenced from code (literal pools, lower addresses); the table is the last reference."""
    hit = None
    s = fw.find(name.encode() + b"\0")
    while s >= 0:
        if s == 0 or fw[s - 1] == 0:
            for o in range(0, len(fw) - 3, 4):
                if word(o) == s + BASE:
                    hit = o
        s = fw.find(name.encode() + b"\0", s + 1)
    return hit


print("\naccel/gyro table, struct { name; bus; direction; addr[2]; eint } (the driver prints 'acc spi_num: %d,eint %d' from bus and eint):")
for n in ("bmi160", "icm4x6xx", "bmi2xy", "lsm6dsm"):
    o = find_struct(n)
    if o is None:
        print("  %-9s no table entry" % n)
        continue
    bus, direction, addr, eint = struct.unpack_from("<iiIi", fw, o + 4)
    print("  %-9s firmware offset 0x%x: SPI bus %d, direction %d, eint (GPIO) %d" % (n, o, bus, direction, eint))
print("\nmagnetometer table, struct { name; i2c_num; direction; addr[2] }:")
o = find_struct("akm09918")
print("  akm09918  firmware offset 0x%x: I2C bus %d, direction %d, address 0x%02x" % (o, word(o + 4), word(o + 8), fw[o + 12]))
print("\nlight/proximity table, struct { name; i2c_num; polling_ps; polling_als; addr[2]; als_level[15]; als_value[16]; ps thresholds...; eint }:")
o = find_struct("stk3x3x")
w = struct.unpack_from("<40I", fw, o + 4)
print("  stk3x3x   firmware offset 0x%x: I2C bus %d, address 0x%02x, eint (GPIO) %d" % (o, w[0], w[3] & 0xFF, w[39]))
print("  als_level (raw counts): %s" % " ".join(str(x) for x in w[4:19]))
print("  als_value (lux)       : %s" % " ".join(str(x) for x in w[19:35]))
print("  after the table       : %s   (proximity thresholds 90 / 40, two zero words, eint)" % " ".join(str(x) for x in w[35:40]))
print("\nSAR table, struct { name; i2c_num; ?; ?; addr } (the driver reads i2c_num at +4 and the address at +0x10, ref/sar_fw_excerpt.txt):")
o = find_struct("sx932x")
w = struct.unpack_from("<4I", fw, o + 4)
print("  sx932x    firmware offset 0x%x: I2C bus %d, address 0x%02x (the two words between: %d, %d)" % (o, w[0], w[3] & 0xFF, w[1], w[2]))
print("\ndirection table at run address 0x31b14 (used by the routine at 0x1ffa0), out[map[i]] = sign[i] * raw[i]:")
for i in range(8):
    e = fw[0x31B14 - BASE + i * 8:][:8]
    sign, mp = struct.unpack("3b", e[:3]), list(e[4:7])
    m = [[0] * 3 for _ in range(3)]
    for k in range(3):
        m[mp[k]][k] = sign[k]
    print("  direction %d: sign %-12s map %s  -> mount matrix rows %s" % (i, list(sign), mp, m))
print("\ndriver names present: " + ", ".join(n for n in ("bmi160", "bmi2xy", "icm4x6xx", "lsm6dsm", "akm09918", "stk3x3x", "bmp280", "sx932x") if n.encode() in fw))
t = fw[0x93148:0x93158]
print("ICM WHO_AM_I switch (firmware offset 0x93138: value - 0x38, table of 16 branch offsets): " + t.hex())
print("  0x38 -> 'ICM40607 detected', 0x41 -> ICM42602, 0x42 -> ICM42605, 0x44 -> ICM42686, 0x47 -> ICM42688, other 0x4x -> 'UN_IDENDITY'")
