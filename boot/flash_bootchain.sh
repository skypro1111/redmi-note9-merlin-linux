#!/bin/bash
# WRITES TO THE PHONE. Replaces the stock bootloader stage (lk) with U-Boot and
# the stock ARM Trusted Firmware (tee1) with the mt6768-mainline TF-A.
# After this Android does NOT boot until rescue/restore_stock_*.sh is run.
# Nothing else is touched: boot, super, userdata, NV partitions stay as they are.
#
# Runs from the booted, rooted Android over adb; checks every write by reading
# it back. Usage: ./flash_bootchain.sh --yes-flash
set -e
[ "$1" = "--yes-flash" ] || { echo "This writes lk and tee1 on the phone. Re-run with --yes-flash."; exit 1; }
HERE="$(cd "$(dirname "$0")" && pwd)"
export ANDROID_SERIAL=${ANDROID_SERIAL:-000000000000}
BK="$HERE/../device_backups/redmi/mainline_prep_20261211/partitions"

adb get-state > /dev/null
[ "$(adb shell su -c id -u | tr -d '\r')" = 0 ] || { echo "no root over adb"; exit 1; }
# the backup must still be what is on the phone
for p in lk tee1; do
	want=$(md5 -q "$BK/$p.img")
	have=$(adb shell "su -c 'md5sum /dev/block/by-name/$p'" | cut -d' ' -f1)
	[ "$want" = "$have" ] || { echo "$p on the phone differs from the backup ($have vs $want): stop"; exit 1; }
done
flash() { # partition image
	local size md5 back
	size=$(stat -f %z "$2"); md5=$(md5 -q "$2")
	adb push "$2" /data/local/tmp/flash.img > /dev/null
	# Android marks the bootloader partitions read-only (a block-layer flag, not eMMC write protect)
	adb shell "su -c 'blockdev --setrw \$(readlink /dev/block/by-name/$1) && dd if=/data/local/tmp/flash.img of=/dev/block/by-name/$1 bs=4096 conv=fsync && sync'" \
		|| { echo "$1: dd failed"; rollback; }
	# read back from the eMMC, not from the page cache
	adb shell "su -c 'echo 3 > /proc/sys/vm/drop_caches'"
	back=$(adb shell "su -c 'head -c $size /dev/block/by-name/$1 | md5sum'" | cut -d' ' -f1)
	adb shell "su -c 'rm -f /data/local/tmp/flash.img'"
	[ "$md5" = "$back" ] || { echo "$1: readback mismatch ($back vs $md5)"; rollback; }
	echo "$1: written and verified ($size bytes)"
}
rollback() {
	echo "Putting stock lk and tee1 back. DO NOT reboot the phone until this says both match."
	"$HERE/rescue/restore_stock_adb.sh"
	exit 1
}
flash tee1 "$HERE/out/atfsign.img"
flash lk "$HERE/out/uboot.img"
echo "Both written. Reboot the phone: U-Boot comes up and waits in fastboot mode; then run ./boot_ram.sh"
