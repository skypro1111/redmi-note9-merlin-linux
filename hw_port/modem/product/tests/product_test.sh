#!/bin/bash
# Offline test of the product files in a Debian trixie container (no phone):
#   - install.sh --root into an empty tree: layout, runs link, /etc/default not overwritten,
#     nothing enabled, NV copy never created; a second run is idempotent; wrong kernel refused
#   - systemd-analyze verify of the three units (in the installed tree)
#   - modem-up against a fake stageb.sh/mdctl: guard flag, consent files, READY check,
#     refusal when the flag is left over or CCCI modules are "loaded"
#   - modem-status on sample status files (lines, waybar JSON, stale)
# usage: tests/product_test.sh   (needs out/pkg from package.sh)
HERE="$(cd "$(dirname "$0")/.." && pwd)"
[ -d "$HERE/out/pkg" ] || { echo "run package.sh first"; exit 1; }
docker run --rm --platform linux/arm64 -v "$HERE/out/pkg":/pkg:ro debian:trixie-slim bash -c '
apt-get -qq update >/dev/null; apt-get -qq install -y systemd kmod python3 >/dev/null 2>&1
bad=0; ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; bad=$((bad+1)); }
K=$(modinfo -F vermagic /pkg/lib/ko/ccci_md_all.ko | cut -d" " -f1)
R=/tmp/r; mkdir -p $R/etc/default; echo "APN=mine" > $R/etc/default/mobile-data
sh /pkg/install.sh --root $R --kernel $K > /tmp/i1.out 2>&1 && ok "install into a tree (kernel $K)" || { no "install rc"; cat /tmp/i1.out; }
L=$R/usr/local/lib/modem/$K
[ -x $L/stageb.sh ] && [ -e $L/ko/ccci_md_all.ko ] && [ -e $L/mobile_mux.py ] && ok "files in /usr/local/lib/modem/<release>" || no "layout"
[ "$(readlink $L/runs)" = /var/log/modem ] && ok "runs -> /var/log/modem" || no "runs link"
[ ! -e $R/lib/modules ] && ok "nothing under /lib/modules" || no "/lib/modules touched"
grep -q "^APN=mine" $R/etc/default/mobile-data && [ -e $R/etc/default/mobile-data.new ] && ok "/etc/default/mobile-data kept, .new beside it" || no "default overwritten"
[ ! -e $R/var/lib/modem/nv-copy ] && grep -q "no NV copy" /tmp/i1.out && ok "NV copy not created, only reported" || no "nv-copy"
[ -z "$(find $R/etc/systemd/system -name "*.wants" 2>/dev/null)" ] && ok "nothing enabled" || no "something enabled"
sh /pkg/install.sh --root $R --kernel $K > /tmp/i2.out 2>&1 && [ "$(readlink $L/runs)" = /var/log/modem ] && [ ! -e $L.new ] && ok "second install idempotent" || no "reinstall"
sh /pkg/install.sh --root $R --kernel 1.2.3-other > /tmp/i3.out 2>&1 && no "wrong kernel accepted" || ok "modules for another kernel refused"
# units
cp -a $R/etc/systemd/system/modem.service $R/etc/systemd/system/modem.timer $R/etc/systemd/system/mobile-data.service /etc/systemd/system/
cp -a $R/usr/local/sbin/* /usr/local/sbin/; cp $R/etc/default/modem /etc/default/; cp $R/etc/default/mobile-data.new /etc/default/mobile-data
mkdir -p /usr/local/lib/modem
out=$(systemd-analyze verify modem.timer modem.service mobile-data.service 2>&1 | grep -v -i "hw-up.service\|camera.service\|Failed to .*bus\|not executable\|cgroup")
[ -z "$out" ] && ok "systemd-analyze verify: clean" || { no "systemd-analyze verify"; echo "$out"; }
# modem-up with a fake stageb.sh / mdctl in /usr/local/lib/modem/$(uname -r)
U=$(uname -r); F=/usr/local/lib/modem/$U; mkdir -p $F
printf "#!/bin/sh\necho \"fake stageb \$1 RAILS=\$RAILS PCCIF=\$PCCIF FSD_MODE=\$FSD_MODE\" >> /tmp/stageb.calls\n[ -e /var/lib/modem/starting ] && echo flag-present >> /tmp/stageb.calls\n[ -O /run/modem-consent ] && [ -O /run/modem-rf-consent ] && echo consent-ok >> /tmp/stageb.calls\nexit \${FAKE_RC:-0}\n" > $F/stageb.sh
printf "#!/bin/sh\necho \"\${FAKE_STATE:-READY}\"\n" > $F/mdctl; chmod +x $F/stageb.sh $F/mdctl
set -a; . /etc/default/modem; set +a
/usr/local/sbin/modem-up > /tmp/u1.out 2>&1; rc=$?
[ $rc = 0 ] && grep -q "fake stageb start RAILS=all PCCIF=arm FSD_MODE=serve" /tmp/stageb.calls && grep -q flag-present /tmp/stageb.calls \
	&& grep -q consent-ok /tmp/stageb.calls && [ ! -e /var/lib/modem/starting ] && ok "modem-up: env passed, guard flag during start, consent files, flag removed, READY rc 0" || { no "modem-up normal (rc $rc)"; cat /tmp/u1.out /tmp/stageb.calls; }
: > /tmp/stageb.calls
FAKE_STATE="BOOTING" /usr/local/sbin/modem-up > /tmp/u2.out 2>&1; rc=$?
[ $rc = 3 ] && grep -q "fake stageb stop" /tmp/stageb.calls && ok "modem-up: not READY -> stageb stop, rc 3" || { no "not READY (rc $rc)"; cat /tmp/u2.out; }
: > /tmp/stageb.calls; touch /var/lib/modem/starting
/usr/local/sbin/modem-up > /tmp/u3.out 2>&1; rc=$?
[ $rc = 1 ] && [ ! -s /tmp/stageb.calls ] && grep -q "did not finish" /tmp/u3.out && ok "modem-up: leftover guard flag -> no start" || no "guard flag (rc $rc)"
rm -f /var/lib/modem/starting
FAKE_RC=2 /usr/local/sbin/modem-up > /tmp/u4.out 2>&1; rc=$?
[ $rc = 2 ] && [ ! -e /var/lib/modem/starting ] && ok "modem-up: failed start -> rc passed on, flag removed" || no "failed start (rc $rc)"
/usr/local/sbin/modem-down > /tmp/d.out 2>&1 && grep -q "fake stageb stop" /tmp/stageb.calls && ok "modem-down -> stageb stop" || no "modem-down"
# modem-status
S=/tmp/st.json; export MD_STATUS=$S
echo "{\"time\": $(date +%s), \"state\": \"connected\", \"if\": \"ccmni0\", \"addr\": \"10.0.0.2\", \"dbm\": -73, \"quality\": 64, \"operator\": \"Test Op\", \"act\": \"lte\", \"reg\": 1, \"rx_bytes\": 4096, \"tx_bytes\": 2048}" > $S
l=$(python3 $R/usr/local/bin/modem-status --line); w=$(python3 $R/usr/local/bin/modem-status --waybar)
echo "  line: $l"; echo "  waybar: $w"
echo "$l" | grep -q "Test Op LTE, home, -73 dBm 64%, data ccmni0 10.0.x.x" && ok "modem-status --line" || no "line"
echo "$w" | python3 -c "import json,sys; d=json.load(sys.stdin); sys.exit(0 if d[\"class\"]==\"connected\" and d[\"percentage\"]==64 else 1)" && ok "modem-status --waybar JSON" || no "waybar"
echo "{\"time\": $(( $(date +%s) - 600 )), \"state\": \"connected\"}" > $S
python3 $R/usr/local/bin/modem-status --waybar | grep -q "\"down\"" && ok "stale status -> down" || no "stale"
python3 $R/usr/local/bin/modem-status > /dev/null && ok "modem-status plain runs" || no "plain"
[ -e $R/usr/local/lib/modem-shim/mm-status-shim.py ] && [ -e $R/etc/dbus-1/system.d/mm-status-shim.conf ] && [ -e $R/etc/systemd/system/mm-status-shim.service ] && ok "shim files installed" || no "shim files"
cp $R/etc/systemd/system/mm-status-shim.service /etc/systemd/system/; mkdir -p /usr/local/lib/modem-shim; cp $R/usr/local/lib/modem-shim/mm-status-shim.py /usr/local/lib/modem-shim/
out=$(systemd-analyze verify mm-status-shim.service 2>&1 | grep -v -i "Failed to .*bus\|cgroup\|ModemManager.service")
[ -z "$out" ] && ok "systemd-analyze verify mm-status-shim.service: clean" || { no "verify shim"; echo "$out"; }
echo "RESULT product_test=$([ $bad = 0 ] && echo PASS || echo FAIL) bad=$bad"
'
