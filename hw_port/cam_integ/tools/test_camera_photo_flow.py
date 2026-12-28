#!/usr/bin/env python3
"""Offline test of the control flow of camera-photo against a simulated phone.

media-ctl and v4l2-ctl are replaced by a model: a sensor whose frame brightness follows
exposure x gain (with the limits and units of the real drivers, an exposure above the control's
limit is clamped as the kernel does), a video node that delivers 8-bit or packed 10-bit lines,
a lens whose blur grows with the distance from one focus position and which only holds its
position while its device node is open, and a torch file that adds light. Checked: the
automatic exposure search ends near the target for dim, normal and bright scenes on every
camera, the mux is switched in the right order, the torch is on during every frame and off
afterwards, the focus sweep finds the sharp position and fails when the lens does not move.

usage: python3 test_camera_photo_flow.py [path of camera-photo]     exit code 0 = all passed
"""
import importlib.machinery
import importlib.util
import io
import os
import sys
import tempfile
from contextlib import redirect_stdout

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "camera-photo")
loader = importlib.machinery.SourceFileLoader("camera_photo", TOOL)
spec = importlib.util.spec_from_loader("camera_photo", loader)
cp = importlib.util.module_from_spec(spec)
loader.exec_module(cp)

tmp = tempfile.mkdtemp(prefix="camera-photo-test.")
cp.TMP = os.path.join(tmp, "frame.raw")
cp.TORCH = os.path.join(tmp, "torch")
cp.SETTLE = 0
fails = 0


def check(ok, text):
    global fails
    print("%s  %s" % ("PASS" if ok else "FAIL", text))
    if not ok:
        fails += 1


class Phone:
    """the parts of the phone the tool talks to"""

    def __init__(self, cam, light, has_mux=True, lens_moves=True, sharp_at=400):
        self.c = cp.CAMS[cam]
        self.light = light              # scene brightness: 10-bit counts per exposure line at gain 1
        self.has_mux = has_mux
        self.lens_moves = lens_moves
        self.sharp_at = sharp_at
        self.ctrl = dict(vertical_blanking=self.c["vblank_def"], exposure=1000,
                         analogue_gain=self.c["gain_unit"], test_pattern=1, focus_absolute=0)
        self.fourcc = None
        self.cmds = []
        self.frames = []                # (exposure, gain, vblank, torch, focus) of every frame
        self.lens_path = os.path.join(tmp, "lens")
        open(self.lens_path, "w").close()
        open(cp.TORCH, "w").write("0")
        self.lens_open = 0
        w, h = self.c["size"]
        rng = np.random.default_rng(7)
        # fine random texture (cells of 2x2 Bayer cells), mean 0.5
        cells = rng.random((h // 4 + 1, w // 4 + 1)).astype(np.float32)
        self.tex = np.kron(cells, np.ones((4, 4), dtype=np.float32))[:h, :w]

    def find(self, name):
        if name == cp.MUX:
            return "/dev/fake-mux" if self.has_mux else None
        if name == self.c.get("lens"):
            return self.lens_path
        return "/dev/fake/" + name.replace(" ", "_")

    def run(self, *cmd, timeout=60):
        self.cmds.append(" ".join(cmd))
        if cmd[0] == "media-ctl":
            return ""
        assert cmd[0] == "v4l2-ctl", cmd
        if "-c" in cmd:
            for kv in cmd[cmd.index("-c") + 1].split(","):
                k, v = kv.split("=")
                v = int(v)
                if k == "exposure":     # the control framework clamps to the current range
                    top = self.c["size"][1] + self.ctrl["vertical_blanking"] - self.c["exp_margin"]
                    v = min(max(v, self.c["exp_min"]), top)
                if k == "focus_absolute" and not self.lens_open:
                    continue            # dw9719: no write while nobody holds the node open
                self.ctrl[k] = v
            return ""
        if any(a.startswith("--set-fmt-video") for a in cmd):
            self.fourcc = cmd[-1].split("pixelformat=")[1]
            return ""
        if "--get-fmt-video" in cmd:
            w = self.c["size"][0]
            return "\tBytes per Line    : %d\n" % ((w * self.bits() // 8 + 7) // 8 * 8)
        if any(a.startswith("--stream-mmap") for a in cmd):
            self.frame([a for a in cmd if a.startswith("--stream-to=")][0][12:])
            return ""
        raise AssertionError("unexpected command %r" % (cmd,))

    def bits(self):
        return 8 if self.fourcc == self.c["fcc"][8] else 10

    def frame(self, path):
        c = self.c
        w, h = c["size"]
        torch = open(cp.TORCH).read().strip() == "1"
        e, g, vb = self.ctrl["exposure"], self.ctrl["analogue_gain"], self.ctrl["vertical_blanking"]
        self.frames.append((e, g, vb, torch, self.ctrl["focus_absolute"]))
        tex = self.tex
        if "lens" in c:
            pos = self.ctrl["focus_absolute"] if self.lens_moves else 0
            n = 1 + 2 * (abs(pos - self.sharp_at) // 64)      # box blur width in pixels
            if n > 1:
                k = np.ones(n, dtype=np.float32) / n
                tex = np.apply_along_axis(lambda r: np.convolve(r, k, "same"), 1, tex[h // 4:3 * h // 4])
                full = np.full((h, w), 0.5, dtype=np.float32)
                full[h // 4:3 * h // 4] = tex
                tex = full
        level = self.light * (3.0 if torch else 1.0) * e * g / c["gain_unit"]
        px = np.clip(np.rint(tex * 2 * level + c["black"]), 0, 1023).astype(np.uint16)
        bpl = (w * self.bits() // 8 + 7) // 8 * 8
        buf = np.zeros((h, bpl), dtype=np.uint8)
        if self.bits() == 8:
            buf[:, :w] = np.minimum((px + 2) >> 2, 255)
        else:
            n5 = (w + 3) // 4
            p = np.zeros((h, n5 * 4), dtype=np.uint64)
            p[:, :w] = px
            p = p.reshape(h, n5, 4)
            word = p[:, :, 0] | (p[:, :, 1] << 10) | (p[:, :, 2] << 20) | (p[:, :, 3] << 30)
            for k in range(5):
                buf[:, k:n5 * 5:5] = (word >> (8 * k)) & 0xff
        buf.tofile(path)


class FakeDone:
    returncode = 0
    stdout = stderr = ""


def shoot(phone, cam, *args):
    """run the tool's main() against the model; returns (exit code, printed text, picture or None)"""
    out = os.path.join(tmp, "out.jpg")
    if os.path.exists(out):
        os.unlink(out)
    real_open, real_close = os.open, os.close

    def fake_open(path, flags, *a):
        if path == phone.lens_path:
            phone.lens_open += 1
        return real_open(path, flags, *a)

    def fake_close(fd):
        if phone.lens_open:
            phone.lens_open -= 1
            phone.ctrl["focus_absolute"] = 0      # the driver parks the lens on suspend
        return real_close(fd)

    cp.run, cp.find = phone.run, phone.find
    cp.os.open, cp.os.close = fake_open, fake_close
    cp.subprocess.run = lambda cmd, **kw: (phone.cmds.append(" ".join(cmd)), FakeDone())[1]
    sys.argv = ["camera-photo", cam, out] + list(args)
    text = io.StringIO()
    try:
        with redirect_stdout(text):
            cp.main()
        rc = 0
    except SystemExit as e:
        rc = e.code if isinstance(e.code, int) else (0 if e.code is None else 1)
        if not isinstance(e.code, int) and e.code is not None:
            text.write(str(e.code) + "\n")
    finally:
        cp.os.open, cp.os.close = real_open, real_close
    return rc, text.getvalue(), (Image.open(out) if os.path.exists(out) else None)


print("camera-photo under test: %s" % TOOL)

# 1. exposure search on every camera: dim (needs the longest frame and full gain), normal, bright
for cam in ("front", "depth", "main", "macro", "uw"):
    c = cp.CAMS[cam]
    h = c["size"][1]
    full = (h + c["vblank_def"] - c["exp_margin"])           # longest exposure at 30 fps
    for label, light in (("normal", 200.0 / full / 4), ("bright", 200.0 / 40), ("dim", 200.0 / full / 40)):
        ph = Phone(cam, light)
        rc, text, img = shoot(ph, cam)
        last = [l for l in text.splitlines() if l.startswith(os.path.join(tmp, "out.jpg"))]
        mean = float(last[0].split("green mean ")[1].split(" ")[0]) if last else -1
        e, g, vb, _, _ = ph.frames[-1]
        ok = rc == 0 and img is not None and img.size == (c["size"][0] // 2, h // 2) and 40 <= mean <= 62.5
        ok = ok and len(ph.frames) <= 8 and e <= h + vb - c["exp_margin"] and g <= c["gain_max"]
        check(ok, "%-5s %-6s scene: %d frames, exposure %d lines, gain %.1fx, vblank %d -> green mean %.1f "
              "(target 50), picture %s" % (cam, label, len(ph.frames), e, g / c["gain_unit"], vb, mean,
                                           img.size if img else None))
        check(ph.cmds[-1].endswith("vertical_blanking=%d" % c["vblank_def"]),
              "%-5s %-6s scene: vertical blanking set back to %d at the end" % (cam, label, c["vblank_def"]))
    want = c["fcc"][c["bits"]]
    check(ph.fourcc == want, "%-5s default pixel format %s (%d bit)" % (cam, want, c["bits"]))

# 2. a scene too dark for the longest frame: the tool says so and still writes a picture
ph = Phone("main", 1e-7)
rc, text, img = shoot(ph, "main")
check(rc == 0 and "darker than the longest allowed exposure" in text and img is not None,
      "main, black scene: stops at the limit (%d frames) with a message" % len(ph.frames))

# 3. mux: the other sensor's link goes off before this one's goes on, then the mux pad format
for cam, other in (("uw", "front"), ("front", "uw")):
    c, o = cp.CAMS[cam], cp.CAMS[other]
    ph = Phone(cam, 0.02)
    shoot(ph, cam, "--exposure", "1000", "--gain", str(c["gain_unit"]))
    links = [x for x in ph.cmds if " -l " in x]
    fmts = [x for x in ph.cmds if " -V " in x]
    off = 'media-ctl -d /dev/media0 -l "%s":0 -> "csi2-mux":%d [0]' % (o["sensor"], o["mux_pad"])
    on = 'media-ctl -d /dev/media0 -l "%s":0 -> "csi2-mux":%d [1]' % (c["sensor"], c["mux_pad"])
    w, h = c["size"]
    f = "[fmt:%s/%dx%d]" % (c["code"], w, h)
    want = ['"%s":0 %s' % (c["sensor"], f), '"csi2-mux":%d %s' % (c["mux_pad"], f),
            '"1a040000.csi":2 %s' % f, '"1a051000.camsv":0 %s' % f]
    check(links == [off, on], "%s with the mux: links set: %s" % (cam, [l.split(" -l ")[1] for l in links]))
    check([x.split(" -V ")[1] for x in fmts] == want, "%s with the mux: formats set on sensor, mux pad %d, "
          "seninf pad 2, CAMSV in this order" % (cam, c["mux_pad"]))
    ph = Phone(cam, 0.02, has_mux=False)
    shoot(ph, cam, "--exposure", "1000", "--gain", str(c["gain_unit"]))
    check(not [x for x in ph.cmds if " -l " in x or "csi2-mux" in x],
          "%s in a tree without the mux: no link or mux command" % cam)
ph = Phone("main", 0.02)
shoot(ph, "main", "--exposure", "1000", "--gain", "32")
check(not [x for x in ph.cmds if "csi2-mux" in x], "main: the mux is not touched")

# 4. torch: on for every frame, off afterwards; frames are brighter with it
ph = Phone("main", 0.004)
rc, text, img = shoot(ph, "main", "--flash")
check(rc == 0 and all(f[3] for f in ph.frames) and open(cp.TORCH).read() == "0",
      "main --flash: torch on during all %d frames, off at the end" % len(ph.frames))
ph0 = Phone("main", 0.004)
shoot(ph0, "main", "--exposure", "1500", "--gain", "64")
m0 = float(shoot(ph0, "main", "--exposure", "1500", "--gain", "64")[1].split("green mean ")[1].split(" ")[0])
m1 = float(shoot(ph0, "main", "--exposure", "1500", "--gain", "64", "--flash")[1].split("green mean ")[1].split(" ")[0])
check(m1 > 2 * m0, "main at a fixed exposure: green mean %.1f without, %.1f with the torch" % (m0, m1))

# 5. focus: fixed position held during the frame, sweep finds the sharp position, a dead lens fails
ph = Phone("main", 0.004)
rc, text, img = shoot(ph, "main", "--focus", "300", "--exposure", "1500", "--gain", "64")
check(rc == 0 and ph.frames[-1][4] == 300 and ph.ctrl["focus_absolute"] == 0 and ph.lens_open == 0,
      "main --focus 300: lens at 300 during the frame, node closed (lens parked) afterwards")
ph = Phone("main", 0.004, sharp_at=400)
rc, text, img = shoot(ph, "main", "--focus-sweep", "0:1023:128")
line = [l for l in text.splitlines() if l.startswith("focus sweep")]
check(rc == 0 and line and "sharpest at 384" in line[0] and line[0].endswith("PASS"),
      "main --focus-sweep 0:1023:128, lens sharp at 400: %s" % (line[0] if line else text[-200:]))
sweep = ph.frames[-8:]
check(len({(f[0], f[1], f[2]) for f in sweep}) == 1, "focus sweep: all positions at one exposure and gain")
ph = Phone("main", 0.004, lens_moves=False)
rc, text, img = shoot(ph, "main", "--focus-sweep", "0:1023:128")
line = [l for l in text.splitlines() if l.startswith("focus sweep")]
check(rc == 4 and line and "FAIL" in line[0], "lens that does not move: exit code %d, %s" % (rc, line[0] if line else ""))
rc, text, img = shoot(Phone("uw", 0.02), "uw", "--focus", "100")
check(rc != 0 and "no focus coil" in text, "uw --focus: refused (%s)" % text.strip()[-40:])

# 6. --raw
ph = Phone("macro", 0.02)
raw = os.path.join(tmp, "m.raw")
shoot(ph, "macro", "--exposure", "500", "--gain", "64", "--raw", raw)
check(os.path.getsize(raw) == 1600 * 1200 * 2, "macro --raw at 10 bit: %d bytes = 1600x1200 16-bit" % os.path.getsize(raw))
shoot(ph, "macro", "--exposure", "500", "--gain", "64", "--raw", raw, "--bits", "8")
check(os.path.getsize(raw) == 1600 * 1200, "macro --raw --bits 8: %d bytes = 1600x1200 8-bit" % os.path.getsize(raw))

for f in os.listdir(tmp):
    os.unlink(os.path.join(tmp, f))
os.rmdir(tmp)
print("%s" % ("ALL PASSED" if not fails else "%d FAILED" % fails))
sys.exit(1 if fails else 0)
