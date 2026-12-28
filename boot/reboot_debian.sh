#!/bin/bash
# Reboots the installed Debian system and waits for it to come back over USB. While U-Boot is in
# its development profile it stops in fastboot after a reset, so this sends `fastboot continue`.
HERE="$(cd "$(dirname "$0")" && pwd)"; t0=$(date +%s)
"$HERE/pssh" 'sync; systemctl reboot' 2>/dev/null; sleep 6
for i in $(seq 1 120); do
	if fastboot devices 2>/dev/null | grep -q fastboot; then sleep 1; fastboot continue >/dev/null 2>&1; echo "U-Boot fastboot seen at $(( $(date +%s)-t0 ))s: continue sent"; break; fi
	"$HERE/pssh" true 2>/dev/null && break
	sleep 1
done
for i in $(seq 1 60); do "$HERE/pssh" true 2>/dev/null && { echo "Debian back after $(( $(date +%s)-t0 ))s"; exit 0; }; sleep 2; done
echo "Debian did not come back"; exit 1
