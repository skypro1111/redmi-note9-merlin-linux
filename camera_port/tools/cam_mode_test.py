#!/usr/bin/python3
"""Mode switch, frame rate and picture check of one camera, through camera-photo's setup().

usage: cam_mode_test.py CAM MODES [--frames N] [--pattern P] [--save DIR] [--exposure E --gain G]
  CAM     front | depth | main | uw   (never macro)
  MODES   comma separated list of full | preview, run in this order on one open camera,
          e.g. full,preview,full,preview
  --pattern P   test pattern menu index for every run (0 = real picture, default 0)
  --save DIR    developed JPEG (camera-photo's develop()) of the last frame of every run

For every run it prints:
  switch: STREAMOFF of the previous run (buffers freed) -> setup() -> buffers + STREAMON
          -> first complete frame, in ms, split into its parts
  fps:    from the driver timestamps of N frames (sequence gaps = dropped frames)
  bands:  mean R/G/B (0..1023 above black) of 8 vertical bands of the middle rows (colour bars)
  green mean and sharpness (camera-photo's measure()/sharpness()) of the last frame
Run as root on the phone, with nothing else using the camera. CAMERA_PHOTO=path selects another
copy of camera-photo.
"""
import argparse
import ctypes
import errno
import fcntl
import mmap
import os
import select
import subprocess
import sys
import time
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec, spec_from_loader

import numpy as np

loader = SourceFileLoader("camera_photo",
                          os.environ.get("CAMERA_PHOTO", "/usr/local/bin/camera-photo"))
spec = spec_from_loader("camera_photo", loader)
cp = module_from_spec(spec)
loader.exec_module(cp)

u8, u32, s32 = ctypes.c_uint8, ctypes.c_uint32, ctypes.c_int32


class Timeval(ctypes.Structure):
    _fields_ = [("sec", ctypes.c_long), ("usec", ctypes.c_long)]


class Timecode(ctypes.Structure):
    _fields_ = [("type", u32), ("flags", u32), ("frames", u8), ("seconds", u8),
                ("minutes", u8), ("hours", u8), ("userbits", u8 * 4)]


class PlaneM(ctypes.Union):
    _fields_ = [("mem_offset", u32), ("userptr", ctypes.c_ulong), ("fd", s32)]


class Plane(ctypes.Structure):
    _fields_ = [("bytesused", u32), ("length", u32), ("m", PlaneM), ("data_offset", u32),
                ("reserved", u32 * 11)]


class BufM(ctypes.Union):
    _fields_ = [("offset", u32), ("userptr", ctypes.c_ulong), ("planes", ctypes.POINTER(Plane)),
                ("fd", s32)]


class Buffer(ctypes.Structure):
    _fields_ = [("index", u32), ("type", u32), ("bytesused", u32), ("flags", u32), ("field", u32),
                ("timestamp", Timeval), ("timecode", Timecode), ("sequence", u32), ("memory", u32),
                ("m", BufM), ("length", u32), ("reserved2", u32), ("request_fd", s32)]


class ReqBufs(ctypes.Structure):
    _fields_ = [("count", u32), ("type", u32), ("memory", u32), ("capabilities", u32),
                ("flags", u8), ("reserved", u8 * 3)]


def _ioc(d, nr, size):
    return (d << 30) | (size << 16) | (ord("V") << 8) | nr


VIDIOC_REQBUFS = _ioc(3, 8, ctypes.sizeof(ReqBufs))
VIDIOC_QUERYBUF = _ioc(3, 9, ctypes.sizeof(Buffer))
VIDIOC_QBUF = _ioc(3, 15, ctypes.sizeof(Buffer))
VIDIOC_DQBUF = _ioc(3, 17, ctypes.sizeof(Buffer))
VIDIOC_STREAMON = _ioc(1, 18, 4)
VIDIOC_STREAMOFF = _ioc(1, 19, 4)
MPLANE, MMAP, FLAG_ERROR, NBUF = 9, 1, 0x40, 4


class Stream:
    def __init__(self, path, h, bpl):
        self.fd = os.open(path, os.O_RDWR | os.O_NONBLOCK)
        self.h, self.bpl, self.maps = h, bpl, []
        self.planes = (Plane * 1)()
        self.b = Buffer()
        rb = ReqBufs(count=NBUF, type=MPLANE, memory=MMAP)
        fcntl.ioctl(self.fd, VIDIOC_REQBUFS, rb)
        for i in range(rb.count):
            b = self.buf(i)
            fcntl.ioctl(self.fd, VIDIOC_QUERYBUF, b)
            p = self.planes[0]
            self.maps.append(mmap.mmap(self.fd, p.length, mmap.MAP_SHARED, mmap.PROT_READ,
                                       offset=p.m.mem_offset))
            fcntl.ioctl(self.fd, VIDIOC_QBUF, self.buf(i))
        self.t_bufs = time.monotonic()
        fcntl.ioctl(self.fd, VIDIOC_STREAMON, ctypes.c_int(MPLANE))
        self.poll = select.poll()
        self.poll.register(self.fd, select.POLLIN)

    def buf(self, i=0):
        b = self.b
        ctypes.memset(ctypes.addressof(b), 0, ctypes.sizeof(b))
        ctypes.memset(ctypes.addressof(self.planes), 0, ctypes.sizeof(self.planes))
        b.index, b.type, b.memory, b.length = i, MPLANE, MMAP, 1
        b.m.planes = ctypes.cast(self.planes, ctypes.POINTER(Plane))
        return b

    def get(self, timeout=2.0):
        """next frame: (index, sequence, timestamp s, complete) or None on timeout"""
        end = time.monotonic() + timeout
        while True:
            left = end - time.monotonic()
            if left <= 0 or not self.poll.poll(int(left * 1000)):
                return None
            b = self.buf()
            try:
                fcntl.ioctl(self.fd, VIDIOC_DQBUF, b)
            except OSError as e:
                if e.errno == errno.EAGAIN:
                    continue
                raise
            ok = not (b.flags & FLAG_ERROR) and self.planes[0].bytesused >= self.h * self.bpl
            return b.index, b.sequence, b.timestamp.sec + b.timestamp.usec / 1e6, ok

    def copy(self, i):
        return np.frombuffer(self.maps[i], dtype=np.uint8,
                             count=self.h * self.bpl).reshape(self.h, self.bpl).copy()

    def put(self, i):
        fcntl.ioctl(self.fd, VIDIOC_QBUF, self.buf(i))

    def close(self):
        try:
            fcntl.ioctl(self.fd, VIDIOC_STREAMOFF, ctypes.c_int(MPLANE))
        except OSError:
            pass
        for m in self.maps:
            m.close()
        fcntl.ioctl(self.fd, VIDIOC_REQBUFS, ReqBufs(count=0, type=MPLANE, memory=MMAP))
        os.close(self.fd)


def bands(m, px):
    r, g, b = cp.planes(m, px)
    h, w = g.shape
    rows = slice(h // 2 - 8, h // 2 + 8)
    out = []
    for k in range(8):
        cols = slice(k * w // 8 + w // 32, (k + 1) * w // 8 - w // 32)
        out.append("%d/%d/%d" % (r[rows, cols].mean(), g[rows, cols].mean(), b[rows, cols].mean()))
    return " ".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cam", choices=["front", "depth", "main", "uw"])
    ap.add_argument("modes")
    ap.add_argument("--frames", type=int, default=60)
    ap.add_argument("--pattern", type=int, default=0)
    ap.add_argument("--save")
    ap.add_argument("--exposure", type=int)
    ap.add_argument("--gain", type=int)
    a = ap.parse_args()
    c = cp.CAMS[a.cam]
    s = None
    for n, name in enumerate(a.modes.split(",")):
        mode = None if name == "full" else name
        m = cp.mode_cfg(c, mode)
        bits = m["bits"]
        t0 = time.monotonic()
        if s:
            s.close()
            s = None
        t1 = time.monotonic()
        sd, vid, bpl = cp.setup(c, bits, mode)
        ctl = ["test_pattern=%d" % a.pattern]
        if a.exposure:
            ctl.append("exposure=%d" % a.exposure)
        if a.gain:
            ctl.append("analogue_gain=%d" % a.gain)
        if a.pattern or a.exposure or a.gain:
            subprocess.run(["v4l2-ctl", "-d", sd, "-c", ",".join(ctl)], check=True)
        t2 = time.monotonic()
        w, h = m["size"]
        s = Stream(vid, h, bpl)
        t3 = time.monotonic()
        first = None
        while first is None:
            f = s.get()
            if f is None:
                sys.exit("run %d %s: no frame within 2 s" % (n, name))
            if f[3]:
                first = f
            else:
                s.put(f[0])
        t4 = time.monotonic()
        s.put(first[0])
        seqs, stamps, bad, last = [], [], 0, None
        for _ in range(a.frames):
            f = s.get()
            if f is None:
                sys.exit("run %d %s: stream stopped" % (n, name))
            if not f[3]:
                bad += 1
            seqs.append(f[1])
            stamps.append(f[2])
            if last is not None:
                s.put(last)
            last = f[0]
        buf = s.copy(last)
        s.put(last)
        fps = (len(seqs) - 1) / (stamps[-1] - stamps[0])
        drops = (seqs[-1] - seqs[0]) - (len(seqs) - 1)
        px = cp.unpack(m, buf, bits)
        print("run %d %s %dx%d bits %d bpl %d" % (n, name, w, h, bits, bpl))
        print("  switch %.0f ms = stop %.0f + setup %.0f + buffers/streamon %.0f + first frame %.0f"
              " (first seq %d)" % ((t4 - t0) * 1e3, (t1 - t0) * 1e3, (t2 - t1) * 1e3,
                                   (t3 - t2) * 1e3, (t4 - t3) * 1e3, first[1]))
        print("  fps %.2f over %d frames (sensor seq %d..%d, %d dropped by the reader, %d bad)"
              % (fps, len(seqs), seqs[0], seqs[-1], drops, bad))
        print("  bands %s" % bands(m, px))
        print("  green mean %.1f, sharpness %.5f" % (cp.measure(m, px)[0], cp.sharpness(m, px)))
        if a.save:
            from PIL import Image
            rgb = cp.develop(m, px)[0]
            path = os.path.join(a.save, "%s-%d-%s.jpg" % (a.cam, n, name))
            Image.fromarray(rgb).save(path, quality=85)
            print("  saved %s" % path)
    if s:
        s.close()


if __name__ == "__main__":
    main()
