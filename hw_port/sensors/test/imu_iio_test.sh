#!/bin/sh
# Motion sensor through the kernel driver. Needs a device tree with out/merlin-imu-icm40607.dtbo
# applied (out/hw-sensors-icm40607.dtb, RAM boot). Run on the phone as root, phone lying still.
#
#   imu_iio_test.sh [dir with the three .ko] [check|explain]
#
#   QUIRKS=0x1f (default)              the ICM-40607 entry as delivered
#   QUIRKS=0                           the driver behaves exactly as unmodified mainline: this is
#                                      the state that showed the gyroscope fault. With "explain"
#                                      it finds which setting causes it.
#   QUIRKS=0x01 .. 0x10                one stock-like setting at a time (bits: 0 temperature sensor
#                                      always on, 1 no INTF_CONFIG1 write, 2 stock gyro filter,
#                                      3 stock start-up waits, 4 no TMST_CONFIG write)
# If the modules are loaded with another QUIRKS value they are unloaded and loaded again.
#
# Pass: dmesg shows "ICM-40607, quirks 0x1f", no "invalid whoami", no "reset error"; IIO devices
# icm40607-accel and icm40607-gyro; last line "RESULT: PASS (accel clean, gyro clean)".
# Fail: "inv-icm42600-spi spi1.0: invalid whoami 0x00 ..." (nothing on the bus), or RESULT: FAIL
# with the kind of fault (start-up / persistent / constant).
KO="${1:-.}"
MODE="${2:-check}"
QUIRKS="${QUIRKS:-0x1f}"
HERE="$(cd "$(dirname "$0")" && pwd)"
TOOL="$HERE/../tools/imu_iio.py"; [ -f "$TOOL" ] || TOOL="$HERE/imu_iio.py"
P=/sys/module/inv_icm42600/parameters/icm40607_quirks
echo "imu@0 compatible: $(tr '\0' ' ' < /sys/bus/spi/devices/spi1.0/of_node/compatible)"
if [ -d /sys/module/inv_icm42600 ] && [ "$(cat $P 2>/dev/null)" != "$(printf '%d' "$QUIRKS")" ]; then
	echo "reloading the modules for icm40607_quirks=$QUIRKS (was $(cat $P 2>/dev/null))"
	rmmod inv_icm42600_spi && rmmod inv_icm42600 || { echo "RESULT: cannot run: rmmod failed"; exit 2; }
fi
for m in inv_sensors_timestamp inv-icm42600 inv-icm42600-spi; do
	n=$(echo $m | tr - _)
	arg=""; [ $m = inv-icm42600 ] && arg="icm40607_quirks=$QUIRKS"
	[ -d /sys/module/$n ] || insmod "$KO/$m.ko" $arg || { echo "RESULT: cannot run: insmod $m failed"; exit 2; }
done
sleep 1
dmesg | grep -i -E "icm4|inv-icm|spi1\.0" | tail -6
echo "spi1.0 driver: $([ -L /sys/bus/spi/devices/spi1.0/driver ] && basename "$(readlink /sys/bus/spi/devices/spi1.0/driver)" || echo none), icm40607_quirks=$(cat $P 2>/dev/null) (31 = all, 0 = as mainline)"
python3 "$TOOL" "$MODE"
