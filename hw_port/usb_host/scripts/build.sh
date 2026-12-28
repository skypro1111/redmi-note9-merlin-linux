#!/bin/bash
# Build everything of hw_port/usb_host:
#   out/bin/usbhost-reg        static arm64 helper (register reads of the charger and the Type-C chip)
#   out/modules/pl2303.ko      the one USB serial driver the running kernel lacks, built from the
#                              kernel's own source as an out-of-tree module
#   out/mock_test.log          the phone scripts run against a mock /sys (test/mock_test.sh)
# Reads /src/linux and /src/out/linux-srv (untouched: only an M= external module build);
# writes under /src/agents/usb_host in the Docker volume and ../out here.
# Run on the Mac:  scripts/build.sh        (log: ../build.log)
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w mt6768-radio-build bash -c '
set -euo pipefail
A=/src/agents/usb_host
KO=/src/out/linux-srv
mkdir -p $A/build /w/out/bin /w/out/modules
echo "kernel release: $(cat $KO/include/config/kernel.release)"
echo "kernel source:  $(git -C /src/linux log -1 --format="%h %s" 2>/dev/null)"

echo "=== helper (static, arm64)"
gcc -O2 -Wall -Wextra -static -o /w/out/bin/usbhost-reg /w/tools/usbhost-reg.c
echo "usbhost-reg: $(stat -c %s /w/out/bin/usbhost-reg) bytes,$(readelf -h /w/out/bin/usbhost-reg | grep Machine: | cut -d: -f2), $(readelf -d /w/out/bin/usbhost-reg | grep -c NEEDED || true) shared libraries"
# on a machine without the phone it must refuse, not touch a bus
rc=0; /w/out/bin/usbhost-reg id || rc=$?; echo "exit status without the phone: $rc (2 = refused)"
rc=0; /w/out/bin/usbhost-reg cc r 0x03 || rc=$?; echo "exit status for the read-to-clear register: $rc (2 = refused)"
rc=0; /w/out/bin/usbhost-reg smb r 0x41 || rc=$?; echo "exit status for a charger interrupt register: $rc (2 = refused)"

echo "=== what the running kernel has built in (modules.builtin)"
for m in usb-storage uas cdc-acm usbserial ch341 cp210x ftdi_sio usbhid hid-generic musb_hdrc mediatek wusb3801 roles smb1351-charger cdc_ether usbnet uvcvideo pl2303; do
	if grep -q "/$m\.ko\$" $KO/modules.builtin; then echo "builtin  $m"; else echo "MISSING  $m"; fi
done
echo "=== options that are not set"
grep -E "^# CONFIG_(USB_SERIAL_PL2303|USB_SERIAL_GENERIC|USB_SERIAL_SIMPLE|USB_SERIAL_CONSOLE|USB_PRINTER|USB_HIDDEV|USB_MON|USB_NET_RNDIS_HOST|USB_NET_CDC_EEM|SND_USB_AUDIO|USB_TMC|INPUT_JOYDEV|USB_OTG_PRODUCTLIST) is not set" $KO/.config

echo "=== module pl2303 (source: /src/linux/drivers/usb/serial/pl2303.[ch], unchanged)"
B=$A/build/pl2303; rm -rf $B; mkdir -p $B
cp /src/linux/drivers/usb/serial/pl2303.c /src/linux/drivers/usb/serial/pl2303.h $B/
cp /w/modules/pl2303/Kbuild $B/
{ make -s -C /src/linux O=$KO ARCH=arm64 M=$B KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 || echo "MAKE FAILED"; } |
	{ grep -v "^make\[" || true; } | tail -40
ls -la $B/pl2303.ko
cp $B/pl2303.ko /w/out/modules/
echo "pl2303.ko: vermagic $(modinfo -F vermagic /w/out/modules/pl2303.ko)"
echo "undefined symbols not exported by the kernel build: $(
	nm -u $B/pl2303.ko | awk "{print \$2}" | while read s; do grep -qw "$s" $KO/Module.symvers || echo -n "$s "; done)(none expected)"

echo "=== phone scripts: syntax (dash) and the mock test"
dash -n /w/phone/usb-host && dash -n /w/phone/usb-host-test && echo "dash -n: ok"
rc=0; sh /w/test/mock_test.sh > /w/out/mock_test.log 2>&1 || rc=$?
grep -E "^(SCENARIO|  FAIL|MOCK)" /w/out/mock_test.log || true
echo "mock test exit status: $rc; ok lines: $(grep -c "^  ok" /w/out/mock_test.log), FAIL lines: $(grep -c "^  FAIL" /w/out/mock_test.log || true)"
echo "=== done"
' 2>&1 | tee "$HERE/build.log"
