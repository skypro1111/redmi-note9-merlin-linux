#!/bin/sh
# Play a WAV on Playback_1 and record Capture_1 (and optionally Capture_2) at the same time.
# The recordings stay in /tmp and are deleted by the caller.
# usage: playrec.sh play.wav seconds [second-capture-pcm]
cd /tmp || exit 1
rm -f rec.wav rec2.wav
arecord -q -D hw:mt6768sound,3 -f S16_LE -c 2 -r 48000 -d "$2" rec.wav 2>rec.err &
[ -n "$3" ] && arecord -q -D hw:mt6768sound,"$3" -f S16_LE -c 2 -r 48000 -d "$2" rec2.wav 2>rec2.err &
sleep 0.5
aplay -q -D hw:mt6768sound,0 "$1" 2>play.err; echo "aplay rc=$?"
wait
cat play.err rec.err rec2.err 2>/dev/null
