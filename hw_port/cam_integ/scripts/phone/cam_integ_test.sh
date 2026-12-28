#!/bin/sh
# Tests of hw_port/cam_integ. Run on the phone as root, from a directory that holds this script,
# camera-test and camera-photo (the versions of tools/ here) and, for the steps that need them,
# dw9719.ko and mtk-seninf.ko. Every step prints PASS / FAIL lines and "RESULT <step>: PASS|FAIL";
# exit code 0 = pass. Which device tree each step needs: NOTES.md section 7.
#
#   pre          read only: what this boot has (tree, modules, media graph, torch LED, pins)
#   photo CAM    colour bars, then a real picture with the automatic exposure -> /tmp/CAM.jpg
#                CAM = main | macro | uw | front | depth
#   mux          front and ultrawide in turn, three rounds, no reboot ("mux" tree)
#   flash        main camera at a fixed exposure, torch off and on: the picture must get brighter
#   pdaf         main sensor with its phase detection stream on and the receiver filter on
#                (needs mtk-seninf.ko of out/ loaded: it has the parameter di_filter)
#   af-id        load dw9719.ko, check that the coil driver chip answered, check i2c2 afterwards
#   af           focus sweep of the main camera -> /tmp/main_focus.jpg
cd "$(dirname "$0")" || exit 1
PATH="$PWD:$PATH"
STEP=${1:-pre}
M=/dev/media0
BASE=/sys/firmware/devicetree/base
MUX=csi2-mux
rc=0
pass() { echo "PASS  $*"; }
fail() { echo "FAIL  $*"; rc=1; }
result() { [ $rc = 0 ] && echo "RESULT $STEP: PASS" || echo "RESULT $STEP: FAIL"; exit $rc; }
have() { [ -e "$(media-ctl -d $M -e "$1" 2>/dev/null)" ]; }
# level of one GPIO as gpiolib sees it (debugfs), "?" if debugfs is not there
gpio() {
	[ -r /sys/kernel/debug/gpio ] || { echo "?"; return; }
	awk -v n="gpio-$1" '$1 == n {print ($0 ~ / hi( |$)/) ? "hi" : "lo"; f=1; exit} END {if (!f) print "?"}' /sys/kernel/debug/gpio
}
# camera-test with frames counted by the CAMSV interrupt: rc 0 = all frames arrived
frames() { camera-test "$1" "$2" "${3:-2}" none > /tmp/cam_integ.$1.log 2>&1; r=$?; tail -2 /tmp/cam_integ.$1.log | sed 's/^/      /'; return $r; }
i2c2_alive() { # the main sensor answers on i2c2: two test pattern frames
	frames main 2 2 && pass "i2c2 alive: main sensor streams 2 frames" || fail "main sensor does not stream: i2c2 dead? (dmesg: -110 on 2-0010)"
}

case $STEP in
pre)
	echo "kernel $(uname -r), tree: $(tr -d '\0' < $BASE/model 2>/dev/null)"
	[ -d $BASE/$MUX ] && echo "tree has /$MUX (front / ultrawide mux)" || echo "tree has no /$MUX"
	[ -d $BASE/soc/i2c@11009000/actuator@c ] && echo "tree has the focus coil node 2-000c" || echo "tree has no focus coil node"
	[ -e $BASE/soc/i2c@11009000/camera@10/lens-focus ] && echo "main sensor has lens-focus" || echo "main sensor has no lens-focus"
	for d in 4-0036 4-0010 2-0010 4-0037 2-002d 2-000c; do
		[ -e /sys/bus/i2c/devices/$d ] || continue
		echo "i2c $d: $(basename "$(readlink /sys/bus/i2c/devices/$d/driver 2>/dev/null)" 2>/dev/null || echo "no driver")"
	done
	for e in "ov13b10_merlin 4-0036" "ov2680 4-0010" "s5kgm1 2-0010" "gc02m1 4-0037" "s5k4h7 2-002d" "$MUX" "dw9719 2-000c"; do
		have "$e" && echo "media entity '$e': $(media-ctl -d $M -e "$e")" || echo "media entity '$e': absent"
	done
	media-ctl -d $M -p 2>/dev/null | grep -E "^- entity|-> |<- " | grep -B1 -A3 -E "$MUX|1a040000.csi" | head -60
	echo "GPIO3 (switch enable, low = on) $(gpio 3), GPIO4 (low = front, high = ultrawide) $(gpio 4), GPIO152 (torch) $(gpio 152), GPIO153 $(gpio 153)"
	grep -E "pin 108 " /sys/kernel/debug/pinctrl/*/pinmux-pins 2>/dev/null | sed 's/^/clock pin: /'
	L=/sys/class/leds/white:torch
	[ -e $L/brightness ] && echo "torch LED: brightness $(cat $L/brightness) of $(cat $L/max_brightness)" || echo "torch LED: absent"
	[ -e /sys/module/mtk_seninf/parameters/di_filter ] && echo "mtk-seninf has di_filter = $(cat /sys/module/mtk_seninf/parameters/di_filter)" || echo "mtk-seninf without di_filter (installed version)"
	echo "s5kgm1 pdaf_off = $(cat /sys/module/s5kgm1/parameters/pdaf_off 2>/dev/null)"
	exit 0
	;;
photo)
	CAM=${2:?camera}
	case $CAM in main|uw) PAT=2 ;; *) PAT=1 ;; esac
	frames $CAM $PAT 2 && pass "$CAM: 2 test pattern frames" || fail "$CAM: test pattern frames did not arrive"
	if [ $rc = 0 ]; then
		camera-photo $CAM /tmp/$CAM.jpg > /tmp/cam_integ.photo.log 2>&1; r=$?
		sed 's/^/      /' /tmp/cam_integ.photo.log | tail -8
		# pass: exit 0 and the last line reports a green mean between 25 and 90 of 255
		g=$(sed -n 's/.*green mean \([0-9.]*\) of 255.*/\1/p' /tmp/cam_integ.photo.log | tail -1)
		if [ $r = 0 ] && [ -s /tmp/$CAM.jpg ] && awk -v g="${g:-0}" 'BEGIN {exit !(g >= 25 && g <= 90)}'; then
			pass "$CAM: picture /tmp/$CAM.jpg, green mean $g (exposure search converged)"
		else
			fail "$CAM: camera-photo rc $r, green mean '${g}' (wanted 25..90; a dark room gives a low value)"
		fi
		echo "      look at /tmp/$CAM.jpg: colours right? (wrong Bayer order shows as a green / magenta cast)"
	fi
	result
	;;
mux)
	have "$MUX" || { fail "no '$MUX' in the media graph: not the mux tree, or front / ultrawide did not both bind"; result; }
	for round in 1 2 3; do
		frames uw 2 2; r=$?; g=$(gpio 4)
		[ $r = 0 ] && [ "$g" != lo ] && pass "round $round uw: 2 frames, GPIO4 $g" || fail "round $round uw: rc $r, GPIO4 $g (wanted hi)"
		frames front 1 2; r=$?; g=$(gpio 4)
		[ $r = 0 ] && [ "$g" != hi ] && pass "round $round front: 2 frames, GPIO4 $g" || fail "round $round front: rc $r, GPIO4 $g (wanted lo)"
	done
	# What proves the switch: only the selected sensor is started, so frames arrive only if the
	# switch connects that sensor's lanes to the SoC. The file sizes below only confirm that
	# the formats were set along the whole path (4080 x 2448 and 5264 x 3120 bytes).
	camera-test uw 2 1 /tmp/uw.raw > /dev/null 2>&1; s=$(stat -c %s /tmp/uw.raw 2>/dev/null)
	[ "$s" = 9987840 ] && pass "uw frame 9987840 bytes" || fail "uw frame '$s' bytes, wanted 9987840"
	camera-test front 1 1 /tmp/front.raw > /dev/null 2>&1; s=$(stat -c %s /tmp/front.raw 2>/dev/null)
	[ "$s" = 16423680 ] && pass "front frame 16423680 bytes" || fail "front frame '$s' bytes, wanted 16423680"
	rm -f /tmp/uw.raw /tmp/front.raw
	frames depth 1 2 && pass "depth still streams" || fail "depth does not stream"
	result
	;;
flash)
	L=/sys/class/leds/white:torch/brightness
	[ -e $L ] || { fail "no torch LED $L"; result; }
	# exposure fixed and short, so that the torch is what changes the picture
	mean() { camera-photo main /tmp/main_$1.jpg --exposure 400 --gain 64 $2 2>&1 | sed -n 's/.*green mean \([0-9.]*\) of 255.*/\1/p' | tail -1; }
	off=$(mean off ""); on=$(mean on --flash)
	echo "      green mean of 255: torch off $off, torch on $on; LED after the run: $(cat $L)"
	[ "$(cat $L)" = 0 ] && pass "torch off again after the run" || fail "torch left on"
	if awk -v a="${off:-0}" -v b="${on:-0}" 'BEGIN {exit !(a > 0 && b > 1.3 * a)}'; then
		pass "torch on makes the picture brighter ($off -> $on): the LED lights and it is the rear one"
	else
		fail "no clear difference ($off -> $on): object too far (hold a sheet of paper 30 cm from the lens, dim room), or GPIO152 does not light the LED"
	fi
	result
	;;
pdaf)
	P=/sys/module/mtk_seninf/parameters/di_filter
	S=/sys/module/s5kgm1/parameters/pdaf_off
	[ -e $P ] || { fail "mtk-seninf has no di_filter: install out/mtk-seninf.ko"; result; }
	frames main 2 4 && pass "baseline: pdaf_off=1, di_filter=0: 4 frames" || fail "baseline does not stream"
	echo 2 > $P
	frames main 2 4 && pass "pdaf_off=1, di_filter=2: 4 frames (the filter does not break the plain stream)" || fail "the filter breaks the plain stream"
	echo N > $S
	frames main 2 4 && pass "pdaf_off=0, di_filter=2: 4 frames: the receiver filter keeps the phase detection stream out" ||
		{ fail "pdaf_off=0 with the filter: no clean frames"; dmesg | grep -i -E "camsv|seninf" | tail -4; }
	echo 0 > $P
	frames main 2 4 && echo "      note: pdaf_off=0 without the filter streams too (not expected)" || echo "      pdaf_off=0 without the filter fails, as known"
	echo Y > $S
	frames main 2 4 && pass "back to pdaf_off=1, di_filter=0: 4 frames" || fail "the default setting no longer streams"
	result
	;;
af-id)
	[ -e /sys/bus/i2c/devices/2-000c ] || { fail "no i2c device 2-000c: this tree has no focus coil node"; result; }
	i2c2_alive; [ $rc = 0 ] || result
	if [ ! -e /sys/module/dw9719 ]; then
		[ -e /sys/module/v4l2_cci ] || insmod /usr/local/lib/camera/$(uname -r)/v4l2-cci.ko
		insmod ./dw9719.ko || insmod /usr/local/lib/camera/$(uname -r)/dw9719.ko || fail "insmod dw9719"
		sleep 2
	fi
	dmesg | grep -E "dw9719|2-000c" | tail -6 | sed 's/^/      /'
	drv=$(basename "$(readlink /sys/bus/i2c/devices/2-000c/driver 2>/dev/null)" 2>/dev/null)
	# the driver binds only if registers 0x06 and 0x07 read back as written (0x40, 0x60)
	[ "$drv" = dw9719 ] && pass "dw9719 bound to 2-000c: mode and prescale read back as written" ||
		fail "dw9719 did not bind: the chip did not return what was written (see the 'read back' line)"
	i2c2_alive
	result
	;;
af)
	have "dw9719 2-000c" || { fail "no 'dw9719 2-000c' in the media graph (tree without lens-focus, or the driver is not bound)"; result; }
	camera-photo main /tmp/main_focus.jpg --focus-sweep ${2:-0:1023:64} > /tmp/cam_integ.af.log 2>&1; r=$?
	sed 's/^/      /' /tmp/cam_integ.af.log | tail -24
	[ $r = 0 ] && pass "sharpness changes with the lens position; sharpest picture /tmp/main_focus.jpg" ||
		fail "camera-photo rc $r (4 = sharpness does not change with the position: lens not moving, or nothing with detail in view)"
	i2c2_alive
	result
	;;
*)
	echo "usage: $0 pre | photo CAM | mux | flash | pdaf | af-id | af [A:B:STEP]"; exit 2 ;;
esac
