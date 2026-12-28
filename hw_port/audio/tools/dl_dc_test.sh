#!/bin/sh
# dl_dc_test.sh: electrical proof that the MT6358 downlink drives its output pins. No sound.
# Run ON THE PHONE as root:   ./dl_dc_test.sh [earpiece|headphones]
#
# *** NOT READ-ONLY ***  It loads mt6358_audprobe.ko and uses it to switch the PMIC "trim
# buffer" (AUDDEC_ANA_CON8 bits [6:0], AUDDEC_ANA_CON9 bit 1) to an output pin, and sets the
# ADC averaging (AUXADC_CON10 bits [2:0]); all three are put back after every stream. See
# mt6358_audprobe.c.
#
# Step 1 (is the measurement path alive?): one silent stream; the ADC channel hp_ofs_cal is
# read with the buffer off and with the buffer on ground, AU_REFN and AVSS28 at 0 and 18 dB.
# Step 2: three 6 s streams with a constant level (0, +0.2, -0.2 of full scale, slow ramps,
# lowest amplifier gain: no audible sound; a few mA DC flow through the earpiece or the
# headphones for 6 s) while the output pins are read through the buffer.
#
# Result line:
#   DL_DC: RESPONDS      on at least one output pin the readings for +0.2 and -0.2 differ by
#                        more than 5 mV and by more than 8 times the spread of the readings:
#                        PCM -> SoC -> MTKAIF -> DAC -> amplifier output works. Exit 0.
#   DL_DC: NO RESPONSE   the buffer reacts when it is switched (step 1) but the output pins do
#                        not follow the stream. Points to the output, but is not a proof: how
#                        the buffer shows a pin that swings around ground is not known. Exit 1.
#   DL_DC: INCONCLUSIVE  nothing moves in step 1 either: the measurement path itself does not
#                        work as assumed, the test says nothing about the output. Exit 3.
# This method was never run on hardware; the vendor uses the buffer for the headphone offset
# trim only (vendor mt6358.c 4810-4877).
HERE=$(cd "$(dirname "$0")" && pwd)
AT="python3 $HERE/audiotool.py"
SS="$HERE/../sound-setup"; [ -x "$SS" ] || SS="$HERE/sound-setup"
MODE=${1:-earpiece}
case "$MODE" in earpiece) INS="hsp hsn refn" ;; headphones) INS="hpl hpr refn" ;; *) echo "usage: $0 [earpiece|headphones]" >&2; exit 2 ;; esac
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 2; }
mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug || exit 2
D=/sys/kernel/debug/mt6358-audprobe
LOADED=0
if [ ! -d "$D" ]; then
	KO="$HERE/../out/mt6358_audprobe.ko"; [ -f "$KO" ] || KO="$HERE/mt6358_audprobe.ko"
	insmod "$KO" || { echo "cannot load $KO" >&2; exit 2; }
	LOADED=1
fi
T=$(mktemp -d /tmp/dldc.XXXXXX) || exit 2
cleanup() { echo off > "$D/trimbuf" 2>/dev/null; "$SS" off >/dev/null 2>&1; [ $LOADED = 1 ] && rmmod mt6358_audprobe; rm -rf "$T"; }
trap cleanup EXIT INT TERM

echo "before: $(cat "$D/trimbuf")"
"$SS" "$MODE" 0 || exit 2

echo "== step 1: measurement path (silent stream)"
$AT gen-dc "$T/dc.wav" 0 0 7 >/dev/null
aplay -q -D hw:mt6768sound,0 "$T/dc.wav" & AP=$!
sleep 1.2
: > "$T/live"
R=$($AT adc hp_ofs_cal 8); echo "buffer off: $R"; echo "off $R" >> "$T/live"
for IN in gnd refn avss28; do
	for G in 0 18; do
		echo "$IN $G" > "$D/trimbuf"
		sleep 0.05
		R=$($AT adc hp_ofs_cal 8); echo "buffer on, input $IN, gain ${G}dB: $R"; echo "$IN$G $R" >> "$T/live"
	done
done
echo "state: $(cat "$D/trimbuf")"
echo off > "$D/trimbuf"
kill -0 $AP 2>/dev/null || echo "WARNING: the stream ended before the readings were done"
wait $AP

echo "== step 2: output pins against the stream level"
: > "$T/res"
for L in 0 0.2 -0.2; do
	$AT gen-dc "$T/dc.wav" $L $L 6 >/dev/null
	aplay -q -D hw:mt6768sound,0 "$T/dc.wav" & AP=$!
	sleep 1.2
	for G in 0 12; do
		for IN in $INS; do
			echo "$IN $G" > "$D/trimbuf"
			sleep 0.05
			R=$($AT adc hp_ofs_cal 8)
			echo "level $L gain ${G}dB input $IN: $R"
			echo "$L $G $IN $R" >> "$T/res"
		done
	done
	echo off > "$D/trimbuf"
	kill -0 $AP 2>/dev/null || echo "WARNING: the stream ended before the readings were done"
	wait $AP
done
"$SS" off
echo "after: $(cat "$D/trimbuf")"

echo
# measurement path: alive if any two of the step 1 readings differ by more than 5 mV and by
# more than 8 times the larger spread
ALIVE=$(awk '
{ split($3, a, "="); split($4, b, "="); n++; m[n] = a[2]; s[n] = b[2] }
END {
	alive = 0
	for (i = 1; i <= n; i++) for (j = i + 1; j <= n; j++) {
		d = m[i] - m[j]; if (d < 0) d = -d
		sd = s[i] > s[j] ? s[i] : s[j]
		if (d > 5 && d > 8 * sd) alive = 1
	}
	print alive
}' "$T/live")
echo "MEASUREMENT_PATH: $([ "$ALIVE" = 1 ] && echo "ALIVE (the ADC reading changes when the buffer is switched)" || echo "NOT PROVEN (the ADC reading is the same whatever the buffer does)")"
echo
echo "pin   gain  V(0)      V(+0.2)   V(-0.2)   V(+)-V(-)  spread   judgment"
awk -v alive="$ALIVE" '
{ split($5, a, "="); split($6, b, "="); k = $3 " " $2; m[k, $1] = a[2]; if (b[2] > sd[k]) sd[k] = b[2]; keys[k] = 1 }
END {
	any = 0
	for (k in keys) {
		d = m[k, "0.2"] - m[k, "-0.2"]; ad = d < 0 ? -d : d
		ok = (ad > 5 && ad > 8 * sd[k])
		split(k, p, " ")
		if (ok && p[1] != "refn") any = 1
		printf "%-5s %2sdB  %8.2f  %8.2f  %8.2f  %+9.2f  %6.2f   %s\n", p[1], p[2], m[k, "0"], m[k, "0.2"], m[k, "-0.2"], d, sd[k], (p[1] == "refn" ? "(reference)" : (ok ? "responds" : "no response"))
	}
	print ""
	if (any) { print "DL_DC: RESPONDS: the DAC and the output amplifier follow the stream"; exit 0 }
	if (alive == 1) { print "DL_DC: NO RESPONSE: the buffer reacts to switching, but the output pins do not follow the stream (points to the output, not a proof)"; exit 1 }
	print "DL_DC: INCONCLUSIVE: the measurement path does not react at all, nothing is known about the output"
	exit 3
}' "$T/res"
