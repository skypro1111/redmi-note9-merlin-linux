#!/usr/bin/python3
"""Build-time check of the GPS/FM overlay against the device tree it goes on (run by build.sh).

  dt_check.py BASE.dts MERGED.dts      (both decompiled with dtc -I dtb -O dts)

1. Who uses GPIO73 and GPIO94 in the base tree, looked for structurally: pinmux cells, any
   property that has the pin controller's phandle followed by the pin number (gpios, *-gpios,
   interrupts-extended, ...), `interrupts` under `interrupt-parent = <pio>`, and gpio hogs.
   There must be none.
2. What the overlay changed: the merged tree must be the base plus additions only.
Exit 0 when both hold.
"""
import re, sys

PINS = (73, 94)


def parse(path):
    props, stack = {}, []
    for line in open(path):
        s = line.strip()
        if s.endswith("{"):
            name = s[:-1].strip().split(":")[-1].strip()
            stack.append("" if name == "/" else name)
        elif s == "};":
            stack.pop()
        elif s.endswith(";") and stack is not None:
            k, _, v = s[:-1].partition(" = ")
            props[("/".join(stack) or "/", k.strip())] = v.strip()
    return props


def cells(v):
    out = []
    for grp in re.findall(r"<([^>]*)>", v or ""):
        out += [int(c, 16) for c in grp.split()]
    return out


def users(props):
    pio = next((n for (n, k) in props if k == "phandle" and n.endswith("pinctrl@10005000")), None)
    if pio is None:
        sys.exit("no pinctrl@10005000 with a phandle")
    ph = cells(props[(pio, "phandle")])[0]
    found = []
    for (node, k), v in sorted(props.items()):
        c = cells(v)
        if k == "pinmux":
            found += ["%s: pinmux GPIO%d function %d" % (node, x >> 8, x & 0xFF) for x in c if x >> 8 in PINS]
        elif k not in ("phandle", "linux,phandle"):
            found += ["%s: %s = <&pio %d ...>" % (node, k, c[i + 1]) for i in range(len(c) - 1) if c[i] == ph and c[i + 1] in PINS]
        if k == "interrupts" and cells(props.get((node, "interrupt-parent"), "")) == [ph]:
            found += ["%s: interrupt line GPIO%d" % (node, x) for x in c[0::2] if x in PINS]
        if k == "gpios" and (node, "gpio-hog") in props and node.startswith(pio):
            found += ["%s: gpio hog GPIO%d" % (node, x) for x in c[0::2] if x in PINS]
    return ph, found


base, merged = parse(sys.argv[1]), parse(sys.argv[2])
ok = True
ph, u = users(base)
print("pin controller phandle 0x%x; users of GPIO73/GPIO94 in the base tree: %s" % (ph, "none" if not u else ""))
for x in u:
    print("   " + x)
    ok = False
_, u = users(merged)
print("users in the merged tree:")
for x in u:
    print("   " + x)
removed = sorted(k for k in base if k not in merged)
changed = sorted(k for k in base if k in merged and base[k] != merged[k])
added = sorted(k for k in merged if k not in base)
print("merged against base: %d properties added, %d changed, %d removed" % (len(added), len(changed), len(removed)))
for k in added:
    print("   + %s: %s = %s" % (k[0], k[1], merged[k][:70]))
for k in changed + removed:
    print("   ! %s: %s" % k)
    ok = False
sys.exit(0 if ok else 1)
