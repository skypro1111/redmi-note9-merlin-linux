#!/bin/bash
# Boots the Debian system installed on the phone with a kernel sent from this computer, without
# writing anything to the phone: the way to try a new kernel before it goes into `boot`.
#   ./boot_emmc.sh [extra kernel cmdline...]          first working kernel (out/Image.gz)
#   KERNEL=out/srv/Image.gz ./boot_emmc.sh            server kernel
#   DTB=out/<name>.dtb ...                            another device tree (camera work)
# If Debian is running it is first rebooted into U-Boot fastboot (reboot-fastboot).
HERE="$(cd "$(dirname "$0")" && pwd)"
KERNEL=${KERNEL:-$HERE/out/Image.gz}
DTB=${DTB:-$HERE/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset.dtb}
if "$HERE/pssh" true 2>/dev/null; then
	"$HERE/pssh" 'if [ -x /usr/local/sbin/reboot-fastboot ]; then /usr/local/sbin/reboot-fastboot; else nohup sh -c "exec 3>/dev/watchdog; sleep 300" >/dev/null 2>&1 & fi' 2>/dev/null
	echo "Linux is up: reboot into fastboot requested"; sleep 6
fi
for i in $(seq 1 90); do fastboot devices 2>/dev/null | grep -q fastboot && break; sleep 1; done
fastboot devices | grep -q fastboot || { echo "no U-Boot fastboot device"; exit 1; }
sleep 1
# `fastboot boot` resets instead of booting while U-Boot's bootargs variable is undefined
fastboot oem run:"setenv bootargs bootopt=64S3,32N2,64N2" >/dev/null 2>&1
fastboot boot "$KERNEL" "$HERE/out/initramfs.cpio.gz" \
	--dtb "$DTB" --header-version 2 \
	--cmdline "console=tty0 rdinit=/none root=PARTLABEL=userdata rootwait rw loglevel=4 watchdog.stop_on_reboot=0 clk_ignore_unused pd_ignore_unused $*" 2>&1 | grep -E "Booting|FAIL|error"
for i in $(seq 1 40); do "$HERE/pssh" true 2>/dev/null && { echo "Debian is up: $("$HERE/pssh" uname -r)"; exit 0; }; sleep 2; done
echo "Debian did not come up"; exit 1
