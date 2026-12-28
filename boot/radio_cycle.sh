#!/bin/bash
# One clean test cycle on the phone: reset (through the hardware watchdog, never `reboot`),
# RAM-boot the kernel with the radio device tree, stream the kernel log to logs/, push devmem.
#   ./radio_cycle.sh <log name> [extra kernel cmdline...]
# Afterwards: ./pssh '<command>' runs a command on the phone.
HERE="$(cd "$(dirname "$0")" && pwd)"
NAME=${1:?log name}; shift
P="$HERE/pssh"
if ping -c 1 -t 1 172.16.42.1 >/dev/null 2>&1; then
	"$P" 'if command -v systemctl >/dev/null; then sync; systemctl reboot; else nohup sh -c "exec 3>/dev/watchdog; sleep 300" >/dev/null 2>&1 & fi'
	echo "Linux is up: reset requested (Debian: systemctl reboot; ramdisk: unfed watchdog), up to a minute"
fi
for i in $(seq 1 90); do fastboot devices 2>/dev/null | grep -q fastboot && break; sleep 1; done
fastboot devices | grep -q fastboot || { echo "no U-Boot fastboot device"; exit 1; }
sleep 1
EXTRA_CMDLINE="$*" "$HERE/boot_ram.sh" 2>&1 | grep -E "Booting|FAIL|error|warning"
for i in $(seq 1 40); do ping -c 1 -t 1 172.16.42.1 >/dev/null 2>&1 && break; sleep 1; done
ping -c 1 -t 1 172.16.42.1 >/dev/null 2>&1 || { echo "Linux did not come up"; exit 1; }
sleep 2
pkill -f "dmesg -w" 2>/dev/null
nohup "$P" 'dmesg -w' > "$HERE/logs/$NAME.dmesg.txt" 2>/dev/null &
cat "$HERE/tools/devmem" | "$P" 'cat > /tmp/devmem; chmod 755 /tmp/devmem; cat /proc/cmdline'
