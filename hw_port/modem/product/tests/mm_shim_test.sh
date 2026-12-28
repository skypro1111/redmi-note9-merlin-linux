#!/bin/bash
# Offline test of mm-status-shim.py in a Debian trixie container on a private session bus, read
# back through libmm-glib (gir1.2-modemmanager-1.0, the library Phosh uses) the way Phosh reads it:
#   no status -> no modem; connected -> modem with signal/technology/operator/state/SIM path,
#   no identifiers; a change -> PropertiesChanged reaches the client; stale -> modem removed;
#   fresh again -> added again; Enable() succeeds (no-op); refuses to start when the
#   modemmanager package is installed (and not masked) or the bus name is taken.
# Voice (run 20), against tests/fake_voice.py (the mobile_mux voice socket protocol), driven the
#   way GNOME Calls 48 does it: CreateCall -> Start -> active -> DTMF -> Hangup -> DeleteCall,
#   incoming RING -> CallAdded -> Accept -> remote hangup, a second call, emergency numbers
#   refused, no number in full in the shim log; system bus: calls need the group dialout.
HERE="$(cd "$(dirname "$0")/.." && pwd)"
docker run --rm --platform linux/arm64 -v "$HERE":/p:ro debian:trixie-slim bash -c '
apt-get -qq update >/dev/null; apt-get -qq install -y --no-install-recommends python3-gi gir1.2-modemmanager-1.0 dbus >/dev/null 2>&1
dpkg-query -W -f="\${db:Status-Status}" modemmanager 2>/dev/null | grep -qx installed && echo "NOTE the modemmanager package got installed in the test container"
bad=0; ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=$((bad+1)); }
export DBUS_SESSION_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address)
export MM_SHIM_BUS=session MD_STATUS=/tmp/st.json POLL_S=1 STALE_S=20 WAIT_S=3
SHIM=/p/overlay/usr/local/lib/modem-shim/mm-status-shim.py
st() { echo "{\"time\": $(( $(date +%s) - ${3:-0} )), \"state\": \"$1\", \"if\": \"ccmni0\", \"addr\": \"10.0.0.2\", \"quality\": $2, \"dbm\": -73, \"operator\": \"Test Op\", \"act\": \"lte\", \"act_mm\": 16384, \"reg\": 1}" > $MD_STATUS.tmp; mv $MD_STATUS.tmp $MD_STATUS; }
python3 $SHIM > /tmp/shim.out 2>&1 & S=$!
sleep 1.5
python3 /p/tests/mm_shim_client.py up change gone back > /tmp/client.out 2>&1 & C=$!
sleep 2
st connected 64; touch $MD_STATUS.go-up; sleep 4
st connected 32; touch $MD_STATUS.go-change; sleep 4
st connected 32 600; touch $MD_STATUS.go-gone; sleep 4
st registered 50; touch $MD_STATUS.go-back
wait $C
cat /tmp/client.out; echo "--- shim:"; cat /tmp/shim.out
J=/tmp/client.out; j() { grep "\"tag\": \"$1\"" $J; }
# p JSON EXPR: EXPR is one of the fixed check expressions of this file (not input data)
p() { python3 -c "import json,sys; d=json.loads(sys.argv[1]); sys.exit(0 if eval(sys.argv[2]) else 1)" "$1" "$2"; }
p "$(j start)" "not d[\"present\"]" && ok "no status: no modem" || no "start"
p "$(j up)" "d[\"present\"] and d[\"quality\"]==[64,True] and d[\"act\"]==16384 and d[\"state\"]==11 and d[\"unlock\"]==1 and d[\"sim\"]!=\"/\" and d[\"operator\"]==\"Test Op\" and d[\"reg\"]==1" \
	&& ok "connected: signal 64, LTE, CONNECTED, unlocked, SIM present, operator, home (via libmm-glib)" || no "up"
p "$(j up)" "d[\"eqid\"] in (None,\"\") and d[\"imei\"] in (None,\"\")" && ok "no identifiers served" || no "identifiers"
p "$(j change)" "d[\"quality\"]==[32,True]" && ok "signal change reaches the client (PropertiesChanged)" || no "change"
p "$(j gone)" "not d[\"present\"] and \"removed\" in d[\"events\"]" && ok "stale status: modem removed" || no "gone"
p "$(j back)" "d[\"present\"] and d[\"state\"]==8 and d[\"quality\"]==[50,True]" && ok "fresh again: modem back, REGISTERED" || no "back"
p "$(j enable)" "not d[\"refused\"]" && ok "Enable() answers success (no-op)" || no "enable"
# voice
python3 /p/tests/fake_voice.py /tmp/v.sock & FV=$!
sleep 0.5; kill $S; wait $S 2>/dev/null
st connected 60
MD_VOICE_SOCK=/tmp/v.sock python3 $SHIM > /tmp/shimv.out 2>&1 & S=$!
sleep 2
( while sleep 2; do st connected 60; done ) & KEEP=$!
timeout 60 python3 /p/tests/mm_voice_client.py /tmp/v.sock > /tmp/voice.out 2>&1
kill $KEEP
J=/tmp/voice.out
cat /tmp/voice.out; echo "--- shim (voice):"; cat /tmp/shimv.out; echo "--- ops:"; cat /tmp/v.sock.ops
p "$(j voice)" "d[\"present\"]" && ok "Modem.Voice present (mm_object_get_modem_voice)" || no "voice iface"
p "$(j enable)" "d[\"ok\"]" && ok "Enable(): success, no-op" || no "enable (voice run)"
p "$(j waiting)" "d[\"value\"] is False" && ok "CallWaitingQuery: false" || no "waiting"
p "$(j emergency)" "d[\"refused\"] and d[\"calls\"]==0" && ok "CreateCall 112/911/101/*100#: refused, no call object" || no "emergency"
grep -q "\"dial\"" /tmp/v.sock.ops && ! grep -q "\"number\": \"112\"" /tmp/v.sock.ops && ok "nothing but the test numbers reached the voice socket" || no "ops"
p "$(j mo1)" "d[\"first\"]=={\"state\":0,\"dir\":2} and d[\"active\"]==4 and 1 in d[\"states\"] and d[\"dtmf\"] and d[\"terminated\"]==7 and d[\"left\"]==0 and d[\"deleted\"]>=1" \
	&& ok "outgoing: UNKNOWN/OUTGOING -> Start -> DIALING .. ACTIVE, DTMF, Hangup -> TERMINATED, DeleteCall" || no "mo1"
grep -q "\"number\": \"+380671234567\"" /tmp/v.sock.ops && ok "dial request carries the normalised number" || no "normalised"
p "$(j mt)" "d[\"seen\"]=={\"state\":3,\"dir\":1,\"number\":\"+380671112233\",\"reason\":2} and d[\"active\"]==4 and d[\"terminated\"]==7 and d[\"reason\"]==4" \
	&& ok "incoming: CallAdded, RINGING_IN with number, Accept -> ACTIVE, remote hangup -> TERMINATED" || no "mt"
p "$(j mo2)" "d[\"active\"]==4 and d[\"terminated\"]==7 and d[\"left\"]==0" && ok "a second outgoing call works (no stale call left)" || no "mo2"
p "$(j ussd)" "d[\"present\"] and d[\"r1\"].startswith(\"Balance\") and d[\"st1\"]==1 and d[\"r2\"]==\"1 Balance 2 Exit\" and d[\"st2\"]==3 and d[\"r3\"]==\"Bye\" and d[\"st3\"]==1 and d[\"bad\"]!=\"accepted\" and d[\"notif\"]==\"Network says hi\" and d[\"changed\"]" \
	&& ok "USSD (Modem3gpp.Ussd via libmm): initiate -> reply/IDLE, menu -> USER_RESPONSE, respond, *#06# refused, network notification" || no "ussd"
! grep -q "Balance" /tmp/shimv.out && ok "shim log: USSD reply text not logged" || no "ussd log"
! grep -Eq "1234567|1112233" /tmp/shimv.out && grep -q "<num..67>" /tmp/shimv.out && ok "shim log: numbers masked" || no "masking"
MC=/p/overlay/usr/local/bin/modem-call
MD_VOICE_SOCK=/tmp/v.sock python3 $MC watch 4 > /tmp/mcw.out 2>&1 & W=$!; sleep 0.5
{ echo 0671234567 | MD_VOICE_SOCK=/tmp/v.sock python3 $MC dial; sleep 1; MD_VOICE_SOCK=/tmp/v.sock python3 $MC list; MD_VOICE_SOCK=/tmp/v.sock python3 $MC hangup 1; } > /tmp/mc.out 2>&1
MD_VOICE_SOCK=/tmp/v.sock python3 $MC ussd '*100#' >> /tmp/mc.out 2>&1
cat /tmp/mc.out
wait $W; cat /tmp/mcw.out
grep -q "alerting <num..67>" /tmp/mcw.out && ok "modem-call watch prints call events" || no "watch"
grep -q "^ok" /tmp/mc.out && grep -q "active <num..67>" /tmp/mc.out && grep -q "Balance 12.50 UAH, tel <12 digits>" /tmp/mc.out && ! grep -q 1234567 /tmp/mc.out && ok "modem-call: dial (number from stdin), list, hangup, ussd; numbers masked" || no "modem-call"
kill $S; wait $S 2>/dev/null
# refusals
MD_VOICE_SOCK=/tmp/v.sock python3 $SHIM > /tmp/shimv2.out 2>&1 & S=$!; sleep 1.5
python3 $SHIM > /tmp/s2.out 2>&1; [ $? = 3 ] && grep -q "already owned" /tmp/s2.out && ok "bus name taken: refuses (rc 3)" || no "name taken"
kill $S; wait $S 2>/dev/null
mkdir -p /tmp/fake; printf "#!/bin/sh\necho installed\n" > /tmp/fake/dpkg-query; chmod +x /tmp/fake/dpkg-query
PATH=/tmp/fake:$PATH python3 $SHIM > /tmp/s3.out 2>&1; [ $? = 3 ] && grep -q "is installed and not masked" /tmp/s3.out && ok "modemmanager installed: refuses (rc 3)" || no "mm installed"
# the system bus with our policy file: root owns the name, an ordinary user reads it
mkdir -p /run/dbus /etc/dbus-1/system.d; cp /p/overlay/etc/dbus-1/system.d/mm-status-shim.conf /etc/dbus-1/system.d/
dbus-daemon --system --fork 2>/tmp/sysbus.err && sleep 0.5
st connected 77
env -u MM_SHIM_BUS python3 $SHIM > /tmp/s4.out 2>&1 & S4=$!; sleep 2
useradd -m u 2>/dev/null
su u -s /bin/sh -c "python3 -c \"
import gi; gi.require_version(\\\"Gio\\\", \\\"2.0\\\"); from gi.repository import Gio, GLib
c = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
r = c.call_sync(\\\"org.freedesktop.ModemManager1\\\", \\\"/org/freedesktop/ModemManager1\\\", \\\"org.freedesktop.DBus.ObjectManager\\\", \\\"GetManagedObjects\\\", None, None, 0, -1, None)
print(\\\"SYS\\\", r.unpack()[0][\\\"/org/freedesktop/ModemManager1/Modem/0\\\"][\\\"org.freedesktop.ModemManager1.Modem\\\"][\\\"SignalQuality\\\"])
\"" > /tmp/s5.out 2>&1
cat /tmp/s5.out | tail -2
grep -q "SYS (77, True)" /tmp/s5.out && ok "system bus + policy file: root owns the name, a normal user reads the modem" || { no "system bus"; cat /tmp/s4.out /tmp/sysbus.err; }
cat > /tmp/cw.py <<EOF2
import gi; gi.require_version("Gio", "2.0"); from gi.repository import Gio, GLib
c = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
try:
    r = c.call_sync("org.freedesktop.ModemManager1", "/org/freedesktop/ModemManager1/Modem/0", "org.freedesktop.ModemManager1.Modem.Voice", "CallWaitingQuery", None, None, 0, -1, None)
    print("CW", r.unpack()[0])
except GLib.Error as e:
    print("CW denied" if "AccessDenied" in e.message else "CW error " + e.message)
try:
    c.call_sync("org.freedesktop.ModemManager1", "/org/freedesktop/ModemManager1/Modem/0", "org.freedesktop.ModemManager1.Modem.Modem3gpp.Ussd", "Initiate", GLib.Variant("(s)", ("*#06#",)), None, 0, -1, None)
    print("USSD passed")
except GLib.Error as e:
    print("USSD denied" if "AccessDenied" in e.message else "USSD reached " + e.message.split(":")[0])
EOF2
su u -s /bin/sh -c "python3 /tmp/cw.py" > /tmp/s6.out 2>&1
usermod -aG dialout u
su u -s /bin/sh -c "python3 /tmp/cw.py" > /tmp/s7.out 2>&1
cat /tmp/s6.out /tmp/s7.out
grep -q "CW denied" /tmp/s6.out && grep -q "CW False" /tmp/s7.out && ok "system bus: voice methods only for the group dialout" || no "dialout policy"
grep -q "USSD denied" /tmp/s6.out && grep -q "USSD reached" /tmp/s7.out && ok "system bus: USSD only for the group dialout (and *#06# refused by the shim)" || no "dialout ussd policy"
kill $S4 2>/dev/null
echo "RESULT mm_shim_test=$([ $bad = 0 ] && echo PASS || echo FAIL) bad=$bad"
'
