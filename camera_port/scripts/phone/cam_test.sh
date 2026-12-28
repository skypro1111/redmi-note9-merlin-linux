#!/bin/sh
# Capture raw frames from one camera. Run on the phone after cam_load.sh.
# usage: cam_test.sh front|depth [test pattern 0..4] [frames] [output file | none] [WxH]
#   front: OV13B10 -> seninf pad 2 -> pad 5 -> CAMSV@1a051000
#   depth: OV2680  -> seninf pad 0 -> pad 4 -> CAMSV@1a050000
# Exit code is that of v4l2-ctl (124 = killed by the timeout).
CAM=${1:-front}; PAT=${2:-1}; N=${3:-2}; OUT=${4:-/tmp/$CAM.raw}
case $CAM in
front) SENSOR="ov13b10_merlin 4-0036"; PAD=2; SV=1a051000; CODE=SGRBG10_1X10; FCC=BA10; SIZE=${5:-4208x3120} ;;
depth) SENSOR="ov2680 4-0010"; PAD=0; SV=1a050000; CODE=SBGGR10_1X10; FCC=BG10; SIZE=${5:-1600x1200} ;;
*) echo "unknown camera $CAM"; exit 2 ;;
esac
W=${SIZE%x*}; H=${SIZE#*x}
M=/dev/media0
SD=$(media-ctl -d $M -e "$SENSOR")
VID=$(media-ctl -d $M -e "$SV.camsv video stream")
[ -n "$SD" ] && [ -n "$VID" ] || { echo "media graph incomplete"; exit 2; }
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
[ "$OUT" = none ] || ls -la "$OUT" 2>/dev/null | awk '{print $5, $9}'
exit $rc
