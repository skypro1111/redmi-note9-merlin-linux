#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""First question to the GPS core of this phone: does its boot ROM speak the opengps-mtk
protocol at all? Needs no firmware file and no numpy. (Added for the merlin port; uses the
framing of opengps-mtk unchanged.)

usage: handshake.py [--dev /dev/stpgps] [--fw FILE] [--profile mt6768|mt6755] [--config HEXFILE]
                    [--minimal] [--tries 4]

  open /dev/stpgps            GPS function on through WMT
  listen 1 s                  the ROM is expected to say nothing before the host speaks
  -> FE08 (configuration)     <- FE31 = the ROM understood the frame and the message
  close                       GPS function off; nothing was downloaded

FE08 is the first message of the stock download: besides the board values it carries the
header of the image that would follow (code size, start and exec address, key, number of
FE0C messages). Without --fw these are the values of this phone's MT6768_E1 image as read
from its libmnl.so (gpscfg.MT6768_HEADER); with --fw they are taken from the file. No FE0C
follows, and closing the device turns the GPS function off.

Exit 0: FE31 came. Exit 1: it did not; the counters and the bytes that did come are printed so
that "the chip said nothing" and "the driver did not deliver it" can be told apart.
"""
import argparse, fcntl, sys, time
from stpgps import NAMES, descramble
from fwload import Chip, PLAIN, prepare, ioctl_int, IOC_LNA_PIN
import gpscfg


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dev", default="/dev/stpgps")
    ap.add_argument("--config", help="FE08 payload as a hex file (default: gpscfg.py)")
    ap.add_argument("--minimal", action="store_true")
    ap.add_argument("--fw", help="firmware file: its header goes into the FE08 (default: the MT6768_E1 values)")
    ap.add_argument("--profile", choices=("mt6755", "mt6768"), default="mt6768")
    ap.add_argument("--tries", type=int, default=4)
    a = ap.parse_args()
    c = Chip(a.dev)
    if a.fw:
        _, cfg = prepare(c, a.fw, a.config, a.minimal, a.profile)
    elif a.config:
        cfg = bytes.fromhex("".join(l.split("#")[0] for l in open(a.config)))
    else:
        lna = ioctl_int(c, IOC_LNA_PIN)
        lna = None if lna is None or lna >= 0xFF else lna
        cfg = gpscfg.build(a.minimal, profile=a.profile, lna_pin=lna)
        print("config  : profile %s, LNA pin from ioctl 16: %s; %s" % (a.profile, lna, gpscfg.show(cfg)))
    # COMBO_IOC_CO_CLOCK_FLAG (11) returns its value; IC_HW_VERSION (7) and IC_FW_VERSION (8)
    # write an int to the pointer argument (stp_chrdev_gps.c:750-781)
    def version(nr):
        buf = bytearray(4)
        try:
            fcntl.ioctl(c.fd, nr, buf, True)
        except OSError as e:
            return "err %d" % e.errno
        return "0x%x" % int.from_bytes(buf, "little")

    print("opened %s (GPS function on); ioctl co_clock=%s hw=%s fw=%s" % (a.dev, c.ioctl(11), version(7), version(8)))
    seen = []
    try:
        return talk(c, a, cfg, seen)
    except OSError as e:
        # EIO from read(): WMT is resetting the whole chip (GPS_read, stp_chrdev_gps.c:282-373)
        print("FAIL: I/O error on %s: %s. A whole-chip reset is the usual cause: kernel log." % (a.dev, e))
        print("transport: %s" % " ".join("%s=%d" % kv for kv in sorted(c.stat.items())))
        return 1


def talk(c, a, cfg, seen):
    def note(f):
        p = f.payload if f.mtype in PLAIN else descramble(f.payload)
        seen.append(f)
        print("  <- %s (%04x) seq %d, checksum %s, %d bytes: %s" % (
            NAMES.get(f.mtype, "?"), f.mtype, f.seq, "ok" if f.ok else "BAD", len(p), p.hex(" ")[:120]))

    end = time.monotonic() + 1.0
    while time.monotonic() < end:
        f = c.recv(end - time.monotonic())
        if f:
            note(f)
    print("before the host spoke: %d bytes, %d frames" % (c.stat["rx_bytes"], len(seen)))
    ack = None
    for k in range(a.tries):
        c.send(0xFE08, cfg)
        print("-> FE08 configuration, %d bytes (try %d)" % (len(cfg), k + 1))
        end = time.monotonic() + 0.5
        while time.monotonic() < end and not ack:
            f = c.recv(end - time.monotonic())
            if f:
                note(f)
                if f.mtype == 0xFE31 and f.ok:
                    ack = f
        if ack:
            break
    print("transport: %s" % " ".join("%s=%d" % kv for kv in sorted(c.stat.items())))
    if c.stat["rx_without_poll"]:
        print("NOTE: %d bytes were read that select() had not announced: look at GPS_poll in gps_drv" % c.stat["rx_without_poll"])
    if ack:
        print("PASS: the GPS boot ROM answered FE08 with FE31 (payload %s): it speaks this protocol" % ack.payload.hex(" "))
        return 0
    if c.stat["rx_bytes"] == 0:
        print("FAIL: no byte came back on the GPS channel after %d x FE08. Either the ROM does not "
              "take this message, or nothing is delivered from STP channel 2 (kernel log)." % a.tries)
    elif not seen:
        print("FAIL: %d bytes came back but no AA F0 ... AA 0F frame: other framing. First bytes: %s" % (
            c.stat["rx_bytes"], bytes(c.raw[:96]).hex(" ")))
    else:
        print("FAIL: frames came back, none of them a valid FE31 (see the list above). First bytes: %s" % bytes(c.raw[:96]).hex(" "))
    return 1


if __name__ == "__main__":
    sys.exit(main())
