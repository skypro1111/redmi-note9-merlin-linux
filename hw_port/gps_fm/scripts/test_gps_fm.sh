#!/bin/sh
# Test of the GPS and FM ports on the phone (Debian, mainline kernel), as root.
# Run after connsys-up has finished (WiFi stack loaded, chip powered).
#
#   test_gps_fm.sh install DIR   copy gps_drv.ko / fmradio_drv.ko / stpgps_bridge / fmtool
#                                from DIR (the contents of hw_port/gps_fm/out and out/modules-srv)
#   test_gps_fm.sh pre           read-only checks of what the tests need
#   test_gps_fm.sh gps           GPS: module, power-on, firmware tick (no sky needed)
#   test_gps_fm.sh gpsraw        GPS: 20 s of the raw stream into /root/gps_raw.bin (information)
#   test_gps_fm.sh fm            FM: module, power-up, chip id, RSSI (no headset needed)
#   test_gps_fm.sh fmscan [-s]   FM: RSSI over the band (wired headset plugged in, or -s for the
#                                built-in antenna; -s also checks its LNA switch, GPIO73)
#   test_gps_fm.sh fmrec MHz     FM: 10 s of sound into /root/fm.wav (needs the sound patch)
#
# Every step prints PASS, FAIL or INFO. Nothing here writes to a partition; the only state it
# changes is: two modules loaded, files under /lib/modules/$(uname -r)/extra and /usr/local/bin,
# one marker line per test in the kernel log (nothing is cleared).
# Closing /dev/stpgps and /dev/fm switches the function off again, so no test leaves GPS or FM on.

REL=$(uname -r)
say() { printf '%s\n' "$*"; }
pass() { say "PASS: $*"; }
fail() { say "FAIL: $*"; FAILED=1; }
info() { say "INFO: $*"; }
FAILED=0

# Kernel log lines of this test only: a marker goes in first, klog prints what follows it.
mark() { MARK="gps_fm_test_$$_$(date +%s)"; echo "$MARK" > /dev/kmsg; }
klog() { dmesg | sed -n "/$MARK/,\$p"; }

# Pin state from the pin controller's debugfs "pins" file, without touching the pin.
# drivers/pinctrl/mediatek/pinctrl-paris.c mtk_pctrl_show_one_pin() prints
#   "NNN: " mode(1) direction(1, 1 = output) output-level(1) input-level(1) drive(2) ...
pin_state() {
	L=$(grep -hE "^pin $1 " /sys/kernel/debug/pinctrl/*/pins 2>/dev/null | head -1)
	[ -n "$L" ] || return 1
	S=${L##*: }
	PIN_MODE=$(printf %s "$S" | cut -c1); PIN_DIR=$(printf %s "$S" | cut -c2); PIN_OUT=$(printf %s "$S" | cut -c3)
	say "pin $1: mode $PIN_MODE, direction $PIN_DIR (1 = output), output level $PIN_OUT   [$L]"
}

need_root() { [ "$(id -u)" = 0 ] || { say "run as root"; exit 2; }; }

cmd_install() {
	D=${1:?directory with the build output}
	mkdir -p /lib/modules/$REL/extra
	# plain .ko files: this Debian's depmod/modprobe do not see compressed modules
	for f in gps_drv.ko fmradio_drv.ko; do
		s=$D/$f; [ -f "$s" ] || s=$D/modules-srv/$f
		cp "$s" /lib/modules/$REL/extra/ || exit 1
		rm -f /lib/modules/$REL/extra/$f.gz
	done
	install -m 755 "$D/stpgps_bridge" "$D/fmtool" /usr/local/bin/ || exit 1
	depmod -a "$REL"
	modinfo gps_drv | grep -E '^(vermagic|depends)'
	modinfo fmradio_drv | grep -E '^(vermagic|depends)'
	say "expected: vermagic starts with $REL, depends: wmt_drv"
}

cmd_pre() {
	lsmod | grep -q '^wmt_drv' && pass "wmt_drv is loaded" || fail "wmt_drv is not loaded (connsys-up first)"
	for f in WMT_SOC.cfg mt6631_fm_v1_patch.bin mt6631_fm_v1_coeff.bin fm_cust.cfg; do
		[ -s /lib/firmware/$f ] && pass "/lib/firmware/$f" || fail "/lib/firmware/$f is missing"
	done
	# GPS on needs the WMT configuration (wmt_func_gps_on returns -1 without it); the same log
	# line shows that it was read at chip power-on
	dmesg | grep -q 'co clock type(1)' && pass "WMT_SOC.cfg was read: co-clock type 1" \
		|| info "no 'co clock type(1)' in dmesg (log may have rotated)"
	N=/proc/device-tree/soc/consys@18002000/pinctrl-names
	if [ -e $N ] && tr '\0' ' ' < $N | grep -q gps_lna_state_oh; then
		pass "device tree has the GPS LNA pinctrl states"
	else
		info "device tree has no GPS LNA states yet: GPS powers on (steps G1-G3 work) but the amplifier stays off; a fix needs dts/mt6768-xiaomi-merlin-gps-fm.dtso (stopgap: hold GPIO94 high from user space with gpioset while testing)"
	fi
	[ -e /proc/device-tree/fm-radio/lna-gpios ] && pass "device tree has the FM LNA switch node" \
		|| info "no /fm-radio node: FM works on the wired headset only, the built-in antenna switch (GPIO73) is not driven"
	# after a boot with the overlay the first thing to look at is that connsys still probes:
	# a pinctrl state that does not parse fails the consys probe, and WiFi/Bluetooth with it
	[ -e /sys/class/net/wlan0 ] && pass "wlan0 is there (consys probed)" || fail "no wlan0"
	say "--- pins 94 (GPS LNA) and 73 (FM LNA switch): owner and state"
	grep -hE '^pin (94|73) ' /sys/kernel/debug/pinctrl/*/pinmux-pins 2>/dev/null
	pin_state 94; pin_state 73
	say "--- sound card:"
	cat /proc/asound/cards 2>/dev/null
	amixer -c 0 controls 2>/dev/null | grep -i connsys || info "no CONNSYS_I2S mixer controls: FM sound cannot be captured until patches/mainline-sound-mt6768-connsys-i2s-fm.patch is in the kernel"
}

cmd_gps() {
	modprobe gps_drv || { fail "modprobe gps_drv"; return; }
	[ -c /dev/stpgps ] && pass "/dev/stpgps exists ($(ls -l /dev/stpgps | awk '{print $5 $6}') expected 191,0)" \
		|| { fail "/dev/stpgps did not appear"; return; }
	mark
	stpgps_bridge info; rc=$?
	[ $rc = 0 ] && pass "GPS function switched on and off through WMT" || fail "stpgps_bridge info, exit $rc"
	klog | grep -E 'WMT turn on GPS|GPS LNA|gps lna|vcn28|GPS_fwctl|func_ctrl|consys pinctrl|gps sync|sync GPS|ops for type|function on failed|OPID\(3\)|OPID\(4\)' | tail -24
	klog | grep -q 'WMT turn on GPS OK' && pass "driver log: WMT turn on GPS OK!" || fail "no 'WMT turn on GPS OK!' in the kernel log"
	klog | grep -q 'ops for type(2) not found' && fail "this wmt_drv has no GPS function ops: it was built without CONFIG_MTK_COMBO_GPS (patches/radio_port-Kbuild-gps-fm-func-ops.patch, scripts/wmt_try.sh)"
	klog | grep -E 'no rx event, trigger f/w assert|wmt_func_ctrl_cmd, 0 != status' && fail "the firmware refused or did not answer the GPS function-on command"
	# no second attempt after a failed function-on: if the firmware did not answer, WMT has
	# asked it to assert and the whole chip is being reset
	[ $rc = 0 ] || return
	# The proof that needs no sky: the GPS firmware answers a control command with its own tick
	# counter, three times, and the counter moves.
	stpgps_bridge fwtick -n 3; rc=$?
	[ $rc = 0 ] && pass "GPS firmware tick read three times and advancing" || fail "stpgps_bridge fwtick, exit $rc"
	klog | grep GPS_fwctl | tail -3
	# LNA pin while GPS is on and after it is off (needs the device tree states)
	if tr '\0' ' ' < /proc/device-tree/soc/consys@18002000/pinctrl-names 2>/dev/null | grep -q gps_lna_state_oh; then
		( stpgps_bridge listen -t 4 > /dev/null 2>&1 & )
		sleep 2
		if pin_state 94 && [ "$PIN_MODE" = 0 ] && [ "$PIN_DIR" = 1 ] && [ "$PIN_OUT" = 1 ]; then
			pass "GPS LNA enable (GPIO94) is driven high while GPS is on"
		else
			fail "GPIO94 is not an output at level 1 while GPS is on"
		fi
		sleep 4
		if pin_state 94 && [ "$PIN_OUT" = 0 ]; then
			pass "GPIO94 is low again after GPS off"
		else
			fail "GPIO94 did not go low after GPS off"
		fi
	else
		info "no GPS LNA states in the device tree: pin test skipped, the amplifier is off"
		pin_state 94
	fi
}

cmd_gpsraw() {
	modprobe gps_drv || { fail "modprobe gps_drv"; return; }
	stpgps_bridge listen -t 20 -o /root/gps_raw.bin; rc=$?
	# Not a pass/fail matter: it is not known whether the MT6631 GPS core says anything before the
	# host library talks to it. Either answer is useful for the next step (see NOTES.md).
	info "listen exit $rc, $(stat -c %s /root/gps_raw.bin 2>/dev/null || echo 0) bytes in /root/gps_raw.bin"
}

cmd_fm() {
	modprobe fmradio_drv || { fail "modprobe fmradio_drv"; return; }
	[ -c /dev/fm ] && pass "/dev/fm exists" || { fail "/dev/fm did not appear"; return; }
	mark
	fmtool probe 100.0; rc=$?
	[ $rc = 0 ] && pass "FM powered up, chip id 0x6631 read from the chip, RSSI read" || fail "fmtool probe, exit $rc"
	klog | grep -iE 'ROM version|Patch version|chip_id|fm sys error|Failed to load firmware|lna|pwr|WMT turn on FM|vcn28|ops for type|function on failed' | tail -16
	klog | grep -q 'ops for type(1) not found' && fail "this wmt_drv has no FM function ops: it was built without CONFIG_MTK_FMRADIO (patches/radio_port-Kbuild-gps-fm-func-ops.patch, scripts/wmt_try.sh)"
	klog | grep -E 'no rx event, trigger f/w assert|wmt_func_ctrl_cmd, 0 != status' && fail "the firmware refused or did not answer the FM function-on command"
}

cmd_fmscan() {
	modprobe fmradio_drv || { fail "modprobe fmradio_drv"; return; }
	if [ "${1:-}" = -s ]; then
		# built-in antenna: its LNA switch (GPIO73) must be high during the scan and low after it,
		# whatever is received
		[ -e /proc/device-tree/fm-radio/lna-gpios ] || { fail "no /fm-radio node in the device tree: GPIO73 is not driven, -s cannot work"; return; }
		fmtool scan "$@" > /tmp/fmscan.log 2>&1 &
		SP=$!
		# the switch goes high right after power-up; look for up to 15 s while the scan runs
		HIGH=0; i=0
		while [ $i -lt 60 ] && kill -0 $SP 2>/dev/null; do
			if pin_state 73 > /dev/null && [ "$PIN_MODE" = 0 ] && [ "$PIN_DIR" = 1 ] && [ "$PIN_OUT" = 1 ]; then HIGH=1; break; fi
			sleep 0.25; i=$((i + 1))
		done
		pin_state 73
		if [ $HIGH = 1 ]; then
			pass "FM short-antenna LNA switch (GPIO73) is driven high during the scan"
		else
			fail "GPIO73 was not seen as an output at level 1 during the scan"
		fi
		wait $SP; rc=$?
		cat /tmp/fmscan.log
		if pin_state 73 && [ "$PIN_OUT" = 0 ]; then
			pass "GPIO73 is low again after the scan"
		else
			fail "GPIO73 did not go low after the scan"
		fi
	else
		fmtool scan "$@"; rc=$?
	fi
	# fmtool scan: 0 = stations received, 3 = the tuner measures but nothing stands out, 1 = failed
	case $rc in
	0) pass "tuner measures and at least one station is received (the driver's own station test)" ;;
	3) pass "tuner measures (RSSI differs across the band)"; fail "no station received: antenna (wired headset for the plain scan, the built-in one with -s)" ;;
	*) fail "fmtool scan, exit $rc" ;;
	esac
}

cmd_fmrec() {
	F=${1:?frequency in MHz}
	modprobe fmradio_drv || { fail "modprobe fmradio_drv"; return; }
	# /proc/asound/pcm lines are "CC-DD: name ..." (card-device); Capture_2 is the front end on
	# memory interface UL2 (mt6768-mt6358.c: capture2 = COMP_CPU("UL2"))
	CARD=$(awk -F'[ :-]+' '/Capture_2/ {print $1+0; exit}' /proc/asound/pcm)
	DEV=$(awk -F'[ :-]+' '/Capture_2/ {print $2+0; exit}' /proc/asound/pcm)
	[ -n "$DEV" ] || { fail "no Capture_2 PCM in /proc/asound/pcm"; return; }
	info "Capture_2 is hw:$CARD,$DEV"
	amixer -c "$CARD" controls | grep -q "UL2_CH1 CONNSYS_I2S_CH1 Switch" || { fail "kernel lacks the connsys I2S sound patch"; return; }
	amixer -q -c "$CARD" cset name='UL2_CH1 CONNSYS_I2S_CH1 Switch' 1
	amixer -q -c "$CARD" cset name='UL2_CH2 CONNSYS_I2S_CH2 Switch' 1
	fmtool play "$F" > /tmp/fmtool.log 2>&1 &
	FP=$!
	sleep 3
	arecord -q -D hw:$CARD,$DEV -f S16_LE -c 2 -r 48000 -d 10 /root/fm.wav; rc=$?
	kill -INT $FP; wait $FP
	amixer -q -c "$CARD" cset name='UL2_CH1 CONNSYS_I2S_CH1 Switch' 0
	amixer -q -c "$CARD" cset name='UL2_CH2 CONNSYS_I2S_CH2 Switch' 0
	cat /tmp/fmtool.log
	[ $rc = 0 ] || { fail "arecord, exit $rc"; return; }
	# 10 s of 48 kHz stereo S16 is 1920044 bytes. Silence (all zero samples) means the I2S clock
	# runs but no data: check with sox if present, else by looking for non-zero bytes.
	SZ=$(stat -c %s /root/fm.wav)
	NZ=$(tail -c +45 /root/fm.wav | tr -d '\000' | wc -c)
	[ "$SZ" -gt 1900000 ] && [ "$NZ" -gt 100000 ] && pass "/root/fm.wav: $SZ bytes, $NZ non-zero (listen to it: that part is the user's)" \
		|| fail "/root/fm.wav: $SZ bytes, $NZ non-zero bytes: no sound data"
}

need_root
c=${1:-}; [ $# -gt 0 ] && shift
case "$c" in
install) cmd_install "$@" ;;
pre) cmd_pre ;;
gps) cmd_gps ;;
gpsraw) cmd_gpsraw ;;
fm) cmd_fm ;;
fmscan) cmd_fmscan "$@" ;;
fmrec) cmd_fmrec "$@" ;;
*) sed -n '2,16p' "$0"; exit 2 ;;
esac
[ "$FAILED" = 0 ]
