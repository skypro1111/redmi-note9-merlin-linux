#!/bin/bash
# Display bring-up, step 2: backlight tests. THE USER MUST WATCH THE SCREEN,
# best in a dark room: a lit backlight behind a black picture is only a faint
# grey glow.
# Every step is undone by "restore" or by a reboot. Nothing is stored in the chip.
#
#   20_backlight.sh dump            registers 00..0a (read only)
#   20_backlight.sh blink           brightness 0 <-> 2047 eight times, 1.5 s each
#   20_backlight.sh pwmprobe        reg 06 = 0x9b for 6 s, then 0x1b for 6 s, twice;
#                                   the user notes "lit" or "dark" for each phase
#   20_backlight.sh reg06 0x1b      write the PWM/channel register, then dump
#   20_backlight.sh mode 0xa9       write the mode register, then dump
#   20_backlight.sh restore         put back what the mainline driver writes
#
# Register values and where they come from:
#   reg 06 = 0x9b  mainline driver (ktd3137.c KTD3137_PWM_DEFAULT): channels 1+2,
#                  bit 7 set
#   reg 06 = 0x1b  stock kernel on this phone (ktd3136_bl.c:305 and :325, mask
#                  0x9b value 0x1b): channels 1+2, bit 7 clear
#   reg 06 = 0x1f  chip default (datasheet): all three channels, bit 7 clear
#   reg 06 = 0x9f  all three channels, bit 7 set
#   reg 02 = 0x99  mainline (20.2 mA, backlight on); 0xa9 stock (21.8 mA,
#                  ktd3136_bl.c brightness path)
# Bit 7 of reg 06: the datasheet (rev 04a, table 10) says 1 = PWM dimming input
# ignored; the stock driver's function names say the opposite. Trying both
# values settles it.
#
# pwmprobe also tells something about the panel. The stock phone runs with bit 7
# clear and its backlight works, so something holds the chip's PWM pin high
# there: most likely the panel's own LEDPWM output, which the panel init
# switches on (51 = ff, 53 = 24). Wiring inferred, not read from a schematic.
#   0x9b lit,  0x1b lit   PWM pin is high: the panel took its init commands
#   0x9b lit,  0x1b dark  PWM pin is low: the panel is not driving it, so it is
#                         most likely not initialised (or the pin is wired to
#                         the SoC, GPIO43, which nothing drives under mainline)
#   0x9b dark, 0x1b lit   bit 7 works the other way round than the datasheet
#                         says: patch 0005 is needed
#   0x9b dark, 0x1b dark  backlight fault: look at register 0a, try 0x1f / 0x9f
B=/sys/class/backlight/ktd3137-backlight
R=/sys/kernel/debug/regmap/0-0036/registers
mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug
need_i2c() { command -v i2cset >/dev/null || { echo "i2cset is missing: apt-get install -y i2c-tools"; exit 1; }; }
dump() { echo "KTD3137 registers:"; cat $R; echo "brightness $(cat $B/brightness) actual $(cat $B/actual_brightness) bl_power $(cat $B/bl_power)"; }

case "$1" in
dump)
	dump ;;
blink)
	echo "WATCH THE SCREEN: it should go dark / lit 8 times, 1.5 s each"
	for i in 1 2 3 4 5 6 7 8; do
		echo 0 > $B/brightness; sleep 1.5
		echo 2047 > $B/brightness; sleep 1.5
		echo "cycle $i"
	done
	dump ;;
pwmprobe)
	need_i2c
	echo 2047 > $B/brightness
	for round in 1 2; do
		for v in 0x9b 0x1b; do
			i2cset -f -y 0 0x36 0x06 $v
			echo 0 > $B/brightness; sleep 0.3; echo 2047 > $B/brightness
			echo "round $round: reg 06 = $v for 6 seconds. LIT OR DARK?  (fault flags 0a: $(i2cget -f -y 0 0x36 0x0a))"
			sleep 6
		done
	done
	i2cset -f -y 0 0x36 0x06 0x9b
	echo 0 > $B/brightness; sleep 0.3; echo 2047 > $B/brightness
	echo "back to 0x9b (the mainline value)"
	grep -h -E "^pin 43 \(" /sys/kernel/debug/pinctrl/*/pins 2>/dev/null
	dump ;;
reg06)
	need_i2c
	[ -n "$2" ] || { echo "usage: $0 reg06 0x1b|0x1f|0x9f|0x9b"; exit 1; }
	i2cset -f -y 0 0x36 0x06 "$2"
	# backlight off and on again: this also clears a latched LED fault
	echo 0 > $B/brightness; sleep 0.3; echo 2047 > $B/brightness; sleep 0.5
	echo "reg 06 = $2 written, backlight switched off and on. LOOK AT THE SCREEN."
	dump ;;
mode)
	need_i2c
	[ -n "$2" ] || { echo "usage: $0 mode 0xa9"; exit 1; }
	i2cset -f -y 0 0x36 0x02 "$2"; sleep 0.3
	echo "reg 02 = $2 written. LOOK AT THE SCREEN."
	dump ;;
restore)
	need_i2c
	i2cset -f -y 0 0x36 0x06 0x9b
	echo 0 > $B/brightness; sleep 0.3; echo 2047 > $B/brightness; sleep 0.5
	dump ;;
*)
	sed -n '2,38p' "$0" ;;
esac
