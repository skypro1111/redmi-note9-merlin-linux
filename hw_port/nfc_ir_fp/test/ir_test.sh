#!/bin/bash
# IR transmitter test for the Redmi Note 9 under mainline Linux. Run on the phone as root.
# NOT YET RUN ON HARDWARE. Expected results of each step: ../NOTES.md, section B.6.
#
# Needs: apt install v4l-utils (ir-ctl); out/bin and out/modules copied to $B.
# The base device tree is enough; dts/merlin-ir-pwm.dtbo is needed for step "measure".
#   ./ir_test.sh              steps find, clock, measure
#   ./ir_test.sh blink        5 s of slow flashes, to look at through another phone's camera
#   ./ir_test.sh send nec:0x0408    one scancode, for a real appliance or an IR receiver
B=${B:-/root/nfc_ir_fp}
step=${1:-all}

find_lirc() {
	LIRC=
	for d in /sys/class/rc/rc*; do
		[ -e $d/uevent ] || continue
		drv=$(sed -n 's/^DRV_NAME=//p' $d/uevent)
		l=$(ls $d | grep -m1 '^lirc')
		echo "$(basename $d): driver $drv, /dev/$l"
		case $drv in pwm-ir-tx|gpio-ir-tx) LIRC=/dev/$l ;; esac
	done
	if [ -z "$LIRC" ]; then
		echo "FAIL: no rc device of pwm-ir-tx or gpio-ir-tx (rc-loopback is not the transmitter)"
		exit 1
	fi
	echo "transmitter: $LIRC"
	ir-ctl -d $LIRC --features
}

clock() {
	echo "== PWM clock source (read only) and the rate the PWM driver computes with"
	insmod $B/modules/mt6768_pwm_clksrc.ko && rmmod mt6768_pwm_clksrc
	dmesg | grep mt6768_pwm_clksrc | tail -1
	grep -E " (pwm_sel|infra_pwm1|infra_pwm|infra_pwm_hclk) " /sys/kernel/debug/clk/clk_summary
	$B/bin/mtk_pins 12
}

measure() {
	echo "== carrier and timing measured at the pin, NEC frame address 0x04 command 0x08"
	$B/bin/irtx_measure -t 3000 &
	sleep 0.5
	ir-ctl -d $LIRC -S nec:0x0408
	wait
}

blink() {
	echo "== 5 s of flashes (0.1 s on, 0.1 s off): look at the top edge of the phone through another phone's camera"
	f=$(mktemp)
	{ echo "carrier 38000"; for i in 1 2; do echo "pulse 100000"; echo "space 100000"; done; echo "pulse 100000"; } > $f
	for i in 1 2 3 4 5 6 7 8 9 10; do ir-ctl -d $LIRC --send=$f; sleep 0.1; done
	rm -f $f
}

find_lirc
case $step in
find) ;;
clock) clock ;;
measure) measure ;;
blink) blink ;;
send) ir-ctl -d $LIRC -S "$2" && echo "sent $2" ;;
all) clock; measure ;;
*) echo "usage: $0 [all|find|clock|measure|blink|send protocol:scancode]"; exit 2 ;;
esac
