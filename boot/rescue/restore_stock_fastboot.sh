#!/bin/bash
# Back to the stock boot chain through U-Boot's fastboot (when U-Boot itself works):
# lk + tee1 (bootloader and TEE), boot (Android kernel), dtbo (U-Boot keeps its environment in the
# last 16 KiB of it). The Debian system in userdata is not touched, and Android's old data is gone:
# crDroid will start only after "format data" in its recovery.
# Not tested: writing through U-Boot's fastboot failed once for userdata ("Failed reading from
# userdata"); the small partitions here were so far written from stock fastboot or from Linux.
# If it fails, use restore_stock_from_linux.sh or restore_stock_brom.sh.
set -e
BK="$(cd "$(dirname "$0")" && pwd)/../../device_backups/redmi/mainline_prep_20261211/partitions"
fastboot flash boot "$BK/boot.img"
fastboot flash dtbo "$BK/dtbo.img"
fastboot flash tee1 "$BK/tee1.img"
fastboot flash lk "$BK/lk.img"
fastboot reboot
