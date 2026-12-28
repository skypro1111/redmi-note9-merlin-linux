#!/usr/bin/python3
"""Test stand-in for the GPS core behind /dev/stpgps: a pseudo-terminal that answers the
bring-up the way opengps-mtk's README describes it for the MT6755 (FE08 -> FE31, FE0C n -> FE32 n,
FE05 start -> FE42, then FE2C/FE42/FE29 messages). It checks nothing about the real chip; it
exists so that the tools and the wrapper can be run end to end without a phone. At the end it
prints what it was told in FE08 and what it received in FE0C (count, bytes, sha256), so a test
can see that the image arrived whole and in the announced number of messages.

  fake_gps_chip.py LINK [--mode ok|silent|garbage|quiet] [--secs N]

quiet: acknowledges everything and starts, then says nothing more.

LINK becomes a symlink to the pty slave; use it as GPS_DEV / --dev.
"""
import hashlib, os, select, struct, sys, time, tty

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "engine", "opengps"))
from stpgps import Deframer, encode, scramble  # noqa: E402

link = sys.argv[1]
mode = sys.argv[sys.argv.index("--mode") + 1] if "--mode" in sys.argv else "ok"
secs = float(sys.argv[sys.argv.index("--secs") + 1]) if "--secs" in sys.argv else 30
m, s = os.openpty()
tty.setraw(s)
if os.path.lexists(link):
    os.unlink(link)
os.symlink(os.ttyname(s), link)
rx, started, ms, seq, chunks = Deframer(), False, 1000, 0, 0
cfg, code, order_ok = None, bytearray(), True
end, nxt = time.monotonic() + secs, 0.0


def out(mtype, payload, plain=False):
    global seq
    os.write(m, encode(mtype, payload if plain else scramble(payload), seq))
    seq = (seq + 1) & 15


while time.monotonic() < end:
    if select.select([m], [], [], 0.05)[0]:
        for f in rx.feed(os.read(m, 8192)):
            if mode == "silent":
                continue
            if mode == "garbage":
                os.write(m, b"\x55\x33 not a frame \x00\x01")
                continue
            if not f.ok:
                continue
            if f.mtype == 0xFE08 and len(f.payload) == 106:
                cfg = struct.unpack("<53H", f.payload)
                out(0xFE31, b"\x1a\x00", plain=True)
            elif f.mtype == 0xFE0C:
                chunks += 1
                order_ok = order_ok and f.payload[:2] == struct.pack("<H", chunks)
                code += f.payload[2:]
                out(0xFE32, f.payload[:2], plain=True)
            elif f.mtype == 0xFE05 and f.payload == bytes.fromhex("3200000100"):
                started = True
                out(0xFE42, bytes(12) + struct.pack("<H", 33438) + bytes(6))
    if started and mode != "quiet" and time.monotonic() >= nxt:
        nxt = time.monotonic() + 0.2             # 5 "seconds" per second, to keep the test short
        ms += 1000
        out(0xFE2C, struct.pack("<HH", ms >> 16, ms & 0xFFFF) + bytes(4))
        out(0xFE42, bytes(12) + struct.pack("<H", 33440) + bytes(6))
        for ch, sv, cn0, st in ((0, 5, 41, 0x20), (1, 17, 28, 0x20), (2, 30, 19, 0)):
            p = bytearray(57)
            p[0], p[1], p[2], p[3], p[6] = ch, sv, 1, cn0, st
            out(0xFE29, bytes(p))
if cfg:
    print("fake chip: FE08 code %d words, start 0x%04x, exec 0x%04x, key %d, announced %d messages, u16[29] %d, u16[30] %d, u16[49] 0x%04x" % (
        cfg[7], cfg[8], cfg[9], cfg[10], cfg[11], cfg[29], cfg[30], cfg[49]))
print("fake chip: %d firmware chunks%s, %d bytes, sha256 %s" % (
    chunks, " in order" if order_ok else " OUT OF ORDER", len(code), hashlib.sha256(bytes(code)).hexdigest()), flush=True)
