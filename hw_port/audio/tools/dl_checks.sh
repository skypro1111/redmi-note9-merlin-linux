#!/bin/sh
# dl_checks.sh: ordered checks of the MT6358 downlink (earpiece, headphones) of the Redmi
# Note 9 on mainline Linux. Run ON THE PHONE as root:   ./dl_checks.sh [earpiece|headphones]
#
# It sets the mixer route at the lowest volume, plays three 6 s streams that contain only a
# constant level (zero, +0.2137, -0.2137 of full scale, with slow ramps: no audible sound, a few mA
# DC through the earpiece coil) and while they play READS: DAPM widget states, the SoC pin
# states, the SoC audio registers, the PMIC registers (regmap debugfs). No register is written
# by this script; the only changes are the mixer route (ALSA controls) and the streams.
# The levels are not round numbers on purpose: whichever bits of the sample the PMIC monitor
# shows, they differ between the three streams.
# One 3 s capture is opened as a control for the monitor registers; it is written to /dev/null,
# nothing is recorded. Run time about 30 s.
#
# Output: one line per stage, in the order of the signal path:
#   KLOG  SOC_PINS  SOC_AFE  LINK  PMIC_DIGITAL  PMIC_ANALOG_REGS
# The first stage that fails is where the downlink breaks; what each one means is printed at
# the end and explained in NOTES.md section 4.
HERE=$(cd "$(dirname "$0")" && pwd)
AT="python3 $HERE/audiotool.py"
SS="$HERE/../sound-setup"; [ -x "$SS" ] || SS="$HERE/sound-setup"
MODE=${1:-earpiece}
case "$MODE" in earpiece|headphones) ;; *) echo "usage: $0 [earpiece|headphones]" >&2; exit 2 ;; esac
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 2; }
mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug || exit 2
T=$(mktemp -d /tmp/dlchk.XXXXXX) || exit 2
trap '"$SS" off >/dev/null 2>&1; rm -rf "$T"' EXIT INT TERM
PCM=hw:mt6768sound,0

echo "== 0. system: $(uname -r), mode $MODE, $(TZ=Europe/Kyiv date '+%F %T %Z')"

echo "== 1. kernel log (lines about the audio path that look like errors)"
dmesg | grep -iE 'mt6358|mt6768-(audio|sound|afe)|11220000|aud[-_](clk|dat)|adda|mtkaif|pinctrl.*GPIO1(3[6-9]|4[0-3])' \
	| grep -iE 'err|fail|cannot|unable|already|timeout|invalid|-22|-16|-110' | tail -15 > "$T/klog"
cat "$T/klog"
echo "KLOG: $([ -s "$T/klog" ] && echo "$(wc -l < "$T/klog") suspicious lines, read them" || echo "PASS (nothing suspicious)")"

echo "== 2. idle, no stream"
$AT pmic 2292 220c 2288 00d8 22ae 22b2 22a4
$AT pins > "$T/pins_idle"; grep -E '^  13[6-9]' "$T/pins_idle"

echo "== 2b. control: the same PMIC monitors while a capture runs (the uplink is known to work)"
"$SS" mic 4 || exit 2
arecord -q -D hw:mt6768sound,3 -f S16_LE -c 2 -r 48000 -d 3 /dev/null 2>/dev/null & AR=$!
sleep 1.0
$AT pmic-mon 12 | tee "$T/mon_cap"
wait $AR

"$SS" "$MODE" 0 || exit 2
$AT gen-dc "$T/pos.wav" 0.2137 0.1071 6 >/dev/null
$AT gen-dc "$T/zero.wav" 0 0 6 >/dev/null
$AT gen-dc "$T/neg.wav" -0.2137 -0.1071 6 >/dev/null

echo "== 3. stream with a constant +0.2137 (left) and +0.1071 (right) of full scale"
aplay -q -D $PCM "$T/pos.wav" & AP=$!
sleep 1.2
$AT dapm | tee "$T/dapm"
$AT pins | tee "$T/pins"
$AT afe | tee "$T/afe"
$AT afe-mon 3 | tee "$T/afemon_pos"
$AT pmic-table "$MODE" 0 | tee "$T/pmic"
$AT pmic-mon 12 | tee "$T/mon_pos"
kill -0 $AP 2>/dev/null || echo "WARNING: the stream ended before the readings were done; results of this stage are not valid"
wait $AP; echo "aplay rc=$?"

echo "== 4. stream of digital zero"
aplay -q -D $PCM "$T/zero.wav" & AP=$!
sleep 1.2
$AT afe-mon 3 | tee "$T/afemon_zero"
$AT pmic-mon 12 | tee "$T/mon_zero"
wait $AP

echo "== 5. stream with a constant -0.2137 / -0.1071"
aplay -q -D $PCM "$T/neg.wav" & AP=$!
sleep 1.2
$AT afe-mon 3 | tee "$T/afemon_neg"
$AT pmic-mon 12 | tee "$T/mon_neg"
wait $AP
"$SS" off

# LINK: the sample monitor of the PMIC receiver must follow the content of the stream.
rx() { awk '/^MON_SUMMARY/ {for (i = 1; i <= NF; i++) if ($i ~ /^rx_values=/) print substr($i, 11)}' "$1"; }
dist() { awk -v k="$2" '/^MON_SUMMARY/ {for (i = 1; i <= NF; i++) if (index($i, k "=") == 1) print substr($i, length(k) + 2)}' "$1"; }
RP=$(rx "$T/mon_pos"); RZ=$(rx "$T/mon_zero"); RN=$(rx "$T/mon_neg")
DP=$(dist "$T/mon_pos" rx_distinct); DZ=$(dist "$T/mon_zero" rx_distinct); DN=$(dist "$T/mon_neg" rx_distinct)
TXD=$(dist "$T/mon_cap" tx_distinct)
if [ "$DP" = 1 ] && [ "$DZ" = 1 ] && [ "$DN" = 1 ]; then
	if [ "$RP" != "$RZ" ] || [ "$RP" != "$RN" ]; then
		LINK="PASS (the received sample is steady within a stream and follows the content: +dc $RP, zero $RZ, -dc $RN)"
	elif [ "${TXD:-0}" -gt 1 ] 2>/dev/null; then
		LINK="FAIL (receive monitor frozen at $RP for every content, while the uplink monitor moves during a capture)"
	else
		LINK="INCONCLUSIVE (receive monitor frozen at $RP, but the uplink monitor is frozen during a capture too: these registers tell nothing)"
	fi
else
	LINK="UNCLEAR (received samples vary within one stream: +dc $RP, zero $RZ, -dc $RN; data moves, read the raw lines of stages 3 to 5)"
fi
PINPAT=$(dist "$T/mon_pos" pin_patterns); DACD=$(dist "$T/mon_pos" dac_in_distinct)

echo
echo "================ RESULT ($MODE) ================"
echo "KLOG              $([ -s "$T/klog" ] && echo "check the lines of stage 1" || echo PASS)"
grep -h '^DAPM_' "$T/dapm" | sed 's/^/DAPM              /'
echo "SOC_PINS          $(grep -h '^SOC_PINS' "$T/pins" | cut -d' ' -f2-)"
echo "SOC_AFE           $(grep -h '^SOC_AFE' "$T/afe" | cut -d' ' -f2-)"
echo "LINK              $LINK"
echo "                  (MTKAIF pin patterns seen at the PMIC: $PINPAT of 8; DAC input values seen: $DACD)"
echo "PMIC_DIGITAL      $(grep -h '^PMIC_DIGITAL' "$T/pmic" | cut -d' ' -f2-)"
echo "PMIC_ANALOG_REGS  $(grep -h '^PMIC_ANALOG_REGS' "$T/pmic" | cut -d' ' -f2-)"
cat <<'TXT'
How to read it (first failing line counts):
  SOC_PINS FAIL          the SoC pins 136-139 are not switched to the audio function: pinctrl
                         state not applied (see KLOG), fix in the device tree or afe-gpio code
  SOC_AFE FAIL           a clock gate, the DL1->ADDA route or the downlink SRC enable is missing
                         in the SoC: the fault is in the mt6768 AFE driver or its clocks
  LINK FAIL              SoC side is set up but no samples arrive in the PMIC: MTKAIF wiring
                         (PMIC pads GPIO_MODE2, SMT_CON1), clock or protocol setting
  LINK UNCLEAR           data moves in the PMIC receiver; whether it is the right data cannot be
                         told from these registers. Treat as "probably passes" and go on
  LINK INCONCLUSIVE      the monitor registers do not work as their names suggest; the link
                         stays undecided, use dl_dc_test.sh
  PMIC_DIGITAL FAIL      PMIC clocks or downlink digital blocks are not as the driver leaves them
  PMIC_ANALOG_REGS FAIL  DAC or amplifier registers differ from the driver sequence
  all PASS               every register the two drivers set is right and data reaches the PMIC:
                         what is left is the analog output itself (run dl_dc_test.sh) or the
                         earpiece not being wired to HSP/HSN (ask the user to listen)
TXT
