#!/usr/bin/env python3
# Identify the motion sensor on SPI1 chip select 0 of the Redmi Note 9 (merlin) from user space,
# through /dev/spidev1.0, and prove it by gravity. No kernel module, no device tree change.
#
#   imu_spidev.py id       [/dev/spidev1.0]   reads only: WHO_AM_I of every chip the stock sensor
#                                             hub firmware can detect on this bus
#   imu_spidev.py gravity  [/dev/spidev1.0]   InvenSense ICM-4x6xx only. WRITES three registers of
#                                             the sensor: soft reset, accel + gyro on, then off.
#                                             Phone at rest. Expects |a| = 9.8 m/s2.
#   imu_spidev.py replay   [/dev/spidev1.0]   ICM only, phone at rest. Finds why the gyroscope is
#                                             wrong under the mainline driver, without that driver:
#                                             1. control: reset state, both sensors on (as "gravity")
#                                             2. the register state the mainline driver sets up for an
#                                                icm42605, sensors switched on with its waits: the
#                                                fault should appear here
#                                             3. from that state, one setting at a time put to the
#                                                value the stock firmware uses, measured, put back
#                                             4. the state the ICM-40607 driver variant sets up
#                                                (patches/0003): must be clean
#                                             Pass = fault seen in 2 and gone in 4. A run that
#                                             does not show the fault in 2 is "inconclusive".
#                                             WRITES sensor registers only; ends with a soft reset
#                                             and everything off.
#   imu_spidev.py --selftest                  runs all modes against a simulated chip (any computer)
#
# /dev/spidev1.0 exists only after spi1.0 is handed to spidev: test/imu_spidev_test.sh does that
# and puts the old driver back afterwards.
#
# Exit code: 0 pass, 1 fail, 2 could not run.
#
# Register facts (hw_port/sensors/NOTES.md section 2 has the sources):
#   ICM-4x6xx bank 0: DEVICE_CONFIG 0x11 (bit 0 soft reset), DRIVE_CONFIG 0x13 (reset 0x05),
#   TEMP_DATA1 0x1d, ACCEL_DATA_X1 0x1f, GYRO_DATA_X1 0x25 (big endian after reset),
#   INT_STATUS 0x2d (bit 4 reset done), PWR_MGMT0 0x4e, GYRO_CONFIG0 0x4f, ACCEL_CONFIG0 0x50,
#   WHO_AM_I 0x75, REG_BANK_SEL 0x76. Read = address | 0x80.
import math
import os
import random
import statistics as st
import struct
import sys
import time

G = 9.80665

# WHO_AM_I values. The first five are the ones the stock firmware's icm4x6xx driver tests for
# (scp1.img, switch at firmware offset 0x93138); the rest are from mainline inv_icm42600.h.
ICM = {
    0x38: ("ICM-40607", "icm40607", "not in the mainline table: use the driver variant of hw_port/sensors (patches/0003)"),
    0x41: ("ICM-42602", "icm42602", ""),
    0x42: ("ICM-42605", "icm42605", ""),
    0x44: ("ICM-42686", "icm42686", "ranges are doubled (32 g, 4000 dps): must use its own compatible"),
    0x47: ("ICM-42688", "icm42688", ""),
    0x40: ("ICM-42600", "icm42600", "no .dtbo built: scripts/build.sh, IMU_COMPAT"),
    0x46: ("ICM-42622", "icm42622", "no .dtbo built: scripts/build.sh, IMU_COMPAT"),
    0x5C: ("ICM-42631", "icm42631", "no .dtbo built: scripts/build.sh, IMU_COMPAT"),
}
# Mount matrix for the ICM from the stock firmware (direction 3): device = M * chip.
MOUNT_ICM = ((0, -1, 0), (1, 0, 0), (0, 0, 1))


class SpiDev:
    SPI_IOC_MESSAGE_1 = 0x40206B00  # _IOW('k', 0, struct spi_ioc_transfer), 32 bytes
    SPI_IOC_WR_MODE = 0x40016B01

    def __init__(self, path, speed=1000000):
        import ctypes
        import fcntl
        self.ctypes, self.fcntl, self.speed = ctypes, fcntl, speed
        self.fd = os.open(path, os.O_RDWR)
        fcntl.ioctl(self.fd, self.SPI_IOC_WR_MODE, struct.pack("B", 0))  # mode 0, as the device tree

    def xfer(self, tx):
        c = self.ctypes
        n = len(tx)
        txb = c.create_string_buffer(bytes(tx), n)
        rxb = c.create_string_buffer(n)
        msg = struct.pack("<QQIIHBBBBBB", c.addressof(txb), c.addressof(rxb), n, self.speed, 0, 8, 0, 0, 0, 0, 0)
        self.fcntl.ioctl(self.fd, self.SPI_IOC_MESSAGE_1, msg)
        return rxb.raw


class MockIcm:
    """A resting ICM-42605 good enough for the self-test: registers, soft reset, power, data."""

    def __init__(self, whoami=0x42, accel_g=(0.02, -0.03, 1.0), dead=False, fault=None):
        # fault: function(registers) -> True while the gyroscope Z axis is off by 20 deg/s
        self.dead, self.accel_g, self.whoami, self.fault = dead, accel_g, whoami, fault
        self.writes = []
        self.reset()

    def reset(self):
        # the banks are not modelled: bank 1 registers 0x7a, 0x7c live in the same table
        self.r = {0x13: 0x05, 0x2D: 0x10, 0x4C: 0x30, 0x4D: 0x91, 0x4E: 0x00, 0x4F: 0x06, 0x50: 0x06,
                  0x51: 0x16, 0x52: 0x11, 0x54: 0x23, 0x64: 0x10, 0x75: self.whoami, 0x76: 0,
                  0x7A: 0x83, 0x7C: 0x5F}

    def data(self):
        fs = self.r[0x50] >> 5
        acc = [int(round(g * (2048 << fs) + random.gauss(0, 3))) for g in self.accel_g]
        gyr = [int(round(random.gauss(4, 1.5))) for _ in range(3)]
        if self.fault and self.fault(self.r):
            gyr[2] = int(round(random.gauss(336, 44)))
        return struct.pack(">h3h3h", int((31.0 - 25) * 132.48), *acc, *gyr)

    def xfer(self, tx):
        if self.dead:
            return bytes(len(tx))
        a = tx[0] & 0x7F
        if tx[0] & 0x80:
            blob = self.data() if self.r.get(0x4E, 0) & 0x0C == 0x0C else bytes(14)  # one sample per burst
            return bytes([0] + [blob[r - 0x1D] if 0x1D <= r <= 0x2A else self.r.get(r, 0)
                                for r in range(a, a + len(tx) - 1)])
        self.writes.append((a, tx[1]))
        if a == 0x11 and tx[1] & 1:
            self.reset()
        else:
            self.r[a] = tx[1]
        return bytes(len(tx))


def rd(bus, reg, n=1):
    return bus.xfer(bytes([reg | 0x80]) + bytes(n))[1:]


def wr(bus, reg, val):
    bus.xfer(bytes([reg, val]))


def identify(bus):
    """Reads only. Returns (kind, whoami) with kind in icm, bmi160, bmi2xy, lsm6, none, unknown."""
    who = [rd(bus, 0x75)[0] for _ in range(3)]
    drive = rd(bus, 0x13)[0]
    bank = rd(bus, 0x76)[0]
    id0 = rd(bus, 0x00, 2)
    lsm = rd(bus, 0x0F)[0]
    print("  reg 0x75 (ICM WHO_AM_I)          : %s" % " ".join("%02x" % x for x in who))
    print("  reg 0x13 (ICM DRIVE_CONFIG)      : %02x   (reset value 05)" % drive)
    print("  reg 0x76 (ICM REG_BANK_SEL)      : %02x   (bank 0 expected)" % bank)
    print("  reg 0x00, two bytes (BMI chip ID): %02x %02x   (BMI160: d1 first; BMI260/270: dummy, then 27/24)" % (id0[0], id0[1]))
    print("  reg 0x0f (ST WHO_AM_I)           : %02x   (LSM6DSM: 6a)" % lsm)
    if len(set(who)) != 1:
        print("FAIL: WHO_AM_I is not stable: bus problem")
        return "unknown", None
    w = who[0]
    if w in ICM:
        name, compat, note = ICM[w]
        print("PASS: %s, WHO_AM_I 0x%02x. Device tree: compatible \"invensense,%s\" (out/merlin-imu-%s.dtbo)%s"
              % (name, w, compat, compat, ". Note: " + note if note else ""))
        if bank != 0:
            print("  note: REG_BANK_SEL is %d, not 0; the gravity test and the kernel driver reset it" % bank)
        return "icm", w
    if w & 0xF0 == 0x40:
        print("FAIL (close): WHO_AM_I 0x%02x looks like an unlisted ICM-426xx (the stock firmware calls 0x4x 'UN_IDENDITY' and drives it)" % w)
        return "icm", w
    if id0[0] in (0xD1, 0xD3):
        print("PASS: Bosch BMI160 (chip ID 0x%02x). The existing device tree node is right; look for another fault" % id0[0])
        return "bmi160", id0[0]
    if id0[1] in (0x24, 0x27):
        print("PASS: Bosch BMI2%s (chip ID 0x%02x after the dummy byte). Needs CONFIG_BMI270_SPI and \"bosch,bmi270\""
              % ("70" if id0[1] == 0x24 else "60", id0[1]))
        return "bmi2xy", id0[1]
    if lsm in (0x69, 0x6A, 0x6B, 0x6C):
        print("PASS: ST LSM6DSx (WHO_AM_I 0x%02x). CONFIG_IIO_ST_LSM6DSX_SPI is built in: compatible \"st,lsm6dsm\"" % lsm)
        return "lsm6", lsm
    if all(x in (0x00, 0xFF) for x in who + [drive, lsm] + list(id0)):
        print("FAIL: nothing answers on this chip select (all 00 or ff)")
        return "none", None
    print("FAIL: something answers but no known ID")
    return "unknown", None


def gravity(bus, who, n=100, sleep=time.sleep):
    """Soft reset, accel and gyro on, n samples, off again. Returns True on pass."""
    wr(bus, 0x76, 0x00)              # bank 0
    wr(bus, 0x11, 0x01)              # DEVICE_CONFIG: soft reset (clears what the bmi160 driver wrote)
    sleep(0.01)
    status = rd(bus, 0x2D)[0]
    print("  after soft reset: INT_STATUS %02x (bit 4 = reset done), WHO_AM_I %02x" % (status, rd(bus, 0x75)[0]))
    ok = True
    if not status & 0x10:
        print("FAIL: reset-done bit not set after the soft reset")
        ok = False
    acfg, gcfg = rd(bus, 0x50)[0], rd(bus, 0x4F)[0]
    double = who == 0x44             # ICM-42686: 32 g / 4000 dps at code 0
    lsb_g = (1024 if double else 2048) << (acfg >> 5)
    lsb_dps = (8.2 if double else 16.4) * (1 << (gcfg >> 5))
    print("  ACCEL_CONFIG0 %02x -> %d LSB/g, GYRO_CONFIG0 %02x -> %.1f LSB/(deg/s)" % (acfg, lsb_g, gcfg, lsb_dps))
    wr(bus, 0x4E, 0x0F)              # PWR_MGMT0: gyro and accel in low-noise mode
    sleep(0.3)                       # gyro start-up
    acc, gyr, temp = [], [], []
    try:
        for _ in range(n):
            t, ax, ay, az, gx, gy, gz = struct.unpack(">h3h3h", rd(bus, 0x1D, 14))
            temp.append(t / 132.48 + 25.0)
            acc.append((ax, ay, az))
            gyr.append((gx, gy, gz))
            sleep(0.01)
    finally:
        wr(bus, 0x4E, 0x00)          # everything off again
    a = [st.mean(s[i] for s in acc) / lsb_g * G for i in range(3)]
    a_sd = [st.pstdev(s[i] for s in acc) / lsb_g * G for i in range(3)]
    w = [st.mean(s[i] for s in gyr) / lsb_dps for i in range(3)]
    w_sd = [st.pstdev(s[i] for s in gyr) / lsb_dps for i in range(3)]
    mag = math.sqrt(sum(x * x for x in a))
    dev = [sum(MOUNT_ICM[r][c] * a[c] for c in range(3)) for r in range(3)]
    print("  %d samples, chip temperature %.1f C" % (n, st.mean(temp)))
    print("  accel chip frame   m/s2: %7.3f %7.3f %7.3f   noise sd %.3f %.3f %.3f" % (*a, *a_sd))
    print("  accel device frame m/s2: %7.3f %7.3f %7.3f   (stock mount matrix; flat on its back = 0 0 +9.8," % tuple(dev))
    print("                                                    upright, USB port down = 0 +9.8 0)")
    print("  gyro  deg/s            : %7.3f %7.3f %7.3f   noise sd %.3f %.3f %.3f" % (*w, *w_sd))
    print("  |a| = %.3f m/s2" % mag)
    if not 9.3 <= mag <= 10.3:
        print("FAIL: |a| outside 9.3 .. 10.3 m/s2 (was the phone at rest?)")
        ok = False
    if not (any(s > 0 for s in a_sd) and all(s < 0.5 for s in a_sd)):
        print("FAIL: accel noise is zero (constant data: sensor not running) or above 0.5 m/s2 (phone moved)")
        ok = False
    if not (any(s > 0 for s in w_sd) and all(s < 2.0 for s in w_sd)) or not all(abs(x) < 10 for x in w):
        print("FAIL: gyro is constant, noisy or far from zero (phone moved?)")
        ok = False
    if ok:
        print("PASS: the chip measures gravity; accelerometer and gyroscope deliver live data")
    return ok


def upd(bus, reg, mask, val):
    old = rd(bus, reg)[0]
    wr(bus, reg, (old & ~mask & 0xFF) | val)
    return old


def measure(bus, seconds, sleep=time.sleep):
    """Accel (m/s2) and gyro (deg/s) mean and sd over a time; ranges as after reset (16 g, 2000 dps)."""
    acc, gyr, t0 = [], [], time.monotonic()
    n = max(int(seconds / 0.01), 20)
    for _ in range(n):
        _, ax, ay, az, gx, gy, gz = struct.unpack(">h3h3h", rd(bus, 0x1D, 14))
        acc.append((ax, ay, az))
        gyr.append((gx, gy, gz))
        sleep(0.01)
    a = [st.mean(s[i] for s in acc) / 2048 * G for i in range(3)]
    w = [st.mean(s[i] for s in gyr) / 16.4 for i in range(3)]
    w_sd = [st.pstdev(s[i] for s in gyr) / 16.4 for i in range(3)]
    return math.sqrt(sum(x * x for x in a)), w, w_sd


def gyro_clean(w, w_sd):
    """Limits from the 'gravity' run on this chip: means under 1 deg/s, noise 0.06 deg/s."""
    return all(abs(x) <= 3.0 for x in w) and all(x <= 0.3 for x in w_sd) and any(x > 0 for x in w_sd)


def soft_reset(bus, sleep):
    wr(bus, 0x76, 0x00)
    wr(bus, 0x11, 0x01)
    sleep(0.01)
    return rd(bus, 0x2D)[0] & 0x10


def mainline_state(bus, sleep):
    """What mainline inv_icm42600 writes at probe for an icm42605 on SPI (core.c, spi.c, buffer.c)."""
    wr(bus, 0x76, 0x01)
    upd(bus, 0x7C, 0x1F, 0x13)      # INTF_CONFIG6: I3C_EN | SDR | DDR
    upd(bus, 0x7A, 0x40, 0x00)      # INTF_CONFIG4: clear I3C_BUS_ONLY
    wr(bus, 0x76, 0x00)
    upd(bus, 0x13, 0x3F, 0x05)      # DRIVE_CONFIG: I2C 20-60 ns, SPI < 2 ns
    upd(bus, 0x4C, 0x03, 0x03)      # INTF_CONFIG0: I2C off
    upd(bus, 0x4C, 0x10, 0x10)      #   sensor data big endian
    upd(bus, 0x4D, 0x08, 0x08)      # INTF_CONFIG1: ACCEL_LP_CLK_RC
    wr(bus, 0x4E, 0x20)             # PWR_MGMT0: all off, temperature sensor disabled
    wr(bus, 0x4F, 0x09)             # GYRO_CONFIG0: 2000 dps, 50 Hz
    wr(bus, 0x50, 0x09)             # ACCEL_CONFIG0: 16 g, 50 Hz
    wr(bus, 0x52, 0x00)             # GYRO_ACCEL_CONFIG0: both filters ODR/2
    wr(bus, 0x14, 0x03)             # INT_CONFIG: INT1 active high, push-pull, pulsed
    upd(bus, 0x64, 0x10, 0x00)      # INT_CONFIG1: clear ASYNC_RESET
    upd(bus, 0x54, 0x1F, 0x11)      # TMST_CONFIG
    upd(bus, 0x4C, 0xE0, 0x20)      # INTF_CONFIG0: FIFO count big endian
    upd(bus, 0x5F, 0x6F, 0x60)      # FIFO_CONFIG1
    wr(bus, 0x4E, 0x23)             # accel on (in_accel_*_raw read), driver waits 20 ms
    sleep(0.02)
    wr(bus, 0x4E, 0x2F)             # gyro on (in_anglvel_*_raw read), driver waits 45 ms
    sleep(0.045)


def variant_state(bus, sleep):
    """What the ICM-40607 variant (patches/0003, all quirks on) writes: mainline_state() minus the
    INTF_CONFIG1 and TMST_CONFIG writes, temperature sensor left on, gyro filter as stock."""
    wr(bus, 0x76, 0x01)
    upd(bus, 0x7C, 0x1F, 0x13)
    upd(bus, 0x7A, 0x40, 0x00)
    wr(bus, 0x76, 0x00)
    upd(bus, 0x13, 0x3F, 0x05)
    upd(bus, 0x4C, 0x03, 0x03)
    upd(bus, 0x4C, 0x10, 0x10)
    wr(bus, 0x51, 0x1A)             # GYRO_CONFIG1 as stock
    wr(bus, 0x4E, 0x00)
    wr(bus, 0x4F, 0x09)
    wr(bus, 0x50, 0x09)
    wr(bus, 0x52, 0x01)             # gyro filter code 1 as stock
    wr(bus, 0x14, 0x03)
    upd(bus, 0x64, 0x10, 0x00)
    upd(bus, 0x4C, 0xE0, 0x20)
    upd(bus, 0x5F, 0x6F, 0x60)
    wr(bus, 0x4E, 0x03)
    sleep(0.03)
    wr(bus, 0x4E, 0x0F)
    sleep(0.08)


def replay(bus, sleep=time.sleep, seconds=1.3):
    def show(label, m):
        mag, w, w_sd = m
        ok = gyro_clean(w, w_sd)
        print("  %-58s %-6s gyro %7.2f %7.2f %7.2f sd %.2f %.2f %.2f deg/s  |a| %.3f"
              % (label, "clean" if ok else "WRONG", *w, *w_sd, mag))
        return ok

    if not soft_reset(bus, sleep):
        print("FAIL: reset-done bit not set after the soft reset")
        return False
    reset_vals = {r: rd(bus, r)[0] for r in (0x13, 0x4C, 0x4D, 0x4F, 0x50, 0x51, 0x52, 0x54, 0x5F, 0x64)}
    print("  reset values: " + " ".join("%02x=%02x" % kv for kv in sorted(reset_vals.items())))
    wr(bus, 0x4E, 0x0F)
    sleep(0.3)
    control = show("1. control: reset state, both on, after 0.3 s", measure(bus, seconds, sleep))

    soft_reset(bus, sleep)
    mainline_state(bus, sleep)
    first = show("2. mainline state, first %.1f s after its 45 ms wait" % seconds, measure(bus, seconds, sleep))
    sleep(1.0)
    later = show("   mainline state, %.1f s later" % (seconds + 1.0), measure(bus, seconds, sleep))
    cured = []
    if first and later:
        print("  the mainline register state does NOT reproduce the fault: the cause is not a register value")
    elif later:
        print("  wrong only at first: a START-UP effect, the 45 ms wait is too short for this chip")
    else:
        print("  fault reproduced and persistent. 3. One setting at a time to the stock value:")
        steps = [("PWR_MGMT0 0x2f -> 0x0f (temperature sensor on)", 0x4E, 0x0F),
                 ("INTF_CONFIG1 back to the reset value %02x" % reset_vals[0x4D], 0x4D, reset_vals[0x4D]),
                 ("GYRO_ACCEL_CONFIG0 0x00 -> 0x01 (gyro filter as stock)", 0x52, 0x01),
                 ("GYRO_CONFIG1 %02x -> 0x1a (as stock)" % reset_vals[0x51], 0x51, 0x1A),
                 ("TMST_CONFIG back to the reset value %02x" % reset_vals[0x54], 0x54, reset_vals[0x54]),
                 ("GYRO_CONFIG0 0x09 -> 0x06 (1 kHz as after reset)", 0x4F, 0x06)]
        for label, reg, val in steps:
            old = rd(bus, reg)[0]
            wr(bus, reg, val)
            sleep(0.3)
            if show("   " + label, measure(bus, seconds, sleep)):
                cured.append(label)
            wr(bus, reg, old)
            sleep(0.1)
    soft_reset(bus, sleep)
    variant_state(bus, sleep)
    variant = show("4. ICM-40607 driver variant state, first %.1f s" % seconds, measure(bus, seconds, sleep))
    soft_reset(bus, sleep)
    wr(bus, 0x4E, 0x00)
    if not control:
        print("FAIL: the control run is not clean: phone moved? Repeat at rest")
        return False
    if first and later:
        print("INCONCLUSIVE: the fault was not reproduced, so a clean step 4 proves nothing")
        return False
    if cured:
        print("EXPLAINED: cured by: " + "; ".join(cured))
    elif not later:
        print("NOT EXPLAINED by a single setting")
    print("%s: the fault was reproduced in step 2, and the register state of the driver variant gives %s gyroscope data"
          % ("PASS" if variant else "FAIL", "clean" if variant else "WRONG"))
    return variant


def selftest():
    random.seed(1)
    out = sys.stdout
    sys.stdout = open(os.devnull, "w")
    try:
        bad = []
        m = MockIcm()
        if identify(m) != ("icm", 0x42) or m.writes:
            bad.append("id of a live chip (or id wrote something)")
        if not gravity(m, 0x42, n=40, sleep=lambda s: None):
            bad.append("gravity on a resting chip")
        if m.r[0x4E] != 0:
            bad.append("sensor left powered")
        if gravity(MockIcm(accel_g=(0.0, 0.0, 0.5)), 0x42, n=40, sleep=lambda s: None):
            bad.append("half gravity passed")
        if identify(MockIcm(dead=True))[0] != "none":
            bad.append("dead bus not reported")
        if identify(MockIcm(whoami=0x38)) != ("icm", 0x38):
            bad.append("ICM-40607")
        nosleep = lambda s: None
        m = MockIcm(whoami=0x38, fault=lambda r: bool(r[0x4E] & 0x20))      # temperature-disable fault
        if not replay(m, nosleep, seconds=0.3) or m.r[0x4E] != 0:
            bad.append("replay: variant state on a chip that dislikes TEMP_DIS")
        m = MockIcm(whoami=0x38, fault=lambda r: r[0x52] & 0x0F == 0)       # a fault the single steps find
        if not replay(m, nosleep, seconds=0.3):
            bad.append("replay: filter fault")
        if replay(MockIcm(whoami=0x38, fault=lambda r: r[0x4F] & 0x0F == 9), nosleep, seconds=0.3):
            bad.append("replay: a fault the variant does not avoid must fail")
        if replay(MockIcm(whoami=0x38), nosleep, seconds=0.3):
            bad.append("replay: a chip without the fault must be inconclusive, not a pass")
    finally:
        sys.stdout = out
    print("imu_spidev.py self-test: %s" % ("FAIL: " + ", ".join(bad) if bad else "ok (10 cases)"))
    return not bad


def main():
    args = sys.argv[1:]
    if args == ["--selftest"]:
        sys.exit(0 if selftest() else 1)
    if not args or args[0] not in ("id", "gravity", "replay"):
        print("usage: imu_spidev.py id|gravity|replay [/dev/spidev1.0] | --selftest   (see the header of this file)")
        sys.exit(2)
    path = args[1] if len(args) > 1 else "/dev/spidev1.0"
    try:
        bus = SpiDev(path)
    except OSError as e:
        print("cannot open %s: %s (run test/imu_spidev_test.sh, it binds spidev first)" % (path, e))
        sys.exit(2)
    print("== %s: identification (reads only)" % path)
    kind, who = identify(bus)
    if args[0] == "id":
        sys.exit(0 if (kind == "icm" and who in ICM) or kind in ("bmi160", "bmi2xy", "lsm6") else 1)
    if kind != "icm":
        print("gravity test is only written for the ICM-4x6xx family: not run")
        sys.exit(1)
    if args[0] == "replay":
        print("== replay of the mainline driver's register state (writes sensor registers; phone must lie still)")
        sys.exit(0 if replay(bus) else 1)
    print("== gravity test (writes DEVICE_CONFIG, PWR_MGMT0 of the sensor; phone must lie still)")
    sys.exit(0 if gravity(bus, who) else 1)


if __name__ == "__main__":
    main()
