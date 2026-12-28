#!/bin/bash
# Back to the stock boot chain from the running Debian system (over ssh on the USB link):
# writes boot, dtbo, tee1 and lk from the backup with dd and checks each by checksum. lk goes
# last: until it is written the phone still starts U-Boot. After the reboot the phone is a stock
# Android bootloader again; Android itself needs "format data" in recovery, because userdata
# holds Debian.          ./restore_stock_from_linux.sh --yes
set -e
[ "$1" = --yes ] || { echo "this replaces the mainline boot chain with the stock one; run with --yes"; exit 1; }
HERE="$(cd "$(dirname "$0")" && pwd)"
BK="$HERE/../../device_backups/redmi/mainline_prep_20261211/partitions"
for p in boot dtbo tee1 lk; do
	want=$(md5 -q "$BK/$p.img"); size=$(stat -f %z "$BK/$p.img")
	got=$(cat "$BK/$p.img" | "$HERE/../pssh" "dd of=/dev/disk/by-partlabel/$p bs=1M conv=fsync 2>/dev/null; sync; echo 3 > /proc/sys/vm/drop_caches; head -c $size /dev/disk/by-partlabel/$p | md5sum | cut -c1-32")
	[ "$want" = "$got" ] && echo "$p: written and verified" || { echo "$p: checksum mismatch ($got, want $want): stopping, nothing rebooted"; exit 1; }
done
echo "done. Reboot the phone: ./pssh 'systemctl reboot' (it comes back in the stock bootloader)"
