#!/bin/bash
# Display and touch bring-up, step 1: read-only state dump. Changes nothing on
# the phone (it only mounts debugfs if it is not mounted).
# Run as root on the phone:   bash 10_readonly.sh 2>&1 | tee /root/display_ro.txt
# No devmem and no clock debugfs on purpose (a read of a clock gated block
# hangs this SoC).

sec()  { echo; echo "=== $*"; }
show() { for f in "$@"; do [ -e "$f" ] && printf '%s: %s\n' "$f" "$(tr '\n' ' ' < "$f" 2>&1)"; done; }

mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug

sec "kernel"
uname -r
sed -E 's/androidboot.serialno=[^ ]+ ?//' /proc/cmdline

sec "console blank timer in seconds (expected 0 = the console never blanks)"
show /sys/module/kernel/parameters/consoleblank

sec "DRM connector (expected: status connected, enabled enabled, dpms On, mode 1080x2340)"
for c in /sys/class/drm/card*-DSI-*; do show "$c/status" "$c/enabled" "$c/dpms" "$c/modes"; done

sec "DRM atomic state of the mediatek card (expected: crtc active=1, a plane with a 1080x2340 fb)"
for d in /sys/kernel/debug/dri/*; do
	[ -f "$d/name" ] && grep -q mediatek "$d/name" && [ -f "$d/state" ] || continue
	echo "$d: $(cat "$d/name")"
	grep -E "^(plane|crtc|connector|encoder)|fb=|crtc=|active=|enable=|mode:|crtc-pos|src-pos|self_refresh|bridge" "$d/state"
	break
done

sec "framebuffer and console"
cat /proc/fb
show /sys/class/graphics/fb0/name /sys/class/graphics/fb0/virtual_size \
     /sys/class/graphics/fb0/bits_per_pixel /sys/class/graphics/fb0/stride
for v in /sys/class/vtconsole/vtcon*; do show "$v/name" "$v/bind"; done
systemctl is-active getty@tty1.service 2>/dev/null | sed 's/^/getty@tty1: /'

sec "backlight device (expected: brightness 2047, actual 2047, bl_power 0)"
B=/sys/class/backlight/ktd3137-backlight
show $B/brightness $B/actual_brightness $B/max_brightness $B/bl_power $B/type

sec "KTD3137 registers, i2c0 0x36, read through the driver's regmap"
echo "expected: 00: 18  02: 99  03: 6e  04: 07  05: ff  06: 9b  07: 44  08: 00  09: 5f  0a: 00"
echo "(00 = chip ID, 0a = fault flags: 80 40 20 = LED channel 3 2 1, 08 = over voltage, 04 = under voltage, 02 = over current, 01 = thermal)"
cat /sys/kernel/debug/regmap/0-0036/registers 2>&1

sec "LCD bias chip, i2c0 0x3e, registers 00 01 03"
echo "expected: 0x0f 0x0f (5.5 V) in 00 and 01 if the chip kept what the stock kernel stored; another value 0x00..0x14 = 4.0 V + 0.1 V * value"
if command -v i2cget >/dev/null; then
	for r in 0x00 0x01 0x03; do printf '%s: ' $r; i2cget -f -y 0 0x3e $r 2>&1; done
else
	echo "i2cget is missing: apt-get install -y i2c-tools, then run this script again"
fi

sec "regulators (expected: lcd_bias_enp and lcd_bias_enn with use count 1 while the picture is on)"
grep -E -A2 "lcd_bias|vio18 |vsys " /sys/kernel/debug/regulator/regulator_summary 2>&1 | head -40

sec "GPIOs requested through gpiolib (look for the panel reset, backlight enable, lcd_bias lines)"
cat /sys/kernel/debug/gpio 2>&1 | grep -vE "^$"

sec "pin registers: GPIO 1 (touch irq) 32-35 (spi0) 43 (disp pwm) 44 (TE) 45 (lcd reset) 92 (touch reset) 160 (backlight enable) 165 (ENN) 169 (ENP)"
echo "digits after 'NNN:' are: mux, direction (1 = out), output level, input level, drive (2 digits), smt, ies, pull enable, pull up"
echo "expected while the picture is on: 045 out 1, 160 out 1, 165 out 1, 169 out 1 (mux 0 = GPIO); 032-035 mux 1 (SPI0)"
for n in 1 32 33 34 35 43 44 45 92 160 165 169; do
	grep -h -E "^pin $n \(" /sys/kernel/debug/pinctrl/*/pins 2>/dev/null
done

sec "touch: SPI device, driver, firmware file, input devices, interrupt"
show /sys/bus/spi/devices/spi0.0/modalias
if [ -e /sys/bus/spi/devices/spi0.0/driver ]; then
	echo "spi0.0 driver: $(basename "$(readlink /sys/bus/spi/devices/spi0.0/driver)")"
else
	echo "spi0.0 driver: none (expected until the touch modules are loaded)"
fi
F=/lib/firmware/nt36672a_tl065fvxm03_01.bin
if [ -f $F ]; then sha256sum $F; echo "expected 8b022898fdca61c604b29be8bd847aed603b9933e3be938ecdee5538ced8d15c (stock novatek_ts_fw.bin)"; else echo "$F: missing"; fi
grep -E "^N:|^H:" /proc/bus/input/devices
grep -iE "spi0\.0|1100a000" /proc/interrupts
lsmod | grep -iE "nvt|dsi_dcs" || echo "no nvt / dsi_dcs_peek module loaded"

sec "dmesg lines about display and touch"
dmesg | grep -iE "ktd3137|nt36672|panel|mtk-dsi|mipi-tx|mediatek-drm|\[drm\]|backlight|iommu.*fault|lcd_bias|nvt|novatek|dsi_dcs_peek|acquire mutex|flip_done|vblank|polling dsi|simple-framebuffer|Console: switching" |
	grep -vE "device_add|Linked as|PM: |devices_kset|bus: |fwnode|driver_bound|really_probe|matched device|pinctrl state|Dropping the link|adding component|binding |bound " | tail -60
