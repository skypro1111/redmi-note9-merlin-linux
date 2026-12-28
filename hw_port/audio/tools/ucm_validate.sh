#!/bin/sh
# ucm_validate.sh: offline checks of the UCM profile, the WirePlumber rule and ucm_test.sh.
# Run ON THE MAC (needs Docker):   tools/ucm_validate.sh        log: ucm2/validate.log
#
# There is no mt6768-sound card off the phone, so nothing here executes a mixer command.
#   A. every cset of the profile against the control dump stored on the phone
#      (hw_port/live/asound.state.speaker-mic) and against the installed sound-setup, plus the
#      mixer state after every sequence PipeWire can run (tools/ucm_check_csets.py)
#   B. alsa-lib of Debian trixie (alsa-utils, alsa-ucm-conf 1.2.14) parses the profile in the
#      layout that "ucm_test.sh install" creates. Without a card alsa-lib cannot expand
#      ${CardId}, so a copy with ${CardId} replaced by mt6768sound is parsed, through the
#      lookup path for "no card" (ucm2/<name>/<name>.conf)
#   C. the WirePlumber rule is valid SPA JSON (spa-json-dump of pipewire-bin 1.4.2)
#   D. dry run of ucm_test.sh with stand-ins for the card (fake alsaucm batch session, aplay,
#      arecord, alsactl, amixer): checks the script's own logic and exit codes only
#   E. the real alsaucm in batch mode, driven by the command functions of ucm_test.sh, with a
#      copy of the profile without cset lines (nothing to execute without a card)
HERE=$(cd "$(dirname "$0")" && pwd)
A=$(cd "$HERE/.." && pwd)
P=$(cd "$A/../.." && pwd)
LOG="$A/ucm2/validate.log"
IMG=audio-ucm-check

docker image inspect $IMG >/dev/null 2>&1 || docker build --platform linux/arm64 -q -t $IMG - <<'EOF' || exit 2
FROM debian:trixie
RUN apt-get update && apt-get install -y --no-install-recommends alsa-utils alsa-ucm-conf libasound2-plugins pipewire-bin wireplumber python3 python3-numpy && rm -rf /var/lib/apt/lists/*
EOF

{
echo "=== A. csets against the card dump and sound-setup"
python3 "$HERE/ucm_check_csets.py" "$A/ucm2/conf.d/mt6768-sound/HiFi.conf" "$P/hw_port/live/asound.state.speaker-mic" \
	"$P/mainline_boot/rootfs/overlay/usr/local/bin/sound-setup"
echo "rc=$?"

docker run --rm --platform linux/arm64 -v "$A":/a:ro $IMG sh -c '
echo
echo "=== B. alsa-lib parse ($(dpkg-query -W -f "\${Package} \${Version}, " alsa-utils alsa-ucm-conf libasound2t64))"
cp -a /usr/share/alsa/ucm2 /tmp/ucm2
mkdir -p /tmp/ucm2/MediaTek/mt6768-sound /tmp/ucm2/conf.d/mt6768-sound
cp /a/ucm2/conf.d/mt6768-sound/*.conf /tmp/ucm2/MediaTek/mt6768-sound/
ln -sfn ../../MediaTek/mt6768-sound/mt6768-sound.conf /tmp/ucm2/conf.d/mt6768-sound/mt6768-sound.conf
ln -s conf.d/mt6768-sound /tmp/ucm2/mt6768-sound
echo "--- as delivered, no card: expected to stop at \${CardId}"
ALSA_CONFIG_UCM2=/tmp/ucm2 alsaucm -c mt6768-sound list _verbs 2>&1 | sed -n 2,3p
sed -i "s/\${CardId}/mt6768sound/g" /tmp/ucm2/MediaTek/mt6768-sound/HiFi.conf
export ALSA_CONFIG_UCM2=/tmp/ucm2
U="alsaucm -c mt6768-sound"
echo "--- with \${CardId} replaced, read through the conf.d link"
$U list _verbs 2>&1 | grep -v "no soundcards"
$U list _devices/HiFi 2>&1 | grep -v "no soundcards"
for d in Speaker Earpiece Headphones; do $U get PlaybackPCM/$d/HiFi get PlaybackPriority/$d/HiFi get PlaybackChannels/$d/HiFi list1 _conflictingdevs/$d/HiFi 2>&1 | grep -v "no soundcards"; done
for d in Mic Headset; do $U get CapturePCM/$d/HiFi get CapturePriority/$d/HiFi get CaptureChannels/$d/HiFi list1 _conflictingdevs/$d/HiFi 2>&1 | grep -v "no soundcards"; done
n=$($U list _devices/HiFi 2>/dev/null | grep -c -E ": (Speaker|Earpiece|Headphones|Mic|Headset)\$")
[ "$n" = 5 ] && echo "UCM_PARSE_OFFLINE: PASS (verb HiFi, 5 devices)" || echo "UCM_PARSE_OFFLINE: FAIL"

echo
echo "=== C. WirePlumber rule ($(dpkg-query -W -f "\${Package} \${Version}, " wireplumber pipewire-bin))"
spa-json-dump /a/wireplumber.conf.d/51-mt6768-disable-loopback.conf | tr -d " \n"; echo
spa-json-dump /a/wireplumber.conf.d/51-mt6768-disable-loopback.conf >/dev/null && echo "WP_RULE_SYNTAX: PASS" || echo "WP_RULE_SYNTAX: FAIL"
grep -c "device.disabled" /usr/share/wireplumber/scripts/monitors/alsa.lua | sed "s/^/lines with device.disabled in the installed alsa.lua: /"

echo
echo "=== D. dry run of ucm_test.sh with stand-ins (logic of the script only)"
mkdir -p /shim /fake/card1/pcm0p/sub0 /fake/card1/pcm3c/sub0
ln -s card1 /fake/mt6768sound
echo closed > /fake/card1/pcm0p/sub0/status; echo closed > /fake/card1/pcm3c/sub0/status
echo " 1 [mt6768sound    ]: mt6768-sound - mt6768-sound" > /fake/cards
cat > /shim/alsaucm <<"EOS"
#!/bin/sh
# stand-in: list/get go to the real alsaucm (no-card path, ${CardId} replaced); a batch
# session is faked and logs the commands it gets
t="$ALSA_CONFIG_UCM2"; [ -n "$t" ] || t=/usr/share/alsa/ucm2
if [ "$3" = -b ]; then
	while IFS= read -r l; do
		case "$l" in
		"get _verb") echo "  _verb=HiFi" ;;
		quit) exit 0 ;;
		*) echo "$l" >> /tmp/ucm_cmds
		   [ "$l" = "$FAIL_ON" ] && { echo "alsaucm: error failed to $l: Invalid argument"; exit 1; } ;;
		esac
	done < "$4"
	exit 0
fi
sed -i "s/\${CardId}/mt6768sound/g" "$t/MediaTek/mt6768-sound/HiFi.conf" 2>/dev/null
[ -e "$t/mt6768-sound" ] || ln -s conf.d/mt6768-sound "$t/mt6768-sound"
shift 2
ALSA_CONFIG_UCM2="$t" /usr/bin/alsaucm -c mt6768-sound "$@" 2>&1 | grep -v "no soundcards"
EOS
cat > /shim/aplay <<"EOS"
#!/bin/sh
for a; do f=$a; done
[ "$f" = /dev/zero ] || python3 -c "import wave,sys; print(wave.open(sys.argv[1]).getnchannels())" "$f" > /tmp/played_channels
exit 0
EOS
cat > /shim/arecord <<"EOS"
#!/bin/sh
for a; do f=$a; done
[ "$f" = /dev/null ] && exit 0
python3 - "$f" "${SHIM_TONE:-1}" <<"EOP"
import sys, numpy as np
sys.dont_write_bytecode = True
sys.path.insert(0, "/a/tools")
import audiotool as at
sr = 48000; n = 4 * sr; t = np.arange(n) / sr; r = np.random.default_rng(1)
x = r.normal(0, 10 ** (-70 / 20), n)
if sys.argv[2] == "1":
    x += ((t > 2.1) & (t < 3.1)) * 10 ** (-75 / 20) * np.sin(2 * np.pi * 2317 * t)
at.write_wav(sys.argv[1], x, r.normal(0, 10 ** (-70 / 20), n))
EOP
EOS
cat > /shim/alsactl <<"EOS"
#!/bin/sh
case "$3" in store) echo state > "$2" ;; restore) echo "alsactl restore" >> /tmp/ucm_cmds ;; esac
EOS
printf "#!/bin/sh\necho \"  : values=on\"\n" > /shim/amixer
chmod +x /shim/*
cp -r /a /w
run() { rm -f /tmp/ucm_cmds /tmp/played_channels; PYTHONDONTWRITEBYTECODE=1 ASOUND=/fake PATH=/shim:$PATH sh /w/tools/ucm_test.sh "$@" > /tmp/out 2>&1; rc=$?; }
ok=1
run check;                 grep "^UCM_" /tmp/out; echo "   exit $rc (expect 0), commands sent: $(grep -c . /tmp/ucm_cmds), last: $(tail -n 2 /tmp/ucm_cmds | tr "\n" ";")"; [ $rc = 0 ] || ok=0
tr "\n" ";" < /tmp/ucm_cmds; echo
SHIM_TONE=0 run check;     grep "^UCM_SPEAKER_TONE" /tmp/out; echo "   exit $rc (expect 1: no tone in the recording)"; [ $rc = 1 ] || ok=0
FAIL_ON="set _enadev Earpiece" run check; grep "^UCM_DEVICES_OPEN" /tmp/out | cut -c1-90; echo "   exit $rc (expect 1: a sequence fails), restore still done: $(grep -c "alsactl restore" /tmp/ucm_cmds)"; [ $rc = 1 ] || ok=0
FAIL_ON="set _verb HiFi" run check; grep "^UCM_VERB_PROBE" /tmp/out | cut -c1-90; echo "   exit $rc (expect 1)"; [ $rc = 1 ] || ok=0
run mono;                  grep "^UCM_SPEAKER_MONO" /tmp/out | cut -c1-80; echo "   exit $rc (expect 0), channels of the played file: $(cat /tmp/played_channels)"; [ $rc = 0 ] && [ "$(cat /tmp/played_channels)" = 1 ] || ok=0
echo RUNNING > /fake/card1/pcm0p/sub0/status; run check; head -n 1 /tmp/out | cut -c1-60; echo "   exit $rc (expect 2: PCM busy)"; [ $rc = 2 ] || ok=0
echo closed > /fake/card1/pcm0p/sub0/status
run install; echo "install exit $rc"; ls -l /usr/share/alsa/ucm2/conf.d/mt6768-sound/ /usr/share/alsa/ucm2/MediaTek/mt6768-sound/ /etc/wireplumber/wireplumber.conf.d/ | grep -v "^total" | awk "{print \$1, \$9, \$10, \$11}"
[ -f /usr/share/alsa/ucm2/conf.d/mt6768-sound/mt6768-sound.conf ] && [ -f /etc/wireplumber/wireplumber.conf.d/51-mt6768-disable-loopback.conf ] || ok=0
run status; grep -E "driver name|: HiFi|: Speaker|: Headset" /tmp/out
run uninstall; echo "uninstall exit $rc, files left: $(find /usr/share/alsa/ucm2 /etc/wireplumber -name "*mt6768*" | wc -l)"
[ -e /usr/share/alsa/ucm2/conf.d/mt6768-sound ] && ok=0
[ $ok = 1 ] && echo "UCM_TEST_DRY_RUN: PASS" || echo "UCM_TEST_DRY_RUN: FAIL"

echo
echo "=== E. real alsaucm batch session with the functions of ucm_test.sh (profile copy without cset lines)"
sed -i "/^[[:space:]]*cset /d" /tmp/ucm2/MediaTek/mt6768-sound/HiFi.conf
printf "#!/bin/sh\nshift 2\nexec /usr/bin/alsaucm -c mt6768-sound \"\$@\"\n" > /shim/alsaucm
sed -n "/^ucm_start() {/,/^ucm_stop() {/p" /a/tools/ucm_test.sh | sed "\$d" > /tmp/h.sh
sed -n "/^ucm_stop() {/,/^}/p" /a/tools/ucm_test.sh >> /tmp/h.sh
PATH=/shim:$PATH; T=/tmp/t; mkdir -p $T; N=1; trap "" PIPE
. /tmp/h.sh
ok=1
ucm_start
for c in "set _verb HiFi" "set _enadev Speaker" "set _enadev Mic" "set _disdev Speaker" "set _enadev Earpiece" "set _disdev Earpiece" "set _enadev Headphones" "set _disdev Mic" "set _enadev Headset"; do
	if ucm "$c"; then echo "ok: $c"; else echo "FAILED: $c"; ok=0; fi
done
if ucm "set _enadev Speaker" >/dev/null; then echo "FAILED: Speaker was enabled while Headphones is on"; ok=0; else echo "ok: Speaker refused while Headphones is enabled, alsaucm stops as on any failing command"; fi
ucm_stop
rm -f $T/cmd; ucm_start
ucm "set _verb HiFi" && ucm "set _enadev Speaker" || ok=0
ucm_stop; [ -z "$UP" ] && echo "ok: reset, quit, alsaucm ended" || ok=0
[ $ok = 1 ] && echo "UCM_BATCH_SESSION: PASS" || echo "UCM_BATCH_SESSION: FAIL"
'
} 2>&1 | tee "$LOG"
