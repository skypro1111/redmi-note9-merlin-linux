#!/bin/bash
# Back to the stock boot chain when nothing boots: mtkclient over BootROM.
# Writes lk + tee1 + boot + dtbo from the backup (see restore_stock_fastboot.sh for what they are).
# Phone off -> hold Vol-Up + Vol-Down -> plug USB (screen stays black).
# Needs sudo on macOS (USB access). If a session sticks: unplug, hold Power
# 15-20 s, try again. With the mainline boot chain a stuck phone may need its battery
# disconnected and reconnected instead: U-Boot and Linux switch the long-press reset off.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
BK="$HERE/../../device_backups/redmi/mainline_prep_20261211/partitions"
cd ~/mtkclient
sudo python3 mtk.py w lk,tee1,boot,dtbo "$BK/lk.img","$BK/tee1.img","$BK/boot.img","$BK/dtbo.img" --preloader "$HERE/preloader_raw.img"
sudo python3 mtk.py reset
