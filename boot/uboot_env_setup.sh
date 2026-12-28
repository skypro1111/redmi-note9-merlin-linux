#!/bin/bash
# Writes our boot settings into U-Boot's saved environment (last 16 KiB of the dtbo partition).
# Run with the phone in U-Boot fastboot.      ./uboot_env_setup.sh dev|auto
#
#   dev   after every reset U-Boot waits in fastboot (needs a computer: `fastboot continue`)
#   auto  boots Debian from the phone's own boot partition, unattended
#
# Protection in the auto profile: U-Boot counts boots in `boot_try` and saves it before starting
# Linux; Debian sets it back to 0 once it is up (boot-confirm.service). Three boots in a row that
# never got that far end in fastboot instead of a fourth attempt. Holding the "Home Button"
# key during a reset sets the counter to 3 by hand. Keys cannot interrupt U-Boot otherwise
# (stdin=serial, bootdelay=-2): with the default settings a held key drops U-Boot to a prompt
# that nobody can see or type at.
# Back to U-Boot defaults from Linux:
#   dd if=/dev/zero of=/dev/disk/by-partlabel/dtbo bs=16384 seek=1023 count=1 conv=fsync
set -e
P=${1:?dev or auto}; [ "$P" = dev ] || [ "$P" = auto ] || { echo "dev or auto"; exit 1; }
fastboot devices | grep -q fastboot || { echo "no U-Boot fastboot device"; exit 1; }
# U-Boot single quotes keep ${boot_try} unexpanded until the command runs (double quotes there
# would store a literal backslash).
ub() { fastboot oem run:"$1" >/dev/null 2>&1 || { echo "U-Boot refused: $1"; exit 1; }; }
# start from U-Boot's built-in defaults, so the result does not depend on what was saved before
ub 'env default -f -a'
ub "setenv bt_a 'if test \${boot_try} = 3; then fastboot usb 0; fi'"
ub "setenv bt_b 'if test \${boot_try} = 2; then setenv boot_try 3; fi'"
ub "setenv bt_c 'if test \${boot_try} = 1; then setenv boot_try 2; fi'"
ub "setenv bt_d 'if test \${boot_try} = 0; then setenv boot_try 1; fi'"
ub 'setenv bt_count "run bt_a; run bt_b; run bt_c; run bt_d; saveenv"'
ub 'setenv bootcmd_auto "run bt_count; run bootcmd_linux; fastboot usb 0; reset"'
ub 'setenv button_cmd_0 "setenv boot_try 3"'
ub 'setenv boot_try 0'
ub 'setenv bootdelay -2'
ub 'setenv stdin serial'
ub "setenv boot_profile $P"
ub 'saveenv'
fastboot oem console > /dev/null 2>&1 || true
fastboot oem run:"printenv bt_a bt_b bt_c bt_d bt_count bootcmd_auto button_cmd_0 boot_try bootdelay stdin boot_profile" >/dev/null 2>&1
fastboot oem console 2>&1 | sed -n 's/^(bootloader) //p'
# `env default` also dropped the variables U-Boot's board code sets at start (kernel_addr_r...),
# and booting from this session resets the phone. They come back after a reset, so reset now.
fastboot reboot >/dev/null 2>&1
echo "saved; U-Boot is restarting with profile $P"
