#!/bin/sh
# ucm_test.sh: test and install the ALSA UCM2 profile of the mt6768-sound card (Redmi Note 9).
# Run ON THE PHONE as root, from a copy of hw_port/audio/ that keeps the layout
# (tools/, ucm2/, wireplumber.conf.d/).
#
#   ucm_test.sh check      test the profile from a temporary copy; nothing is installed and
#                          the mixer is put back as it was. Makes ONE sound: a 2317 Hz tone of
#                          1 s at -50 dBFS on the loudspeaker (the level the live agent used:
#                          faint, about 30 dB over the microphone noise).
#   ucm_test.sh mono       optional, one more such tone: does the loudspeaker also play a one
#                          channel stream? (see NOTES.md 9.6)
#   ucm_test.sh install    copy the profile and the WirePlumber rule into the system
#   ucm_test.sh uninstall  remove them again
#   ucm_test.sh status     what is installed, and what alsa-lib finds for the card
#
# "check" does, in this order:
#   1. copies /usr/share/alsa/ucm2 to a temporary directory and adds the profile there in the
#      same layout that "install" creates; alsa-lib is pointed at it with ALSA_CONFIG_UCM2
#   2. alsaucm list _verbs, list _devices/HiFi                        -> UCM_PARSE
#   3. set _verb HiFi only, then opens Playback_1 and Capture_1 with 1 s of silence. This is
#      what PipeWire does when it tests the card                      -> UCM_VERB_PROBE
#   4. set _enadev Speaker and Mic, plays the tone, records it with the built-in microphones
#      and measures it (numbers only, the recording is deleted)       -> UCM_SPEAKER_TONE
#   5. enables Earpiece, Headphones and Headset one after the other and opens the PCM with
#      1 s of silence (no sound)                                      -> UCM_DEVICES_OPEN
#   6. disables everything (alsaucm reset) and restores the mixer state saved at the start
# Exit code 0 if all four lines say PASS.
HERE=$(cd "$(dirname "$0")" && pwd)
A=$(cd "$HERE/.." && pwd)
AT="python3 $HERE/audiotool.py"
SRC="$A/ucm2/conf.d/mt6768-sound"
WPSRC="$A/wireplumber.conf.d/51-mt6768-disable-loopback.conf"
UCM=/usr/share/alsa/ucm2
WPDST=/etc/wireplumber/wireplumber.conf.d
CARD=mt6768sound
ASOUND=${ASOUND:-/proc/asound}      # only changed by the offline dry run of this script
F=2317; DB=-50

# The layout Debian's alsa-ucm-conf uses: the files live in ucm2/MediaTek/<name>/ and
# ucm2/conf.d/<card driver name>/<card driver name>.conf is a link to the main file.
put_tree() {
	mkdir -p "$1/MediaTek/mt6768-sound" "$1/conf.d/mt6768-sound" || return 1
	cp "$SRC/mt6768-sound.conf" "$SRC/HiFi.conf" "$1/MediaTek/mt6768-sound/" || return 1
	ln -sfn ../../MediaTek/mt6768-sound/mt6768-sound.conf "$1/conf.d/mt6768-sound/mt6768-sound.conf"
}

need_root() { [ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 2; }; }
card_number() {
	[ -e "$ASOUND/$CARD" ] || { echo "no card $CARD" >&2; exit 2; }
	N=$(readlink "$ASOUND/$CARD" | sed 's/^card//')
}

# ---- one alsaucm process for the whole test: the state of UCM (which verb and devices are
# enabled) lives in the process, so "disable" in a new process would do nothing.
ucm_start() {
	mkfifo "$T/cmd" || exit 2
	if command -v stdbuf >/dev/null; then
		stdbuf -oL alsaucm -c "hw:$N" -b "$T/cmd" > "$T/ucm.out" 2>&1 &
	else
		alsaucm -c "hw:$N" -b "$T/cmd" > "$T/ucm.out" 2>&1 &
	fi
	UP=$!
	# read-write: opening a FIFO this way never blocks, also if alsaucm has already stopped
	exec 3<> "$T/cmd"
}
# send one command and wait until alsaucm has finished it (a "get _verb" after it answers)
ucm() {
	kill -0 "$UP" 2>/dev/null || { echo "alsaucm has stopped:"; cat "$T/ucm.out"; return 1; }
	before=$(grep -c '^  _verb=' "$T/ucm.out")
	echo "$1" >&3; echo "get _verb" >&3
	i=0
	while [ "$(grep -c '^  _verb=' "$T/ucm.out")" -le "$before" ]; do
		i=$((i + 1))
		if [ $i -gt 50 ] || ! kill -0 "$UP" 2>/dev/null; then
			echo "alsaucm: '$1' failed:"; cat "$T/ucm.out"; return 1
		fi
		sleep 0.1
	done
	return 0
}
ucm_stop() {
	if [ -n "$UP" ] && kill -0 "$UP" 2>/dev/null; then
		echo "reset" >&3; echo "quit" >&3
	fi
	exec 3>&-
	[ -n "$UP" ] && wait "$UP" 2>/dev/null
	UP=
}

play_silence() { aplay -q -D "hw:$N,0" -t raw -f S16_LE -c 2 -r 48000 -d 1 /dev/zero 2>"$T/err"; }
rec_silence() { arecord -q -D "hw:$N,3" -t raw -f S16_LE -c 2 -r 48000 -d 1 /dev/null 2>"$T/err"; }

# play the tone file $1 on Playback_1 and look for the tone in Capture_1. The recording starts
# 0.5 s before playback, the file has 1.5 s of silence first: the tone is sent at 2.0 s.
tone_test() {
	arecord -q -D "hw:$N,3" -f S16_LE -c 2 -r 48000 -d 4 "$T/rec.wav" 2>"$T/rec.err" & AR=$!
	sleep 0.5
	aplay -q -D "hw:$N,0" "$1" 2>"$T/play.err"; prc=$?
	wait $AR
	[ $prc = 0 ] || { echo "aplay failed: $(cat "$T/play.err")"; rm -f "$T/rec.wav"; return 1; }
	[ -s "$T/rec.err" ] && cat "$T/rec.err"
	$AT check-burst "$T/rec.wav" $F 2.0 1.0; rc=$?
	rm -f "$T/rec.wav"
	return $rc
}

prepare() {
	need_root; card_number
	for c in alsaucm aplay arecord alsactl python3; do
		command -v $c >/dev/null || { echo "missing program: $c" >&2; exit 2; }
	done
	for s in pcm0p pcm3c; do
		st=$(head -n 1 "$ASOUND/card$N/$s/sub0/status" 2>/dev/null)
		[ "$st" = closed ] || { echo "PCM $s of the card is in use ($st): stop the sound server first (as the session user: systemctl --user stop pipewire.socket pipewire wireplumber)" >&2; exit 2; }
	done
	T=$(mktemp -d /tmp/ucmtest.XXXXXX) || exit 2
	trap '' PIPE
	trap 'ucm_stop; [ -f "$T/state" ] && alsactl -f "$T/state" restore "$N" 2>/dev/null; rm -rf "$T"' EXIT
	trap 'exit 130' INT TERM
	cp -a "$UCM" "$T/ucm2" && put_tree "$T/ucm2" || { echo "cannot build the temporary UCM tree" >&2; exit 2; }
	export ALSA_CONFIG_UCM2="$T/ucm2"
	alsactl -f "$T/state" store "$N" || { echo "cannot save the mixer state" >&2; exit 2; }
	echo "== card $CARD is hw:$N, kernel $(uname -r), $(TZ=Europe/Kyiv date '+%F %T %Z')"
	echo "== UCM tree under test: $T/ucm2 (copy of $UCM plus the profile)"
}

case "$1" in
check)
	prepare
	echo "== 1. what alsa-lib parses"
	V=$(alsaucm -c "hw:$N" list _verbs 2>&1); echo "$V"
	D=$(alsaucm -c "hw:$N" list _devices/HiFi 2>&1); echo "$D"
	alsaucm -c "hw:$N" get PlaybackPCM/Speaker/HiFi get CapturePCM/Mic/HiFi 2>&1
	R_PARSE="PASS"
	echo "$V" | grep -q ': HiFi$' || R_PARSE="FAIL (no verb HiFi)"
	for d in Speaker Earpiece Headphones Mic Headset; do
		echo "$D" | grep -q ": $d\$" || R_PARSE="FAIL (device $d missing)"
	done

	R_PROBE="not run"; R_TONE="not run"; R_OPEN="not run"
	if [ "$R_PARSE" = PASS ]; then
		ucm_start
		echo "== 2. verb only, as PipeWire tests the card: both PCMs must open"
		if ucm "set _verb HiFi"; then
			R_PROBE="PASS"
			play_silence || R_PROBE="FAIL (Playback_1: $(cat "$T/err"))"
			rec_silence || R_PROBE="$R_PROBE FAIL (Capture_1: $(cat "$T/err"))"
			case "$R_PROBE" in *FAIL*) R_PROBE=${R_PROBE#PASS } ;; esac
		else
			R_PROBE="FAIL (the verb's EnableSequence failed, see above)"
		fi
		echo "$R_PROBE"

		echo "== 3. Speaker + Mic: one tone, $F Hz, 1 s, $DB dBFS"
		if ucm "set _enadev Speaker" && ucm "set _enadev Mic"; then
			$AT gen-tone "$T/tone.wav" $F $DB 1.5 1.0 0.3 >/dev/null
			if tone_test "$T/tone.wav"; then R_TONE="PASS"; else R_TONE="FAIL (the microphones do not hear the tone)"; fi
		else
			R_TONE="FAIL (EnableSequence of Speaker or Mic failed)"
		fi

		echo "== 4. the other devices: enable, open the PCM with silence"
		R_OPEN="PASS"
		ucm "set _disdev Speaker" && ucm "set _enadev Earpiece" && play_silence || R_OPEN="FAIL (Earpiece: $(cat "$T/err" 2>/dev/null))"
		echo "Earpiece: $(amixer -c "$N" cget name='Earpiece Switch' | awk -F= '/: values=/{print "Earpiece Switch=" $2}') $(amixer -c "$N" cget name='Speaker Switch' | awk -F= '/: values=/{print "Speaker Switch=" $2}')"
		ucm "set _disdev Earpiece" && ucm "set _enadev Headphones" && play_silence || R_OPEN="$R_OPEN FAIL (Headphones: $(cat "$T/err" 2>/dev/null))"
		echo "Headphones: $(amixer -c "$N" cget name='Headphone Switch' | awk -F= '/: values=/{print "Headphone Switch=" $2}') $(amixer -c "$N" cget name='Headphone Volume' | awk -F= '/: values=/{print "Headphone Volume=" $2}')"
		ucm "set _disdev Mic" && ucm "set _enadev Headset" && rec_silence || R_OPEN="$R_OPEN FAIL (Headset: $(cat "$T/err" 2>/dev/null))"
		echo "Headset: $(amixer -c "$N" cget name='Headset Mic Switch' | awk -F= '/: values=/{print "Headset Mic Switch=" $2}') $(amixer -c "$N" cget name='PGA L Mux' | awk -F= '/: values=/{print "PGA L Mux item=" $2}')"
		case "$R_OPEN" in *FAIL*) R_OPEN=${R_OPEN#PASS } ;; esac
		ucm_stop
		echo "after reset: $(amixer -c "$N" cget name='Speaker Switch' | awk -F= '/: values=/{print "Speaker Switch=" $2}') $(amixer -c "$N" cget name='Internal Mic Switch' | awk -F= '/: values=/{print "Internal Mic Switch=" $2}')"
	fi
	echo
	echo "UCM_PARSE:        $R_PARSE"
	echo "UCM_VERB_PROBE:   $R_PROBE"
	echo "UCM_SPEAKER_TONE: $R_TONE"
	echo "UCM_DEVICES_OPEN: $R_OPEN"
	echo "(the mixer is restored to its state before the test when this script ends)"
	[ "$R_PARSE$R_PROBE$R_TONE$R_OPEN" = PASSPASSPASSPASS ]
	;;
mono)
	prepare
	ucm_start
	R="FAIL (UCM sequences failed)"
	if ucm "set _verb HiFi" && ucm "set _enadev Speaker" && ucm "set _enadev Mic"; then
		$AT gen-tone "$T/tone.wav" $F $DB 1.5 1.0 0.3 1 >/dev/null
		if tone_test "$T/tone.wav"; then
			R="PASS (a one channel stream is accepted and reaches the loudspeaker: PlaybackChannels 1 is possible for Speaker)"
		else
			R="FAIL (a one channel stream is not played: keep PlaybackChannels 2)"
		fi
	fi
	ucm_stop
	echo "UCM_SPEAKER_MONO: $R"
	case "$R" in PASS*) exit 0 ;; *) exit 1 ;; esac
	;;
install)
	need_root
	[ -d "$UCM" ] || { echo "$UCM does not exist: install the package alsa-ucm-conf first" >&2; exit 2; }
	put_tree "$UCM" || exit 1
	mkdir -p "$WPDST" && cp "$WPSRC" "$WPDST/" || exit 1
	echo "installed:"
	ls -l "$UCM/MediaTek/mt6768-sound/" "$UCM/conf.d/mt6768-sound/" "$WPDST/51-mt6768-disable-loopback.conf"
	cat <<EOF

Now restart the user session so that PipeWire and WirePlumber read the card again:
    systemctl restart phosh
If the user's sound services are still the old ones after that (same start time in
"systemctl --user status wireplumber"), restart them as the session user (not root):
    systemctl --user restart wireplumber pipewire
From now on the phone can make system sounds. To keep it quiet (as the session user):
    wpctl set-mute @DEFAULT_AUDIO_SINK@ 1
Then, as the session user, check:
    wpctl status
Expected: under Audio/Devices one device for the card and no "Loopback"; under Sinks
"... Speaker" marked with * as the default; under Sources "... Internal Microphones".
    pactl list cards | grep -E 'Name:|Active Profile|HiFi'      (needs pipewire-pulse)
Expected: profiles "HiFi (Speaker, Mic)", "HiFi (Headphones, Mic)", "HiFi (Earpiece, Mic)" and
the same three with Headset; active: the one with Speaker and Mic.
If the card still has no sink:
    journalctl --user -b -u wireplumber -u pipewire | grep -i -E 'ucm|mt6768|profile'
    dmesg | grep 'no backend DAIs'
To undo: $0 uninstall
EOF
	;;
uninstall)
	need_root
	rm -f "$UCM/conf.d/mt6768-sound/mt6768-sound.conf" "$UCM/MediaTek/mt6768-sound/mt6768-sound.conf" \
		"$UCM/MediaTek/mt6768-sound/HiFi.conf" "$WPDST/51-mt6768-disable-loopback.conf"
	rmdir "$UCM/conf.d/mt6768-sound" "$UCM/MediaTek/mt6768-sound" 2>/dev/null
	echo "removed; restart the session (systemctl restart phosh)"
	;;
status)
	card_number
	ls -l "$UCM/MediaTek/mt6768-sound/" "$UCM/conf.d/mt6768-sound/" "$WPDST/51-mt6768-disable-loopback.conf" 2>&1
	echo "card driver name: $(awk -v n="$N" '$1 == n {sub(/.*\]: /, ""); sub(/ - .*/, ""); print}' "$ASOUND/cards")"
	alsaucm -c "hw:$N" list _verbs 2>&1
	alsaucm -c "hw:$N" list _devices/HiFi 2>&1
	;;
*)
	sed -n '2,27p' "$0" | sed 's/^# \{0,1\}//'
	exit 1
	;;
esac
