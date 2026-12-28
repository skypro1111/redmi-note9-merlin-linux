#!/bin/bash
# Starts the mainline kernel + ramdisk from RAM through U-Boot's fastboot.
# Writes nothing to the phone's storage. Needs U-Boot running in fastboot mode
# (its default "dev" profile does that at power-on).
#   ./boot_ram.sh            device tree with the WiFi/BT nodes
#   ./boot_ram.sh plain      the project's unmodified device tree
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
DTB="$HERE/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset.dtb"
[ "$1" = plain ] && DTB="$HERE/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-lpreset.dtb"
# No root= on purpose: the kernel's built-in default points at an eMMC
# partition, and this boot must live entirely in the ramdisk.
# clk_ignore_unused pd_ignore_unused: without them the connectivity chip never answers
# (version id reads 0); which clock or domain it needs is not narrowed down yet.
# The -lpreset device trees turn the power-key hardware reset back on (U-Boot and the kernel
# switch it off otherwise), and watchdog.stop_on_reboot=0 keeps the hardware watchdog running
# through a reboot, so a hung reboot resets itself. Do not run `reboot` on the phone before
# a reset through an unfed /dev/watchdog has been seen to work.
# U-Boot resets instead of booting when its bootargs variable is undefined (seen on every
# start that goes straight into fastboot), so define it first. The value is what U-Boot's own
# Android boot attempt leaves there; the kernel ignores it.
fastboot oem run:"setenv bootargs bootopt=64S3,32N2,64N2" >/dev/null 2>&1 || echo "warning: could not set bootargs in U-Boot"
fastboot boot "$HERE/out/Image.gz" "$HERE/out/initramfs.cpio.gz" --dtb "$DTB" --header-version 2 \
	--cmdline "console=tty0 console=ttyGS0,115200 rdinit=/init log_buf_len=16M loglevel=7 watchdog.stop_on_reboot=0 clk_ignore_unused pd_ignore_unused $EXTRA_CMDLINE"
echo "After ~15 s: ls /dev/tty.usbmodem*  ->  screen /dev/tty.usbmodemXXXX 115200   (or: telnet 172.16.42.1)"
