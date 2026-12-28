#!/bin/sh
# X1: does the EMI MPU let a non-AP master reach DRAM that no region covers?
# The WiFi stack is started once WITHOUT the two regions (26 and 29) that the
# port normally asks TF-A to open for the connectivity chip. If WiFi still
# comes up, uncovered DRAM is open to other masters (the modem plan needs no
# new tee1). If it does not and the MPU records a violation, it is closed.
# See ../SCOPING.md, section 8d.
#
# The regions cannot be removed once set (TF-A offers no clear call), so the
# experiment has to be the first WiFi start of a boot. Two ways to get there,
# both from the Mac, both change nothing on storage and are gone at the next
# boot because they live only in that boot's kernel command line:
#
#   way 1 (the normal start path, preferred)
#     KERNEL=out/srv/Image.gz DTB=<the usual tree> ./boot_emmc.sh wifiport_shim.emimpu=0
#     modprobe takes "module.option=value" from the kernel command line, so
#     connsys.service loads wifiport_shim with emimpu=0 by itself. Then:
#       x1.sh [--with-emi-vio]
#
#   way 2 (if way 1 reports "not armed")
#     KERNEL=... DTB=... ./boot_emmc.sh systemd.mask=connsys.service
#     WiFi is not started at boot. Then:
#       x1.sh --start [--with-emi-vio]
#     which writes "options wifiport_shim emimpu=0" to /run/modprobe.d (tmpfs)
#     and runs the unchanged /usr/local/sbin/connsys-up.
#
#   x1.sh --parse FILE     print the verdict for a result file again
# Options: --dir DIR   where mdprecheck.ko and precheck.sh are (default: next
#                      to this script, then ../precheck)
#          --out FILE
#          --with-emi-vio  also read the EMI MPU violation status (CEN_EMI);
#                      needed to tell "closed" from "WiFi failed for another reason"
#
# What it changes while it runs: nothing on storage but its result files. It
# loads mdprecheck (read-only, never stays loaded). With --start it writes one
# file in /run and starts WiFi. In that boot regions 26 and 29 stay unset; if
# the answer is "closed", WiFi is down until the next boot (use USB).
# It ends with one fixed line:
#   X1 VERDICT: OPEN | CLOSED | CLOSED-UNCONFIRMED | UNCLEAR | INVALID  (reason)
# Exit code: 0 OPEN, 3 CLOSED or CLOSED-UNCONFIRMED, 4 UNCLEAR, 2 INVALID, 1 usage.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
DIR=""
OUT=""
PARSE=""
START=0
EMI=0
# test hooks
CMDLINE_FILE="${X1_CMDLINE_FILE:-/proc/cmdline}"
SYSFS="${X1_SYSFS:-/sys}"
RUNDIR="${X1_RUNDIR:-/run}"
CONNSYS_UP="${X1_CONNSYS_UP:-/usr/local/sbin/connsys-up}"
while [ $# -gt 0 ]; do
	case "$1" in
	--start) START=1 ;;
	--with-emi-vio) EMI=1 ;;
	--dir) DIR="$2"; shift ;;
	--out) OUT="$2"; shift ;;
	--parse) PARSE="$2"; shift ;;
	*) echo "usage: x1.sh [--start] [--with-emi-vio] [--dir DIR] [--out FILE] | --parse FILE"; exit 1 ;;
	esac
	shift
done

verdict() {
	awk '
	function hexval(s,   i, c, n, d) {
		n = 0; s = tolower(s); sub(/^0x/, "", s)
		for (i = 1; i <= length(s); i++) {
			c = substr(s, i, 1); d = index("0123456789abcdef", c) - 1
			if (d < 0) return -1
			n = n * 16 + d
		}
		return n
	}
	function field(line, key,   i, n, a, kv) {
		n = split(line, a, " ")
		for (i = 1; i <= n; i++) { split(a[i], kv, "="); if (kv[1] == key) return kv[2] }
		return ""
	}
	/^ARMED / { armed_cmd = field($0, "cmdline"); param = field($0, "param"); way = field($0, "way") }
	/^CONNSYS / { connsys = field($0, "state") }
	/^SHIM\|/ {
		nshim++
		if ($0 ~ /region 26: left alone \(emimpu=0\)/) la26 = 1
		if ($0 ~ /region 29: left alone \(emimpu=0\)/) la29 = 1
		if ($0 ~ /open for AP and CONN|already open/) opened = 1
	}
	/^WLAN / { wlan = field($0, "present"); oper = field($0, "operstate") }
	/^LINK / { link = field($0, "connected") }
	/^SCAN / { bss = field($0, "bss") + 0 }
	/^mdprecheck: MPU r=26 / { r26 = 1; z26 = (field($0, "st") == "ok" && hexval(field($0, "sa")) == 0 && hexval(field($0, "ea")) == 0 && hexval(field($0, "apc0")) == 0) }
	/^mdprecheck: MPU r=29 / { r29 = 1; z29 = (field($0, "st") == "ok" && hexval(field($0, "sa")) == 0 && hexval(field($0, "ea")) == 0 && hexval(field($0, "apc0")) == 0) }
	/^mdprecheck: REG blk=cen_emi name=EMI_MPUS / { have_vio = 1; mpus = field($0, "val") }
	/^mdprecheck: REG blk=cen_emi name=EMI_MPUT / { mput = field($0, "val") }
	END {
		print "X1   WiFi start without EMI MPU regions 26 and 29"
		print ""
		printf "  %-34s %s\n", "kernel command line option", armed_cmd == "" ? "(not recorded)" : armed_cmd
		printf "  %-34s %s\n", "wifiport_shim emimpu parameter", param == "" ? "(not recorded)" : param " (N = regions not requested)"
		printf "  %-34s 26:%s 29:%s%s\n", "shim said \"left alone\"", la26 ? "yes" : "no", la29 ? "yes" : "no", opened ? "  BUT a region was opened in this boot" : ""
		printf "  %-34s 26:%s 29:%s\n", "regions read back as unset", r26 ? (z26 ? "yes" : "NO") : "not read", r29 ? (z29 ? "yes" : "NO") : "not read"
		printf "  %-34s %s\n", "WiFi start (connsys)", connsys
		printf "  %-34s %s, %s\n", "wlan0", wlan == "yes" ? "present" : "absent", oper
		printf "  %-34s %d, link %s\n", "networks seen in a scan", bss, link == "yes" ? "connected" : "not connected"
		if (have_vio) {
			m = hexval(mpus)
			if (m == 0) printf "  %-34s none since reset (EMI_MPUS=%s)\n", "EMI MPU violation", mpus
			else {
				dom = int(m / 2097152) % 16; reg = int(m / 65536) % 32
				printf "  %-34s latched: domain %d, region %d, master id 0x%04x (EMI_MPUS=%s EMI_MPUT=%s)\n", "EMI MPU violation", dom, reg, m % 65536, mpus, mput
			}
		} else printf "  %-34s not read (run again with --with-emi-vio; the status stays until reset)\n", "EMI MPU violation"
		print ""

		# The parameter is the proof of arming. The "left alone" lines are only
		# shown: a start that dies early never gets to ask for region 29.
		if (param != "N" || opened) {
			print "X1 VERDICT: INVALID (not armed: WiFi was started with the regions requested, or not started by the shim at all. Reboot with the option and run again)"; exit 2
		}
		if (!r26 || !r29) { print "X1 VERDICT: INVALID (regions 26 and 29 could not be read back; mdprecheck did not run)"; exit 2 }
		if (!z26 || !z29) { print "X1 VERDICT: INVALID (region 26 or 29 is set although the shim left it alone: something else set it)"; exit 2 }
		wifi_ok = (connsys == "active" && wlan == "yes" && (bss > 0 || link == "yes"))
		wifi_dead = (connsys != "active" || wlan != "yes")
		vio = have_vio && hexval(mpus) != 0
		vdom = vio ? int(hexval(mpus) / 2097152) % 16 : -1
		if (wifi_ok && !vio) {
			print "X1 VERDICT: OPEN (WiFi runs with regions 26 and 29 unset" (have_vio ? ", no violation recorded" : ", violation status not read") ": DRAM that no region covers is reachable by the connectivity chip)"; exit 0
		}
		if (wifi_ok && vio) {
			print "X1 VERDICT: UNCLEAR (WiFi runs, but a violation by domain " vdom " is recorded: report both)"; exit 4
		}
		if (wifi_dead && vio && vdom == 2) {
			print "X1 VERDICT: CLOSED (WiFi did not start and the MPU recorded a violation by domain 2, the connectivity chip: uncovered DRAM is closed to other masters)"; exit 3
		}
		if (wifi_dead && vio) {
			print "X1 VERDICT: UNCLEAR (WiFi did not start; a violation is recorded, but by domain " vdom ", not 2)"; exit 4
		}
		if (wifi_dead && !have_vio) {
			print "X1 VERDICT: CLOSED-UNCONFIRMED (WiFi did not start without the regions; run x1.sh --with-emi-vio now, in this boot, to see whether the MPU recorded it)"; exit 3
		}
		if (wifi_dead) {
			print "X1 VERDICT: UNCLEAR (WiFi did not start, but no violation is recorded: the cause may be something else; keep dmesg)"; exit 4
		}
		print "X1 VERDICT: UNCLEAR (wlan0 is there but no network was seen and there is no link; scan again by hand before deciding)"; exit 4
	}' "$1"
}

if [ -n "$PARSE" ]; then
	[ -f "$PARSE" ] || { echo "no such file: $PARSE"; exit 1; }
	verdict "$PARSE"; exit $?
fi
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
if [ -z "$DIR" ]; then
	DIR="$HERE"
	[ -f "$DIR/precheck.sh" ] || DIR="$HERE/../precheck"
fi
KO="$DIR/mdprecheck.ko"; [ -f "$KO" ] || KO="$DIR/out/mdprecheck.ko"
[ -f "$DIR/precheck.sh" ] && [ -f "$KO" ] || { echo "precheck.sh and mdprecheck.ko not found (use --dir)"; exit 1; }
TAG="$(date +%s)p$$"
[ -n "$OUT" ] || OUT="./x1-$TAG.txt"
WAY=1

if [ $START -eq 1 ]; then
	WAY=2
	if [ -d "$SYSFS/module/wifiport_shim" ]; then
		echo "wifiport_shim is already loaded in this boot: the experiment cannot start here."
		echo "Reboot with systemd.mask=connsys.service (way 2) or wifiport_shim.emimpu=0 (way 1)."
		exit 1
	fi
	mkdir -p "$RUNDIR/modprobe.d"
	echo "options wifiport_shim emimpu=0" > "$RUNDIR/modprobe.d/x1-emimpu.conf"
	echo "x1: starting WiFi with emimpu=0 ($CONNSYS_UP), up to 150 s" >&2
	if command -v timeout >/dev/null 2>&1; then
		timeout 150 "$CONNSYS_UP" > "$OUT.connsys-up.log" 2>&1; CRC=$?
	else
		"$CONNSYS_UP" > "$OUT.connsys-up.log" 2>&1; CRC=$?
	fi
	[ $CRC -eq 0 ] && CSTATE=active || CSTATE="failed(rc=$CRC)"
else
	i=0
	while [ $i -lt 150 ]; do
		CSTATE="$(systemctl is-active connsys.service 2>/dev/null)"
		[ "$CSTATE" = activating ] || break
		sleep 1; i=$((i + 1))
	done
	[ -n "$CSTATE" ] || CSTATE=unknown
fi
sleep 3

if tr ' ' '\n' < "$CMDLINE_FILE" | grep -qx 'wifiport_shim\.emimpu=0'; then ACMD=yes; else ACMD=no; fi
PARAM="$(cat "$SYSFS/module/wifiport_shim/parameters/emimpu" 2>/dev/null || echo missing)"
if [ -e "$SYSFS/class/net/wlan0" ]; then
	WL=yes; OPER="$(cat "$SYSFS/class/net/wlan0/operstate" 2>/dev/null || echo unknown)"
else
	WL=no; OPER=none
fi
BSS=0; CONN=no
if [ "$WL" = yes ]; then
	iw dev wlan0 link 2>/dev/null | grep -q '^Connected' && CONN=yes
	BSS="$(iw dev wlan0 scan dump 2>/dev/null | grep -c '^BSS')"
	[ "$BSS" -gt 0 ] 2>/dev/null || BSS="$(iw dev wlan0 scan 2>/dev/null | grep -c '^BSS')"
	[ -n "$BSS" ] || BSS=0
fi
PARGS=""; [ $EMI -eq 1 ] && PARGS="--with-emi-vio"
sh "$DIR/precheck.sh" --ko "$KO" --out "$OUT.precheck.txt" $PARGS > "$OUT.precheck.stdout" 2>&1
{
	echo "# x1 result file"
	echo "INFO tag=$TAG"
	echo "INFO kernel=$(uname -r)"
	echo "INFO time=$(date '+%Y-%m-%d_%H:%M:%S_%Z')"
	echo "ARMED way=$WAY cmdline=$ACMD param=$PARAM"
	echo "CONNSYS state=$CSTATE"
	dmesg | sed 's/^\[[^]]*\] *//' | grep 'wifiport: EMI MPU region' | sed 's/^/SHIM|/'
	echo "WLAN present=$WL operstate=$OPER"
	echo "LINK connected=$CONN"
	echo "SCAN bss=$BSS"
	grep -E '^mdprecheck: MPU r=(26|29) |^mdprecheck: REG blk=cen_emi ' "$OUT.precheck.txt" 2>/dev/null
	echo "WMTLOG lines_with_fail_or_timeout=$(dmesg | grep -i -c -E 'wmt.*(fail|timeout)')"
} > "$OUT"
verdict "$OUT" > "$OUT.verdict.txt"; RC=$?
cat "$OUT.verdict.txt"
echo "(raw lines: $OUT, region table: $OUT.precheck.txt.verdict.txt; keep 'dmesg > x1-dmesg.txt' as well)"
exit $RC
