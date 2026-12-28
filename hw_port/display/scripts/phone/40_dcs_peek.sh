#!/bin/bash
# Display bring-up, step 4: ask the panel itself (read-only DCS reads through
# the DSI link). The picture blinks once per read. See the header of
# panel/dsi_dcs_peek/dsi_dcs_peek.c.
#
#   40_dcs_peek.sh            KO=<dir with dsi_dcs_peek.ko> to override the place
#
# Refuses to run unless the DRM connector is enabled with dpms On: with the
# display pipeline off, the DSI registers are clock gated and touching them
# hangs the phone.
KO="${KO:-/usr/local/lib/display/$(uname -r)}"
C=$(ls -d /sys/class/drm/card*-DSI-* 2>/dev/null | head -1)
[ -n "$C" ] || { echo "no DSI connector in /sys/class/drm"; exit 1; }
en=$(cat "$C/enabled"); dp=$(cat "$C/dpms")
echo "$C: enabled=$en dpms=$dp consoleblank=$(cat /sys/module/kernel/parameters/consoleblank)"
[ "$en" = enabled ] && [ "$dp" = On ] || { echo "the display pipeline is not on: NOT loading the module"; exit 1; }
[ -f "$KO/dsi_dcs_peek.ko" ] || { echo "no $KO/dsi_dcs_peek.ko"; exit 1; }
rmmod dsi_dcs_peek 2>/dev/null
insmod "$KO/dsi_dcs_peek.ko" || { echo "insmod failed:"; dmesg | tail -5; exit 1; }
sleep 0.5
dmesg | grep -E "dsi_dcs_peek|dsi get|polling dsi|type is 0x02|not recognized" | tail -40
rmmod dsi_dcs_peek
cat <<'TXT'

How to read it:
 * "N of 14 reads answered", N > 0, and 0a = 9c: the panel has power, is out of
   reset, got the init commands and believes it is displaying. If the picture
   is still black the HS video stream is not understood (see NOTES.md, branch B2).
 * 0a = 08 or 18 or another value without bit 2 (04): the panel answers but is
   not in "display on": the init commands did not take (NOTES.md, branch B3).
 * every read "error -62" (ETIME) or "no data": no answer from the panel. The
   LP link, the bias rails or the reset are wrong, or the mainline driver's read
   path does not work on this SoC (it has not been proven on MT6768). This
   result alone decides nothing (NOTES.md, branch B4).
 * 52 = ff and 54 = 24 are what the init sequence wrote (known content).
TXT
