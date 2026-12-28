#!/bin/sh
# Stage A of the modem plan on the phone: runs mdstagea.ko in one mode and
# prints what it did. No modem firmware is loaded or started; nothing can
# transmit. See ../SCOPING.md sections 8b and 8c.
#
#   stagea.sh check      read and print only (run this first)
#   stagea.sh poweroff   switch the MD1 power domain off (bus protection, isolation, reset)
#   stagea.sh remap      program remap BANK0/BANK4 to the stock values (needs poweroff first)
#   stagea.sh all        poweroff, then remap
#   stagea.sh undo       write the eight remap registers back to 0 (the domain stays off)
#   stagea.sh --parse FILE   print the verdict for a result file again (any machine)
# Options: --ko FILE (default: mdstagea.ko next to this script, then out/mdstagea.ko), --out FILE
#
# What it changes: only what the module writes (list in SCOPING.md 8c). Nothing
# on storage except the result file. A reboot puts every register back; the
# lock bit is never set.
# It ends with three fixed lines:
#   STAGE_A VERDICT: OK|REFUSED|FAILED|FAULT|INCOMPLETE ...
#   STAGE_A STATE: domain=on|off|other remap=zero|stock|other lock=clear|set
#   STAGE_A WIFI: before=... after=...
# Exit code: 0 OK, 3 REFUSED, 4 FAILED or FAULT, 2 INCOMPLETE, 1 usage.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
KO="$HERE/mdstagea.ko"; [ -f "$KO" ] || KO="$HERE/out/mdstagea.ko"
OUT=""
MODE=""
PARSE=""
while [ $# -gt 0 ]; do
	case "$1" in
	check|poweroff|remap|all|undo) MODE="$1" ;;
	--ko) KO="$2"; shift ;;
	--out) OUT="$2"; shift ;;
	--parse) PARSE="$2"; shift ;;
	*) echo "usage: stagea.sh check|poweroff|remap|all|undo [--ko FILE] [--out FILE] | --parse FILE"; exit 1 ;;
	esac
	shift
done

wifi_state() {
	if [ -e /sys/class/net/wlan0 ]; then
		echo "$(cat /sys/class/net/wlan0/operstate 2>/dev/null || echo unknown)"
	else
		echo none
	fi
}

verdict() {
	awk '
	function reg(phase, name) { return ((phase "," name) in v) ? v[phase "," name] : "" }
	function hex(s,   i, c, n, d) {
		n = 0; s = tolower(s); sub(/^0x/, "", s)
		for (i = 1; i <= length(s); i++) {
			c = substr(s, i, 1); d = index("0123456789abcdef", c) - 1
			if (d < 0) return -1
			n = n * 16 + d
		}
		return n
	}
	function bit(val, b) { return int(hex(val) / (2 ^ b)) % 2 }
	/^INFO mode=/ { sub(/^INFO mode=/, ""); mode = $0 }
	/^WIFI / { wifi = $0; sub(/^WIFI /, "", wifi) }
	/^mdstagea: BEGIN / { begin = 1 }
	/^mdstagea: END / { end = 1 }
	/^mdstagea: REG / {
		ph = ""; nm = ""; val = ""
		for (i = 3; i <= NF; i++) {
			split($i, kv, "=")
			if (kv[1] == "phase") ph = kv[2]
			if (kv[1] == "name") nm = kv[2]
			if (kv[1] == "val") val = kv[2]
		}
		v[ph "," nm] = val; seen[ph] = 1
	}
	/^mdstagea: WRITE / { nw++; wline[nw] = $0; sub(/^mdstagea: WRITE /, "", wline[nw]) }
	/^mdstagea: GUARD / { g[++ng] = $0; sub(/^mdstagea: /, "", g[ng]) }
	/^mdstagea: NOTE / { g[++ng] = $0; sub(/^mdstagea: /, "", g[ng]) }
	/^mdstagea: FAULT / { g[++ng] = $0; sub(/^mdstagea: /, "", g[ng]) }
	/^mdstagea: RESULT / {
		res = $0; sub(/^mdstagea: RESULT /, "", res)
		for (i = 3; i <= NF; i++) {
			split($i, kv, "=")
			if (kv[1] == "result") result = kv[2]
			if (kv[1] == "writes") writes = kv[2]
			if (kv[1] == "step") step = kv[2]
		}
		why = res; sub(/^.*why=/, "", why)
	}
	END {
		last = ("after" in seen) ? "after" : "before"
		print "MODEM STAGE A   mode=" mode "   (no modem firmware, nothing transmits)"
		print ""
		if (!begin || !end || result == "" || !("before" in seen)) {
			print "The kernel log of this run is not complete (BEGIN, RESULT or END missing)."
			print ""
			print "STAGE_A VERDICT: INCOMPLETE (read dmesg | grep mdstagea by hand before doing anything else)"
			print "STAGE_A STATE: unknown"
			print "STAGE_A WIFI: " (wifi == "" ? "not recorded" : wifi)
			exit 2
		}
		print "  before any write:"
		for (i = 1; i <= ng; i++) print "    " g[i]
		print ""
		printf "  %-22s %-12s %-12s\n", "register", "before", last == "after" ? "after" : "(no change)"
		n = split("MD1_PWR_CON PWR_STATUS PWR_STATUS_2ND MD_EXTRA_PWR_CON MD_SRAM_ISO_CON POWERON_CONFIG_EN TOPAXI_PROTECTEN TOPAXI_PROTECTSTA1 TOPAXI_PROTECTEN_1 TOPAXI_PROTECTSTA1_1 MD1_BANK0_MAP0 MD1_BANK0_MAP1 MD1_BANK0_MAP2 MD1_BANK0_MAP3 MD1_BANK1_MAP0 MD1_BANK1_MAP1 MD1_BANK1_MAP2 MD1_BANK1_MAP3 MD1_BANK4_MAP0 MD1_BANK4_MAP1 MD1_BANK4_MAP2 MD1_BANK4_MAP3 MD_HW_REMAP_LOCK MD_SRCCLKENA", names, " ")
		for (i = 1; i <= n; i++) {
			b = reg("before", names[i]); a = reg(last, names[i])
			printf "  %-22s %-12s %-12s%s\n", names[i], b, last == "after" ? a : "", (last == "after" && a != b) ? "  changed" : ""
		}
		print ""
		print "  writes: " (nw + 0)
		for (i = 1; i <= nw; i++) print "    " wline[i]
		print ""

		s1 = bit(reg(last, "PWR_STATUS"), 0); s2 = bit(reg(last, "PWR_STATUS_2ND"), 0)
		p1 = reg(last, "TOPAXI_PROTECTSTA1"); p2 = reg(last, "TOPAXI_PROTECTSTA1_1")
		prot = bit(p1, 3) + bit(p1, 4) + bit(p1, 7) + bit(p2, 6)
		c = reg(last, "MD1_PWR_CON")
		is_on = bit(c, 0) && !bit(c, 1) && bit(c, 2) && bit(c, 3) && !bit(c, 4) && !bit(c, 8)
		is_off = !bit(c, 0) && bit(c, 1) && !bit(c, 2) && !bit(c, 3) && bit(c, 4) && bit(c, 8)
		if (is_on && s1 && s2 && prot == 0) dom = "on"
		else if (is_off && !s1 && !s2 && prot == 4 && bit(reg(last, "MD_EXTRA_PWR_CON"), 0)) dom = "off"
		else dom = "other"
		z = 1; st = 1
		split("0x00b100af 0x00b500b3 0x00b900b7 0x00bd00bb", s0, " ")
		split("0x007b0079 0x007f007d 0x00830081 0x00770085", s4, " ")
		for (i = 0; i < 4; i++) {
			b0 = reg(last, "MD1_BANK0_MAP" i); b1 = reg(last, "MD1_BANK1_MAP" i); b4 = reg(last, "MD1_BANK4_MAP" i)
			if (hex(b0) != 0 || hex(b4) != 0) z = 0
			if (b0 != s0[i + 1] || b4 != s4[i + 1]) st = 0
			if (hex(b1) != 0) { z = 0; st = 0 }
		}
		rm = z ? "zero" : st ? "stock" : "other"
		lk = bit(reg(last, "MD_HW_REMAP_LOCK"), 16) ? "set" : "clear"

		if (result == "ok") { print "STAGE_A VERDICT: OK mode=" mode " writes=" writes; rc = 0 }
		else if (result == "refused") { print "STAGE_A VERDICT: REFUSED, nothing written (" why ")"; rc = 3 }
		else if (result == "failed") { print "STAGE_A VERDICT: FAILED at step " step " after " writes " writes (" why ")"; rc = 4 }
		else { print "STAGE_A VERDICT: FAULT, the module blocked one of its own writes; do not go on, report (" why ")"; rc = 4 }
		print "STAGE_A STATE: domain=" dom " remap=" rm " lock=" lk
		print "STAGE_A WIFI: " (wifi == "" ? "not recorded" : wifi)
		exit rc
	}' "$1"
}

if [ -n "$PARSE" ]; then
	[ -f "$PARSE" ] || { echo "no such file: $PARSE"; exit 1; }
	verdict "$PARSE"; exit $?
fi
[ -n "$MODE" ] || { echo "usage: stagea.sh check|poweroff|remap|all|undo [--ko FILE] [--out FILE] | --parse FILE"; exit 1; }
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
[ -f "$KO" ] || { echo "module not found: $KO"; exit 1; }
VM="$(modinfo -F vermagic "$KO" 2>/dev/null | cut -d' ' -f1)"
if [ -n "$VM" ] && [ "$VM" != "$(uname -r)" ]; then
	echo "module is built for kernel $VM, this is $(uname -r): not loading it"; exit 1
fi
TAG="$(date +%s)p$$"
[ -n "$OUT" ] || OUT="./mdstagea-$MODE-$TAG.txt"
W0="$(wifi_state)"
MSG="$(insmod "$KO" tag="$TAG" mode="$MODE" 2>&1)"; RC=$?
sleep 1
[ "$MODE" = check ] || sleep 5
W1="$(wifi_state)"
{
	echo "# mdstagea result file"
	echo "INFO tag=$TAG"
	echo "INFO mode=$MODE"
	echo "INFO kernel=$(uname -r)"
	echo "INFO time=$(date '+%Y-%m-%d_%H:%M:%S_%Z')"
	echo "INSMOD rc=$RC msg=$MSG"
	dmesg | sed 's/^\[[^]]*\] *//' | awk -v t="tag=$TAG" '
		/^mdstagea: BEGIN / { on = index($0, t) > 0 }
		on && /^mdstagea: / { print }
		/^mdstagea: END / { on = 0 }'
	echo "WIFI before=$W0 after=$W1$( [ "$W0" = up ] && [ "$W1" != up ] && echo ' DROPPED' )"
} > "$OUT"
verdict "$OUT" > "$OUT.verdict.txt"; RC=$?
cat "$OUT.verdict.txt"
echo "(raw lines: $OUT, this table: $OUT.verdict.txt)"
exit $RC
