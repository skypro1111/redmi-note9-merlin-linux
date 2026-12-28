#!/usr/bin/env python3
"""Show the non-zero words of a stock register dump (stock_dumps/<cam>/<block>.passN.txt).

usage: dump_show.py <dir> <block> [lo hi]      offsets relative to the block base, hex
Prints: offset, pass0 value, and pass1 value when it differs ('skipped' words are shown as such).
"""
import sys

def load(path):
    d = {}
    for line in open(path):
        a, _, v = line.partition(':')
        v = v.strip()
        d[int(a, 16)] = v
    return d

def main():
    d, block = sys.argv[1], sys.argv[2]
    lo = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0
    hi = int(sys.argv[4], 16) if len(sys.argv) > 4 else 1 << 32
    p0 = load(f'{d}/{block}.pass0.txt')
    p1 = load(f'{d}/{block}.pass1.txt')
    base = min(p0)
    for a in sorted(p0):
        off = a - base
        if not lo <= off < hi:
            continue
        v0, v1 = p0[a], p1.get(a, '?')
        if v0 in ('00000000',) and v1 == v0:
            continue
        print(f'{off:05x}: {v0}' + (f'  -> {v1}' if v1 != v0 else ''))

main()
