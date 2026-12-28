#!/bin/bash
# Which fingerprint sensor is fitted? Run on the phone as root.
# NOT YET RUN ON HARDWARE. Needs a device tree with dts/merlin-fp-spidev.dtbo applied and
# out/bin copied to $B. Expected results: ../NOTES.md, section C.5.
B=${B:-/root/nfc_ir_fp}
# The spidev node of the overlay, whatever number Linux gave the bus (spi2.0 with
# the spi2 alias of the running device tree).
SPI=
for d in /sys/bus/spi/devices/spi*; do
	[ -e "$d/of_node/name" ] || continue
	[ "$(tr -d '\0' < "$d/of_node/name")" = fp-probe ] && SPI=/dev/spidev${d##*/spi}
done
if [ -z "$SPI" ] || [ ! -e "$SPI" ]; then
	echo "FAIL: no spidev device for the node fp-probe: merlin-fp-spidev.dtbo not applied, or spi2 did not probe"
	dmesg | grep -i -E "spi2|11012000|spidev" | tail -5
	exit 1
fi
echo "== sensor rail (expected: vldo28 enabled, 2800 mV)"
grep -E "vldo28" /sys/kernel/debug/regulator/regulator_summary
echo "== pins (expected: GPIO25..28 mode 2, GPIO31 mode 0)"
$B/bin/mtk_pins 25 26 27 28 31 8
echo "== ID reads"
$B/bin/fp_id -s $SPI -r 31
