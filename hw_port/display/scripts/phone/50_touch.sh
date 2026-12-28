#!/bin/bash
# Touchscreen bring-up: load the Novatek NT36672A SPI touch driver and check it.
#
#   50_touch.sh load [intree|vendorfix] [module parameters]
#   50_touch.sh status
#   50_touch.sh events [seconds]     THE USER MUST TOUCH THE SCREEN meanwhile
#   50_touch.sh unload
#
# intree    = the driver as it is in the kernel tree (novatek-nvt-ts-spi.ko)
# vendorfix = the same with the stock driver's values where they differ and a
#             chip ID read (nvt-ts-spi-vendorfix.ko); parameters e.g.
#             eng_rst_addr=0x3fff6 strict_status=1
# Both need novatek-nvt-ts-core.ko and the firmware file.
#
# The chip is the display driver chip (touch and display in one). Its touch
# part has no flash: the firmware must be sent after every power-up, which the
# driver does at load time and again each time the panel is switched on. So
# the panel must be on when the module is loaded.
KO="${KO:-/usr/local/lib/display/$(uname -r)}"
FW=/lib/firmware/nt36672a_tl065fvxm03_01.bin
FWSUM=8b022898fdca61c604b29be8bd847aed603b9933e3be938ecdee5538ced8d15c
DEV=/sys/bus/spi/devices/spi0.0

input_node() {
	for i in "$DEV"/input/input*; do
		[ -d "$i" ] || continue
		for e in "$i"/event*; do [ -d "$e" ] && { echo "/dev/input/$(basename "$e")"; return; }; done
	done
}
irq_count() { awk '/spi0\.0/ { s = 0; for (i = 2; i <= NF && $i ~ /^[0-9]+$/; i++) s += $i; print s; exit }' /proc/interrupts; }
status() {
	if [ -e $DEV/driver ]; then echo "spi0.0 driver: $(basename "$(readlink $DEV/driver)")"; else echo "spi0.0 driver: none"; fi
	n=$(input_node); echo "input node: ${n:-none}"
	grep -E "spi0\.0" /proc/interrupts || echo "no spi0.0 interrupt line"
	dmesg | grep -iE "spi0\.0|nvt|novatek" | grep -vE "device_add|Linked as|PM: |devices_kset|bus: |fwnode|driver_bound|really_probe|matched device|pinctrl state" | tail -30
}

case "$1" in
load)
	v="${2:-intree}"; shift; shift
	case "$v" in intree) m=novatek-nvt-ts-spi.ko ;; vendorfix) m=nvt-ts-spi-vendorfix.ko ;; *) echo "intree or vendorfix"; exit 1 ;; esac
	[ -f "$KO/novatek-nvt-ts-core.ko" ] && [ -f "$KO/$m" ] || { echo "modules not found in $KO"; exit 1; }
	[ -f $FW ] || { echo "$FW is missing: copy the stock novatek_ts_fw.bin there under this name"; exit 1; }
	[ "$(sha256sum $FW | cut -d' ' -f1)" = $FWSUM ] || echo "WARNING: $FW is not the stock novatek_ts_fw.bin of this phone (sha256 differs)"
	C=$(ls -d /sys/class/drm/card*-DSI-* 2>/dev/null | head -1)
	[ -n "$C" ] && [ "$(cat "$C/dpms")" = On ] || { echo "the panel is not on (dpms): the chip has no power, not loading"; exit 1; }
	[ -e $DEV/driver ] && { echo "spi0.0 already has a driver: run '$0 unload' first"; exit 1; }
	# both variants register the same driver name: a variant left loaded after
	# a failed probe would make the other one fail at insmod
	rmmod nvt_ts_spi_vendorfix 2>/dev/null; rmmod novatek_nvt_ts_spi 2>/dev/null
	insmod "$KO/novatek-nvt-ts-core.ko" 2>/dev/null || lsmod | grep -q novatek_nvt_ts_core || { echo "core insmod failed"; dmesg | tail -5; exit 1; }
	insmod "$KO/$m" "$@" || { echo "insmod $m failed"; dmesg | tail -10; exit 1; }
	sleep 3
	status
	cat <<'TXT'

PASS needs all of:
 * a line "Detected <W>x<H> touchscreen with <N> max touches": the numbers are
   read back from the running firmware, so the line proves the firmware was
   accepted (the chip checks its CRC), started and answers. Expected
   1080x2340 and 10 (the stock driver's defaults and the stock device tree;
   inferred, not seen in a dump). Other plausible numbers still mean a working
   link: put them into the report.
 * an input node, and no "failed" line
 * vendorfix only: "trim id 0a .. .. 72 66 03" or another row of the list in
   the message (chip ID, read before any firmware is sent)
Then run:  50_touch.sh events
Typical failures:
 "read failed, status: 0x.."       dummy byte of a read is not 0xff -> try vendorfix
 "firmware failed to boot, status: 0xa1|0xa2|0xa3"  firmware runs, the in-tree
                                    driver wants exactly 0xa0 -> try vendorfix
 "firmware failed to boot, status: 0x00 or 0xff"    no answer on SPI, or the
                                    chip has no power (panel off), or CRC error
 "Unsupported touchscreen parameters: .."  15 bytes of firmware info follow;
                                    put them into the report
 "unable to load firmware: -2"      firmware file missing
TXT
	;;
status)
	status ;;
events)
	n=$(input_node); [ -n "$n" ] || { echo "no input node: load the driver first"; exit 1; }
	t="${2:-10}"; b=$(irq_count)
	echo "TOUCH AND DRAG ON THE SCREEN for $t seconds (corners first: top left, top right, bottom left, bottom right)"
	timeout "$t" cat "$n" | perl -e '
		binmode STDIN; my %n = (0x35 => "X", 0x36 => "Y", 0x39 => "ID", 0x2f => "SLOT");
		my ($cnt, %min, %max) = (0);
		while (read(STDIN, my $ev, 24) == 24) {
			my ($s, $us, $type, $code, $val) = unpack("q q S S l", $ev);
			next unless $type == 3 && exists $n{$code};
			$cnt++;
			printf "%s=%d\n", $n{$code}, $val if $cnt <= 40;
			if ($code == 0x35 || $code == 0x36) {
				$min{$code} = $val if !defined $min{$code} || $val < $min{$code};
				$max{$code} = $val if !defined $max{$code} || $val > $max{$code};
			}
		}
		printf "%d multitouch events; X %s..%s (panel 0..1079), Y %s..%s (panel 0..2339)\n", $cnt,
			$min{0x35} // "-", $max{0x35} // "-", $min{0x36} // "-", $max{0x36} // "-";'
	a=$(irq_count); echo "touch interrupts during the test: $((a - b))"
	echo "PASS: interrupts > 0, events > 0, and the corner touches gave X and Y near 0 and near 1079 / 2339 in the right corners"
	;;
unload)
	rmmod nvt_ts_spi_vendorfix 2>/dev/null; rmmod novatek_nvt_ts_spi 2>/dev/null; rmmod novatek_nvt_ts_core 2>/dev/null
	status ;;
*)
	sed -n '2,18p' "$0" ;;
esac
