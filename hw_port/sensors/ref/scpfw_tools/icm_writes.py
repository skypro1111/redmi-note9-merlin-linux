#!/usr/bin/env python3
# List every register write of the stock firmware's icm4x6xx driver, from its disassembly.
#   python3 -I dis2.py <firmware part> -0x4cf16 0x91c00 0x96700 > icm_dis.txt
#   python3 -I icm_writes.py icm_dis.txt
# The driver writes a register with the routine at run address 0x44e9c: r0 = register,
# r1 = value, r2 = time to wait afterwards in microseconds. For each call this looks back for
# the instruction that loads each argument. "?(...)" = not a constant: the instruction is shown
# (a value kept in the driver's state and changed with orr / bic / and).
import re
import sys

L = open(sys.argv[1]).read().split("\n")


def back(i, reg):
    for j in range(i - 1, max(i - 14, 0), -1):
        m = re.search(r"(movs|mov\.w|movw|mov)\s+%s, #(0x[0-9a-f]+|\d+)" % reg, L[j])
        if m:
            return m.group(2)
        if re.search(r"\b(ldr\w*|add\w*|orr\w*|bic\w*|and\w*|mov\w*|ub?fx|uxt\w+|eor\w*|sub\w*|lsl\w*)\s+%s," % reg, L[j]):
            return "?(" + L[j].split(":", 1)[1].strip()[:44] + ")"
    return "?"


for i, l in enumerate(L):
    if re.search(r"bl\s+#0x44e9c\b", l):
        print("%s  reg=%-5s value=%-34s wait_us=%s" % (l.split(":")[0].strip(), back(i, "r0"), back(i, "r1"), back(i, "r2")))
