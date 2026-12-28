#!/bin/sh
# Rear main camera S5KGM1: I2C-only check. Needs the device tree with the
# i2c2 / camera@10 nodes, v4l2-cci.ko loaded, s5kgm1.ko in the directory of
# this script (or already loaded). No CSI, seninf or CAMSV involved.
#
# PASS: "PASS: driver bound, chip ID 0x08d1 read at probe" and, in step 3,
#       "0x08 0xd1" from the second, independent read.
# FAIL: the line says which step failed; the kernel lines are printed.
#       The driver reads the ID up to three times and logs each attempt.
#       "chip ID mismatch: read 0x487b" would mean the ultrawide S5K4H7
#       answers at this address. Any other value, usually followed by
#       "chip ID read 2 failed: -110", means no powered sensor at 0x10 (this
#       controller reports no NACK: an absent chip reads as invented bytes and
#       the next transfer times out once). -110 on the very first read means
#       the bus itself does not work: check that i2c2 has its base on
#       channel 1 (0x11009100) and its pins.
#       Do not poke address 0x10 with i2cget/i2ctransfer before loading the
#       module: a transfer to the unpowered sensor makes the next one time out.
cd "$(dirname "$0")" || exit 1
DEV=/sys/bus/i2c/devices/2-0010
[ -d /sys/firmware/devicetree/base/soc/i2c@11009000/camera@10 ] || { echo "FAIL: device tree has no camera@10 on i2c2"; exit 2; }
[ -e $DEV ] || { echo "FAIL: $DEV missing: i2c2 controller not probed (status, pins, reg)"; exit 2; }
# 1. load
if [ ! -e /sys/module/s5kgm1 ]; then
	[ -e /sys/module/v4l2_cci ] || insmod v4l2-cci.ko || { echo "FAIL: insmod v4l2-cci"; exit 1; }
	insmod s5kgm1.ko ${INIT_MODE:+init_mode=$INIT_MODE} || { echo "FAIL: insmod s5kgm1"; exit 1; }
	sleep 1
fi
# 2. probe result
dmesg | grep -E "s5kgm1|2-0010" | tail -8
drv=$(basename "$(readlink $DEV/driver 2>/dev/null)" 2>/dev/null)
if [ "$drv" = s5kgm1 ] && dmesg | grep -q "s5kgm1 2-0010: chip ID 0x08d1"; then
	echo "PASS: driver bound, chip ID 0x08d1 read at probe"
else
	echo "FAIL: driver not bound (driver='$drv')"; exit 1
fi
# 3. second read from user space with the sensor held powered
#    (expected: 0x08 0xd1; register 0x0005 = frame counter, 0xff while idle)
if command -v i2ctransfer >/dev/null; then
	echo on > $DEV/power/control; sleep 0.2
	echo "chip ID (0x0000): $(i2ctransfer -f -y 2 w2@0x10 0x00 0x00 r2 2>&1)"
	echo "frame counter (0x0005): $(i2ctransfer -f -y 2 w2@0x10 0x00 0x05 r1 2>&1)"
	echo auto > $DEV/power/control
fi
# 4. powered down again? (runtime PM, 1 s autosuspend)
sleep 2
echo "runtime status: $(cat $DEV/power/runtime_status)   (expected: suspended)"
grep -E "cam_main_dvdd|cam_avdd|vcamio" /sys/kernel/debug/regulator/regulator_summary 2>/dev/null | awk '{print "  regulator", $1, "use", $2, "open", $3}' | head -6
