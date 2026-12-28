#!/bin/sh
# Test the i2c-mt6768 module on the phone. Run as root after a RAM boot with a
# device tree that moves the bus to "merlin,mt6768-i2c" and after
# `insmod i2c-mt6768.ko`. Needs i2c-tools (i2cdetect, i2ctransfer).
#
# usage: i2c_vnd_test.sh [-b BUS] [-n LOOPS] [-L] [-K] [-X] [-H 'command']
#   -b BUS   bus number, default 4
#   -n N     NACK-then-read loops, default 20 (5 where the reference is a command)
#   -L       also run the control: the unchanged i2c-mt65xx code (legacy=1) on
#            the same bus must lose the NACK, as it did before; then the bus
#            must work again at the first attempt
#   -K       also flip the knobs one at a time towards i2c-mt65xx, to see which
#            difference loses the NACK (the root cause), and whether the bus
#            works at the first attempt after each
#   -X       also look for what makes a transfer hang for 2 s (seen on bus 4
#            with the camera rails on, in a scan, at the address after 0x21),
#            and examine it: short scans (transfers back to back in one
#            process), every address read in a process of its own, the level
#            of SCL and SDA while a transfer hangs, after 1 s of rest, with
#            the IBI interrupt, with the vendor's recovery only. Runs right
#            after step 6, before -L and -K, while the -H command still runs.
#            About 10 s plus 2 s per hang.
#   -H CMD   run CMD in the background during the test to keep the chips
#            powered, e.g. for bus 4:
#            -H '/root/cam/cam_test.sh front 1 900 none'
#   Environment, to test with another chip:
#   REF_ADDR, REF_WR (bytes to write, may be empty), REF_N (bytes to read),
#   REF_EXP (expected `i2ctransfer` output, or "any" = two equal reads), or
#   REF_CMD (a command that talks to the reference chip; exit code 0 = good),
#   OTH_ADDR, OTH_WR, OTH_N, OTH_EXP (a second chip that may be unpowered),
#   ABSENT (an address with no chip), ALLOWED (addresses that may answer),
#   UNBIND (i2c device whose driver is unbound during the test and bound
#   again after it), PINS ("SCL SDA" GPIO numbers of the bus), XSCANS (the
#   short scans of -X, "first-last ..."), DEVNAME (device of the bus in the
#   kernel log, e.g. 11011000.i2c; found by itself).
#
# The parameters of the module act on EVERY bus it drives. While -L, -K and
# parts of -X run, the other buses of the module use the changed setting too:
# keep them idle (no camera on another bus, no NFC polling) for that time. The
# defaults are set again at the end, also when the script is interrupted.
#
# What it checks
#   1 the bus is driven by i2c-mt6768
#   2 the reference chip returns its known content, through the FIFO, then
#     with fifo_max=0 through DMA, then (bus 1 and 4) in a long read
#   3 a read from an absent address fails (not: returns bytes), and fast
#   4 N times: absent read, absent write, absent long read, a read from the
#     second chip (which may be unpowered); after each of them the reference
#     at once; every reference must succeed, nothing may take 2 s
#   5 i2cdetect -r shows no address outside the list of real chips, and the
#     reference works at the first attempt after the scan
#   6 the driver logged no timeout and needed no recovery in steps 2-5
#   L control: with legacy=1 the absent read "succeeds" (the old fault)
#   K which knob brings the fault back
#   X see above; prints outcomes, it has no verdict
#
# Pass: steps 1-6 begin with PASS, then "RESULT: PASS", exit code 0.
# Fail: at least one of them begins with FAIL, then "RESULT: FAIL (n)", exit
# code 1. The log lines of the driver for the failed step are printed, and
# where a transfer hung the level of SCL and SDA.
# The verdict is that of steps 1-6. -L, -K and -X print INFO lines after it;
# WARN means that the bus did not work at the first attempt after a control.
#
# Only the log lines of this bus are counted (the module may drive others).
# The kernel log stays quiet: the script runs with trace=2 (a line for a failed
# transfer other than a NACK, with the transfers before it, and a line for a
# recovery). Only step 3 and the controls switch to a line per NACK, each for
# a handful of transfers. Every transfer is in
# /sys/kernel/debug/i2c/i2c-BUS/xfer_ring whatever "trace" says.
#
# Chips, from stock-i2c.txt, the stock device tree and camera_port/NOTES.md
# section 1 (7-bit addresses; the stock camera_* nodes carry placeholders):
#   bus 0  0x36 backlight (stock lm3697@36 or ktd@37, mainline binds KTD3137 at
#          0x36: reg 0x00 = 0x18 or 0x12), 0x3e lcd_bias, 0x5d cap_touch
#          (placeholder: the touch panel is on SPI in stock-spi.txt)
#   bus 1  0x47 STK3337 (reg 0x3e = 0x5f), 0x0c AK09918 (reg 0x00,0x01 =
#          0x48 0x0c; its driver switches the supply off when idle, so it may
#          not answer). From the mainline device tree; not in stock-i2c.txt,
#          where the sensors hang on the sensor hub. Not checked against stock.
#   bus 2  0x10 S5KGM1 (0x0000 = 0x08 0xd1; powered only while it streams or
#          probes: the reference, so run with -H and a main camera capture),
#          0x2d S5K4H7 (0x0000 = 0x48 0x7b: the second chip), 0x50 and 0x51
#          EEPROMs, 0x0c AF coil, 0x60 "mtk-usb"
#   bus 3  0x28 NFC (nq-nci; the reference is the chip check of
#          hw_port/nfc_ir_fp, which raises the enable pin, sends CORE_RESET and
#          expects 40 00 01 00 and the notification; the kernel NFC driver is
#          unbound meanwhile), 0x08 "nfc" placeholder
#   bus 4  0x36 OV13B10 (0x300a.. = 0x56 0x0d 0x42), 0x10 depth sensor (0x300a..
#          = 0x26 0x80), 0x37 GC02M1 (0xf0,0xf1 = 0x02 0xe0), 0x18 AF
#          placeholder, and three EEPROMs with a 16-bit offset, the address of
#          each from the vendor's cam_cal list (cam_cal/src/mt6768/
#          cam_cal_list.c:86-108, used at cam_cal/src/common/v2/
#          eeprom_driver.c:75,110; that is why 0x52 has no stock tree node):
#          0x51 front OV13B10 (0xA2; first 8 bytes 01 07 14 04 1d 0f 2d 18,
#          measured), 0x50 macro GC02M1 (0xA0), 0x52 depth OV2180 (0xA4,
#          lines 94-95; the OV2180 driver takes chip ID 0x2680 + 2 as its own
#          0x2682: ov2180_mipi_raw_Sensor.c:1009-1010). Byte 0x0001 of each is
#          the module maker: 0x07 or, in the "sunny" variant, 0x01.
#          The sensors answer only while powered and out of reset.
#   bus 5  0x34 "subpmic_pmu" (stock 3.4 MHz, push-pull)
#   bus 6  none
#   bus 7  0x55 SMB1351, 0x60 WUSB3801, 0x34 speaker amplifier, 0x21 FUSB303
#          (alternative to the WUSB3801; one of the two is fitted)
# SCL/SDA GPIO numbers per bus: scl-gpio-id / sda-gpio-id of the stock tree.

BUS=4; LOOPS=""; DO_LEGACY=0; DO_KNOBS=0; DO_X=0; HOLD=""
while getopts "b:n:LKXH:" o; do
	case $o in
	b) BUS=$OPTARG ;;
	n) LOOPS=$OPTARG ;;
	L) DO_LEGACY=1 ;;
	K) DO_KNOBS=1 ;;
	X) DO_X=1 ;;
	H) HOLD=$OPTARG ;;
	*) echo "usage: $0 [-b BUS] [-n LOOPS] [-L] [-K] [-X] [-H 'command']"; exit 2 ;;
	esac
done

# Per bus: reference chip with known content, an address with no chip, the
# addresses that are allowed to answer, and the SCL and SDA pins.
case $BUS in
0) : "${REF_ADDR:=0x36}" "${REF_WR=0x00}" "${REF_N:=1}" "${REF_EXP:=0x18|0x12}"
   : "${ABSENT:=0x2a}" "${ALLOWED:=36 37 3e 5d}" "${PINS=83 82}" ;;
1) : "${REF_ADDR:=0x47}" "${REF_WR=0x3e}" "${REF_N:=1}" "${REF_EXP:=0x5f}"
   : "${ABSENT:=0x2a}" "${ALLOWED:=0c 47}" "${REF_LONG:=1}" "${PINS=84 81}" ;;
2) : "${REF_ADDR:=0x10}" "${REF_WR=0x00 0x00}" "${REF_N:=2}" "${REF_EXP:=0x08 0xd1}"
   : "${OTH_ADDR=0x2d}" "${OTH_WR=0x00 0x00}" "${OTH_N:=2}" "${OTH_EXP:=0x48 0x7b}"
   : "${ABSENT:=0x2a}" "${ALLOWED:=0c 10 2d 50 51 60}" "${PINS=103 104}" ;;
3) : "${REF_CMD=/root/nfc_ir_fp/bin/nfc_chipcheck -b 3 -a 0x28 -e 159 -f 17 -i 9}"
   : "${REF_ADDR:=0x28}" "${UNBIND=3-0028}"
   : "${ABSENT:=0x2a}" "${ALLOWED:=08 28}" "${PINS=50 51}" ;;
4) : "${REF_ADDR:=0x51}" "${REF_WR=0x00 0x00}" "${REF_N:=8}"
   : "${REF_EXP:=0x01 0x07 0x14 0x04 0x1d 0x0f 0x2d 0x18}"
   : "${ABSENT:=0x2a}" "${ALLOWED:=10 18 36 37 50 51 52}" "${REF_LONG:=1}"
   : "${PINS=105 106}" "${MAKER:=0x50 0x51 0x52}"
   # 0x20-0x22 hung at 0x22 on the phone, 0x08-0x21 did not; the others tell
   # "the transfer after 0x21" from "the second transfer after 0x20"
   : "${XSCANS=0x20-0x22 0x21-0x22 0x20-0x21 0x22-0x23}" ;;
7) : "${REF_ADDR:=0x60}" "${REF_WR=0x01}" "${REF_N:=1}" "${REF_EXP:=any}"
   : "${ABSENT:=0x2a}" "${ALLOWED:=21 34 55 60}" "${PINS=175 176}" ;;
*) : "${REF_ADDR:?set REF_ADDR for bus $BUS}" "${REF_WR=}" "${REF_N:=1}" "${REF_EXP:=any}"
   : "${ABSENT:=0x2a}" "${ALLOWED:=}" "${PINS=}" ;;
esac

: "${REF_CMD=}" "${REF_WR=}" "${REF_N:=1}" "${REF_EXP:=any}"
: "${REF_LONG:=0}"	# 1 = a longer read begins with the same bytes
: "${OTH_ADDR=}" "${OTH_WR=}" "${OTH_N:=1}" "${OTH_EXP:=}"
: "${UNBIND=}"
: "${XSCANS=}"		# short scans for -X, the first is the one expected to hang
: "${MAKER=}"		# EEPROMs whose byte 0x0001 is the module maker
if [ -z "$LOOPS" ]; then
	if [ -n "$REF_CMD" ]; then LOOPS=5; else LOOPS=20; fi
fi
PARM=${PARM:-/sys/module/i2c_mt6768/parameters}
SYSI2C=${SYSI2C:-/sys/bus/i2c/devices}
DBG=${DBG:-/sys/kernel/debug}
KMSG=${KMSG:-/dev/kmsg}
RING=$DBG/i2c/i2c-$BUS/xfer_ring
TMP=${TMPDIR:-/tmp}/i2c_vnd_test.$$
FAILS=0; WARNS=0
warn() { echo "WARN: $*"; WARNS=$((WARNS + 1)); }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }
info() { echo "INFO: $*"; }
now_ms() { echo $(($(date +%s%N) / 1000000)); }
ind() { sed 's/^/      /'; }
# the driver's lines since the start of this run; "ring" lines repeat earlier
# transfers and are left out where lines are counted
drvall() { dmesg | sed -n "/$MARK/,\$p" | grep "i2c-mt6768 ${DEV:+$DEV:}"; }
tmo_lines() { drvall | grep -v " ring " | grep "ret=-110"; }
hold_state() {
	if [ -z "$HOLD_PID" ]; then echo "no -H command"
	elif kill -0 "$HOLD_PID" 2> /dev/null; then echo "the -H command is still running"
	else echo "the -H command has ENDED (the chips may be unpowered)"; fi
}
drvlog() { drvall | grep -v " ring " | tail -n "${1:-3}" | ind; }

defaults() {
	echo 0 > $PARM/legacy; echo 1 > $PARM/irq_sel; echo 0 > $PARM/ack_irq
	echo 8 > $PARM/fifo_max; echo 0 > $PARM/rs_trig; echo 1 > $PARM/hw_timeout
	echo 0 > $PARM/timeout_en; echo 1 > $PARM/mcu_intr
	echo 0 > $PARM/ibi; echo 0x7f > $PARM/recover
}

# xfer <limit ms> <i2ctransfer arguments...>: sets OUT, RC, MS
xfer() {
	lim=$1; shift
	t0=$(now_ms)
	OUT=$(timeout 5 i2ctransfer -f -y "$BUS" "$@" 2>&1); RC=$?
	MS=$(($(now_ms) - t0))
	[ "$MS" -le "$lim" ] || RC=slow
}

# the reference: sets OUT, RC, MS. A command gets 3 s more than a transfer.
ref_read() {
	if [ -n "$REF_CMD" ]; then
		t0=$(now_ms)
		timeout 20 sh -c "$REF_CMD" > "$TMP/ref" 2>&1; RC=$?
		OUT=$(tail -1 "$TMP/ref")
		MS=$(($(now_ms) - t0))
		[ "$MS" -le $(($1 + 6000)) ] || RC=slow
	elif [ -n "$REF_WR" ]; then
		# shellcheck disable=SC2086
		xfer "$1" "w$(echo $REF_WR | wc -w | tr -d ' ')@$REF_ADDR" $REF_WR "r$REF_N"
	else
		xfer "$1" "r$REF_N@$REF_ADDR"
	fi
}

ref_ok() {
	[ "$RC" = 0 ] || return 1
	[ -z "$REF_CMD" ] || return 0
	case $REF_EXP in
	any) [ -n "$REF_FIRST" ] && [ "$OUT" = "$REF_FIRST" ] ;;
	*) echo "$OUT" | grep -qxE "$REF_EXP" ;;
	esac
}

# After a control: the reference must work at the first attempt. Sets TRY to
# the attempt that worked (1..3) or to "none".
ref_tries() {
	TRY=none
	for t in 1 2 3; do
		ref_read 2500
		if ref_ok; then TRY=$t; break; fi
	done
}

# Number of the next transfer of this bus, empty without the ring file
ring_next() {
	[ -r "$RING" ] || return 0
	sed -n '1s/.*: \([0-9]*\) transfers.*/\1/p' "$RING"
}

# ring_since <number>: the records of the transfers from that number on
ring_since() {
	[ -r "$RING" ] && [ -n "$1" ] || return 0
	awk -v n="$1" '/^#/ { next }
		{ s = $NF; sub(/^#/, "", s); if (s + 0 >= n + 0) print }' "$RING"
}

# ring_brief <number>: counts, and in full every record that is neither a
# success nor a NACK together with the one before it
ring_brief() {
	ring_since "$1" | awk '
		{ n++; r = ""; for (i = 1; i <= NF; i++) if ($i ~ /^ret=/) r = substr($i, 5)
		  if (r == "0") ok++; else if (r == "-6") nack++;
		  else { other++; if (prev != "") print "      " prev; print "      " $0; prev = ""; next }
		  prev = $0 }
		END { if (n) printf "      ring: %d transfers: %d ok, %d NACK, %d other\n", n, ok, nack, other }'
}

# Level of SCL and SDA as the pin controller reads them: raw lines of
# /sys/kernel/debug/pinctrl/*/pins and, parsed from "NNN: MDOI...", the input bit
pins() {
	[ -n "$PINS" ] || { echo "      pins: no GPIO numbers for bus $BUS (set PINS='scl sda')"; return; }
	found=0; lv=""
	for f in "$DBG"/pinctrl/*/pins; do
		[ -r "$f" ] || continue
		for p in $PINS; do
			l=$(grep "^pin $p " "$f") || continue
			found=1
			echo "      $l"
			lv="$lv $(echo "$l" | sed -n 's/.* [0-9][0-9][0-9]: \([0-9]\)[0-9][0-9]\([0-9]\).*/mode=\1,in=\2/p')"
		done
	done
	if [ "$found" = 1 ]; then
		# shellcheck disable=SC2086
		set -- $lv
		echo "      pins: SCL(${PINS% *}) ${1:-?}  SDA(${PINS#* }) ${2:-?}   (in=1 high, in=0 held low)"
	else
		echo "      pins: no $DBG/pinctrl/*/pins (debugfs not mounted?)"
	fi
}

# the interrupt of the controller: its count, the driver's count of interrupts
# it could not handle, and whether the kernel gave up on the interrupt
irqstate() {
	grep -i "i2c" /proc/interrupts 2> /dev/null | ind
	[ ! -r "$RING" ] || head -1 "$RING" | ind
	dmesg | grep -i "nobody cared\|Disabling IRQ" | tail -2 | ind
}

# hang <label> <command...>: run the command; if it is still running after
# HD seconds and again 0.3 s later (a transfer that hangs waits 2 s) print the
# pin levels meanwhile. Sets OUT, RC, MS (the time the command itself took).
HD=0.06
hang() {
	lbl=$1; shift
	( t0=$(now_ms); "$@" > "$TMP/out" 2>&1; rc=$?
	  echo $(($(now_ms) - t0)) > "$TMP/ms"; echo $rc > "$TMP/rc" ) &
	hp=$!
	sleep "$HD"
	if [ ! -s "$TMP/rc" ]; then
		echo "      $lbl: still running after $HD s, pins meanwhile:"
		pins
		sleep 0.3
		if [ ! -s "$TMP/rc" ]; then
			echo "      $lbl: still running 0.3 s later, pins meanwhile:"
			pins
		fi
	fi
	wait "$hp"
	OUT=$(cat "$TMP/out"); RC=$(cat "$TMP/rc"); MS=$(cat "$TMP/ms")
	rm -f "$TMP/out" "$TMP/rc" "$TMP/ms"
}

# what one transfer did, from its result: sets WHAT (and W1: the first word)
what() {
	case "$RC:$OUT" in
	0:*) W1=ACK; WHAT="ACK ($OUT)" ;;
	*"No such device"*) W1=NACK; WHAT="NACK" ;;
	*"timed out"*) W1=TIMEOUT; WHAT="TIMEOUT" ;;
	*) W1=OTHER; WHAT="rc=$RC '$OUT'" ;;
	esac
	WHAT="$WHAT, ${MS} ms"
}

cleanup() {
	trap - EXIT INT TERM
	defaults
	echo 1 > $PARM/trace
	[ -z "$HOLD_PID" ] || { kill "$HOLD_PID" 2>/dev/null; wait "$HOLD_PID" 2>/dev/null; }
	[ -z "$REBIND" ] || echo "$UNBIND" > "$REBIND/bind" 2> /dev/null
	rm -rf "$TMP"
}

command -v i2ctransfer > /dev/null && command -v i2cdetect > /dev/null ||
	{ echo "FAIL: i2c-tools are not installed"; exit 2; }
[ -d $PARM ] || { echo "FAIL: i2c-mt6768.ko is not loaded"; exit 2; }
[ -e $PARM/recover ] || { echo "FAIL: this i2c-mt6768.ko is the first build (no 'recover' parameter); load the new one"; exit 2; }

# 1: who drives the bus
NAME=$(cat "$SYSI2C/i2c-$BUS/name" 2>/dev/null)
if [ "$NAME" = i2c-mt6768 ]; then
	pass "1 bus $BUS is driven by i2c-mt6768"
	dmesg | grep "i2c-mt6768.*i2c-$BUS:" | tail -1 | ind
else
	echo "FAIL: 1 bus $BUS is driven by '$NAME', not by i2c-mt6768 (wrong device tree?)"
	exit 2
fi

HOLD_PID=""; REBIND=""
mkdir -p "$TMP"
trap cleanup EXIT
trap 'exit 130' INT TERM
[ -r "$RING" ] || mount -t debugfs none "$DBG" 2> /dev/null
[ -r "$RING" ] || info "no $RING: the ring of transfers is not shown (debugfs not mounted)"

# the device of this bus, to pick its lines from the kernel log
DEV=${DEVNAME:-}
[ -n "$DEV" ] || DEV=$(basename "$(dirname "$(readlink -f "$SYSI2C/i2c-$BUS")")")
case $DEV in *.i2c) ;; *) DEV=$(sed -n '1s/^# \([^ :]*\):.*/\1/p' "$RING" 2> /dev/null) ;; esac
case $DEV in *.i2c) ;; *) DEV=$(dmesg | sed -n "s/.*i2c-mt6768 \([^ :]*\): i2c-$BUS:.*/\1/p" | tail -1) ;; esac
case $DEV in *.i2c) ;; *) DEV=""; info "device name of bus $BUS not found: the log lines of every bus of the module are counted" ;; esac

defaults
echo 2 > $PARM/trace
MARK="i2c_vnd_test $$ start"
echo "$MARK" > "$KMSG" 2>/dev/null

if [ -n "$UNBIND" ] && [ -e "$SYSI2C/$UNBIND/driver" ]; then
	REBIND=$(readlink -f "$SYSI2C/$UNBIND/driver")
	echo "$UNBIND" > "$REBIND/unbind"
	info "driver of $UNBIND unbound for the test (bound again at the end)"
fi
if [ -n "$HOLD" ]; then
	sh -c "$HOLD" > "$TMP.hold.log" 2>&1 &
	HOLD_PID=$!
	sleep 3
fi

# 2: the reference chip
REF_FIRST=""
ref_read 500; REF_FIRST=$OUT
if [ "$REF_EXP" = any ] && [ -z "$REF_CMD" ]; then ref_read 500; fi
if ref_ok; then
	pass "2 reference $REF_ADDR on bus $BUS: $OUT (${MS} ms)"
else
	if [ -n "$REF_CMD" ]; then EXPTXT="exit code 0 of: $REF_CMD"; else EXPTXT=$REF_EXP; fi
	fail "2 reference $REF_ADDR on bus $BUS: rc=$RC '$OUT' (${MS} ms), expected '$EXPTXT'"
	drvlog 2
	echo "      Is the chip powered? Bus 4: -H '/root/cam/cam_test.sh front 1 900 none'; bus 2: -H with a capture from the main camera"
fi
REF_SHORT=$OUT

# the same through DMA: none of the reads above or below is longer than 8 bytes
echo 0 > $PARM/fifo_max
ref_read 500
if ref_ok; then
	pass "2 the same through DMA (fifo_max=0): $OUT (${MS} ms)"
else
	fail "2 reference through DMA (fifo_max=0): rc=$RC '$OUT' (${MS} ms)"
	drvlog 2
fi
echo 8 > $PARM/fifo_max

# a long read (FIFO write, DMA read in one transaction) begins with the same bytes
if [ "$REF_LONG" = 1 ] && [ -z "$REF_CMD" ]; then
	SAVE_N=$REF_N; REF_N=$((REF_N + 24))
	ref_read 500
	REF_N=$SAVE_N
	case "$OUT" in
	"$REF_SHORT "*) [ "$RC" = 0 ] && pass "2 long read of $((SAVE_N + 24)) bytes begins with the same bytes (${MS} ms)" ||
		fail "2 long read: rc=$RC (${MS} ms)" ;;
	*) fail "2 long read of $((SAVE_N + 24)) bytes: rc=$RC '$OUT' (${MS} ms)"; drvlog 2 ;;
	esac
fi

# 3: an absent address must not answer (the one NACK line that is logged)
echo 3 > $PARM/trace
xfer 500 "r4@$ABSENT"
echo 2 > $PARM/trace
if [ "$RC" != 0 ] && [ "$RC" != slow ]; then
	pass "3 read from absent $ABSENT fails: ${OUT##*: } (${MS} ms)"
else
	fail "3 read from absent $ABSENT: rc=$RC '$OUT' (${MS} ms); must fail with 'No such device or address' within 500 ms"
fi
drvlog 1

# 4: a failed transfer, then a real one at once
BAD=0; i=0; O_ID=0; O_NACK=0; O_ODD=0
refchk() {
	ref_read 500
	ref_ok && return
	BAD=$((BAD + 1)); echo "      loop $i: reference after $1: rc=$RC '$OUT' ${MS} ms"
	[ "$BAD" -gt 3 ] || { drvlog 3; pins; }
}
while [ "$i" -lt "$LOOPS" ]; do
	i=$((i + 1))
	xfer 500 "r1@$ABSENT"
	[ "$RC" != 0 ] && [ "$RC" != slow ] || { BAD=$((BAD + 1)); echo "      loop $i: absent read rc=$RC '$OUT' ${MS} ms"; }
	refchk "NACKed read"
	xfer 500 "w1@$ABSENT" 0x00
	[ "$RC" != 0 ] && [ "$RC" != slow ] || { BAD=$((BAD + 1)); echo "      loop $i: absent write rc=$RC '$OUT' ${MS} ms"; }
	refchk "NACKed write"
	# a long absent read goes through DMA
	xfer 500 "r16@$ABSENT"
	[ "$RC" != 0 ] && [ "$RC" != slow ] || { BAD=$((BAD + 1)); echo "      loop $i: absent 16-byte read rc=$RC '$OUT' ${MS} ms"; }
	refchk "NACKed DMA read"
	# the second chip: powered it gives its ID, unpowered it must be a NACK;
	# whatever it does, the reference must work right after
	if [ -n "$OTH_ADDR" ]; then
		# shellcheck disable=SC2086
		xfer 500 "w$(echo $OTH_WR | wc -w | tr -d ' ')@$OTH_ADDR" $OTH_WR "r$OTH_N"
		what
		if [ "$RC" = 0 ] && [ "$OUT" = "$OTH_EXP" ]; then O_ID=$((O_ID + 1))
		elif [ "$W1" = NACK ]; then O_NACK=$((O_NACK + 1))
		else
			O_ODD=$((O_ODD + 1)); BAD=$((BAD + 1))
			echo "      loop $i: second chip $OTH_ADDR: $WHAT (neither its ID '$OTH_EXP' nor a NACK)"; drvlog 3; pins
		fi
		refchk "the read from the second chip $OTH_ADDR"
	fi
done
OTH_TXT=""
[ -z "$OTH_ADDR" ] || OTH_TXT=", read from second chip $OTH_ADDR ($O_ID x its ID, $O_NACK x NACK, $O_ODD x other)"
if [ "$BAD" = 0 ]; then
	pass "4 $LOOPS x (absent read, absent write, absent 16-byte read$OTH_TXT, each followed by the reference)"
else
	fail "4 failed-then-real transfer: $BAD bad steps in $LOOPS loops$OTH_TXT"
fi

# 5: i2cdetect shows only real chips and leaves the bus working
N5=$(ring_next)
HD=0.4		# a scan without a hang is over long before
hang "scan" timeout 60 i2cdetect -y -r "$BUS"
HD=0.06
DET=$OUT; DRC=$RC; DMS=$MS
# cells are 3 characters wide from column 5; "UU" = a driver holds the address
ANSWER=$(echo "$DET" | awk 'NR > 1 { row = substr($1, 1, 1);
	for (i = 0; i < 16; i++) { cell = substr($0, 5 + i * 3, 2);
		if (cell ~ /^[0-9a-f][0-9a-f]$/) printf "%s ", cell;
		else if (cell == "UU") printf "%s%x ", row, i } }')
EXTRA=""
for a in $ANSWER; do
	case " $ALLOWED " in *" $a "*) ;; *) EXTRA="$EXTRA $a" ;; esac
done
ref_tries
if [ "$DRC" = 0 ] && [ -z "$EXTRA" ] && [ "$TRY" = 1 ]; then
	pass "5 i2cdetect -r $BUS (${DMS} ms): answering: ${ANSWER:-none}; allowed: $ALLOWED; the reference works right after"
else
	fail "5 i2cdetect -r $BUS rc=$DRC (${DMS} ms): unexpected addresses:${EXTRA:- none} (answering: $ANSWER); reference after the scan: attempt $TRY"
	echo "$DET" | ind
fi
ring_brief "$N5"

# 6: no timeout and no recovery in the log of this run
TMO=$(tmo_lines | wc -l | tr -d ' ')
RCV=$(drvall | grep -c ": recover ")
if [ "$TMO" = 0 ] && [ "$RCV" = 0 ]; then
	pass "6 no transfer timed out, no recovery was needed"
else
	fail "6 $TMO transfers timed out, $RCV recoveries; the failed transfers, those before them (ring) and the recoveries:"
	drvall | tail -60 | ind
	echo "      interrupt of the controller:"
	irqstate
fi

# the module maker byte of each EEPROM (not part of the verdict)
for a in $MAKER; do
	xfer 500 "w2@$a" 0x00 0x01 r1
	case "$RC:$OUT" in
	0:0x07 | 0:0x01) info "EEPROM $a byte 0x0001 (module maker) = $OUT, one of the two values the vendor sensor drivers accept (0x07, 0x01)" ;;
	0:*) info "EEPROM $a byte 0x0001 = $OUT: not 0x07 or 0x01, so not what the vendor sensor drivers expect there" ;;
	*) info "EEPROM $a does not answer: ${OUT##*: }" ;;
	esac
done

if [ "$FAILS" = 0 ]; then VERDICT="RESULT: PASS"; else VERDICT="RESULT: FAIL ($FAILS)"; fi
[ "$DO_LEGACY$DO_KNOBS$DO_X" = 000 ] || echo "steps 1-6: $VERDICT; the lines below are controls and do not change it"

# X: what makes a transfer hang, and what holds the bus then
if [ "$DO_X" = 1 ]; then
	# xscan <first> <last>: i2cdetect over the range (transfers back to back in
	# one process), the pins while one of them hangs. Sets N (first transfer),
	# SMS, STMO (the addresses that timed out)
	xscan() {
		N=$(ring_next); TB=$(tmo_lines | wc -l)
		hang "scan $1-$2" timeout 30 i2cdetect -y -r "$BUS" "$1" "$2"
		SMS=$MS
		STMO=$(tmo_lines | tail -n +$((TB + 1)) | sed -n 's/.* a=\([0-9a-f]*\) .*/ 0x\1/p' | tr -d '\n')
	}
	ring_last() { [ ! -r "$RING" ] || tail -n "$1" "$RING" | grep -v "^#" | ind; }
	defaults; echo 2 > $PARM/trace
	echo "X: bus $BUS; $(hold_state); the records are those of $RING"
	echo "   X0 at rest:"
	pins
	for a in $MAKER; do
		xfer 500 "r1@$a"; what; echo "      r1@$a: $WHAT"
	done

	# X1: short scans. Which of them hang, and at which address
	REPRO=""
	for r in $XSCANS; do
		xscan "${r%-*}" "${r#*-}"
		info "X1 scan $r (${SMS} ms): timed out at:${STMO:- none}; $(hold_state)"
		ring_since "$N" | ind
		[ -z "$STMO" ] || [ -n "$REPRO" ] || REPRO=$r
	done

	# X2: every address read once, a process each (some ms apart), each
	# followed by a read of the absent address
	SELF=""; TRIG=""; a=8
	while [ "$a" -le 119 ]; do
		h=$(printf '%02x' "$a"); a=$((a + 1))
		[ "0x$h" != "$ABSENT" ] || continue
		[ ! -e "$SYSI2C/$BUS-00$h" ] || continue	# a chip with a node: left alone
		xfer 2500 "r1@0x$h"; what
		case $W1 in ACK | NACK) ;; *) SELF="$SELF 0x$h"; echo "      r1@0x$h itself: $WHAT"; ring_last 4 ;; esac
		xfer 2500 "r1@$ABSENT"; what
		[ "$W1" = NACK ] || { TRIG="$TRIG 0x$h"; echo "      after r1@0x$h the read of $ABSENT: $WHAT"; ring_last 4; }
	done
	info "X2 single reads: failed other than by a NACK:${SELF:- none}; made the next read (of $ABSENT) fail so:${TRIG:- none}; $(hold_state)"

	# the scan to examine: the first that hung; else the first of the list
	# (bus 4: the one that hung on the phone); else the address found by X2
	if [ -z "$REPRO" ]; then
		REPRO=${XSCANS%% *}
		T=${TRIG# }; T=${T%% *}
		[ -n "$REPRO" ] || [ -z "$T" ] || REPRO=$T-$(printf '0x%02x' $((T + 1)))
		[ -z "$REPRO" ] || info "X no scan hung in this state; the runs below use $REPRO all the same"
	fi

	if [ -n "$REPRO" ]; then
		A=${REPRO%-*}; B=${REPRO#*-}; P=$(printf '0x%02x' $((B - 1)))
		if [ $((B)) -gt $((A)) ]; then
			# X3: all but the last address, the pins right after, then the next
			# transfer from a new process
			ref_read 2500
			xscan "$A" "$P"
			echo "      right after the scan $A-$P (${SMS} ms, timed out at:${STMO:- none}), pins:"; pins
			N=$(ring_next)
			hang "r1@$ABSENT after the scan" timeout 5 i2ctransfer -f -y "$BUS" "r1@$ABSENT"; what
			info "X3 scan $A-$P, then from a new process a read of $ABSENT: $WHAT"
			ring_since "$N" | ind

			# X4: one second of rest in between
			ref_read 2500
			xscan "$A" "$P"; sleep 1; N=$(ring_next)
			hang "r1@$ABSENT after 1 s" timeout 5 i2ctransfer -f -y "$BUS" "r1@$ABSENT"; what
			info "X4 scan $A-$P, 1 s of rest, then a read of $ABSENT: $WHAT"
			ring_since "$N" | ind

			# X5: a real chip as the next transfer
			ref_read 2500
			xscan "$A" "$P"; N=$(ring_next)
			ref_read 2500
			if ref_ok; then R="ok (${MS} ms)"; else R="rc=$RC '$OUT' (${MS} ms)"; fi
			info "X5 scan $A-$P, then the reference: $R"
			ring_since "$N" | ind
		fi

		# X6: with the IBI interrupt unmasked: when does INTR_STAT bit 7 come
		# (irq_us = microseconds after START; an address byte takes about 25)
		ref_read 2500
		echo 1 > $PARM/ibi
		xscan "$A" "$B"
		echo 0 > $PARM/ibi
		info "X6 scan $REPRO with ibi=1 (${SMS} ms): timed out at:${STMO:- none}; $(hold_state)"
		ring_since "$N" | ind
		ref_tries; info "X6 reference after it: attempt $TRY"

		# X7: the vendor's recovery alone (recover=7): is it enough after the hang
		echo 7 > $PARM/recover
		xscan "$A" "$B"
		info "X7 scan $REPRO with recover=7, the vendor stages only (${SMS} ms): timed out at:${STMO:- none}; $(hold_state)"
		ring_since "$N" | ind
		ref_tries
		if [ "$TRY" = 1 ]; then
			info "X7 reference after it: ok at the first attempt"
		else
			warn "X7 reference after it with recover=7: attempt $TRY"
		fi
		defaults
	fi

	echo "   X the driver's recovery lines of this part, and its interrupt:"
	drvall | grep ": recover " | tail -12 | ind
	irqstate
	ref_tries
	[ "$TRY" = 1 ] || warn "X reference at the end: attempt $TRY"
	echo "   X read as: SDA or SCL in=0 while a transfer waits (or right after the scan) ="
	echo "   a chip holds the line (no driver can end that; the chip must lose power or get"
	echo "   its clock); both in=1 while it waits = the controller is stuck by itself."
fi

# L: the control. The old code on the same bus must show the old fault, and the
# bus must work again at once after it.
if [ "$DO_LEGACY" = 1 ]; then
	echo "L: $(hold_state)"
	echo 4 > $PARM/trace
	echo 1 > $PARM/legacy
	xfer 2500 "r4@$ABSENT"
	if [ "$RC" = 0 ]; then
		info "L control: legacy=1, read from absent $ABSENT 'succeeds': $OUT (the old fault, as expected)"
	else
		info "L control: legacy=1, read from absent $ABSENT fails: rc=$RC '$OUT' (the old fault is NOT reproduced)"
	fi
	drvlog 1
	ref_read 2500
	info "L control: legacy=1, reference right after: rc=$RC '$OUT' (${MS} ms; the old code timed out once here on bus 4)"
	drvlog 1
	echo 0 > $PARM/legacy
	echo 3 > $PARM/trace
	ref_tries
	if [ "$TRY" = 1 ]; then
		info "L back to the vendor sequence: reference ok at the first attempt: $OUT (${MS} ms)"
	else
		warn "L back to the vendor sequence: reference worked at attempt $TRY (last: rc=$RC '$OUT', ${MS} ms)"
		irqstate
	fi
	drvlog 4
	echo 2 > $PARM/trace
fi

# K: one difference to i2c-mt65xx at a time
if [ "$DO_KNOBS" = 1 ]; then
	echo "K: $(hold_state)"
	for set in "irq_sel=0" "irq_sel=0 ack_irq=1" "ack_irq=1" "fifo_max=0" \
		   "rs_trig=1" "mcu_intr=0" "hw_timeout=0" "ibi=1" \
		   "irq_sel=0 ack_irq=1 fifo_max=0 rs_trig=1 mcu_intr=0 hw_timeout=0"; do
		defaults
		echo 4 > $PARM/trace
		for kv in $set; do echo "${kv#*=}" > "$PARM/${kv%%=*}"; done
		xfer 2500 "r1@$ABSENT"
		if [ "$RC" = 0 ]; then R="NACK LOST (returned $OUT)"; else R="NACK seen (rc=$RC, ${MS} ms)"; fi
		ref_tries
		if [ "$TRY" = 1 ]; then
			info "K $set: $R; reference ok at the first attempt"
		else
			warn "K $set: $R; reference worked at attempt $TRY (last: rc=$RC '$OUT', ${MS} ms)"
		fi
		drvall | grep -v " ring " | grep -v "a=${REF_ADDR#0x} .*ret=0 " | tail -3 | ind
	done
	defaults
	echo 3 > $PARM/trace
	ref_tries
	if [ "$TRY" = 1 ]; then
		info "K back to the defaults: reference ok at the first attempt: $OUT"
	else
		warn "K back to the defaults: reference worked at attempt $TRY (last: rc=$RC '$OUT', ${MS} ms)"
		irqstate
	fi
	drvlog 3
	echo 2 > $PARM/trace
fi

[ "$WARNS" = 0 ] || echo "WARN: $WARNS control steps did not leave the bus working at the first attempt"
echo "$VERDICT"
[ "$FAILS" = 0 ] || exit 1
exit 0
