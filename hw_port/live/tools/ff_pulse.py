#!/usr/bin/env python3
# One short pulse on a force-feedback (vibration) input device, then stop and remove the
# effect. usage: ff_pulse.py /dev/input/eventN [milliseconds] [magnitude 0..65535]
import sys, os, fcntl, struct, time
dev = sys.argv[1]
ms = int(sys.argv[2]) if len(sys.argv) > 2 else 300
mag = int(sys.argv[3]) if len(sys.argv) > 3 else 0x8000
EV_FF, FF_RUMBLE = 0x15, 0x50
EVIOCSFF, EVIOCRMFF = 0x40304580, 0x40044581      # struct ff_effect is 48 bytes on arm64
fd = os.open(dev, os.O_RDWR)
# type, id(-1 = new), direction, trigger(button, interval), replay(length, delay), pad, rumble(strong, weak)
eff = bytearray(struct.pack("HhHHHHHxxHH", FF_RUMBLE, -1, 0, 0, 0, ms, 0, mag, mag).ljust(48, b"\0"))
fcntl.ioctl(fd, EVIOCSFF, eff, True)
eid = struct.unpack_from("h", eff, 2)[0]
ev = lambda val: os.write(fd, struct.pack("qqHHi", 0, 0, EV_FF, eid, val))
try:
    ev(1); time.sleep(ms / 1000.0)
finally:
    ev(0); fcntl.ioctl(fd, EVIOCRMFF, eid); os.close(fd)
print("pulse of %d ms, magnitude %d, effect id %d: played and removed" % (ms, mag, eid))
