#!/bin/bash
# Why does the fingerprint reader give no answer? One ordered diagnosis, a verdict per step.
# Run on the phone as root. NOT YET RUN ON HARDWARE. Expected output: ../NOTES.md, section D.
#
# Needs: a boot with out/dtb/...-hw-fpdiag.dtb (dts/merlin-fp-diag.dtso on the hw tree);
# out/bin copied to $B (default /root/nfc_ir_fp).
#   B=/root/nfc_ir_fp ./fp_diag.sh 2>&1 | tee fp_diag.log
#
# It also runs on the tree of the first test (...-camera-nfc-ir-fp.dtb): then the rail cannot
# be switched and step 4 only resets.
#
# What it changes: the reset pin GPIO31, the rail vldo28 (off and on), SPI transfers on spi2,
# and for the time of the run the pulls of GPIO28 and GPIO8 (put back at the end).
B=${B:-/root/nfc_ir_fp}
PINS="25 26 27 28 31 8"

echo "=== step 0: what is running"
uname -r
tr -d '\0' < /proc/device-tree/model; echo
mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug

SPI=; RAIL=; REG=
for d in /sys/bus/spi/devices/spi*; do
	[ -e "$d/of_node/name" ] || continue
	[ "$(tr -d '\0' < "$d/of_node/name")" = fp-probe ] && SPI=/dev/spidev${d##*/spi}
done
for d in /sys/bus/platform/devices/*; do
	[ -e "$d/of_node/name" ] || continue
	[ "$(tr -d '\0' < "$d/of_node/name")" = fp-rail ] && [ -e "$d/state" ] && RAIL=$d/state
done
for d in /sys/class/regulator/regulator.*; do
	[ "$(cat "$d/name" 2>/dev/null)" = vldo28 ] && REG=$d
done
echo "spidev of the node fp-probe: ${SPI:-none}"
echo "rail switch (node fp-rail):  ${RAIL:-none}"
echo "regulator vldo28:            ${REG:-none}"
if [ -z "$SPI" ] || [ ! -e "$SPI" ]; then
	echo "STEP 0: FAIL (no spidev device: this boot has no fingerprint overlay, or spi2 did not probe)"
	dmesg | grep -i -E "11012000|spi2|spidev|fp-rail|vldo28" | tail -8
	exit 2
fi
echo "STEP 0: PASS"

echo
echo "=== step 1: pins (mode, direction, level, input buffer, pull; compared with the kernel)"
echo "expected: GPIO25..28 mode 2; GPIO31 mode 0 dir out; GPIO8 mode 0 dir in; ies 1 on all;"
echo "          pull down on GPIO28 and GPIO8, none on the others"
T=$($B/bin/mtk_pins -k $PINS); KRC=$?
echo "$T"
echo "owners (kernel):"
grep -h -E "^pin (25|26|27|28|31|8) " /sys/kernel/debug/pinctrl/*/pinmux-pins
NOPULL=; S1=fail; S2=fail
if [ $((KRC & 2)) != 0 ]; then
	echo "the tool's reading of input enable or pull DIFFERS from the kernel's: its pull switching is not trusted and stays off"
	NOPULL=-n
fi
BAD=$(echo "$T" | awk '
	$1 ~ /^GPIO(25|26|27|28)$/ && $3 != 2 { printf "%s is not in mode 2 (SPI2); ", $1 }
	$1 == "GPIO31" && ($3 != 0 || $5 != "out") { printf "GPIO31 is not a GPIO output; " }
	$1 == "GPIO8" && $3 != 0 { printf "GPIO8 is not in GPIO mode; " }
	$1 == "GPIO28" && $11 != 1 { printf "input buffer of GPIO28 (MISO) is off; " }')
if [ -n "$BAD" ]; then
	echo "STEP 1: FAIL ($BAD: pinmux problem, the device tree did not take effect)"
elif [ $KRC != 0 ]; then
	echo "STEP 1: PASS for mode and direction, but the tool and the kernel disagree on a pin (see the lines marked DIFFERS)"
	S1=doubt
else
	echo "STEP 1: PASS"
	S1=pass
fi

echo
echo "=== step 2: rail vldo28 (state = what Linux asked for, status = what the PMIC reports)"
if [ -z "$REG" ]; then
	echo "STEP 2: FAIL (no regulator named vldo28: PMIC regulator driver not probed)"
else
	show() { echo "$1: state $(cat $REG/state 2>/dev/null), status $(cat $REG/status 2>/dev/null), $(cat $REG/microvolts 2>/dev/null) uV, users $(cat $REG/num_users 2>/dev/null)"; }
	show "as found"
	if [ -n "$RAIL" ]; then
		echo enabled > "$RAIL"; sleep 0.05
		show "after enabling"
	fi
	if [ "$(cat $REG/status)" = on ]; then
		echo "STEP 2: PASS (the PMIC reports vldo28 on; set to $(cat $REG/microvolts) uV, expected 2800000)"
		S2=pass
	elif [ "$(cat $REG/state)" = enabled ]; then
		echo "STEP 2: FAIL (Linux enabled vldo28 but the PMIC reports it $(cat $REG/status): the PMIC refuses, for example over-current on the rail)"
	else
		echo "STEP 2: FAIL (vldo28 is off and this device tree gives no way to switch it on)"
	fi
fi

echo
echo "=== steps 3 to 5: signals at the pads, power cycle and reset, ID reads"
$B/bin/fp_diag -s "$SPI" ${RAIL:+-R "$RAIL"} ${REG:+-G "$REG"} $NOPULL | tee /tmp/fp_diag.out
RC=${PIPESTATUS[0]}

echo
echo "=== pins after the run (pulls must be as in step 1)"
$B/bin/mtk_pins $PINS

echo
echo "=== conclusion"
O=/tmp/fp_diag.out
PADS=$(grep -c "^STEP pads: PASS (function 2" $O)
POWER=$(grep -c "^STEP power: PASS" $O)
if grep -q "^STEP id: PASS" $O; then
	grep "^STEP id: PASS" $O
	echo "The reader answers. What made it answer this time is in the differences to the first test (rail power cycle, pulls)."
elif [ $S1 = fail ]; then
	echo "Step 1 failed: the pins are not set up as SPI2. The reader was not really tested."
elif [ $S2 != pass ]; then
	echo "Step 2 failed: the rail vldo28 is not on. The reader may simply be without supply."
elif [ $PADS = 0 ]; then
	echo "Step pads did not pass cleanly (SPI signals or the reset pin): the reader was not really tested. Read its lines."
elif [ $POWER = 0 ]; then
	echo "Step power did not pass (rail not switched, or not switchable in this tree): no verdict on the reader from this run."
elif [ $S1 != pass ]; then
	echo "The tool and the kernel disagree about a pin (step 1): no verdict on the reader until that is explained."
elif grep -q "NOBODY DRIVES MISO" $O; then
	echo "Pins, rail and SPI controller do what the vendor kernel made them do (steps 1 to 4 passed), and the"
	echo "reader stays silent. What is left: the reader is not connected or broken, or its supply is not the"
	echo "PMIC's vldo28 (the vendor kernel knows no other). Question for the user: did the fingerprint reader"
	echo "work on this phone under the stock system?"
else
	echo "Steps 1 to 4 passed, the reader gave no ID, and MISO is not simply floating:"
	grep "^STEP id: FAIL" $O
fi
exit $RC
