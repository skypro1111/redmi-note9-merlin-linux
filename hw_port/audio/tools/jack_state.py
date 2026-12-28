#!/usr/bin/env python3
# jack_state.py: state and events of the headset jack (input device of mt6358_accdet.ko).
# Run ON THE PHONE as root.
#   jack_state.py            print the switch states now and the driver's own status
#   jack_state.py watch [s]  print plug and key events for s seconds (default 30)
# Expected: nothing plugged "HEADPHONE=0 MICROPHONE=0"; headphones (3 pole) "HEADPHONE=1
# MICROPHONE=0"; headset (4 pole) "HEADPHONE=1 MICROPHONE=1"; watch shows one line per event,
# e.g. "SW_HEADPHONE_INSERT 1", "KEY_PLAYPAUSE 1", "KEY_PLAYPAUSE 0".
import fcntl, glob, os, select, struct, sys, time

NAME = "MT6358 Headset Jack"
EV_KEY, EV_SW = 1, 5
SW = {2: "SW_HEADPHONE_INSERT", 4: "SW_MICROPHONE_INSERT"}
KEY = {164: "KEY_PLAYPAUSE", 115: "KEY_VOLUMEUP", 114: "KEY_VOLUMEDOWN"}


def find():
    for n in glob.glob("/sys/class/input/event*/device/name"):
        if open(n).read().strip() == NAME:
            return "/dev/input/" + n.split("/")[4]
    sys.exit("no input device '%s': is mt6358_accdet.ko loaded?" % NAME)


dev = find()
fd = os.open(dev, os.O_RDONLY | os.O_NONBLOCK)
# EVIOCGSW(8): _IOC(_IOC_READ, 'E', 0x1b, 8)
buf = fcntl.ioctl(fd, (2 << 30) | (8 << 16) | (ord("E") << 8) | 0x1b, bytes(8))
sw = int.from_bytes(buf, "little")
print("%s: HEADPHONE=%d MICROPHONE=%d" % (dev, sw >> 2 & 1, sw >> 4 & 1))
st = "/sys/kernel/debug/mt6358-accdet/status"
if os.path.exists(st):
    print(" ".join(l.strip().replace(": ", "=") for l in open(st)))
if len(sys.argv) > 1 and sys.argv[1] == "watch":
    end = time.time() + (float(sys.argv[2]) if len(sys.argv) > 2 else 30)
    print("watching for %.0f s: plug, unplug, press the buttons" % (end - time.time()))
    while time.time() < end:
        if not select.select([fd], [], [], 0.5)[0]:
            continue
        data = os.read(fd, 24 * 64)
        for i in range(0, len(data) - 23, 24):
            _, _, typ, code, val = struct.unpack("qqHHi", data[i:i + 24])
            if typ == EV_SW:
                print("%s %d" % (SW.get(code, "SW_%d" % code), val), flush=True)
            elif typ == EV_KEY:
                print("%s %d" % (KEY.get(code, "KEY_%d" % code), val), flush=True)
