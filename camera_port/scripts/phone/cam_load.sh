#!/bin/sh
# Run on the phone after a RAM boot with the camera device tree.
# Loads the camera modules from the directory of this script, in order.
# No transfer is sent to an address without a chip before the sensors bind:
# on this bus the transfer after a NACK times out once.
cd "$(dirname "$0")" || exit 1
for m in v4l2-cci ov13b10_merlin ov2680 phy-mtk-mipi-csi-mt6768 mtk-seninf mtk-camsv; do
	insmod $m.ko || { echo "insmod $m FAILED"; exit 1; }
	sleep 0.7
done
sleep 1
for d in 4-0036 4-0010; do
	echo "$d: $(basename "$(readlink /sys/bus/i2c/devices/$d/driver 2>/dev/null)" 2>/dev/null)"
done
media-ctl -d /dev/media0 -p | grep -E "^- entity" | cut -c1-70
