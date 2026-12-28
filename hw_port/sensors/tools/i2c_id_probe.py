#!/usr/bin/env python3
# Read the ID registers of every sensor the stock sensor hub firmware knows on its I2C bus 0,
# which is the application processor's i2c1 (GPIO81 SDA, GPIO84 SCL) under mainline.
# Reads only (each read is "write register address, repeated start, read").
#
#   i2c_id_probe.py [bus]     default bus 1 (/dev/i2c-1)
#   i2c_id_probe.py --selftest
#
# An address scan proves nothing on this phone: the mainline i2c-mt65xx driver reports no NACK and
# an absent chip reads as zeros (hw_port/TEST_LOG.md). So every line compares an ID with its known
# value, two known chips serve as positive controls and two empty addresses as negative controls.
# Exit code: 0 if both positive controls answer with their IDs, 1 otherwise, 2 could not run.
import os
import struct
import sys

I2C_RDWR = 0x0707
I2C_M_RD = 0x0001

# address, register, length, expected (None = negative control, "info" = just print), what
# SX9325: the stock sensor hub firmware reads 0xfa and requires 0x22 (scp1.img, firmware offset
# 0x9e7dc); the vendor driver sx932x.h calls 0x22 "just for sx9325" and has the chip's own I2C
# address in register 0x14. Register 0x00 is not read: reading it clears the interrupt flags.
PROBES = [
    (0x0C, 0x00, 2, b"\x48\x0c", "AK09918 magnetometer, WIA1 WIA2            (positive control)"),
    (0x47, 0x3E, 1, b"\x5f", "STK3337 light/proximity, product ID         (positive control)"),
    (0x28, 0xFA, 1, b"\x22", "Semtech SX9325 SAR sensor, WHO_AM_I"),
    (0x28, 0x14, 1, b"\x28", "SX9325 register 0x14 holds its own I2C address (second proof)"),
    (0x28, 0xFB, 1, "info", "SX9325 revision register of the vendor driver"),
    (0x28, 0xFE, 1, "info", "revision register of the mainline sx9324 driver"),
    (0x28, 0x10, 2, "info", "SX9325 general control 0, 1 (scan period, phase enables)"),
    (0x76, 0xD0, 1, b"\x58", "Bosch BMP280 barometer, chip ID, address 0x76"),
    (0x77, 0xD0, 1, b"\x58", "Bosch BMP280 barometer, chip ID, address 0x77"),
    (0x29, 0xFA, 1, None, "nothing expected here                       (negative control)"),
    (0x30, 0x00, 2, None, "nothing expected here                       (negative control)"),
]


def read_reg(fd, addr, reg, n):
    import ctypes
    import fcntl
    wbuf = ctypes.create_string_buffer(bytes([reg]), 1)
    rbuf = ctypes.create_string_buffer(n)
    # struct i2c_msg { __u16 addr; __u16 flags; __u16 len; __u8 *buf; } with padding: 16 bytes
    msgs = ctypes.create_string_buffer(
        struct.pack("<HHHxxQ", addr, 0, 1, ctypes.addressof(wbuf)) +
        struct.pack("<HHHxxQ", addr, I2C_M_RD, n, ctypes.addressof(rbuf)), 32)
    fcntl.ioctl(fd, I2C_RDWR, struct.pack("<QI4x", ctypes.addressof(msgs), 2))
    return rbuf.raw


def run(reader):
    controls = 0
    for addr, reg, n, want, what in PROBES:
        try:
            got = reader(addr, reg, n)
            txt = " ".join("%02x" % b for b in got)
        except OSError as e:
            got, txt = None, "error: %s" % (e.strerror or e)
        if want == "info":
            verdict = ""
        elif want is None:
            verdict = "absent, as expected" if got is None or not any(got) else "UNEXPECTED answer"
        elif got == want:
            verdict = "PRESENT"
            controls += "positive control" in what
        elif got is None or not any(got) or all(b == 0xFF for b in got):
            verdict = "absent"
        else:
            verdict = "answers with another ID: look at it"
        print("  0x%02x reg 0x%02x: %-28s %-34s %s" % (addr, reg, txt, verdict, what))
    ok = controls == 2
    print("RESULT: %s" % ("PASS (both positive controls answered; the other lines are the findings)" if ok else
                          "FAIL: a positive control did not answer with its ID, the bus cannot be judged"))
    return ok


def selftest():
    chips = {(0x0C, 0x00): b"\x48\x0c", (0x47, 0x3E): b"\x5f", (0x28, 0xFA): b"\x22", (0x28, 0x14): b"\x28"}
    out = sys.stdout
    sys.stdout = open(os.devnull, "w")
    try:
        a = run(lambda addr, reg, n: chips.get((addr, reg), bytes(n)))
        b = run(lambda addr, reg, n: bytes(n))
    finally:
        sys.stdout = out
    ok = a and not b
    print("i2c_id_probe.py self-test: %s" % ("ok (2 cases)" if ok else "FAIL"))
    return ok


def main():
    if sys.argv[1:] == ["--selftest"]:
        sys.exit(0 if selftest() else 1)
    bus = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    try:
        fd = os.open("/dev/i2c-%d" % bus, os.O_RDWR)
    except OSError as e:
        print("cannot open /dev/i2c-%d: %s (modprobe i2c-dev?)" % (bus, e))
        sys.exit(2)
    print("== ID registers on /dev/i2c-%d" % bus)
    sys.exit(0 if run(lambda addr, reg, n: read_reg(fd, addr, reg, n)) else 1)


if __name__ == "__main__":
    main()
