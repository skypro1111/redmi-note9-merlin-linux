#!/bin/bash
# NFC test for the Redmi Note 9 (merlinnfc) under mainline Linux. Run on the phone as root.
# NOT YET RUN ON HARDWARE. Expected results of each step: ../NOTES.md, section A.6.
#
# Needs: a device tree with dts/merlin-nfc.dtbo applied; out/bin and out/modules of this
# directory copied to $B (default /root/nfc_ir_fp).
#   B=/root/nfc_ir_fp ./nfc_test.sh            all steps
#   ./nfc_test.sh chip | stack | clock         one step
B=${B:-/root/nfc_ir_fp}
DRV=/sys/bus/i2c/drivers/nxp-nci_i2c
step=${1:-all}

# The NFC node of the device tree, whatever number Linux gave its bus. With the
# i2c3 alias of the running device tree this is 3-0028; it is looked up anyway,
# because on a bus without NACK a wrong bus number would not be noticed.
DEV=
for d in /sys/bus/i2c/devices/*-0028; do
	[ -e "$d/of_node/name" ] || continue
	[ "$(tr -d '\0' < "$d/of_node/name")" = nfc ] && DEV=$(basename "$d")
done
BUS=${DEV%%-*}

pins() {
	echo "== pins (expected: GPIO9 mode 0 in; GPIO11 mode 1; GPIO17, GPIO159 mode 0 out; GPIO50, GPIO51 mode 1)"
	$B/bin/mtk_pins 9 11 17 159 50 51
}

clock() {
	echo "== PMIC clock buffer XO_NFC (read only)"
	insmod $B/modules/mt6358_xo_nfc.ko && rmmod mt6358_xo_nfc
	dmesg | grep mt6358_xo_nfc | tail -2
}

chip() {
	echo "== chip check without the kernel NFC stack"
	if [ -z "$DEV" ]; then
		echo "FAIL: no I2C device with address 0x28 from a device tree node named nfc (merlin-nfc.dtbo not applied?)"
		return 1
	fi
	echo "NFC node: $DEV (/dev/i2c-$BUS)"
	bound=0
	if [ -e /sys/bus/i2c/devices/$DEV/driver ]; then
		bound=1
		echo $DEV > $DRV/unbind
	fi
	$B/bin/nfc_chipcheck -b $BUS -a 0x28 -e 159 -f 17 -i 9
	rc=$?
	if [ $rc != 0 ]; then
		# Exit 3 is "PASS WITH A DOUBT": the interrupt line did not follow. The
		# kernel driver uses it as a level interrupt; a line stuck high would
		# keep its handler running. Leave the driver unbound until that is clear.
		echo "chip check exit $rc: the kernel driver is left unbound (bind by hand: echo $DEV > $DRV/bind)"
		return $rc
	fi
	[ $bound = 1 ] && echo $DEV > $DRV/bind
	return 0
}

stack() {
	echo "== kernel NFC stack: power up and poll for a tag (hold a card or tag to the back of the phone)"
	if [ -z "$DEV" ] || [ ! -e /sys/bus/i2c/devices/$DEV/driver ]; then
		echo "FAIL: nxp-nci_i2c is not bound to $DEV; dmesg:"
		dmesg | grep -i -E "nxp-nci|nfc" | tail -5
		return 1
	fi
	$B/bin/nfc_poll -t 30
	rc=$?
	echo "== kernel messages (a line with \"PLL didn't lock\" means the chip gets no 26 MHz clock)"
	dmesg | grep -i -E "nfc|nci|PLL" | tail -8
	return $rc
}

case $step in
pins) pins ;;
clock) clock ;;
chip) chip ;;
stack) stack ;;
all) pins; clock; chip && stack ;;
*) echo "usage: $0 [all|pins|clock|chip|stack]"; exit 2 ;;
esac
