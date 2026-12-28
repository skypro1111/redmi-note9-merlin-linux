#!/bin/sh
# Test of the mt6358_fg_lite fuel gauge module on the phone (run as root on the Redmi Note 9
# under Debian). Every step prints PASS, FAIL or INFO lines and ends with a summary; the exit
# status is 0 only if nothing failed. Nothing here writes to the PMIC or the charger: the script
# loads the module and reads sysfs.
#
#   fg_test.sh load /path/to/mt6358_fg_lite.ko   load the module, show what it found
#   fg_test.sh check                             one-shot checks against hwstat's readings
#   fg_test.sh count [seconds]                   coulomb counter against integrated current (default 180)
#   fg_test.sh unplug [seconds]                  watch while the user unplugs and replugs the charger (default 120)
#   fg_test.sh all /path/to/mt6358_fg_lite.ko    load, check, count
#
# NOTES.md section 8 says what each step proves and what it does not.

B=${FG_BATTERY:-/sys/class/power_supply/mt6358-battery}
C=${FG_CHARGER:-/sys/class/power_supply/smb1351-usb}
DT=${FG_DT:-/sys/firmware/devicetree/base/battery}
IIO=${FG_IIO:-/sys/bus/iio/devices}
FAILS=0
pass() { echo "PASS  $*"; }
fail() { echo "FAIL  $*"; FAILS=$((FAILS + 1)); }
info() { echo "INFO  $*"; }
st() { sed -n "s/^$1 //p" $B/fg_state; }	# one field of fg_state
need_gauge() {
	[ -d $B ] && return 0
	fail "$B does not exist: the module is not loaded or its probe failed (dmesg | grep mt6358-fg-lite)"
	summary
}
summary() {
	if [ $FAILS -eq 0 ]; then echo "RESULT: PASS"; exit 0; fi
	echo "RESULT: FAIL ($FAILS)"; exit 1
}

do_load() {
	ko=$1
	[ -f "$ko" ] || { fail "no module file '$ko'"; summary; }
	if [ -d $B ]; then
		info "already loaded"
	else
		insmod "$ko" || fail "insmod failed"
		sleep 4
	fi
	dmesg | grep "mt6358-fg-lite" | tail -12
	if [ -d $B ]; then
		pass "power supply mt6358-battery registered"
	elif dmesg | grep -q "mt6358-fg-lite.*not running"; then
		fail "the gauge block of the PMIC is stopped (FG_ON clear). The module wrote nothing. See NOTES.md section 7"
	elif dmesg | grep -q "mt6358-fg-lite.*did not latch"; then
		fail "the gauge did not answer the read latch. See NOTES.md section 7"
	elif ! dmesg | grep -q "mt6358-fg-lite"; then
		fail "the driver did not probe at all: is there a mediatek,mt6358-gauge device? ls /sys/bus/platform/devices | grep gauge"
	else
		fail "probe failed, see the lines above"
	fi
	if [ ! -d $B ]; then
		# a probe that waits for a supplier (ADC, charger, RTC) prints nothing: show that too
		for f in /sys/bus/platform/devices/*gauge*/waiting_for_supplier; do
			[ -e "$f" ] && info "$f: $(cat $f)"
		done
		[ -e /sys/kernel/debug/devices_deferred ] && info "deferred probes: $(grep -i gauge /sys/kernel/debug/devices_deferred | tr '\n' ' ')"
		info "platform devices: $(ls /sys/bus/platform/devices | grep -i gauge | tr '\n' ' ')"
	fi
	dmesg | grep -q "mt6358-fg-lite.*time counter did not advance" && info "the module warned that the gauge's time counter stood still at load: see the time counter line of 'check'"
	dmesg | grep -q "mt6358-fg-lite.*clock gate bits" && info "the module warned about gauge clock gate bits: keep the SWCID line for the report"
}

# Whole percent that the 25 C OCV table of the booted device tree gives for an OCV in uV
table_percent() {
	idx=$(od -An -v -tu4 --endian=big $DT/ocv-capacity-celsius 2>/dev/null | tr -s ' ' '\n' | grep -v '^$' | grep -n '^25$' | head -1 | cut -d: -f1)
	[ -n "$idx" ] || return 1
	od -An -v -tu4 --endian=big $DT/ocv-capacity-table-$((idx - 1)) | tr -s ' ' '\n' | grep -v '^$' |
		awk -v ocv="$1" 'NR % 2 == 1 { v = $1; next }
			{ if (!done && ocv > v) { if (pv == "") print $1; else printf "%.0f\n", $1 + (pc - $1) * (ocv - v) / (pv - v); done = 1 }
			  pv = v; pc = $1; last = $1 }
			END { if (!done) print last }'
}

do_check() {
	need_gauge
	echo "--- properties"
	for f in status present capacity voltage_now current_now current_avg charge_counter charge_now charge_full_design temp; do
		printf '%-20s %s\n' $f "$(cat $B/$f 2>&1)"
	done
	echo "--- fg_state"; cat $B/fg_state
	echo "--- checks"

	# 1. voltage: the same PMIC ADC channel that hwstat reads, so this proves only the plumbing
	adc=$(grep -l MT6358 $IIO/iio:device*/name 2>/dev/null | head -1 | xargs -r dirname)
	v=$(cat $B/voltage_now)
	if [ -n "$adc" ]; then
		hv=$(awk -v r="$(cat $adc/in_voltage0_raw)" -v s="$(cat $adc/in_voltage0_scale)" 'BEGIN{printf "%.0f", r*s*1000}')
		d=$((v - hv)); [ $d -lt 0 ] && d=$((-d))
		if [ $d -le 30000 ]; then pass "voltage_now $v uV, hwstat's ADC reading $hv uV, difference $d uV (limit 30000)"
		else fail "voltage_now $v uV but hwstat's ADC reading is $hv uV (difference $d uV, limit 30000)"; fi
	else
		fail "no MT6358 IIO device to compare the voltage with"
	fi
	if [ "$v" -ge 3300000 ] && [ "$v" -le 4450000 ]; then pass "voltage in the range of a working cell (3.30 to 4.45 V)"
	else fail "voltage $v uV outside 3.30 to 4.45 V"; fi

	# 2. the gauge block is on and left idle after a read
	con0=$(st fgadc_con0); con1=$(st fgadc_con1)
	if [ $((con0 & 1)) -eq 1 ]; then pass "FGADC_CON0 $con0: FG_ON set"; else fail "FGADC_CON0 $con0: FG_ON clear"; fi
	if [ $((con1 & 0x9f0f)) -eq 0 ]; then pass "FGADC_CON1 $con1: idle (no latch pending, no reset bit)"
	else fail "FGADC_CON1 $con1: latch or reset bits left set (mask 0x9f0f)"; fi
	t0=$(st nter_raw); s0=$(date +%s)

	# 3. current: sign and size against what the charger says
	sum=0; min=99999999; max=-99999999; n=0
	while [ $n -lt 10 ]; do
		i=$(cat $B/current_now); sum=$((sum + i)); n=$((n + 1))
		[ $i -lt $min ] && min=$i; [ $i -gt $max ] && max=$i
		sleep 0.5
	done
	avg=$((sum / n))
	# the gauge's own clock, measured over the 5 s of sampling above. 2 counts per second were
	# seen on stock at 200 mA; what the counter does when the gauge idles near 0 mA is not known
	t1=$(st nter_raw); s1=$(date +%s); dn=$((t1 - t0)); ds=$((s1 - s0))
	if [ $dn -ge $((2 * ds - 3)) ] && [ $dn -le $((2 * ds + 3)) ]; then pass "gauge time counter advanced $dn counts in $ds s (2 per second expected)"
	elif [ $avg -ge -60000 ] && [ $avg -le 60000 ]; then info "gauge time counter advanced $dn counts in $ds s (2 per second expected) at $((avg / 1000)) mA: not judged near zero current, the gauge may idle in a sleep mode. Repeat while charging or on battery"
	else fail "gauge time counter advanced $dn counts in $ds s at $((avg / 1000)) mA, expected about $((2 * ds))"; fi
	cs=$(cat $C/status 2>/dev/null); ccc=$(cat $C/constant_charge_current 2>/dev/null || echo 2000000)
	info "current_now over 5 s: average $avg uA, min $min, max $max; charger says '$cs', charge current setting $ccc uA"
	case "$cs" in
	Charging)
		if [ $avg -gt 20000 ] && [ $avg -le $((ccc * 11 / 10)) ]; then pass "charger charging and the gauge sees +$((avg / 1000)) mA into the battery (must be above 20 mA and below the charge current setting + 10 %)"
		else fail "charger says Charging but the gauge current is $avg uA (expected +20000 to $((ccc * 11 / 10)))"; fi ;;
	Full|"Not charging")
		if [ $avg -ge -60000 ] && [ $avg -le 60000 ]; then pass "charger idle with input present and the battery current is near zero ($((avg / 1000)) mA, limit +-60)"
		else fail "charger says '$cs' but the battery current is $avg uA (expected within +-60000). If it is negative the system draws more than the input limit: not a gauge fault, look at input_current_limit"; fi ;;
	Discharging)
		if [ $avg -le -40000 ] && [ $avg -ge -2500000 ]; then pass "no charger and the gauge sees $((avg / 1000)) mA out of the battery (expected -40 to -2500 mA)"
		else fail "no charger but the gauge current is $avg uA (expected -40000 to -2500000): wrong sign or scale"; fi ;;
	*)
		fail "cannot read the charger status ($C/status): no reference for the current" ;;
	esac
	gs=$(cat $B/status)
	if [ $avg -lt -20000 ] && [ "$gs" != Discharging ]; then fail "status '$gs' while the battery is drained at $avg uA"
	else pass "status '$gs' is consistent with the current"; fi

	# 4. temperature
	t=$(cat $B/temp 2>/dev/null)
	if [ -n "$t" ] && [ "$t" -ge 50 ] && [ "$t" -le 550 ]; then pass "temp $t (0.1 C) is plausible (5 to 55 C)"
	else fail "temp '$t' missing or outside 5 to 55 C"; fi

	# 5. capacity against the OCV table, meaningful only when little current flows
	cap=$(cat $B/capacity); rint=$(st r_int_uohm)
	ocv=$((v - avg / 1000 * rint / 1000))
	exp=$(table_percent $ocv)
	kind=$(st anchor_kind)
	if [ -z "$exp" ]; then
		info "capacity $cap %: no 25 C table found in /sys/firmware/devicetree to compare with"
	else
		d=$((cap - exp)); [ $d -lt 0 ] && d=$((-d))
		if [ $avg -ge -100000 ] && [ $avg -le 100000 ]; then
			if [ "$kind" = rested ]; then lim=3; else lim=10; fi
			if [ $d -le $lim ]; then pass "capacity $cap %, the OCV table gives $exp % for $ocv uV; difference $d (limit $lim with anchor '$kind')"
			else fail "capacity $cap % but the OCV table gives $exp % for $ocv uV (difference $d, limit $lim with anchor '$kind')"; fi
		else
			info "capacity $cap %, table $exp % for an estimated OCV of $ocv uV: not judged at $((avg / 1000)) mA, repeat when the battery current is within +-100 mA"
		fi
	fi
	info "anchor: $kind, $(st anchor_age_s) s old, $(st anchor_permille) permille at OCV $(st anchor_ocv_uv) uV; battery has rested $(st rest_s) s"
	info "a float voltage of 4.10 V (battery-care.service) is 72 % of this battery: a plateau near 72 % on the charger is correct"
}

do_count() {
	need_gauge
	secs=${1:-180}
	echo "--- coulomb counter against the integral of current_now over $secs s"
	q0=$(cat $B/charge_counter); n0=$(st nter_raw); t0=$(date +%s%N); tp=$t0; acc=0
	while :; do
		sleep 1
		i=$(cat $B/current_now); t=$(date +%s%N)
		acc=$((acc + i * ((t - tp) / 1000000)))		# uA * ms
		tp=$t
		[ $(((t - t0) / 1000000000)) -ge $secs ] && break
	done
	q1=$(cat $B/charge_counter); n1=$(st nter_raw)
	ms=$(((t - t0) / 1000000))
	dq=$((q1 - q0)); integ=$((acc / 3600000))	# uAh
	iavg=$((acc / ms))
	d=$((dq - integ)); [ $d -lt 0 ] && d=$((-d))
	lim=$((integ / 7)); [ $lim -lt 0 ] && lim=$((-lim)); [ $lim -lt 150 ] && lim=150
	info "average current $iavg uA over $ms ms; counter moved $dq uAh, the integral of current_now is $integ uAh"
	if [ $d -le $lim ]; then pass "counter and integrated current agree within $d uAh (limit $lim = 15 % or 150 uAh)"
	else fail "counter moved $dq uAh but the current integrates to $integ uAh (difference $d, limit $lim): unit or sign error, or a very bursty load (repeat once)"; fi
	if [ $integ -gt -300 ] && [ $integ -lt 300 ]; then info "less than 0.3 mAh moved: this run proves little. Repeat while charging or on battery"; fi
	dn=$((n1 - n0)); en=$((ms / 500)); d=$((dn - en)); [ $d -lt 0 ] && d=$((-d))
	if [ $d -le $((en / 50 + 3)) ]; then pass "gauge time counter: $dn counts in $ms ms (expected $en at 0.5 s per count)"
	elif [ $iavg -ge -60000 ] && [ $iavg -le 60000 ]; then info "gauge time counter: $dn counts in $ms ms (expected $en) at $((iavg / 1000)) mA: not judged near zero current"
	else fail "gauge time counter: $dn counts in $ms ms at $((iavg / 1000)) mA, expected $en"; fi
}

do_unplug() {
	need_gauge
	secs=${1:-120}
	echo "--- within the next $secs s: unplug the charger for at least 20 s, then plug it back"
	echo "    (run this over WiFi ssh, the USB link goes away with the cable)"
	n=0; min=99999999; seen_dis=0; last=0; lasts=
	while [ $n -lt $secs ]; do
		i=$(cat $B/current_now); s=$(cat $B/status); o=$(cat $C/online 2>/dev/null)
		[ $i -lt $min ] && min=$i
		[ "$o" = 0 ] && [ "$s" = Discharging ] && [ $i -lt -40000 ] && seen_dis=$((seen_dis + 1))
		[ $((n % 5)) -eq 0 ] && echo "    t=$n s  charger online=$o  status=$s  current=$i uA  capacity=$(cat $B/capacity) %"
		last=$i; lasts=$s; lasto=$o
		n=$((n + 1)); sleep 1
	done
	if [ $seen_dis -ge 10 ]; then pass "unplugged: status Discharging and current below -40 mA for $seen_dis s (lowest $min uA)"
	else fail "never saw 10 s of 'charger offline, status Discharging, current below -40 mA' (saw $seen_dis s, lowest current $min uA). Was the charger unplugged?"; fi
	if [ "$lasto" = 1 ] && [ $last -gt -20000 ]; then pass "plugged back: charger online, status '$lasts', current $last uA"
	else fail "at the end: charger online=$lasto, status '$lasts', current $last uA (expected online and no drain)"; fi
}

case "$1" in
load)	do_load "$2" ;;
check)	do_check ;;
count)	do_count "$2" ;;
unplug)	do_unplug "$2" ;;
all)	do_load "$2"; [ -d $B ] && { do_check; do_count 180; } ;;
*)	sed -n '2,14p' "$0"; exit 2 ;;
esac
summary
