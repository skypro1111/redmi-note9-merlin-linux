#!/usr/bin/env python3
"""Checks on a decompiled device tree (dtc -I dtb -O dts) of the camera graph.

usage: check_dtb.py TREE.dts [mux] [af|af-id]
Always: every remote-endpoint points at an endpoint that points back; which device nodes
select a pin group that muxes GPIO108 (CMMCLK2).
mux:    the csi2-mux node, its three links, its mux control on GPIO4, the GPIO4 hog disabled,
        the front sensor without the clock pin.
af:     actuator@c on i2c2 with both supplies and lens-focus on the main sensor.
af-id:  the actuator without lens-focus.
Exit code 0 = all checks passed.
"""
import re
import sys


class Node:
    def __init__(self, name, parent):
        self.name, self.parent, self.props, self.kids = name, parent, {}, []

    def path(self):
        return "/" if self.parent is None else (self.parent.path().rstrip("/") + "/" + self.name)

    def walk(self):
        yield self
        for k in self.kids:
            yield from k.walk()

    def cells(self, prop):
        v = self.props.get(prop, "")
        return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", v)]


def parse(text):
    root = cur = None
    for line in text.splitlines():
        line = line.strip()
        if line.endswith("{"):
            name = line[:-1].strip().split(": ")[-1]      # dtc prints labels as "label: name"
            node = Node(name, cur)
            if cur is None:
                root = node
            else:
                cur.kids.append(node)
            cur = node
        elif line == "};":
            cur = cur.parent
        elif "=" in line and line.endswith(";") and cur is not None:
            k, v = line[:-1].split("=", 1)
            cur.props[k.strip()] = v.strip()
        elif line.endswith(";") and cur is not None and not line.startswith("/"):
            cur.props[line[:-1]] = ""
    return root


fails = 0


def check(ok, text):
    global fails
    print("%s  %s" % ("PASS" if ok else "FAIL", text))
    if not ok:
        fails += 1


root = parse(open(sys.argv[1]).read())
what = sys.argv[2:]
nodes = list(root.walk())
by_ph = {n.cells("phandle")[0]: n for n in nodes if n.cells("phandle")}
by_path = {n.path(): n for n in nodes}


def device(ep):
    """the node that owns an endpoint (parent of port / ports)"""
    n = ep.parent
    while n.name.startswith("port") or n.name == "ports":
        n = n.parent
    return n


# 1. endpoint pairs
eps = [n for n in nodes if "remote-endpoint" in n.props]
ok = True
for ep in eps:
    other = by_ph.get(ep.cells("remote-endpoint")[0])
    back = other and other.cells("remote-endpoint") and by_ph.get(other.cells("remote-endpoint")[0])
    good = back is ep
    ok &= good
    print("  %-52s -> %s%s" % (ep.path(), other.path() if other else "NOTHING",
                               "" if good else "   <-- does not point back"))
check(ok, "%d endpoints, every remote-endpoint points at an endpoint that points back" % len(eps))

# 2. who muxes GPIO108 (pinmux value 0x6c01 = pin 108, function 1)
groups = {n.parent.cells("phandle")[0]: n.parent for n in nodes
          if 0x6c01 in n.cells("pinmux") and n.parent.cells("phandle")}
users = [n for n in nodes if n.props.get("status") != '"disabled"'
         and any(p.startswith("pinctrl-") and p != "pinctrl-names" and set(n.cells(p)) & set(groups)
                 for p in n.props)]
print("  GPIO108 as CMMCLK2 is selected by: %s" % ", ".join(u.path() for u in users))
check(len(users) == 1, "exactly one enabled device selects the GPIO108 clock pin")

sensors = {"front": "/soc/i2c@11011000/camera@36", "uw": "/soc/i2c@11009000/camera@2d",
           "main": "/soc/i2c@11009000/camera@10"}
seninf_p2 = by_path.get("/soc/csi@1a040000/ports/port@2/endpoint")
pio = by_path["/soc/pinctrl@10005000"]

if "mux" in what:
    mux = by_path.get("/csi2-mux")
    check(mux is not None and mux.props.get("compatible") == '"video-mux"', "/csi2-mux is a video-mux")
    check(users and users[0] is mux, "the clock pin belongs to the mux node")
    ctl = by_ph.get(mux.cells("mux-controls")[0])
    gp = ctl.cells("mux-gpios")
    check(ctl.props.get("compatible") == '"gpio-mux"' and by_ph.get(gp[0]) is pio and gp[1:] == [4, 0],
          "mux control = gpio-mux on GPIO4, active high (%s)" % ctl.path())
    want = {"port@0": sensors["front"], "port@1": sensors["uw"], "port@2": "/soc/csi@1a040000"}
    for port, dev in want.items():
        ep = by_path.get("/csi2-mux/%s/endpoint" % port)
        other = by_ph.get(ep.cells("remote-endpoint")[0]) if ep else None
        check(other is not None and device(other).path() == dev, "mux %s <-> %s" % (port, dev))
    other = by_ph.get(seninf_p2.cells("remote-endpoint")[0])
    check(device(other) is mux and seninf_p2.cells("data-lanes") == [1, 3, 0, 4]
          and seninf_p2.cells("clock-lanes") == [2],
          "seninf port@2 is fed by the mux, lanes unchanged (clock 2, data 1 3 0 4)")
    hog = by_path.get("/soc/pinctrl@10005000/cam-mipi-switch-sel-hog")
    check(hog is not None and hog.props.get("status") == '"disabled"', "GPIO4 hog disabled")
    hog = by_path.get("/soc/pinctrl@10005000/cam-mipi-switch-en-hog")
    check(hog is not None and "status" not in hog.props and hog.cells("gpios") == [3, 0]
          and "output-low" in hog.props, "GPIO3 hog (switch enable, low) kept")
    front = by_path[sensors["front"]]
    grp = by_ph.get(front.cells("pinctrl-0")[0])
    muxed = sorted(c for n in grp.walk() for c in n.cells("pinmux"))
    check(muxed == [0x6d00], "front sensor pin group = reset GPIO109 only (%s)" % [hex(c) for c in muxed])
else:
    other = by_ph.get(seninf_p2.cells("remote-endpoint")[0])
    print("  seninf port@2 is fed by %s" % device(other).path())

if "af" in what or "af-id" in what:
    vcm = by_path.get("/soc/i2c@11009000/actuator@c")
    check(vcm is not None and vcm.props.get("compatible") == '"dongwoon,dw9800k"' and vcm.cells("reg") == [0x0c],
          "actuator@c on i2c2: dongwoon,dw9800k at 0x0c")
    vdd = by_ph.get(vcm.cells("vdd-supply")[0])
    vio = by_ph.get(vcm.cells("vio-supply")[0])
    check(vdd.name == "ldo_vldo28" and vdd.cells("regulator-min-microvolt") == [2800000]
          and vdd.cells("regulator-max-microvolt") == [2800000], "vdd = vldo28 fixed at 2.8 V")
    check(vio.name == "ldo_vcamio", "vio = vcamio")
    check(vcm.cells("dongwoon,sac-mode") == [1] and vcm.cells("dongwoon,vcm-prescale") == [0x60],
          "sac-mode 1 (register 0x06 = 0x40), prescale 0x60 (register 0x07)")
    main = by_path[sensors["main"]]
    lf = main.cells("lens-focus")
    if "af" in what:
        check(lf and by_ph.get(lf[0]) is vcm, "main sensor lens-focus -> actuator@c")
    else:
        check(not lf, "main sensor has no lens-focus (probe-only stage)")

print("%s: %s" % (sys.argv[1].split("/")[-1], "ALL PASSED" if not fails else "%d FAILED" % fails))
sys.exit(1 if fails else 0)
