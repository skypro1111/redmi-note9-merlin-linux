#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Summary of an `ogps.py --log` file without any coordinates: epochs, satellites the core
reported (FE29), their best C/N0 and whether they locked, navigation subframes, and whether the
engine reported a fix (counted from its console output file; the positions stay in that file).
(Added for the merlin port.)

usage: satsum.py LOG [CONSOLE_OUTPUT]
"""
import collections, sys

SYS = {0x01: "GPS", 0x10: "GLONASS"}


def main():
    log = sys.argv[1]
    n = collections.Counter()
    sv = {}
    for line in open(log, errors="replace"):
        f = line.split()
        if len(f) != 4 or f[1] != "c":
            continue
        try:
            mt, p = int(f[2], 16), bytes.fromhex(f[3])
        except ValueError:
            continue
        n[mt] += 1
        if mt == 0xFE29 and len(p) >= 7:
            k = (p[2], p[1])
            s = sv.setdefault(k, {"n": 0, "cn0": 0, "locked": 0, "pullin": 0})
            s["n"] += 1
            s["cn0"] = max(s["cn0"], p[3])
            s["locked"] += p[6] == 0x40
            s["pullin"] += p[6] == 0x20
    print("chip messages: %d epochs (FE2C), %d core status (FE42), %d measurements (FE29), %d GPS subframes (FE2B)" % (
        n[0xFE2C], n[0xFE42], n[0xFE29], n[0xFE2B]))
    if sv:
        print("system   sv  reports  best C/N0  locked  pull-in")
        for (sy, s), v in sorted(sv.items(), key=lambda kv: -kv[1]["cn0"]):
            print("%-8s %3d  %7d  %6d dB-Hz %6d  %7d" % (SYS.get(sy, "0x%02x" % sy), s, v["n"], v["cn0"], v["locked"], v["pullin"]))
    locked = sum(1 for v in sv.values() if v["locked"])
    print("satellites reported: %d, of them locked at least once: %d, best C/N0: %d dB-Hz" % (
        len(sv), locked, max([v["cn0"] for v in sv.values()] or [0])))
    fixes = 0
    if len(sys.argv) > 2:
        for line in open(sys.argv[2], errors="replace"):
            fixes += line.startswith(("FIX ", "COLD FIX"))
        print("position fix: %s (%d fix lines; the coordinates are in %s on the phone, not printed here)" % (
            "YES" if fixes else "no", fixes, sys.argv[2]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
