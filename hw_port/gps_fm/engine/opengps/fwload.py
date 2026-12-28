#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Open-source GPS-core bring-up for the MT6755 connsys GPS (replaces mnld's firmware download).

usage: fwload.py [--fw /lib/firmware/mediatek/mt6755_gps.bin] [--listen SECS] [--log FILE]

Sequence (from stock mnld, see README.md):
  open /dev/stpgps (powers the GPS function on via WMT), ioctls 11/10/9/7/8 (informational)
  -> FE08 config (106 bytes)              <- FE31
  -> FE0C chunk i = u16 index (1..44) + 1400 firmware bytes   <- FE32 u16 index
  -> FE05 32 00 00 01 00 (start)          <- FE42 (core alive; then 1 Hz FE42/FE2C)
With --listen the chip's messages are decoded and printed for SECS seconds. No channel
assignment is sent, so the core runs idle (that part is still mnld's job in phase 1).
The device must not be held by mnld at the same time.
"""
import argparse, fcntl, os, select, sys, time
from stpgps import Deframer, encode, descramble, NAMES
import gpscfg, fwimage

HERE = os.path.dirname(os.path.abspath(__file__))
CHUNK = fwimage.FRAG                   # merlin port: kept for callers; the cutting is in fwimage.py
IOC_CO_CLOCK, IOC_RTC, IOC_EFUSE, IOC_HWVER, IOC_FWVER = 11, 10, 9, 7, 8
IOC_LNA_PIN = 16                       # COMBO_IOC_GET_GPS_LNA_PIN: writes an int to the pointer argument
PLAIN = {0xFE31, 0xFE32}


class Chip:
    # merlin port (hw_port/gps_fm): three changes to this class, see ../merlin.patch
    #  * one write() to /dev/stpgps becomes one STP packet whose header has a 12-bit length field
    #    (stp_core.c, full-set branch of mtk_wcn_stp_send_data), and GPS_write() takes up to
    #    16384 bytes: a frame longer than 4095 bytes would go out with a wrong length. A frame is
    #    still one write() as upstream does it (its longest is 2812 bytes), and only what exceeds
    #    WRITE_MAX is split. GPS_WRITE_MAX in the environment sets another limit.
    #  * the device is opened non-blocking and read after every wait, whether or not select()
    #    reported it readable: the stock driver has no poll method and the port's own one is new,
    #    so reception must not depend on it. The counters say which way the bytes came.
    #  * the device path is a parameter.
    WRITE_MAX = int(os.environ.get("GPS_WRITE_MAX", "4095"))

    def __init__(self, path="/dev/stpgps"):
        self.fd = os.open(path, os.O_RDWR | os.O_NONBLOCK)
        self.rx = Deframer()
        self.q = []
        self.stat = {"tx_bytes": 0, "tx_full": 0, "rx_bytes": 0, "rx_after_poll": 0, "rx_without_poll": 0}
        self.raw = bytearray()                 # the first received bytes, for diagnostics

    def send(self, mtype, payload=b""):
        data = encode(mtype, payload)
        pos = tries = 0
        while pos < len(data):
            try:
                pos += os.write(self.fd, data[pos:pos + self.WRITE_MAX])
            except OSError as e:
                if e.errno not in (28, 11):    # ENOSPC: STP tx window full; wait for it to drain
                    raise
                tries += 1
                self.stat["tx_full"] += 1
                if tries > 200:
                    raise OSError(28, "stpgps tx buffer stays full")
                time.sleep(0.005)
        self.stat["tx_bytes"] += len(data)

    def recv(self, timeout):
        end = time.monotonic() + timeout
        while not self.q:
            left = end - time.monotonic()
            if left <= 0:
                return None
            ready = select.select([self.fd], [], [], min(left, 0.2))[0]
            try:
                data = os.read(self.fd, 4096)
            except BlockingIOError:
                data = b""
            if not data:
                if ready:                      # a driver without a poll method always says "ready"
                    time.sleep(0.005)
                continue
            self.stat["rx_bytes"] += len(data)
            self.stat["rx_after_poll" if ready else "rx_without_poll"] += len(data)
            if len(self.raw) < 4096:
                self.raw += data[:4096 - len(self.raw)]
            self.q += self.rx.feed(data)
        return self.q.pop(0)

    def wait(self, mtype, timeout=1.0, payload=None):
        end = time.monotonic() + timeout
        while True:
            f = self.recv(max(0, end - time.monotonic()))
            if f is None:
                raise TimeoutError("no %s" % NAMES.get(mtype, hex(mtype)))
            if f.mtype == mtype and (payload is None or f.payload[:len(payload)] == payload):
                return f

    def request(self, mtype, payload, reply, tries=4, timeout=0.5, match=None):
        """send and wait for the reply, resending if it does not come: with Bluetooth active on
        the same connsys link the boot ROM misses about half of the first FE08 configurations"""
        for k in range(tries):
            self.send(mtype, payload)
            try:
                return self.wait(reply, timeout, match)
            except TimeoutError:
                if k == tries - 1:
                    raise

    def ioctl(self, cmd, arg=0):
        try:
            return fcntl.ioctl(self.fd, cmd, arg)
        except OSError as e:
            return "err %d" % e.errno


def ioctl_int(c, nr):
    """merlin port: ioctls 7, 8 and 16 write an int through the pointer argument."""
    buf = bytearray(4)
    try:
        fcntl.ioctl(c.fd, nr, buf, True)
    except OSError:
        return None
    return int.from_bytes(buf, "little")


def prepare(c, fw_path, config, minimal, profile=None):
    """merlin port: (image, FE08 payload) for a firmware file. The image header fills u16[7..11];
    the other words follow the image (MT6768 image -> this phone's values) unless a hex file
    or --profile says otherwise."""
    img = fwimage.Image(open(fw_path, "rb").read())
    print("firmware %s: %s" % (fw_path, img.describe()))
    if config:
        cfg = bytes.fromhex("".join(l.split("#")[0] for l in open(config)))
        print("config  : from %s, sent as it is (%s)" % (config, gpscfg.show(cfg)))
        return img, cfg
    profile = profile or img.profile or "mt6755"
    lna = ioctl_int(c, IOC_LNA_PIN) if c else None
    if lna is not None and lna >= 0xFF:
        lna = None                             # 0xffffffff: WMT does not know the pin
    cfg = gpscfg.build(minimal, image=img, profile=profile, lna_pin=lna)
    print("config  : profile %s%s; %s" % (profile, "" if profile != "mt6768" else
          ", LNA pin %s" % ("%d from ioctl 16" % lna if lna is not None else "%d (device tree value; ioctl 16 gave none)" % gpscfg.LNA_PIN_MERLIN),
          gpscfg.show(cfg)))
    return img, cfg


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fw", default="/lib/firmware/mediatek/mt6755_gps.bin")
    ap.add_argument("--profile", choices=("mt6755", "mt6768"), help="FE08 values (default: by the image)")
    ap.add_argument("--config", help="FE08 config as hex file (default: built by gpscfg.py)")
    ap.add_argument("--minimal", action="store_true", help="only the FE08 fields the core needs")
    ap.add_argument("--listen", type=float, default=0)
    ap.add_argument("--log")
    ap.add_argument("--dev", default="/dev/stpgps")
    a = ap.parse_args()
    t0 = time.monotonic()
    c = Chip(a.dev)
    fw, cfg = prepare(c, a.fw, a.config, a.minimal, a.profile)
    print("ioctl co_clock=%s rtc=%s" % (c.ioctl(IOC_CO_CLOCK), c.ioctl(IOC_RTC)))
    try:
        load_and_listen(c, a, fw, cfg, t0)
    except (TimeoutError, OSError) as e:       # merlin port: say how far it got, and the counters
        print("FAILED: %s" % e)
        print("transport: %s" % " ".join("%s=%d" % kv for kv in sorted(c.stat.items())))
        print("first bytes received: %s" % (bytes(c.raw[:64]).hex(" ") or "none"))
        raise SystemExit(1)
    print("transport: %s" % " ".join("%s=%d" % kv for kv in sorted(c.stat.items())))
    os.close(c.fd)


def load_and_listen(c, a, fw, cfg, t0):
    print("config  -> ack %s" % c.request(0xFE08, cfg, 0xFE31).payload.hex(" "))
    n = len(fw.pieces)                         # merlin port: cut as the stock loader does (fwimage.py)
    for i, piece in enumerate(fw.pieces):
        idx = (i + 1).to_bytes(2, "little")
        c.request(0xFE0C, idx + piece, 0xFE32, timeout=1.0, match=idx)
    print("firmware %d bytes in %d chunks, all acked (%.0f ms)" % (len(fw.code), n, (time.monotonic() - t0) * 1e3))
    c.send(0xFE05, bytes.fromhex("3200000100"))
    f = c.wait(0xFE42, 2.0)
    print("start   -> FE42 after %.0f ms: GPS core firmware running" % ((time.monotonic() - t0) * 1e3))
    log = open(a.log, "w") if a.log else None
    end = time.monotonic() + a.listen
    while time.monotonic() < end:
        f = c.recv(end - time.monotonic())
        if not f:
            continue
        p = f.payload if f.mtype in PLAIN else descramble(f.payload)
        line = "%.3f <- %-9s seq%d len%3d %s" % (time.monotonic() - t0, f.name, f.seq, len(p), p.hex(" "))
        print(line[:200], flush=True)
        if log:
            log.write(line + "\n")


if __name__ == "__main__":
    main()
