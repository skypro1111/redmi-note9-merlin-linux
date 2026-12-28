#!/bin/sh
# Tests for the ultrawide (S5K4H7) and macro (GC02M1) cameras. Run on the
# phone, as root, from the directory that holds s5k4h7.ko and gc02m1.ko.
# Same style as camera_port/scripts/phone/cam_test.sh. Which device tree each
# step needs is written in ../../NOTES.md, section 7.
#
#   cam_uw_macro_test.sh id
#       Load the two sensor modules and check that each bound to its chip.
#       Binding includes the chip ID comparison, so on this I2C controller
#       (no NACK, made-up bytes from an absent chip) it is the only proof
#       that the sensor is powered, clocked and out of reset.
#       Pass: "PASS uw", "PASS macro", exit 0.
#
#   cam_uw_macro_test.sh uw|macro [test pattern] [frames] [output file | none]
#       Capture raw frames. Test pattern first: uw 2 = colour bars,
#       macro 1 = the chip's only pattern; 0 = real scene.
#       uw:    S5K4H7 -> seninf pad 2 -> pad 5 -> CAMSV@1a051000
#              3264x2448, Bayer GRBG, 10 bit packed: 4080 bytes per line,
#              9987840 bytes per frame
#       macro: GC02M1 -> seninf pad 3 -> pad 7 -> CAMSV@1a053000
#              1600x1200, Bayer RGGB, 10 bit packed: 2000 bytes per line,
#              2400000 bytes per frame
#       BITS=8 selects 8-bit output (3264 / 1600 bytes per line).
#       Exit code is that of v4l2-ctl (124 = killed by the timeout).
cd "$(dirname "$0")" || exit 1
CAM=${1:-id}

# i2c device (bus-addr) bound to a driver, empty if none
bound() { ls /sys/bus/i2c/drivers/$1 2>/dev/null | grep -E '^[0-9]+-[0-9a-f]{4}$' | head -1; }

if [ "$CAM" = id ]; then
	rc=0
	[ -e /sys/module/v4l2_cci ] || insmod /usr/local/lib/camera/$(uname -r)/v4l2-cci.ko ||
		{ echo "v4l2-cci.ko is not loaded and not found"; exit 2; }
	# s5k4h7 needs the clock pin GPIO108, which the front sensor node muxes
	# (except with the uw device tree, where the s5k4h7 node does it)
	[ -e /sys/bus/i2c/drivers/ov13b10_merlin ] ||
		echo "note: ov13b10_merlin is not loaded; s5k4h7 needs it for its clock pin unless this is the uw device tree"
	for m in s5k4h7 gc02m1; do
		[ -e /sys/module/$m ] || insmod ./$m.ko || { echo "insmod $m FAILED"; rc=1; }
		sleep 0.7
	done
	sleep 1
	for p in "uw s5k4h7 0x487b" "macro gc02m1 0x02e0"; do
		set -- $p
		dev=$(bound $2)
		if [ -n "$dev" ]; then
			echo "PASS $1: $2 bound to $dev (chip ID $3 read and compared)"
		else
			echo "FAIL $1: $2 did not bind"
			rc=1
		fi
	done
	dmesg | grep -E "s5k4h7|gc02m1" | tail -8
	exit $rc
fi

case $CAM in
uw)    DRV=s5k4h7; PAD=2; SV=1a051000; CODE=SGRBG10_1X10; FCC=BA10; FCC8=GRBG; W=3264; H=2448; PAT=${2:-2} ;;
macro) DRV=gc02m1; PAD=3; SV=1a053000; CODE=SRGGB10_1X10; FCC=RG10; FCC8=RGGB; W=1600; H=1200; PAT=${2:-1} ;;
*) echo "usage: $0 id | uw|macro [pattern] [frames] [file|none]"; exit 2 ;;
esac
N=${3:-2}; OUT=${4:-/tmp/$CAM.raw}
[ "${BITS:-10}" = 8 ] && FCC=$FCC8
DEV=$(bound $DRV)
[ -n "$DEV" ] || { echo "$DRV is not bound: run '$0 id' first"; exit 2; }
SENSOR="$DRV $DEV"
M=/dev/media0
SD=$(media-ctl -d $M -e "$SENSOR")
VID=$(media-ctl -d $M -e "$SV.camsv video stream")
[ -n "$SD" ] && [ -n "$VID" ] || { echo "media graph incomplete (is \"$SENSOR\" linked to the seninf in this device tree?)"; exit 2; }
media-ctl -d $M -V "\"$SENSOR\":0 [fmt:$CODE/${W}x${H}]" || exit 2
media-ctl -d $M -V "\"1a040000.csi\":$PAD [fmt:$CODE/${W}x${H}]" || exit 2
# the source pad of the CAMSV follows its sink pad
media-ctl -d $M -V "\"$SV.camsv\":0 [fmt:$CODE/${W}x${H}]" || exit 2
v4l2-ctl -d $SD -c test_pattern=$PAT || exit 2
v4l2-ctl -d $VID --set-fmt-video=width=$W,height=$H,pixelformat=$FCC || exit 2
BPL=$(v4l2-ctl -d $VID --get-fmt-video | awk '/Bytes per Line/ {print $5}')
echo "$CAM: $SD -> $VID, ${W}x${H}, $BPL bytes per line, pattern $PAT, $N frames"
irqs() { grep "$SV" /proc/interrupts | awk '{s=0; for(i=2;i<=9;i++) s+=$i; print s}'; }
irq0=$(irqs); t0=$(date +%s.%N)
LOG=/tmp/cam_test.$CAM.log
if [ "$OUT" = none ]; then
	timeout $((20 + N)) v4l2-ctl -d $VID --stream-mmap=3 --stream-count=$N > $LOG 2>&1
else
	rm -f "$OUT"
	timeout $((20 + N)) v4l2-ctl -d $VID --stream-mmap=3 --stream-count=$N --stream-to="$OUT" > $LOG 2>&1
fi
rc=$?
t1=$(date +%s.%N); irq1=$(irqs)
tr '\r' '\n' < $LOG | grep -E "fps|error|rror|fail" | tail -2
echo "v4l2-ctl rc=$rc, $(awk -v a=$t0 -v b=$t1 'BEGIN{printf "%.1f", b-a}') s, CAMSV interrupts $((irq1 - irq0))"
if [ "$OUT" != none ] && [ -s "$OUT" ]; then
	SZ=$(stat -c %s "$OUT"); FR=$((BPL * H))
	echo "$SZ bytes in $OUT = $((SZ / FR)) frames of $FR bytes, remainder $((SZ % FR))"
	# A test pattern is static: every frame must have the same checksum
	i=0; while [ $i -lt $((SZ / FR)) ]; do
		dd if="$OUT" bs=$FR skip=$i count=1 2>/dev/null | md5sum | cut -c1-12
		i=$((i + 1))
	done | sort | uniq -c | awk '{print "  " $1 " frame(s) with md5 " $2}'
fi
dmesg | tail -5 | grep -E "camsv|seninf|$DRV|csi" || true
exit $rc
