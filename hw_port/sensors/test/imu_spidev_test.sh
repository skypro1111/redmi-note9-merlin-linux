#!/bin/sh
# Identify the motion sensor on spi1.0 from user space and (second mode) prove it by gravity.
# Run on the phone as root, phone lying still. No module, no reboot.
#
#   imu_spidev_test.sh id        reads only on the SPI bus
#   imu_spidev_test.sh gravity   also writes three registers of the sensor (soft reset, power on,
#                                power off) and reads 100 samples
#   imu_spidev_test.sh replay    sets up the register state of the mainline driver and of the
#                                ICM-40607 driver variant in turn and measures the gyroscope in
#                                each (writes sensor registers; about 20 s). Pass: step 2 "WRONG"
#                                (fault reproduced) and step 4 "clean".
#
# What it changes and puts back: spi1.0 is unbound from its driver (bmi160_spi, which drives the
# wrong chip), bound to spidev through driver_override, and after the test bound back to the driver
# it had. KEEP=1 leaves it on spidev (/dev/spidev1.0) instead.
#
# Pass: last line "RESULT: PASS". Expected with an ICM chip:
#   PASS: ICM-42605, WHO_AM_I 0x42. Device tree: compatible "invensense,icm42605" ...
#   |a| = 9.8xx m/s2
#   PASS: the chip measures gravity; accelerometer and gyroscope deliver live data
# Fail: "FAIL: nothing answers on this chip select (all 00 or ff)" or |a| out of range.
MODE="${1:-id}"
DEV=spi1.0
SYS=/sys/bus/spi/devices/$DEV
HERE="$(cd "$(dirname "$0")" && pwd)"
TOOL="$HERE/../tools/imu_spidev.py"; [ -f "$TOOL" ] || TOOL="$HERE/imu_spidev.py"
[ -d "$SYS" ] || { echo "RESULT: cannot run: $SYS does not exist"; exit 2; }
[ -d /sys/bus/spi/drivers/spidev ] || { echo "RESULT: cannot run: no spidev driver (CONFIG_SPI_SPIDEV)"; exit 2; }
OLD=""; [ -L "$SYS/driver" ] && OLD="$(basename "$(readlink "$SYS/driver")")"
echo "spi1.0 driver before: ${OLD:-none}"
restore() {
	[ "${KEEP:-0}" = 1 ] && { echo "KEEP=1: spi1.0 stays on spidev"; return; }
	[ -L "$SYS/driver" ] && echo $DEV > "$SYS/driver/unbind"
	echo > "$SYS/driver_override"
	[ -n "$OLD" ] && [ "$OLD" != spidev ] && echo $DEV > "/sys/bus/spi/drivers/$OLD/bind" 2>/dev/null
	echo "spi1.0 driver after: $([ -L "$SYS/driver" ] && basename "$(readlink "$SYS/driver")" || echo none)"
}
trap restore EXIT
if [ "$OLD" != spidev ]; then
	[ -n "$OLD" ] && echo $DEV > "$SYS/driver/unbind"
	echo spidev > "$SYS/driver_override"
	echo $DEV > /sys/bus/spi/drivers/spidev/bind || { echo "RESULT: cannot run: spidev did not bind"; exit 2; }
fi
[ -c /dev/spidev1.0 ] || sleep 1
python3 "$TOOL" "$MODE" /dev/spidev1.0
RC=$?
case $RC in 0) echo "RESULT: PASS";; 1) echo "RESULT: FAIL";; *) echo "RESULT: cannot run";; esac
exit $RC
