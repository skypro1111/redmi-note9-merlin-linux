#!/bin/sh
# Offline test of phone/usb-host and phone/usb-host-test against a mock /sys tree.
# It proves the scripts' own logic (the order of the steps, every verdict, the way back after
# each kind of failure and after a kill). It proves NOTHING about the phone's hardware or the
# kernel drivers: the "phone" here is the simulator below, written from reading the drivers.
# Run by scripts/build.sh inside the build container (dash); output in out/mock_test.log.
HERE=$(cd "$(dirname "$0")/.." && pwd)
TOP=$(mktemp -d)
FAILED=0
now_ms() { echo $(( $(date +%s%N) / 1000000 )); }

mktree() {	# the phone as it sits on the computer's cable: gadget, charging
	M=$1
	t=$M/sys/class/typec
	mkdir -p $t/port0 $t/port0-partner
	echo "[dual] source sink" > $t/port0/port_type
	echo "source [sink]" > $t/port0/power_role
	echo "host [device]" > $t/port0/data_role
	echo sink > $t/port0/preferred_role
	echo none > $t/port0-partner/accessory_mode
	mkdir -p $M/sys/class/usb_role/11200000.usb-role-switch
	echo device > $M/sys/class/usb_role/11200000.usb-role-switch/role
	r=$M/sys/class/regulator/regulator.7
	mkdir -p $r; echo smb1351-usb-otg-vbus > $r/name; echo disabled > $r/state; : > $r/7-0060-vbus
	c=$M/sys/class/power_supply/smb1351-usb
	mkdir -p $c; echo 1 > $c/online; echo Full > $c/status; echo 4100000 > $c/constant_charge_voltage
	a="$M/sys/bus/iio/devices/iio:device0"
	mkdir -p "$a"; echo MT6358 > "$a/name"; echo cdt_v > "$a/in_voltage1_label"; echo 1 > "$a/in_voltage1_scale"
	setv $M 5100
	mkdir -p $M/sys/class/udc/musb-hdrc.0.auto; echo configured > $M/sys/class/udc/musb-hdrc.0.auto/state
	mkdir -p $M/sys/devices/platform/soc/11200000.usb/musb-hdrc.0.auto/usb1 $M/sys/bus/usb/devices
	ln -s $M/sys/devices/platform/soc/11200000.usb/musb-hdrc.0.auto/usb1 $M/sys/bus/usb/devices/usb1
	mkdir -p $M/sys/bus/platform/devices/musb-hdrc.0.auto; echo b_peripheral > $M/sys/bus/platform/devices/musb-hdrc.0.auto/mode
	for d in smb1351-charger wusb3801; do mkdir -p $M/sys/bus/i2c/drivers/$d; done
	mkdir -p $M/sys/bus/i2c/devices/7-0055 $M/sys/bus/i2c/devices/7-0060
	ln -s $M/sys/bus/i2c/drivers/smb1351-charger $M/sys/bus/i2c/devices/7-0055/driver
	ln -s $M/sys/bus/i2c/drivers/wusb3801 $M/sys/bus/i2c/devices/7-0060/driver
	: > $M/sys/bus/i2c/drivers/wusb3801/bind; : > $M/sys/bus/i2c/drivers/wusb3801/unbind
	: > $M/sys/bus/i2c/drivers/wusb3801/7-0060
	for d in usb-storage uas cdc_acm usbhid hub ch341; do mkdir -p $M/sys/bus/usb/drivers/$d; done
	for d in ch341-uart cp210x ftdi_sio; do mkdir -p $M/sys/bus/usb-serial/drivers/$d; done
	echo 0x00 > $M/cc_stat
	mkdir -p $M/log $M/bin
	cat > $M/bin/usbhost-reg <<EOF
#!/bin/sh
# stand-in for the register helper
M=$M
case "\$1 \$2" in
"id ") [ -e \$M/id_bad ] && { echo "FAIL  mock: wrong chip id"; exit 1; }; echo "ok    mock: chip ids"; exit 0;;
"dump ") echo "mock register dump";;
"otg 0") echo disabled > \$M/sys/class/regulator/regulator.7/state; [ -e \$M/stuck_hard ] || rm -f \$M/stuck_bit; echo 0x02;;
"smb r") # 0x32 bit 0 = the boost; stuck_bit = the chip says on while the regulator file says off
	if [ "\$3" = 0x32 ] && { [ -e \$M/stuck_bit ] || [ "\$(cat \$M/sys/class/regulator/regulator.7/state)" = enabled ]; }; then echo 0x03
	elif [ "\$3" = 0x32 ]; then echo 0x02; else echo 0x00; fi;;
"otg 1") echo enabled > \$M/sys/class/regulator/regulator.7/state; echo forced > \$M/forced; echo 0x03;;
"cc r") cat \$M/cc_stat;;
*) echo 0x00;;
esac
EOF
	chmod +x $M/bin/usbhost-reg
	# systemd-run stand-in: runs the service command detached with ONLY the environment the
	# unit would get (--setenv), and stores the timer's command instead of running it
	cat > $M/bin/systemd-run <<EOT
#!/bin/sh
M=$M
echo "systemd-run \$*" >> \$M/systemd.log
timer=; envs=
while [ \$# -gt 0 ]; do
	case \$1 in
	--on-active=*) timer=1;;
	--setenv=*) envs="\$envs \${1#--setenv=}";;
	--*) ;;
	*) break;;
	esac
	shift
done
if [ -n "\$timer" ]; then
	for a in "\$@"; do echo "\$a"; done > \$M/failsafe.args
	echo "\$envs" > \$M/failsafe.env
else
	env -i PATH="\$PATH" SYSROOT=\$M USBHOST_FAST=1 \$envs "\$@" > \$M/unit.out 2>&1 &
	echo \$! > \$M/test.pid
fi
EOT
	printf '#!/bin/sh\necho "systemctl $*" >> %s/systemd.log\n' $M > $M/bin/systemctl
	chmod +x $M/bin/systemd-run $M/bin/systemctl
}
setv() { echo $(( $2 * 39 / 369 )) > "$1/sys/bus/iio/devices/iio:device0/in_voltage1_raw"; }

# The simulated phone. What it does on each event is what the kernel drivers do
# (wusb3801.c wusb3801_hw_update, musb/mediatek.c mtk_otg_switch_set).
#   UNPLUG_AT  ms after start when the computer is unplugged (never = stays)
#   ATTACH_AT  ms after start when the adapter is plugged in
#   NEEDS      passive | source | irqlost | never | srcpartner
#   VBUS       mV the boost delivers
#   ENUM       direct | restart | never
#   STICKY     1 = the chip does not release the device when the port type becomes sink
#   DROP_AT    ms after enumeration when the device vanishes (0 = never)
#   REPLUG     1 = the computer is plugged back in 300 ms after the device was released
sim() {
	M=$1
	T=$M/sys/class/typec; RO=$M/sys/class/usb_role/11200000.usb-role-switch/role
	RG=$M/sys/class/regulator/regulator.7/state
	start=$(now_ms); unplugged=; attached=; enumerated=; armed=; restart=; rebind=; t_att=0; t_enum=0; t_det=; back=
	while [ ! -e $M/stop ]; do
		t=$(( $(now_ms) - start ))
		pt=$(cat $T/port0/port_type 2>/dev/null)
		case $pt in
		dual) echo "[dual] source sink" > $T/port0/port_type;;
		source) echo "dual [source] sink" > $T/port0/port_type;;
		sink) echo "dual source [sink]" > $T/port0/port_type;;
		*) pt=$(echo "$pt" | sed -n 's/.*\[\([a-z]*\)\].*/\1/p');;
		esac
		role=$(cat $RO 2>/dev/null)
		if [ -n "$attached" ]; then
			[ "$role" = none ] && armed=1
			[ "$role" = host ] && [ -n "$armed" ] && restart=1
		fi
		if [ -s $M/sys/bus/i2c/drivers/wusb3801/unbind ]; then	# remove(): regulator off, role none
			: > $M/sys/bus/i2c/drivers/wusb3801/unbind
			echo disabled > $RG; echo none > $RO; echo unbound > $M/unbound
		fi
		if [ -s $M/sys/bus/i2c/drivers/wusb3801/bind ]; then	# probe(): device tree defaults
			: > $M/sys/bus/i2c/drivers/wusb3801/bind
			rebind=1; echo "[dual] source sink" > $T/port0/port_type; pt=dual; rm -f $M/unbound
		fi
		if [ -z "$unplugged" ] && [ "$UNPLUG_AT" != never ] && [ $t -ge "$UNPLUG_AT" ]; then
			unplugged=1
			rm -rf $T/port0-partner; setv $M 40; echo "not attached" > $M/sys/class/udc/musb-hdrc.0.auto/state
			echo none > $RO; echo 0 > $M/sys/class/power_supply/smb1351-usb/online
		fi
		if [ -n "$unplugged" ] && [ -z "$attached" ] && [ $t -ge "$ATTACH_AT" ] && [ "$pt" != sink ]; then
			go=
			case $NEEDS in
			passive) go=1;;
			source) [ "$pt" = source ] && go=1;;
			irqlost) echo 0x04 > $M/cc_stat; [ -n "$rebind" ] && go=1;;
			srcpartner)
				mkdir -p $T/port0-partner; echo none > $T/port0-partner/accessory_mode
				echo "source [sink]" > $T/port0/power_role; setv $M 5080; echo device > $RO;;
			esac
			if [ -n "$go" ]; then
				attached=1; t_att=$t
				mkdir -p $T/port0-partner; echo none > $T/port0-partner/accessory_mode
				echo "[source] sink" > $T/port0/power_role; echo "[host] device" > $T/port0/data_role
				echo enabled > $RG; echo host > $RO; setv $M "$VBUS"; echo 0x04 > $M/cc_stat
			fi
		fi
		if [ -n "$attached" ] && [ -z "$enumerated" ] && [ $t -ge $((t_att + 200)) ]; then
			if [ "$ENUM" = direct ] || { [ "$ENUM" = restart ] && [ -n "$restart" ]; }; then
				enumerated=1; t_enum=$t
				d=$M/sys/bus/usb/devices/1-1
				mkdir -p $d "$d:1.0/ttyUSB0"
				echo 1a86 > $d/idVendor; echo 7523 > $d/idProduct; echo 12 > $d/speed; echo ff > $d/bDeviceClass
				echo "" > $d/manufacturer; echo "USB Serial" > $d/product
				ln -s $M/sys/bus/usb/drivers/ch341 "$d:1.0/driver"
			fi
		fi
		if [ -n "$enumerated" ] && [ "$DROP_AT" != 0 ] && [ $t -ge $((t_enum + DROP_AT)) ]; then
			rm -rf $M/sys/bus/usb/devices/1-1 "$M/sys/bus/usb/devices/1-1:1.0"
		fi
		if [ -n "$attached" ] && [ "$pt" = sink ] && [ "$STICKY" != 1 ]; then	# detach
			attached=
			rm -rf $T/port0-partner $M/sys/bus/usb/devices/1-1 "$M/sys/bus/usb/devices/1-1:1.0"
			echo "source [sink]" > $T/port0/power_role; echo "host [device]" > $T/port0/data_role
			echo disabled > $RG; echo none > $RO; setv $M 30; echo 0x00 > $M/cc_stat
			t_det=$t
		fi
		if [ "$REPLUG" = 1 ] && [ -n "$t_det" ] && [ -z "$back" ] && [ $t -ge $((t_det + 300)) ]; then
			back=1	# the computer again: a source partner, the driver sets the role to device
			mkdir -p $T/port0-partner; echo none > $T/port0-partner/accessory_mode
			echo "source [sink]" > $T/port0/power_role; echo "host [device]" > $T/port0/data_role
			setv $M 5090; echo device > $RO; echo 1 > $M/sys/class/power_supply/smb1351-usb/online
			echo configured > $M/sys/class/udc/musb-hdrc.0.auto/state
		fi
		if [ -n "$attached" ] && [ "$(cat $RG)" = disabled ]; then setv $M 30; fi
		sleep 0.01
	done
}

# run one scenario: name, expected RESULT code, then VAR=value settings
#   simulator settings: see above
#   HOLD        seconds of hold
#   KILL_AT     s after start: SIGTERM to the test
#   NOHELPER    1 = usbhost-reg is not installed
#   IDBAD       1 = the chip identity check fails
#   START_SINK  1 = the port starts sink-only, as an earlier `usb-host off` leaves it
#   MODE=start  go through `usb-host-test start` (stand-in systemd-run), then run the stored
#               failsafe command exactly as the timer would
#   KILL9_AT    s after start: SIGKILL to the test (no handler can run), MODE=start only
#   WANT_CC     expected "CC method"
#   WANT_GADGET expected first word after "GADGET:"
scenario() {
	name=$1; want=$2; shift 2
	UNPLUG_AT=300; ATTACH_AT=900; NEEDS=passive; VBUS=5010; ENUM=direct; STICKY=0; DROP_AT=0; REPLUG=0
	KILL_AT=; NOHELPER=; IDBAD=; HOLD=8; START_SINK=; MODE=run; KILL9_AT=; WANT_CC=; WANT_GADGET=; T_BACK=4
	for kv in "$@"; do eval "$kv"; done
	M=$TOP/$name; mktree $M
	[ -n "$IDBAD" ] && : > $M/id_bad
	if [ -n "$START_SINK" ]; then
		echo "dual source [sink]" > $M/sys/class/typec/port0/port_type; echo none > $M/sys/class/typec/port0/preferred_role
	fi
	reg=$M/bin/usbhost-reg; [ -n "$NOHELPER" ] && reg=$M/bin/absent
	sim $M &
	SIM=$!
	if [ "$MODE" = start ]; then
		( PATH=$M/bin:$PATH SYSROOT=$M USBHOST_FAST=1 USBHOST_REG=$reg USBHOST_LOG=$M/log \
		  T_UNPLUG=40 T_PASSIVE=30 T_SOURCE=20 T_ENUM=12 T_BACK=$T_BACK \
		  sh $HERE/phone/usb-host-test start $HOLD ) > $M/stdout.txt 2>&1
		rc=start-$?
		TP=$(cat $M/test.pid 2>/dev/null)
		n=0
		while [ -n "$TP" ] && kill -0 $TP 2>/dev/null; do
			sleep 0.1; n=$((n + 1))
			if [ -n "$KILL9_AT" ] && [ $n -eq $((KILL9_AT * 10)) ]; then kill -KILL $TP; fi
			[ $n -gt 900 ] && { echo "  FAIL  the test unit did not end"; FAILED=$((FAILED + 1)); kill -KILL $TP; }
		done
		before=$(grep '^RESULT:' $M/log/latest/result.txt 2>/dev/null | tail -n 1)
		# the timer fires: the stored command line, argument by argument, with the unit's environment
		set --
		while IFS= read -r a; do set -- "$@" "$a"; done < $M/failsafe.args
		env -i PATH="$M/bin:$PATH" SYSROOT=$M USBHOST_FAST=1 $(cat $M/failsafe.env) "$@" > $M/failsafe.out 2>&1
		echo "    failsafe command: $* -> exit $?; RESULT before it: '${before}'"
	else
		( SYSROOT=$M USBHOST_FAST=1 USBHOST_REG=$reg USBHOST_LOG=$M/log \
		  T_UNPLUG=40 T_PASSIVE=30 T_SOURCE=20 T_ENUM=12 T_BACK=$T_BACK \
		  exec sh $HERE/phone/usb-host-test run $HOLD $M/log/run ) > $M/stdout.txt 2>&1 &
		TP=$!
		if [ -n "$KILL_AT" ]; then
			( sleep "$KILL_AT"; kill -TERM $TP 2>/dev/null ) &
		fi
		wait $TP; rc=$?
	fi
	sleep 0.3	# let the simulator settle on the last writes
	: > $M/stop; wait $SIM 2>/dev/null
	F=$M/log/latest/result.txt
	res=$(grep '^RESULT:' $F 2>/dev/null | tail -n 1)
	rst=$(grep '^RESTORE:' $F 2>/dev/null | tail -n 1)
	gad=$(grep '^GADGET:' $F 2>/dev/null | tail -n 1)
	boost=$(cat $M/sys/class/regulator/regulator.7/state)
	role=$(cat $M/sys/class/usb_role/11200000.usb-role-switch/role)
	pt=$(sed -n 's/.*\[\([a-z]*\)\].*/\1/p' $M/sys/class/typec/port0/port_type)
	echo "SCENARIO $name: exit $rc; $res"
	case $name in pass-passive|fail-vbus|killed-in-hold|start-sigkill) sed 's/^/    | /' $F;; esac
	echo "    $rst; after: boost $boost, role $role, port_type $pt$( [ -e $M/unbound ] && echo ', wusb3801 unbound')$( [ -e $M/forced ] && echo ', BOOST WAS FORCED'); $gad"
	t() { if "$@"; then return 0; fi; return 1; }
	yes() { echo "  ok    $*"; }
	no() { echo "  FAIL  $*"; FAILED=$((FAILED + 1)); }
	case "$res" in "RESULT: $want "*) yes "verdict $want";; *) no "expected $want";; esac
	[ "$(grep -c '^RESULT:' $F 2>/dev/null)" = 1 ] && yes "exactly one RESULT line" || no "RESULT lines: $(grep -c '^RESULT:' $F 2>/dev/null)"
	[ "$boost" = disabled ] && yes "boost off at the end" || no "boost left $boost"
	[ "$role" != host ] && yes "role is not host at the end ($role)" || no "role left host"
	[ "$rst" = "RESTORE: ok" ] && yes "RESTORE: ok" || no "$rst"
	case "$want:$pt" in
	FAIL-UNPLUG:dual|FAIL-PRECHECK:dual|FAIL-SRC:dual) yes "nothing was switched: port_type still dual";;
	FAIL-UNPLUG:*|FAIL-PRECHECK:*|FAIL-SRC:*) no "port_type $pt although nothing should have been switched";;
	*:sink) yes "port left sink-only";;
	*) [ -e $M/unbound ] && yes "driver unbound (port_type $pt)" || no "port_type $pt at the end, expected sink";;
	esac
	[ ! -e $M/forced ] && yes "the boost was never forced by hand" || no "the test forced the boost"
	if [ -n "$WANT_CC" ]; then
		case "$res" in *"CC method $WANT_CC,"*) yes "CC method $WANT_CC";; *) no "expected CC method $WANT_CC";; esac
	fi
	if [ -n "$WANT_GADGET" ]; then
		case "$gad" in "GADGET: $WANT_GADGET"*) yes "$gad";; *) no "expected GADGET: $WANT_GADGET, got '$gad'";; esac
	fi
	case $rc in
	start-0) grep -q "unit=usb-host-failsafe.*--on-active=" $M/systemd.log && grep -q "unit=usb-host-test " $M/systemd.log \
			&& yes "start armed the failsafe timer and started the test unit" || no "systemd-run calls: $(cat $M/systemd.log)";;
	start-*) no "usb-host-test start returned $rc: $(cat $M/stdout.txt)";;
	0) [ "$want" = PASS ] || no "exit status 0 for a failure";;
	*) [ "$want" != PASS ] || no "exit status $rc for PASS";;
	esac
}

scenario pass-passive      PASS          WANT_CC=passive REPLUG=1 T_BACK=40 WANT_GADGET=back
scenario pass-source-only  PASS          NEEDS=source WANT_CC=source WANT_GADGET=not
scenario pass-lost-irq     PASS          NEEDS=irqlost WANT_CC=rebind
scenario pass-restart      PASS          ENUM=restart
scenario pass-from-sink    PASS          START_SINK=1 WANT_CC=passive
scenario pass-sticky-chip  PASS          STICKY=1
scenario pass-sticky-nohelper PASS       STICKY=1 NOHELPER=1
scenario fail-unplug       FAIL-UNPLUG   UNPLUG_AT=never WANT_GADGET=back
scenario fail-precheck     FAIL-PRECHECK IDBAD=1
scenario fail-src          FAIL-SRC      NEEDS=srcpartner
scenario fail-cc           FAIL-CC       NEEDS=never
scenario fail-vbus         FAIL-VBUS     VBUS=3100
scenario fail-enum         FAIL-ENUM     ENUM=never
scenario fail-drop         FAIL-DROP     DROP_AT=1500 HOLD=120
scenario killed-in-hold    FAIL-KILLED   KILL_AT=5 HOLD=600
scenario start-pass        PASS          MODE=start
scenario start-sigkill     FAIL-FAILSAFE MODE=start KILL9_AT=5 HOLD=600

# usb-host alone: the safety refusals
echo "SCENARIO guards"
M=$TOP/guards; mktree $M
U="env SYSROOT=$M USBHOST_FAST=1 USBHOST_REG=$M/bin/usbhost-reg sh $HERE/phone/usb-host"
chk() { want=$1; shift; out=$("$@" 2>&1); rc=$?
	if [ $rc -eq "$want" ]; then echo "  ok    exit $rc: $(echo "$out" | tail -n 1)"; else echo "  FAIL  exit $rc, expected $want: $out"; FAILED=$((FAILED + 1)); fi; }
chk 2 $U on			# the computer is attached
chk 2 $U on --force		# same
chk 0 $U off			# a gadget on the computer's cable: must not touch the port
[ "$(cat $M/sys/class/typec/port0/port_type)" = "[dual] source sink" ] && echo "  ok    off left the port of an attached computer alone" || { echo "  FAIL  off rewrote port_type"; FAILED=$((FAILED + 1)); }
chk 0 $U on --ext-power		# powered adapter: role only
[ "$(cat $M/sys/class/usb_role/11200000.usb-role-switch/role)" = host ] && [ "$(cat $M/sys/class/regulator/regulator.7/state)" = disabled ] \
	&& echo "  ok    --ext-power: role host, boost untouched" || { echo "  FAIL  --ext-power state"; FAILED=$((FAILED + 1)); }
chk 0 $U off			# and back: role device because a source is attached
[ "$(cat $M/sys/class/usb_role/11200000.usb-role-switch/role)" = device ] && echo "  ok    off put the role back to device" || { echo "  FAIL  role after off"; FAILED=$((FAILED + 1)); }
setv $M 9000
chk 2 $U on --ext-power		# 9 V on the port
rm -rf $M/sys/class/typec/port0-partner; setv $M 5000
chk 2 $U on			# voltage without a CC partner
chk 2 $U on --force
setv $M 40; echo 0 > $M/sys/class/power_supply/smb1351-usb/online
chk 3 $U on --force		# guards pass, the boost gives no 5 V (the mock ADC stays at 40 mV): switched off again
[ "$(cat $M/sys/class/regulator/regulator.7/state)" = disabled ] && echo "  ok    failed --force left the boost off" || { echo "  FAIL  boost left on"; FAILED=$((FAILED + 1)); }
# the chip's OTG bit is set while the regulator file says disabled: off must go by the chip
echo none > $M/sys/class/usb_role/11200000.usb-role-switch/role; : > $M/stuck_bit
chk 0 $U off
[ ! -e $M/stuck_bit ] && echo "  ok    off cleared an OTG bit the regulator file did not show" || { echo "  FAIL  OTG bit still set"; FAILED=$((FAILED + 1)); }
: > $M/stuck_bit; : > $M/stuck_hard
chk 1 $U off			# the bit cannot be cleared: off must say so
rm -f $M/stuck_bit $M/stuck_hard; rm -f $M/unbound
: > $M/id_bad
chk 2 $U on			# wrong chip id
echo "    precheck on the mock tree:"; rm $M/id_bad; mktree $TOP/pre
SYSROOT=$TOP/pre USBHOST_REG=$TOP/pre/bin/usbhost-reg sh $HERE/phone/usb-host-test precheck | sed 's/^/    /'

if [ $FAILED -eq 0 ]; then echo "MOCK TEST: PASS"; else echo "MOCK TEST: FAIL ($FAILED)"; fi
rm -rf "$TOP"
[ $FAILED -eq 0 ]
