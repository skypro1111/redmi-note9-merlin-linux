#!/bin/sh
# earpiece_loop_test.sh: does the earpiece make sound? No human ear needed.
# Run ON THE PHONE as root:   ./earpiece_loop_test.sh [handset volume 0-18, default 10 = 0 dB]
#
# Plays a 2317 Hz tone of 2 s on the earpiece (-40, then -30, then -20 dBFS; it stops at the
# first level that is heard) and records the two built-in microphones (gain 24 dB) at the same
# time. Then the same stream once more with the earpiece amplifier switched off (control).
# The recordings stay in a temporary directory in /tmp, are analysed there and deleted; only
# numbers are printed. Loudest sound: a quiet earpiece tone, like a call at low volume.
#
# PASS: the tone stands 15 dB above the same frequency in the silence before it AND 10 dB above
# the strongest of ten neighbouring frequencies, on at least one microphone, AND the control
# run shows no tone. Detection limit with the measured -70 dBFS noise floor: about -95 dBFS.
HERE=$(cd "$(dirname "$0")" && pwd)
AT="python3 $HERE/audiotool.py"
SS="$HERE/../sound-setup"; [ -x "$SS" ] || SS="$HERE/sound-setup"
VOL=${1:-10}
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 2; }
T=$(mktemp -d /tmp/eploop.XXXXXX) || exit 2
trap '"$SS" off >/dev/null 2>&1; rm -rf "$T"' EXIT INT TERM
F=2317

# one run: play $1 and record 6 s. Playback starts 0.5 s after the recording, the tone is sent
# 3 s after the recording starts; the silent reference is taken from 1.3 to 2.4 s, well after the
# amplifier has powered up.
run() {
	arecord -q -D hw:mt6768sound,3 -f S16_LE -c 2 -r 48000 -d 6 "$T/rec.wav" 2>"$T/rec.err" & AR=$!
	sleep 0.5
	aplay -q -D hw:mt6768sound,0 "$1" 2>"$T/play.err" || { echo "aplay failed: $(cat "$T/play.err")"; }
	wait $AR
	[ -s "$T/rec.err" ] && cat "$T/rec.err"
	$AT check-tone "$T/rec.wav" $F 3.0 2.0; rc=$?
	rm -f "$T/rec.wav"
	return $rc
}

"$SS" mic 4 || exit 2
RESULT="FAIL: no tone at any level up to -20 dBFS"
for DB in -40 -30 -20; do
	$AT gen-tone "$T/tone.wav" $F $DB 2.5 2.0 0.5 >/dev/null
	"$SS" earpiece "$VOL" || exit 2
	echo "== earpiece on, tone $DB dBFS, Handset Volume $VOL"
	if run "$T/tone.wav"; then
		echo "== control: same stream, Earpiece Switch off"
		amixer -q -c mt6768sound cset name='Earpiece Switch' off
		if run "$T/tone.wav"; then
			RESULT="FAIL: the tone is also there with the earpiece off (crosstalk or another output is active)"
		else
			RESULT="PASS: earpiece tone heard by a microphone at $DB dBFS and absent in the control run"
		fi
		break
	fi
done
"$SS" off
echo "EARPIECE_LOOP: $RESULT"
case "$RESULT" in PASS*) exit 0 ;; *) exit 1 ;; esac
