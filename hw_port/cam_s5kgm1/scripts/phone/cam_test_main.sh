#!/bin/sh
# Capture raw frames from the rear main camera (Samsung S5KGM1).
# Run on the phone after the camera modules and s5kgm1.ko are loaded
# (cam_main_id.sh passed). Style and steps of camera_port's cam_test.sh.
# usage: cam_test_main.sh [test pattern 0..4] [frames] [output file | none]
#   S5KGM1 2-0010 -> seninf pad 1 (CSI1) -> pad 6 -> CAMSV@1a052000
#   (default route of mtk_seninf.c for input 1. Routes cannot be changed from
#   user space on this kernel; if the default route table of the driver is
#   changed, set SV= to the CAMSV that input 1 then goes to.)
#   test pattern: 0 off, 1 solid colour, 2 colour bars (the one the vendor
#   driver uses), 3 bars fading to grey, 4 PN9
#   BITS=8 writes one byte per pixel (video node format GRBG).
#   INIT_MODE=0|1|2 selects how the sensor init table is sent (see NOTES.md).
#   PDAF_OFF=1|0 switches the sensor's second CSI-2 stream (phase detection
#   data on virtual channel 1) off / on (see NOTES.md, section 7).
# Expected with the defaults (pattern 2, 2 frames, 10 bit):
#   "main: ... 4000x3000, 5000 bytes per line", v4l2-ctl rc=0, 2 CAMSV
#   interrupts or more, file of 2 * 15000000 bytes (BITS=8: 2 * 12000000).
# Exit code is that of v4l2-ctl (124 = killed by the timeout = no frame).
PAT=${1:-2}; N=${2:-2}; OUT=${3:-/tmp/main.raw}
SENSOR="s5kgm1 2-0010"; PAD=1; SV=${SV:-1a052000}; CODE=SGRBG10_1X10; W=4000; H=3000
if [ "${BITS:-10}" = 8 ]; then FCC=GRBG; else FCC=BA10; fi
M=/dev/media0
SD=$(media-ctl -d $M -e "$SENSOR")
VID=$(media-ctl -d $M -e "$SV.camsv video stream")
[ -n "$SD" ] && [ -n "$VID" ] || { echo "media graph incomplete (sensor '$SD', video '$VID')"; exit 2; }
[ -z "$INIT_MODE" ] || echo "$INIT_MODE" > /sys/module/s5kgm1/parameters/init_mode
[ -z "$PDAF_OFF" ] || echo "$PDAF_OFF" > /sys/module/s5kgm1/parameters/pdaf_off
media-ctl -d $M -V "\"$SENSOR\":0 [fmt:$CODE/${W}x${H}]" || exit 2
media-ctl -d $M -V "\"1a040000.csi\":$PAD [fmt:$CODE/${W}x${H}]" || exit 2
# the source pad of the CAMSV follows its sink pad
media-ctl -d $M -V "\"$SV.camsv\":0 [fmt:$CODE/${W}x${H}]" || exit 2
v4l2-ctl -d $SD -c test_pattern=$PAT || exit 2
v4l2-ctl -d $VID --set-fmt-video=width=$W,height=$H,pixelformat=$FCC || exit 2
BPL=$(v4l2-ctl -d $VID --get-fmt-video | awk '/Bytes per Line/ {print $5}')
echo "main: $SD -> $VID, ${W}x${H}, $BPL bytes per line, pattern $PAT, $N frames, init_mode $(cat /sys/module/s5kgm1/parameters/init_mode), pdaf_off $(cat /sys/module/s5kgm1/parameters/pdaf_off)"
irqs() { grep "$SV" /proc/interrupts | awk '{s=0; for(i=2;i<=9;i++) s+=$i; print s}'; }
irq0=$(irqs); t0=$(date +%s.%N)
LOG=/tmp/cam_test.main.log
# While it streams: the sensor's own frame counter (register 0x0005) must
# change between reads and must not be 0xff. That tells a sensor that does
# not run from a receiver that does not receive. Printed for runs of 90
# frames or more and when the capture timed out.
( sleep 2; for i in 1 2 3; do
	echo "sensor frame counter: $(i2ctransfer -f -y 2 w2@0x10 0x00 0x05 r1 2>&1)"; sleep 0.11
  done ) > /tmp/cam_test.main.fc 2>&1 &
if [ "$OUT" = none ]; then
	timeout $((20 + N)) v4l2-ctl -d $VID --stream-mmap=3 --stream-count=$N > $LOG 2>&1
else
	rm -f "$OUT"
	timeout $((20 + N)) v4l2-ctl -d $VID --stream-mmap=3 --stream-count=$N --stream-to="$OUT" > $LOG 2>&1
fi
rc=$?
t1=$(date +%s.%N); irq1=$(irqs)
wait
tr '\r' '\n' < $LOG | grep -E "fps|error|rror|fail" | tail -2
echo "v4l2-ctl rc=$rc, $(awk -v a=$t0 -v b=$t1 'BEGIN{printf "%.1f", b-a}') s, CAMSV interrupts $((irq1 - irq0))"
# only meaningful when the stream was still on 2 s after the start
if [ $rc != 0 ] || [ $N -ge 90 ]; then cat /tmp/cam_test.main.fc; fi
[ "$OUT" = none ] || ls -la "$OUT" 2>/dev/null | awk '{print $5, $9}'
dmesg | tail -5 | grep -E "s5kgm1|camsv|seninf" || true
exit $rc
