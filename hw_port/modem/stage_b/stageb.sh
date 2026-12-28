#!/bin/bash
# stageb.sh - stage B of the modem bring-up, on the phone (Debian, root).
#
#   stageb.sh check   read only. Reads: SPM/infracfg_ao registers, the EMI MPU
#                     through the TF-A read call (mdprecheck.ko), the md1img
#                     partition, the device tree, /proc/iomem. Writes nothing,
#                     does not set any partition read-only, starts nothing.
#   stageb.sh start   STARTS MODEM FIRMWARE. Refused unless /run/modem-consent
#                     exists (the orchestrator creates it after asking the
#                     user) and every check passes. Then: NV partitions
#                     read-only, mdldr.ko loads the image (domain off first),
#                     the seven CCCI modules, mdfsd in trace mode, mdctl hold --start,
#                     wait up to 40 s for HS1 and print the boot stage.
#                     Anything that fails after the first write -> stop.
#   stageb.sh stop    end the mdctl holder (closing the monitor = stop), stop
#                     mdfsd, then switch the modem domain off with mdldr.ko
#                     mode=off, which does not need the CCCI driver. Works in
#                     any state; the modules stay loaded (reboot before the
#                     next start).
#
# Files, next to this script (copy the directory to /root/modem/stage_b):
#   mdldr.ko mdctl mdfsd mdprecheck.ko ko/{7 CCCI modules}.ko
# Log of every run: runs/stageb-<mode>-<time>.log (also on the terminal).
# Exit: 0 ok / HS1 seen; 1 refused; 2 failed (after stop); 3 started, no HS1;
#       4 kernel oops or dead ccci_fsm thread (after stop; reboot).
# The modem session is held by "mdctl hold --start" (pid in /run/mdctl.pid):
# it keeps /dev/ccci_monitor open like the vendor ccci_mdinit; its exit
# closes the monitor, which makes the kernel stop the modem.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
MODE="${1:-}"
CONSENT=/run/modem-consent
MD1IMG_MD5=20bc36b246a1bd2321574efd82c4828f
KO_ORDER="ccci_compat_stubs ccci_util_lib ccci_auxadc ccmni ccci_md_all ccci_ccif ccci_cldma"
NV_PARTS="nvram nvdata nvcfg persist protect1 protect2"
FSD_MODE="${FSD_MODE:-trace}"	# trace | serve | none
RPCD_ARGS="${RPCD_ARGS:-}"	# extra mdrpcd options, e.g. "--prop ro.product.device=merlin"
NVROOT=/var/lib/modem/nv-copy	# mdfsd's default root (nvcopy.sh output)
RPCD_MODE="${RPCD_MODE:-serve}"	# serve | none (mdrpcd answers the user-space RPC ops on /dev/ccci_rpc)
WAIT_S="${WAIT_S:-60}"		# seconds to wait for READY after the start
CCCI_DEBUG="${CCCI_DEBUG:-3}"
CCB="${CCB:-1}"			# 1 (default since run 5): mdctl --ccb, stock CCB ctrl headers before the start; 0: skip
RAILS="${RAILS:-dump}"		# dump (read only) | apply (RF LDO HW op mode + CW23) | pins (stock RF pin modes) | all; all but dump need /run/modem-rf-consent
ASSERT_AFTER="${ASSERT_AFTER:-0}"	# N>0: mdctl asks the modem to assert if still BOOTING N s after the start (shows where it waits)
RF_CONSENT=/run/modem-rf-consent
SPM="${SPM:-sample}"		# sample (default, read only): mdspm.ko liveness timeline from just before the start | off
SPM_PERIOD_MS="${SPM_PERIOD_MS:-1000}"; SPM_COUNT="${SPM_COUNT:-150}"
MDSRC_AT="${MDSRC_AT:--1}"	# N>=0: mdspm sets SPM AP_MDSRC_REQ b0 N s after its load (0 = before the start); -1 off
SPMMASK_AT="${SPMMASK_AT:--1}"	# N>=0: mdspm sets the SPM MD clock/infra/DDR request mask bits N s after its load (0 = before the start); -1 off
SPMCCIF_AT="${SPMCCIF_AT:--1}"	# N>=0: mdspm sets the SPM CCIF0 MD/AP event mask bits (CCIF as SPM wake source); -1 off
SPMVRF18_AT="${SPMVRF18_AT:--1}"	# N>=0: mdspm sets the SPM MD VRF18 (RF rail) request mask bit; needs /run/modem-rf-consent; -1 off
PCCIF="${PCCIF:-off}"		# off (default: no 0x505 SMC at all) | arm: TF-A tee1-mdmpu-mdaes-pccif only (ccci_compat_stubs refuses to load on any other):
				# the driver's 0x505 calls go to TF-A and its secure PCCIF responder answers the modem's AMMS requests (../tfa/FLASH_PLAN.md section 9)
# PCCIF=linux: mdpccif.ko serves the PCCIF from Linux (AP_CCIF1 is NO_SEC for the AP), TF-A responder left off; works on any TF-A
AT_TTY="${AT_TTY:-0}"	# 1: the AT channel /dev/ttyC0 becomes a real tty (/sys/class/tty/ttyC0, for ModemManager); 0 (default): CCCI char node as before
SIMWATCH="${SIMWATCH:-1}"	# 1 (default, read only): mdsimwatch.ko logs VSIM1/2 enable/output, SIM hot-plug pins and SIM pin activity from before the start; 0 off
PCCIF_POLL_MS="${PCCIF_POLL_MS:-2}"	# PCCIF=arm: N>0 serve the PCCIF by polling every N ms (needs TF-A pccif2, section 10); 0: FIQ only (v1 behaviour)
# the three regions of the new TF-A (../tfa/FLASH_PLAN.md section 6, check 3)
MPU_WANT="r=28 st=ok sa=0x00000000 ea=0x000035ff apc0=0x00a00028 apc1=0x00000000
r=30 st=ok sa=0x00003a00 ea=0x00006dff apc0=0x00a00028 apc1=0x00000000
r=31 st=ok sa=0x00007600 ea=0x0000ffff apc0=0x00a00028 apc1=0x00000000"

mkdir -p "$HERE/runs"
LOG="$HERE/runs/stageb-${MODE:-none}-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
exec > >(tee -a "$LOG") 2>&1
say() { echo "stageb: $*"; }
refuse() { say "RESULT $MODE=refused why=$*"; exit 1; }
kmsg_since() { dmesg | awk -v t="$1" 'BEGIN{n=0} { if (index($0,t)) n=1; if (n) print }'; }
mark() { local m="stageb-mark-$$-$RANDOM"; echo "$m" > /dev/kmsg; echo "$m"; }

# insmod a module that always returns -ENODEV and print its lines
run_probe_ko() {	# run_probe_ko KO PREFIX args...
	local ko=$1 pfx=$2 m; shift 2
	m=$(mark)
	insmod "$ko" "$@" >/dev/null 2>&1
	kmsg_since "$m" | sed -n "s/^.*\($pfx.*\)$/\1/p"
}

checks() {	# prints CHECK lines; returns the number of failures
	local bad=0 out krel v m pc tb
	krel=$(uname -r)
	say "kernel $krel"
	for f in mdldr.ko mdprecheck.ko mdctl mdfsd; do
		[ -e "$HERE/$f" ] || { say "CHECK file $f: MISSING"; bad=$((bad+1)); }
	done
	for k in mdldr mdprecheck; do
		[ -e "$HERE/$k.ko" ] || continue
		v=$(modinfo -F vermagic "$HERE/$k.ko" 2>/dev/null | cut -d' ' -f1)
		[ "$v" = "$krel" ] || { say "CHECK vermagic $k: $v (kernel $krel) FAIL"; bad=$((bad+1)); }
	done
	for k in $KO_ORDER; do
		v=$(modinfo -F vermagic "$HERE/ko/$k.ko" 2>/dev/null | cut -d' ' -f1)
		[ "$v" = "$krel" ] || { say "CHECK module ko/$k.ko: '${v:-missing}' FAIL"; bad=$((bad+1)); }
	done
	# already loaded?
	out=$(grep -E "^(ccci_|ccmni)" /proc/modules | cut -d' ' -f1 | tr '\n' ' ')
	[ -z "$out" ] && say "CHECK ccci modules loaded: none ok" || { say "CHECK ccci modules loaded: $out (reboot first) FAIL"; bad=$((bad+1)); }
	# device tree: stage A + B overlays in the running tree
	for n in /proc/device-tree/reserved-memory/modem@ae000000 /proc/device-tree/reserved-memory/modem-shared@76000000 /proc/device-tree/mddriver/ccci,modem_info_v2 /proc/device-tree/ccifdriver@10209000 /proc/device-tree/cldmadriver@10014000; do
		[ -e "$n" ] && say "CHECK dt ${n#/proc/device-tree} ok" || { say "CHECK dt ${n#/proc/device-tree} MISSING"; bad=$((bad+1)); }
	done
	# SIM: what the modem asks over RPC (hot-plug EINT attributes, SIM pin numbers); informational
	for n in MD1-SIM1-HOT-PLUG-EINT MD1-SIM2-HOT-PLUG-EINT; do
		[ -e /proc/device-tree/$n/interrupts ] && say "CHECK dt /$n ok (interrupts $(od -An -tx1 /proc/device-tree/$n/interrupts | tr -s ' ' | sed 's/^ //'))" || say "CHECK dt /$n MISSING (warning: the modem's SIM hot-plug query fails)"
	done
	if [ -e /proc/device-tree/mddriver/ccci,modem_info_v2 ]; then
		v=$(od -An -tx1 /proc/device-tree/mddriver/ccci,modem_info_v2 | tr -d ' \n')
		w="0000ff7900000000100600000000000003000000""0c00000001000000""0000000000000000000000000000000000000000"
		[ "$v" = "$w" ] && say "CHECK dt modem_info_v2 = tag block 0x79ff0000, 0x610 bytes, v3, 12 tags ok" \
			|| { say "CHECK dt modem_info_v2 $v (want $w) FAIL"; bad=$((bad+1)); }
	fi
	# iomem: the blocks must not be System RAM
	for a in ae000000 76000000; do
		if grep -i "^ *$a-" /proc/iomem | grep -q "System RAM"; then
			say "CHECK iomem $a: System RAM FAIL"; bad=$((bad+1))
		else
			say "CHECK iomem $a: not System RAM ok"
		fi
	done
	# md1img partition, read only
	m=$(md5sum < /dev/disk/by-partlabel/md1img | cut -c1-32)
	[ "$m" = "$MD1IMG_MD5" ] && say "CHECK md1img md5 $m ok" || { say "CHECK md1img md5 $m (want $MD1IMG_MD5) FAIL"; bad=$((bad+1)); }
	# TF-A modem regions (EMI MPU read call, mdprecheck.ko returns -ENODEV)
	if [ -e "$HERE/mdprecheck.ko" ]; then
		pc=$(run_probe_ko "$HERE/mdprecheck.ko" "mdprecheck: " tag=stageb$$)
		out=$(echo "$pc" | sed -n 's/^mdprecheck: MPU \(r=[0-9]* st=[a-z]* sa=[^ ]* ea=[^ ]* apc0=[^ ]* apc1=[^ ]*\).*/\1/p')
		# which TF-A build (SIP call count, answered without a print by every build): pccif = tee1-mdmpu-mdaes-pccif
		tb=$(echo "$pc" | sed -n 's/^mdprecheck: TFA sip_call_count=\(0x[0-9a-f]*\) build=\([a-z0-9]*\).*/\2 (sip call count \1)/p')
		if [ "${PCCIF:-off}" = arm ]; then
			case "$tb:$PCCIF_POLL_MS" in pccif2*|pccif\ *:0) say "CHECK tfa build $tb ok (PCCIF=arm PCCIF_POLL_MS=$PCCIF_POLL_MS)";;
			*) say "CHECK tfa build ${tb:-unknown} FAIL (PCCIF=arm with PCCIF_POLL_MS=$PCCIF_POLL_MS needs tee1-mdmpu-mdaes-pccif2; v1 only with PCCIF_POLL_MS=0)"; bad=$((bad+1));; esac
		else
			say "CHECK tfa build ${tb:-unknown (old mdprecheck.ko)}"
		fi
		while read -r w; do
			r=${w%% *}
			g=$(echo "$out" | grep "^$r ")
			[ "$g" = "$w" ] && say "CHECK tfa $r ok" || { say "CHECK tfa $r got '${g:-none}' want '$w' FAIL"; bad=$((bad+1)); }
		done <<< "$MPU_WANT"
	fi
	# NV partitions: report the read-only flag (check changes nothing)
	for p in $NV_PARTS; do
		d=$(readlink -f /dev/disk/by-partlabel/$p 2>/dev/null)
		[ -b "$d" ] && say "CHECK nv $p $d ro=$(blockdev --getro "$d")" || say "CHECK nv $p: no such partition"
	done
	# loader dry run: plan, guards, power state, remap (reads only)
	if [ -e "$HERE/mdldr.ko" ]; then
		out=$(run_probe_ko "$HERE/mdldr.ko" "mdldr: " mode=check)
		echo "$out" | sed 's/^/  /'
		echo "$out" | grep -q "RESULT result=ok mode=check" || { say "CHECK mdldr mode=check: not ok FAIL"; bad=$((bad+1)); }
	fi
	# modem supply rails (read only; reported, not judged): the base DT has
	# vmodem/vsram_others always-on, the RF rails (vpa vrf12 vrf18 vfe28
	# vsim1 vsim2) not, so the regulator core may have switched them off
	if [ -r /sys/kernel/debug/regulator/regulator_summary ]; then
		say "CHECK rails (regulator_summary, use/open/enabled):"
		grep -iE "^ *(vcore|vmodem|vsram_others|vs1|vs2|vxo22|vbif28|vpa|vrf12|vrf18|vfe28|vsim1|vsim2) " /sys/kernel/debug/regulator/regulator_summary | sed 's/^/  /'
	fi
	for r in /sys/class/regulator/regulator.*; do
		n=$(cat $r/name 2>/dev/null)
		case " vmodem vsram_others vpa vrf12 vrf18 vfe28 vsim1 vsim2 VPA VRF12 VRF18 VFE28 VSIM1 VSIM2 " in *" $n "*) say "CHECK rail $n state=$(cat $r/state 2>/dev/null) uV=$(cat $r/microvolts 2>/dev/null)";; esac
	done
	# real rail state from the PMIC (SW enable, HW op-mode owner bits, real
	# output) and the SIM / RF pin modes; read only (mdrails.ko, no params)
	if [ -e "$HERE/mdrails.ko" ]; then
		say "CHECK rails (mdrails dump, read only):"
		run_probe_ko "$HERE/mdrails.ko" "mdrails: " | sed 's/^/  /'
	fi
	[ -f "$CONSENT" ] && say "CHECK consent $CONSENT present" || say "CHECK consent $CONSENT absent (start will refuse)"
	return $bad
}

HOLDPID=/run/mdctl.pid
TAINTED="${STAGEB_TAINTED:-/proc/sys/kernel/tainted}"
# a kernel oops/BUG since marker $1 (run 1: NULL deref in the ccci_fsm thread)
kernel_broken() { kmsg_since "$1" | grep -qE "Internal error: Oops|Unable to handle kernel|kernel BUG at|BUG: |Kernel panic|rcu_preempt detected stalls|rcu: INFO: .* detected stalls|hard LOCKUP"; }
# the CCCI state machine thread (kthread "ccci_fsm"); dead = nothing will power the modem off
fsm_alive() { pgrep -x ccci_fsm >/dev/null 2>&1; }
holder_alive() { [ -s "$HOLDPID" ] && kill -0 "$(cat "$HOLDPID")" 2>/dev/null; }
# bit 7 (D) of the taint mask: some thread already died in the kernel
kernel_died_before() { local t; t=$(cat "$TAINTED" 2>/dev/null); case "$t" in ''|*[!0-9]*) t=0;; esac; [ $(( t & 128 )) != 0 ]; }

FOLLOWPID=/run/stageb-follow.pid
SPMFOLLOWPID=/run/stageb-spmfollow.pid
# copy every power-on step / oops / stall line of the kernel log to a file
# under runs/, fsync per line: survives a hang that resets the phone
start_follower() {	# start_follower FILE
	setsid bash -c 'dmesg -w 2>/dev/null | grep --line-buffered -E "ccci step|ccci compat|mdldr: (RESULT|STATE)|Internal error|Unable to handle|detected stalls|LOCKUP|BUG" | while IFS= read -r l; do printf "%s\n" "$l" >> "$0"; sync "$0"; done' "$1" &
	echo $! > "$FOLLOWPID"
}
stop_follower() { [ -s "$FOLLOWPID" ] && kill -- -"$(cat "$FOLLOWPID")" 2>/dev/null; rm -f "$FOLLOWPID"; }
save_dmesg() { local f="$HERE/runs/dmesg-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).txt"; dmesg > "$f" 2>&1; sync "$f" "$LOG" 2>/dev/null; say "kernel log saved: $f"; }
# mdldr with a deadline: with a stalled CPU the module load may never return
# (its failing init waits in module teardown), so read its RESULT from the log
run_ldr_deadline() {	# run_ldr_deadline MODE SECONDS
	local m i; m=$(mark)
	( insmod "$HERE/mdldr.ko" mode="$1" >/dev/null 2>&1 & )
	for i in $(seq 1 $(( $2 * 5 ))); do
		kmsg_since "$m" | grep -q "mdldr: END" && break
		sleep 0.2
	done
	kmsg_since "$m" | sed -n 's/^.*\(mdldr: .*\)$/\1/p'
}

# every file of the CCCI debugfs directory (ccci_dump holds the boot and
# packet history the kernel log does not show)
spm_timeline() {	# spm_timeline TAG: save the mdspm lines so far; print START/ACTION/END and every sample where a modem-side value changed
	local f="$HERE/runs/mdspm-$1-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
	if [ -s "${SPMLIVE:-/nonexistent}" ]; then cp "$SPMLIVE" "$f"; else dmesg | grep -o "mdspm: .*" > "$f"; fi; sync "$f" 2>/dev/null
	[ -s "$f" ] || return 0
	say "mdspm timeline $1: $(grep -c " s=" "$f") samples -> $f; START/ACTION/END lines (each with the 3 samples after it) and the samples where r15/md13/pwr/mdsrc/md2s/vm/ccif/pccif/bs/vio/aesck changed:"
	awk '/mdspm: (START|ACTION|END|RESULT)/{print; c=3; next} / s=[0-9]/{k=""; for(i=1;i<=NF;i++) if($i ~ /^(r15|md13|pwr|mdsrc|s2md|md2s|vm|ap|md|pc|pcd|bs|vio|aes22|aesck)=/) k=k" "$i; if(k!=p) {print "  chg " $0; n++} else if(c>0) print "  +   " $0; if(c>0) c--; p=k}' "$f" | awk '/ACTION|START|END|RESULT|^  \+/{print; next} {if(++m<=80) print}' | sed "s/^/  /"
}

pccif_status() {	# pccif_status TAG: TF-A PCCIF responder state (ccci_compat_stubs tfa_status), saved to runs/
	local p=/sys/module/ccci_compat_stubs/parameters f
	if [ -r /sys/module/mdpccif/parameters/status ]; then
		f="$HERE/runs/pccif-linux-$1-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
		timeout 5 cat /sys/module/mdpccif/parameters/status > "$f" 2>&1; sync "$f" 2>/dev/null
		say "Linux PCCIF responder $1 (-> $f):"; sed 's/^/  /' "$f"
	fi
	[ -r $p/tfa_status ] || return 0
	[ "$PCCIF" = arm ] || [ "$(cat $p/tfa_pccif 2>/dev/null)" = 1 ] || return 0
	f="$HERE/runs/pccif-$1-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
	timeout 5 cat $p/tfa_status > "$f" 2>&1; sync "$f" 2>/dev/null
	say "TF-A PCCIF responder $1 (-> $f):"; sed 's/^/  /' "$f"
}

smem_look() {	# smem_look TAG: read-only shared memory look (mdsmem.ko), saved to runs/
	[ -e "$HERE/mdsmem.ko" ] || return 0
	local f="$HERE/runs/mdsmem-$1-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
	run_probe_ko "$HERE/mdsmem.ko" "mdsmem: " tag=$1 > "$f"
	say "smem look $1: $(grep -c . "$f") lines -> $f ($(grep -o "RESULT.*" "$f"))"
}

save_ccci_debugfs() {
	local d="$HERE/runs/ccci-debugfs-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S)" f
	[ -d /sys/kernel/debug/ccci ] || return 0
	mkdir -p "$d"
	for f in /sys/kernel/debug/ccci/*; do [ -f "$f" ] && timeout 5 cat "$f" > "$d/$(basename "$f").txt" 2>/dev/null; done
	sync "$d"/* 2>/dev/null
	say "ccci debugfs saved: $d"
}

do_stop() {
	local out m
	say "stop: begin"
	save_ccci_debugfs
	if lsmod | grep -q "^mdspm "; then
		rmmod mdspm && say "stop: mdspm removed (SPM values it set, if any, restored)"
		sleep 0.3; SPMLIVE=$(ls -t "$HERE"/runs/mdspm-live-*.log 2>/dev/null | head -1); spm_timeline stop
	fi
	[ -s "$SPMFOLLOWPID" ] && { kill -- -"$(cat "$SPMFOLLOWPID")" 2>/dev/null; rm -f "$SPMFOLLOWPID"; }
	if holder_alive; then
		m=$(mark)
		# closing /dev/ccci_monitor is the stop: the kernel's close handler
		# forces the state machine to stop and power the modem off
		kill -TERM "$(cat "$HOLDPID")"
		if fsm_alive; then
			for i in $(seq 1 50); do
				kmsg_since "$m" | grep -q "ccci compat md1: RESULT off" && break
				kernel_broken "$m" && { say "stop: kernel oops during the FSM stop"; break; }
				sleep 0.2
			done
			kmsg_since "$m" | grep "ccci compat md1: RESULT" | sed 's/^/  /'
		else
			say "stop: ccci_fsm thread is dead; switching off without it"
		fi
		for i in $(seq 1 10); do holder_alive || break; sleep 0.2; done
		holder_alive && kill -KILL "$(cat "$HOLDPID")"
	fi
	rm -f "$HOLDPID"
	pkill -x mdfsd 2>/dev/null && say "stop: mdfsd stopped"
	pkill -x mdrpcd 2>/dev/null && say "stop: mdrpcd stopped"
	lsmod | grep -q "^mdrails " && { rmmod mdrails && say "stop: mdrails removed (RF LDO op mode and CW23 restored)"; }
	out=$(run_ldr_deadline off 15)
	echo "$out" | sed 's/^/  /'
	if lsmod | grep -q "^mdsimwatch "; then
		f="$HERE/runs/simwatch-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
		dmesg | grep -o "mdsimwatch: .*\|ccci rpc: .*\|simtest-mark-.*" > "$f"; sync "$f" 2>/dev/null
		rmmod mdsimwatch && say "stop: mdsimwatch removed; $(grep -c "mdsimwatch: t=" "$f") change lines, rpc lines $(grep -c "ccci rpc:" "$f") -> $f"
		grep "mdsimwatch: t=" "$f" | grep -v "(same)" | tail -15 | sed "s/^/  /"
	fi
	if lsmod | grep -q "^mdpccif "; then
		pccif_status stop
		rmmod mdpccif && say "stop: mdpccif (Linux PCCIF responder) removed"
	fi
	if [ "$(cat /sys/module/ccci_compat_stubs/parameters/tfa_pccif 2>/dev/null)" = 1 ]; then
		pccif_status stop
		echo 0 > /sys/module/ccci_compat_stubs/parameters/tfa_pccif && say "stop: TF-A PCCIF responder disarmed"
	fi
	[ -n "$out" ] || say "stop: mdldr gave no answer within 15 s (stalled kernel?)"
	stop_follower
	sync "$LOG" 2>/dev/null
	kernel_died_before && say "stop: the kernel has had an oops this boot: REBOOT before anything else"
	if echo "$out" | grep -q "RESULT result=ok"; then
		say "RESULT stop=ok (modem domain off; reboot before the next start)"
		return 0
	fi
	say "RESULT stop=FAILED: domain not confirmed off. Reboot the phone."
	return 2
}

[ "$(id -u)" = 0 ] || refuse "run as root"
case "$MODE" in
check)
	checks; n=$?
	say "RESULT check=$([ $n = 0 ] && echo ok || echo "not_ready failures=$n") (nothing was written)"
	exit $([ $n = 0 ] && echo 0 || echo 1)
	;;
stop)
	do_stop; exit $?
	;;
start)
	case "$RAILS" in dump|apply|pins|all) ;; *) refuse "RAILS must be dump, apply, pins or all";; esac
	case "$ASSERT_AFTER" in ''|*[!0-9]*) refuse "ASSERT_AFTER must be a number";; esac
	case "$SPM" in sample|off) ;; *) refuse "SPM must be sample or off";; esac
	case "$PCCIF" in off|arm|linux) ;; *) refuse "PCCIF must be off, arm or linux";; esac
	case "$SIMWATCH" in 0|1) ;; *) refuse "SIMWATCH must be 0 or 1";; esac
	case "$AT_TTY" in 0|1) ;; *) refuse "AT_TTY must be 0 or 1";; esac
	case "$PCCIF_POLL_MS" in [0-9]|[1-9][0-9]) ;; *) refuse "PCCIF_POLL_MS must be 0..99";; esac
	[ "$PCCIF" = linux ] && { [ "$PCCIF_POLL_MS" -ge 1 ] || refuse "PCCIF=linux needs PCCIF_POLL_MS >= 1"; [ -e "$HERE/mdpccif.ko" ] || refuse "PCCIF=linux needs mdpccif.ko"; }
	for v in "MDSRC_AT=$MDSRC_AT" "SPMMASK_AT=$SPMMASK_AT" "SPMCCIF_AT=$SPMCCIF_AT" "SPMVRF18_AT=$SPMVRF18_AT"; do
		case "${v#*=}" in -1) ;; ''|*[!0-9]*) refuse "${v%%=*} must be -1 or 0..600";; *) [ "${v#*=}" -le 600 ] || refuse "${v%%=*} must be -1 or 0..600";; esac
	done
	if [ "$SPMVRF18_AT" != -1 ]; then
		[ -f "$RF_CONSENT" ] || refuse "SPMVRF18_AT needs $RF_CONSENT (the modem's RF rail request reaches the SPM)"
		[ "$(stat -c %u "$RF_CONSENT")" = 0 ] || refuse "$RF_CONSENT not owned by root"
	fi
	if [ "$MDSRC_AT" != -1 ] || [ "$SPMMASK_AT" != -1 ] || [ "$SPMCCIF_AT" != -1 ] || [ "$SPMVRF18_AT" != -1 ]; then
		[ "$SPM" = sample ] || refuse "MDSRC_AT/SPMMASK_AT/SPMVRF18_AT need SPM=sample"
		[ -e "$HERE/mdspm.ko" ] || refuse "MDSRC_AT/SPMMASK_AT/SPMVRF18_AT need mdspm.ko"
	fi
	if [ "$RAILS" != dump ]; then	# checked first: the gate for the transmit-capable rail writes
		[ -f "$RF_CONSENT" ] || refuse "RAILS=$RAILS needs $RF_CONSENT (RF rails usable: with a SIM the modem can register and transmit)"
		[ "$(stat -c %u "$RF_CONSENT")" = 0 ] || refuse "$RF_CONSENT not owned by root"
		[ -e "$HERE/mdrails.ko" ] || refuse "RAILS=$RAILS needs mdrails.ko"
	fi
	case "$FSD_MODE" in trace|serve|none) ;; *) refuse "FSD_MODE must be trace, serve or none";; esac
	if [ "$FSD_MODE" = serve ]; then	# the five drive dirs of the copy (names only, nothing read)
		for d in nvdata/md nvdata/md_cmn protect1/md protect2/md nvcfg; do
			[ -d "$NVROOT/$d" ] && [ ! -L "$NVROOT/$d" ] || say "start: WARNING copy dir $NVROOT/$d missing: mdfsd answers -9 for that whole drive"
		done
		[ -d "$NVROOT/nvdata/md" ] || refuse "FSD_MODE=serve but $NVROOT/nvdata/md missing (run nvcopy.sh)"
	fi
	[ -f "$CONSENT" ] || refuse "$CONSENT missing (the orchestrator creates it after asking the user)"
	[ "$(stat -c %u "$CONSENT")" = 0 ] || refuse "$CONSENT not owned by root"
	kernel_died_before && refuse "the kernel already had an oops this boot (taint D); reboot first"
	holder_alive && refuse "an mdctl holder is already running; ./stageb.sh stop and reboot first"
	checks || refuse "checks failed (see CHECK lines)"
	say "start: consent present, all checks passed"
	if [ "$RAILS" != dump ]; then
		case "$RAILS" in apply) rp="apply=1";; pins) rp="pins=1";; all) rp="apply=1 pins=1";; esac
		out=$(run_probe_ko "$HERE/mdrails.ko" "mdrails: " $rp)
		echo "$out" | sed 's/^/  /'
		echo "$out" | grep -q "RESULT mode=.*stays loaded" || refuse "mdrails $rp failed"
	fi
	for p in $NV_PARTS; do
		d=$(readlink -f /dev/disk/by-partlabel/$p 2>/dev/null)
		[ -b "$d" ] || continue
		blockdev --setro "$d" && [ "$(blockdev --getro "$d")" = 1 ] || refuse "cannot set $p read-only"
		say "start: $p ($d) read-only"
	done
	# --- from here on every failure ends in do_stop ---
	out=$(run_probe_ko "$HERE/mdldr.ko" "mdldr: " mode=load)
	echo "$out" | sed 's/^/  /'
	echo "$out" | grep -q "RESULT result=ok" || { say "start: loader failed"; do_stop; exit 2; }
	M0=$(mark)
	for k in $KO_ORDER; do
		args=""
		[ "$k" = ccci_md_all ] && args="ccci_rx_trace=1 ccci_debug_enable=$CCCI_DEBUG at_tty=$AT_TTY"
		[ "$k" = ccci_compat_stubs ] && [ "$PCCIF" = arm ] && args="tfa_smc=1 tfa_poll_ms=$PCCIF_POLL_MS tfa_pccif=1"
		if ! err=$(insmod "$HERE/ko/$k.ko" $args 2>&1); then
			say "start: insmod $k $args failed: $err"
			[ "$k" = ccci_compat_stubs ] && [ "$PCCIF" = arm ] && { say "start: PCCIF=arm needs TF-A tee1-mdmpu-mdaes-pccif2 (or pccif with PCCIF_POLL_MS=0):"; dmesg | grep -o "ccci compat: \(TF-A\|tfa_pccif\|PCCIF\).*" | tail -4 | sed "s/^/  /"; }
			do_stop; exit 2
		fi
		[ "$k" = ccci_compat_stubs ] && [ "$PCCIF" = arm ] && dmesg | grep -o "ccci compat: \(TF-A\|PCCIF\).*" | tail -12 | sed "s/^/  /"
		say "start: insmod $k ok"
	done
	say "start: interrupts of the new drivers (a count > 0 here, before the modem runs, means a line was active at probe):"
	grep -E "CCIF|CLDMA|MD_WDT|ccif|cldma" /proc/interrupts | sed 's/^/  /'
	for i in $(seq 1 50); do [ -c /dev/ccci_monitor ] && break; sleep 0.2; done
	[ -c /dev/ccci_monitor ] || { say "start: /dev/ccci_monitor did not appear"; dmesg | grep -i ccci | tail -30; do_stop; exit 2; }
	kernel_broken "$M0" && { say "start: kernel oops while loading the modules"; do_stop; exit 4; }
	fsm_alive || { say "start: no ccci_fsm thread after insmod"; do_stop; exit 2; }
	say "start: ccci_fsm thread pid $(pgrep -x ccci_fsm | tr '\n' ' ')"
	# do NOT open /dev/ccci_monitor here: every close of it forces a modem
	# stop (run 1: a stop before the first start crashed CLDMA)
	if [ "$FSD_MODE" != none ] && [ -c /dev/ccci_fs ]; then
		FSDLOG="$HERE/runs/mdfsd-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
		nohup "$HERE/mdfsd" --$FSD_MODE > "$FSDLOG" 2>&1 &
		say "start: mdfsd --$FSD_MODE pid $!"
	fi
	if [ "$RPCD_MODE" != none ] && [ -x "$HERE/mdrpcd" ] && [ -c /dev/ccci_rpc ]; then
		RPCLOG="$HERE/runs/mdrpcd-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
		nohup "$HERE/mdrpcd" --$RPCD_MODE $RPCD_ARGS > "$RPCLOG" 2>&1 &
		say "start: mdrpcd --$RPCD_MODE pid $!"
	else
		say "start: no mdrpcd (RPCD_MODE=$RPCD_MODE, binary or /dev/ccci_rpc missing)"
	fi
	STEPLOG="$HERE/runs/steps-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
	start_follower "$STEPLOG"
	say "start: step trail (fsync per line): $STEPLOG"
	smem_look pre
	if [ "$SPM" = sample ] && [ -e "$HERE/mdspm.ko" ]; then
		# every mdspm line to a file as it is printed (run 8: the kernel log wrapped and lost the first 36 s)
		SPMLIVE="$HERE/runs/mdspm-live-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
		setsid bash -c 'dmesg -w 2>/dev/null | grep --line-buffered -o "mdspm: .*" >> "$0"' "$SPMLIVE" &
		echo $! > "$SPMFOLLOWPID"
		sleep 0.3
		if err=$(insmod "$HERE/mdspm.ko" period_ms="$SPM_PERIOD_MS" count="$SPM_COUNT" mdsrc_at="$MDSRC_AT" mask_at="$SPMMASK_AT" ccif_at="$SPMCCIF_AT" vrf18_at="$SPMVRF18_AT" 2>&1); then
			say "start: mdspm sampling every ${SPM_PERIOD_MS} ms x $SPM_COUNT (mdsrc_at=$MDSRC_AT mask_at=$SPMMASK_AT ccif_at=$SPMCCIF_AT vrf18_at=$SPMVRF18_AT); t in its lines = ms since this load"
			dmesg | grep -o "mdspm: \(START\|ACTION\|s=0 \).*" | tail -4 | sed "s/^/  /"
		else
			say "start: mdspm load failed: $err"
			[ "$MDSRC_AT$SPMMASK_AT$SPMCCIF_AT$SPMVRF18_AT" = "-1-1-1-1" ] || { do_stop; exit 2; }
		fi
	fi
	if [ "$SIMWATCH" = 1 ] && [ -e "$HERE/mdsimwatch.ko" ]; then
		if err=$(insmod "$HERE/mdsimwatch.ko" period_ms=10 2>&1); then
			say "start: mdsimwatch (read only) every 10 ms; changes go to dmesg"; dmesg | grep -o "mdsimwatch: t=.*" | tail -1 | sed "s/^/  /"
		else
			say "start: mdsimwatch load failed (continuing without it): $err"
		fi
	fi
	if [ "$PCCIF" = linux ]; then
		if err=$(insmod "$HERE/mdpccif.ko" poll_ms="$PCCIF_POLL_MS" 2>&1); then
			say "start: mdpccif (Linux PCCIF responder) polling every $PCCIF_POLL_MS ms"; dmesg | grep -o "mdpccif: .*" | tail -1 | sed "s/^/  /"
		else
			say "start: mdpccif load failed: $err"; do_stop; exit 2
		fi
	fi
	M=$(mark)
	say "start: >>> mdctl hold --start: the CCCI state machine powers the modem on and releases it <<<"
	HOLDLOG="$HERE/runs/mdctl-$(TZ=Europe/Kyiv date +%Y%m%d-%H%M%S).log"
	rm -f /run/mdctl.state
	margs="--start"
	[ "$CCB" = 1 ] && margs="$margs --ccb"
	[ "$ASSERT_AFTER" -gt 0 ] && margs="$margs --assert-after $ASSERT_AFTER"
	say "start: mdctl hold $margs"
	nohup "$HERE/mdctl" hold $margs > "$HOLDLOG" 2>&1 &
	echo $! > "$HOLDPID"
	for i in $(seq 1 25); do grep -q "RESULT start=" "$HOLDLOG" && break; sleep 0.2; done
	grep "HOLD\|RESULT\|BOOTCFG\|CCB" "$HOLDLOG" | sed 's/^/  /'
	grep -q "RESULT start=sent" "$HOLDLOG" || { say "start: the start call was not accepted"; do_stop; exit 2; }
	hs1=0; FSDLOG="${FSDLOG:-/nonexistent}"
	# HS1 evidence: the FSM's dump buffer (debugfs shim, untested), or any
	# request on the FS port (the modem only sends them after HS1)
	hs2=0
	for i in $(seq 1 "$WAIT_S"); do
		sleep 1
		st=$("$HERE/mdctl" state)
		sync "$LOG" 2>/dev/null
		if kernel_broken "$M"; then
			say "RESULT start=kernel_oops_or_stall (stopping now; reboot the phone afterwards)"
			say "last step: $(kmsg_since "$M" | grep -o "ccci step [0-9]* .*" | tail -1)"
			kmsg_since "$M" | grep -A12 -E "Internal error|Unable to handle|kernel BUG|BUG: |detected stalls|LOCKUP" | head -30 | sed 's/^/  /'
			save_dmesg
			smem_look post	# read only: the modem's exception record in the shared memory survives an AP-side oops
			pccif_status post
			do_stop; exit 4
		fi
		fsm_alive || { say "RESULT start=fsm_dead (ccci_fsm thread gone at t=${i}s; stopping; reboot afterwards)"; save_dmesg; do_stop; exit 4; }
		holder_alive || { say "t=${i}s mdctl holder exited"; do_stop; say "RESULT start=holder_died"; exit 2; }
		dump=$(cat /sys/kernel/debug/ccci/ccci_dump 2>/dev/null | grep -E "HS1|HS2|BOOT_WAITING|POWER ON|boot_status|bootup|MD_BOOT|READY|EXCEPTION|runtime data" | tail -5)
		echo "$dump" | grep -qE "BOOT_WAITING_FOR_HS2|send runtime data|HS2" && hs1=1
		grep -q "TRACE op=" "$FSDLOG" 2>/dev/null && hs1=1
		kmsg_since "$M" | grep -q "md_state change from 2 to 3" && hs1=1
		say "t=${i}s $st | last: $(kmsg_since "$M" | grep -o "ccci step [0-9]* .*" | tail -1)"
		echo "$st" | grep -q READY && { hs2=1; break; }
		echo "$st" | grep -q EXCEPTION && { say "t=${i}s EXCEPTION: waiting 15 s for the EE record/dump"; sleep 15; break; }
	done
	save_ccci_debugfs
	smem_look post
	pccif_status post
	spm_timeline post
	[ -e "$HERE/mdrails.ko" ] && ! lsmod | grep -q "^mdrails " && { say "rails after the start (read only):"; run_probe_ko "$HERE/mdrails.ko" "mdrails: " | sed 's/^/  /'; }
	grep -q "^ASSERT" "$HOLDLOG" 2>/dev/null && say "$(grep "^ASSERT" "$HOLDLOG")"
	say "modem exception record (EE dumper lines; empty = the modem did not answer the assert):"
	kmsg_since "$M" | grep -E "force assert|filename|line = |offender|fatal|[Aa]ssert|ex_type|EX_|MD_EX|ee_case|exception type|task|Dump MD EX" | grep -v "ccci step" | head -60 | sed 's/^/  /'
	say "boot stage lines (ccci_dump):"
	cat /sys/kernel/debug/ccci/ccci_dump 2>/dev/null | grep -E "HS1|HS2|BOOT_WAITING|POWER ON|boot|MD_BOOT|READY|EXCEPTION|runtime" | tail -40 | sed 's/^/  /'
	say "power-on steps reached (ccci step NN, see ../ccci/NOTES.md):"
	kmsg_since "$M" | grep -oE "ccci (step [0-9]+|compat).*" | sed 's/^/  /'
	say "kernel log since start:"
	kmsg_since "$M" | grep -v "mdspm: " | grep -iE "ccci|mdldr|md1|modem" | tail -40 | sed 's/^/  /'
	if [ $hs1 = 1 ]; then
		[ -s "$FSDLOG" ] && { say "first FS requests:"; grep "TRACE op=" "$FSDLOG" | head -20 | sed 's/^/  /'; }
		[ "$FSD_MODE" = trace ] && say "note: trace mode never answers, so the FSM's 30 s HS2 timeout will report EXCEPTION/MD_BOOT_HS2_FAIL; expected"
		say "packets from the modem (ccci rx):"
		kmsg_since "$M" | grep -o "ccci rx .*" | head -60 | sed 's/^/  /'
		[ $hs2 = 1 ] && say "RESULT start=ready (HS2 done, modem READY). Running; './stageb.sh stop' to power it off." \
			|| say "RESULT start=hs1 (handshake 1 only; stage $("$HERE/mdctl" state)). Running; './stageb.sh stop' to power it off."
		exit 0
	fi
	say "RESULT start=no_hs1: stopping"
	do_stop
	exit 3
	;;
*)
	echo "usage: $0 check|start|stop"; exit 1
	;;
esac
