#!/bin/sh
# precheck.sh - run the read-only modem pre-check (LC1, LC2 of
# hw_port/modem/SCOPING.md) on the phone and print a verdict table.
#
#   sudo ./precheck.sh                      load mdprecheck.ko (next to this
#                                           script), collect, print the verdict
#   sudo ./precheck.sh --ko /path/x.ko --out /path/result.txt
#   sudo ./precheck.sh --with-emi-vio       also do the opt-in second pass that
#                                           reads the EMI MPU violation status
#                                           (first read of that block under the
#                                           mainline boot chain: see mdprecheck.c)
#   ./precheck.sh --parse result.txt        no phone access: verdict from a
#                                           saved result file
#
# What it does on the phone: checks that the module was built for the running
# kernel, loads it once (the load fails with "No such device" on purpose, the
# module never stays loaded), copies only the "mdprecheck: " lines of this run
# out of dmesg, adds the System RAM / reserved / kernel lines of /proc/iomem and the
# md line of the genpd summary, and writes all of that to one file. Nothing
# is written to any register, partition or setting. No modem firmware is
# started. dmesg is not cleared.
#
# Planned memory blocks (SCOPING.md section 7) can be overridden for a
# what-if verdict:  MD_BLOCK=0xAE000000:0x08000000 SH_BLOCK=0x76000000:0x04000000
#
# Verdicts are GO / BLOCKED / UNDECIDED and fail closed: anything missing or
# refused is UNDECIDED. LC1 alone never says GO for the memory protection;
# when nothing is in the way it says "X1 decides".
#
# Exit code: 0 the data is complete (whatever the verdict), 2 the data is
# incomplete, 1 usage or environment error.
set -u
set -f

HERE=$(cd "$(dirname "$0")" && pwd)
KO="$HERE/mdprecheck.ko"
OUT=""
PARSE=""
WITH_EMI=0
MD_BLOCK=${MD_BLOCK:-0xAE000000:0x08000000}
SH_BLOCK=${SH_BLOCK:-0x76000000:0x04000000}

die() { echo "precheck: $*" >&2; exit 1; }

usage() {
	sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
	case "$1" in
	--ko) [ $# -ge 2 ] || die "--ko needs a path"; KO=$2; shift 2 ;;
	--out) [ $# -ge 2 ] || die "--out needs a path"; OUT=$2; shift 2 ;;
	--parse) [ $# -ge 2 ] || die "--parse needs a file"; PARSE=$2; shift 2 ;;
	--with-emi-vio) WITH_EMI=1; shift ;;
	-h|--help) usage; exit 0 ;;
	*) usage; exit 1 ;;
	esac
done

# ---------------------------------------------------------------- helpers

ishex() {	# 0x followed by 1..16 hex digits
	case "$1" in
	0x*) ;;
	*) return 1 ;;
	esac
	_h=${1#0x}
	[ -n "$_h" ] && [ ${#_h} -le 16 ] || return 1
	case "$_h" in
	*[!0-9a-fA-F]*) return 1 ;;
	esac
	return 0
}

isnum() {
	case "$1" in
	''|*[!0-9]*) return 1 ;;
	esac
	return 0
}

isname() {
	case "$1" in
	''|*[!A-Za-z0-9_]*) return 1 ;;
	esac
	return 0
}

hex8() { printf '0x%08x' "$1"; }

perm() {	# perm APC0 APC1 DOMAIN -> 0..7
	if [ "$3" -lt 8 ]; then
		echo $(( ($1 >> (3 * $3)) & 7 ))
	else
		echo $(( ($2 >> (3 * ($3 - 8))) & 7 ))
	fi
}

domstr() {	# domstr APC0 APC1 [N] -> p0-p1-...
	_n=${3:-16}; _s=""; _d=0
	while [ $_d -lt "$_n" ]; do
		_s="$_s$(perm "$1" "$2" $_d)"
		_d=$((_d + 1))
		[ $_d -lt "$_n" ] && _s="$_s-"
	done
	echo "$_s"
}

permname() {
	case "$1" in
	0) echo open ;;
	1) echo secure-only ;;
	2) echo "secure RW, non-secure R" ;;
	3) echo "secure RW, non-secure W" ;;
	4) echo read-only ;;
	5) echo FORBIDDEN ;;
	6) echo "open (secure R)" ;;
	*) echo "code $1" ;;
	esac
}

isopen() { [ "$1" = 0 ] || [ "$1" = 6 ]; }

row() { printf '%-21s | %-44s | %-46s | %s\n' "$1" "$2" "$3" "$4"; }

rule() { echo "----------------------------------------------------------------------------------------------------------------------------------------"; }

# Stock reference for a region: sets S_RANGE, S_DOM (d0..d7), S_WHAT; empty
# S_RANGE = stock left that region unused or it was not captured.
#   13-24, 30: ref/stock_lk_modem_load.log lines 127-152 (set by LK)
#   0,1,5,8-11: info/emi_mpu_config.txt (stock Android running)
#   31: vendor kernel emi/submodule/mpu_v1.c:422-432, mt6768/mpu_platform.c:45-52
stock_region() {
	S_RANGE=""; S_DOM=""; S_WHAT=""
	case "$1" in
	0)  S_RANGE=0x70000000-0x74ffffff; S_DOM=1-5-5-5-5-5-5-5; S_WHAT="TEE memory" ;;
	1)  S_RANGE=0x4ce00000-0x4ce5ffff; S_DOM=1-5-5-5-5-5-5-5; S_WHAT="ATF memory" ;;
	5)  S_RANGE=0x7fc00000-0x7fdfffff; S_DOM=1-5-5-5-1-5-5-5; S_WHAT="TEE secure memory" ;;
	8)  S_RANGE=0x7ff00000-0x7ffbffff; S_DOM=5-5-5-5-5-5-5-5; S_WHAT="SSPM memory" ;;
	9)  S_RANGE=0x9f3f0000-0x9f8fffff; S_DOM=0-5-5-5-5-5-5-5; S_WHAT="AP-only area" ;;
	10) S_RANGE=0xaf5a0000-0xaf6cffff; S_DOM=0-4-5-5-0-5-6-4; S_WHAT="inside modem image (runtime)" ;;
	11) S_RANGE=0x78900000-0x78ffffff; S_DOM=6-4-5-5-6-5-6-5; S_WHAT="inside shared memory (runtime)" ;;
	13) S_RANGE=0xae000000-0xaf70ffff; S_DOM=4-4-5-5-5-5-5-4; S_WHAT="LK: modem ROM" ;;
	14) S_RANGE=0xb5000000-0xb56fffff; S_DOM=4-4-5-5-5-5-5-4; S_WHAT="LK: DSP ROM" ;;
	15) S_RANGE=0xb5700000-0xb5dfffff; S_DOM=4-0-5-5-5-5-5-0; S_WHAT="LK: DSP RW" ;;
	16) S_RANGE=0xb2600000-0xb267ffff; S_DOM=4-4-5-5-5-5-5-4; S_WHAT="LK: modem RO area" ;;
	17) S_RANGE=0xb1a30000-0xb24cffff; S_DOM=4-0-5-5-5-5-5-0; S_WHAT="LK: modem RW" ;;
	18) S_RANGE=0xb0000000-0xb1a2ffff; S_DOM=4-0-5-5-5-5-5-4; S_WHAT="LK: modem RW (HW RO)" ;;
	19) S_RANGE=0xafc00000-0xafc9ffff; S_DOM=4-4-5-5-5-5-5-0; S_WHAT="LK: modem RO (HW RW)" ;;
	20) S_RANGE=0xb5000000-0xb5dfffff; S_DOM=4-0-5-5-5-5-5-0; S_WHAT="LK: padding" ;;
	21) S_RANGE=0xb2600000-0xb267ffff; S_DOM=4-0-5-5-5-5-5-0; S_WHAT="LK: padding" ;;
	22) S_RANGE=0xb24e0000-0xb250ffff; S_DOM=4-0-5-5-5-5-5-0; S_WHAT="LK: padding" ;;
	23) S_RANGE=0x76000000-0x76bfffff; S_DOM=0-0-5-5-5-5-5-0; S_WHAT="LK: CCB shared memory" ;;
	24) S_RANGE=0x78000000-0x78ffffff; S_DOM=0-0-5-0-5-5-5-0; S_WHAT="LK: AP-modem shared memory" ;;
	30) S_RANGE=0xae000000-0xbdffffff; S_DOM=0-4-5-5-0-5-6-5; S_WHAT="LK: whole modem block" ;;
	31) S_RANGE="all DRAM"; S_DOM=0-5-5-5-0-5-6-5; S_WHAT="stock kernel: AP region, modem forbidden" ;;
	esac
}

# ---------------------------------------------------------------- collect

run_pass() {	# run_pass NAME insmod-args...
	_pass=$1; shift
	_err=$(insmod "$KO" "tag=$TAG" "$@" 2>&1)
	_rc=$?
	echo "INSMOD pass=$_pass rc=$_rc msg=$(echo "$_err" | tr '\n' ' ')" >> "$OUT"
	dmesg | sed -n 's/^.*\(mdprecheck: .*\)$/\1/p' | awk -v t="tag=$TAG" -v p="pass=$_pass" '
		$2 == "BEGIN" && $3 == t && $5 == p { on = 1 }
		on { print }
		$2 == "END" && $3 == t && $4 == p { on = 0 }
	' >> "$OUT"
	sync
}

collect() {
	[ "$(id -u)" = 0 ] || die "run as root (insmod and dmesg need it)"
	[ -f "$KO" ] || [ ! -f "$HERE/out/mdprecheck.ko" ] || KO="$HERE/out/mdprecheck.ko"
	[ -f "$KO" ] || die "module not found: $KO"
	command -v insmod >/dev/null 2>&1 || die "insmod not found"
	command -v dmesg >/dev/null 2>&1 || die "dmesg not found"
	KREL=$(uname -r)
	VM=$(modinfo -F vermagic "$KO" 2>/dev/null | cut -d' ' -f1)
	[ -n "$VM" ] || VM=$(tr -c '[:print:]' '\n' < "$KO" | sed -n 's/^vermagic=\([^ ]*\).*/\1/p' | head -n 1)
	[ "$VM" = "$KREL" ] || die "module is built for '$VM', the running kernel is '$KREL': not loading it"
	if grep -q '^mdprecheck ' /proc/modules; then
		die "a module named mdprecheck is loaded already; that should be impossible, look at it first"
	fi
	TAG="$(date +%s)p$$"
	[ -n "$OUT" ] || OUT="./mdprecheck-$TAG.txt"
	{
		echo "# mdprecheck result file"
		echo "INFO tag=$TAG"
		echo "INFO kernel=$KREL"
		echo "INFO time=$(TZ=Europe/Kyiv date '+%Y-%m-%d_%H:%M:%S_%Z')"
		echo "INFO cmdline_flags=$(tr ' ' '\n' < /proc/cmdline | grep ignore_unused | tr '\n' ',')"
	} > "$OUT" || die "cannot write $OUT"
	sync

	run_pass main

	grep -E 'System RAM|[Rr]eserved|Kernel' /proc/iomem | sed 's/^/IOMEM|/' >> "$OUT"
	if [ -r /sys/kernel/debug/pm_genpd/pm_genpd_summary ]; then
		grep -i -E '^md' /sys/kernel/debug/pm_genpd/pm_genpd_summary | sed 's/^/GENPD|/' >> "$OUT"
	else
		echo "GENPD|not readable (debugfs not mounted?)" >> "$OUT"
	fi
	sync

	if [ "$WITH_EMI" = 1 ]; then
		echo "precheck: main pass saved to $OUT; now the opt-in EMI violation pass" >&2
		run_pass emi_vio emi_vio=1
	fi
}

# ------------------------------------------------------------------ parse

n_begin=0; n_end=0; end_lines=-1; main_lines=0
smc_st=missing; smc_a0=-
mpu_ok=0; mpu_refused=0; mpu_bad=0; mpu_mismatch=0; refused_list=""
cur_pass=""; emi_pass=0; insmod_main=""
reg_count=0
IOMEM_LINES=""; GENPD_LINE=""
kernel_info=""; time_info=""; flags_info=""

parse_mpu() {
	r=""; st=""; sa=""; ea=""; apc0=""; apc1=""; start=""; end=""; lock=""; dom=""; a0=""
	for tok in "$@"; do
		case "$tok" in
		r=*) r=${tok#r=} ;;
		st=*) st=${tok#st=} ;;
		sa=*) sa=${tok#sa=} ;;
		ea=*) ea=${tok#ea=} ;;
		apc0=*) apc0=${tok#apc0=} ;;
		apc1=*) apc1=${tok#apc1=} ;;
		start=*) start=${tok#start=} ;;
		end=*) end=${tok#end=} ;;
		lock=*) lock=${tok#lock=} ;;
		dom=*) dom=${tok#dom=} ;;
		a0=*) a0=${tok#a0=} ;;
		esac
	done
	isnum "$r" && [ "$r" -lt 32 ] || { mpu_bad=$((mpu_bad + 1)); return; }
	eval "_seen=\${R${r}_st:-}"
	[ -z "$_seen" ] || { mpu_bad=$((mpu_bad + 1)); return; }
	if [ "$st" != ok ]; then
		mpu_refused=$((mpu_refused + 1))
		refused_list="$refused_list r$r(a0=$a0)"
		eval "R${r}_st=refused"
		return
	fi
	if ! ishex "$sa" || ! ishex "$ea" || ! ishex "$apc0" || ! ishex "$apc1"; then
		mpu_bad=$((mpu_bad + 1)); return
	fi
	_start=$(( 0x40000000 + ($sa << 16) ))
	_end=$(( 0x40000000 + (($ea + 1) << 16) - 1 ))
	_lock=$(( ($apc0 >> 31) & 1 ))
	_dom=$(domstr "$apc0" "$apc1")
	# the module printed its own decode: it must agree with ours
	if ! ishex "$start" || ! ishex "$end" || [ $(( $start )) -ne $_start ] || \
	   [ $(( $end )) -ne $_end ] || [ "$lock" != "$_lock" ] || [ "$dom" != "$_dom" ]; then
		mpu_mismatch=$((mpu_mismatch + 1))
	fi
	eval "R${r}_st=ok; R${r}_sa=$sa; R${r}_ea=$ea; R${r}_apc0=$apc0; R${r}_apc1=$apc1"
	eval "R${r}_start=$_start; R${r}_end=$_end; R${r}_lock=$_lock; R${r}_dom=$_dom"
	mpu_ok=$((mpu_ok + 1))
}

parse_reg() {
	name=""; val=""; blk=""
	for tok in "$@"; do
		case "$tok" in
		name=*) name=${tok#name=} ;;
		val=*) val=${tok#val=} ;;
		blk=*) blk=${tok#blk=} ;;
		esac
	done
	isname "$name" && ishex "$val" || return
	eval "REG_$name=$val"
	reg_count=$((reg_count + 1))
}

parse_file() {
	[ -r "$1" ] || die "cannot read $1"
	while IFS= read -r line || [ -n "$line" ]; do
		case "$line" in
		"mdprecheck: "*)
			rest=${line#mdprecheck: }
			# shellcheck disable=SC2086
			set -- $rest
			kind=${1:-}; [ $# -gt 0 ] && shift
			case "$kind" in
			BEGIN)
				cur_pass=""
				for tok in "$@"; do
					case "$tok" in pass=*) cur_pass=${tok#pass=} ;; esac
				done
				[ "$cur_pass" = main ] && n_begin=$((n_begin + 1))
				[ "$cur_pass" = emi_vio ] && emi_pass=1
				;;
			END)
				_p=""; _l=""
				for tok in "$@"; do
					case "$tok" in
					pass=*) _p=${tok#pass=} ;;
					lines=*) _l=${tok#lines=} ;;
					esac
				done
				if [ "$_p" = main ]; then
					n_end=$((n_end + 1))
					isnum "$_l" && end_lines=$_l
				fi
				cur_pass=""
				;;
			SMC)
				[ "$cur_pass" = main ] && main_lines=$((main_lines + 1))
				for tok in "$@"; do
					case "$tok" in
					st=*) smc_st=${tok#st=} ;;
					a0=*) smc_a0=${tok#a0=} ;;
					esac
				done
				;;
			MPU)
				[ "$cur_pass" = main ] && main_lines=$((main_lines + 1))
				parse_mpu "$@"
				;;
			REG)
				[ "$cur_pass" = main ] && main_lines=$((main_lines + 1))
				parse_reg "$@"
				;;
			BLK)
				[ "$cur_pass" = main ] && main_lines=$((main_lines + 1))
				;;
			esac
			;;
		"IOMEM|"*) IOMEM_LINES="$IOMEM_LINES
${line#IOMEM|}" ;;
		"GENPD|"*) GENPD_LINE=${line#GENPD|} ;;
		"INSMOD pass=main "*) insmod_main=${line#INSMOD pass=main } ;;
		"INFO kernel="*) kernel_info=${line#INFO kernel=} ;;
		"INFO time="*) time_info=${line#INFO time=} ;;
		"INFO cmdline_flags="*) flags_info=${line#INFO cmdline_flags=} ;;
		esac
	done < "$1"
}

reg() {	# reg NAME -> value or empty
	eval "echo \${REG_$1:-}"
}

# ---------------------------------------------------------------- verdict

# check_block LABEL START SIZE: sets BLK_STATE (UNCOVERED, OPEN_BY_REGION,
# BLOCKED) and BLK_NOTE
check_block() {
	_bs=$(( $2 )); _be=$(( $2 + $3 - 1 ))
	BLK_STATE=UNCOVERED; BLK_NOTE=""; _first=""; _firstfull=0; _firstopen=0; _restrict=""; _n=0
	_r=0
	while [ $_r -lt 32 ]; do
		eval "_st=\${R${_r}_st:-}"
		if [ "$_st" = ok ]; then
			eval "_sa=\$R${_r}_sa; _ea=\$R${_r}_ea; _a0=\$R${_r}_apc0; _a1=\$R${_r}_apc1; _rs=\$R${_r}_start; _re=\$R${_r}_end; _lk=\$R${_r}_lock"
			if [ $(( $_sa | $_ea | $_a0 | $_a1 )) -ne 0 ] && [ "$_rs" -le "$_be" ] && [ "$_re" -ge "$_bs" ]; then
				_n=$((_n + 1))
				_d0=$(perm "$_a0" "$_a1" 0); _d1=$(perm "$_a0" "$_a1" 1); _d7=$(perm "$_a0" "$_a1" 7)
				_full=0
				[ "$_rs" -le "$_bs" ] && [ "$_re" -ge "$_be" ] && _full=1
				_open=1
				isopen "$_d0" && isopen "$_d1" && isopen "$_d7" || _open=0
				if [ -z "$_first" ]; then _first=$_r; _firstfull=$_full; _firstopen=$_open; fi
				if [ $_open -eq 0 ]; then
					_restrict="$_restrict r$_r[$(hex8 "$_rs")-$(hex8 "$_re") AP:$(permname "$_d0") modem:$(permname "$_d1") modem-hw:$(permname "$_d7") lock=$_lk]"
				fi
			fi
		fi
		_r=$((_r + 1))
	done
	if [ $_n -eq 0 ]; then
		BLK_STATE=UNCOVERED
		BLK_NOTE="no MPU region touches it"
	elif [ "$_firstfull" = 1 ] && [ "$_firstopen" = 1 ]; then
		BLK_STATE=OPEN_BY_REGION
		BLK_NOTE="region $_first covers it and is open for AP, modem and modem hardware${_restrict:+; higher-numbered regions restrict it:$_restrict}"
	elif [ -n "$_restrict" ]; then
		BLK_STATE=BLOCKED
		BLK_NOTE="restricted by:$_restrict"
	else
		BLK_STATE=UNCOVERED
		BLK_NOTE="$_n open region(s) touch it but do not cover it"
	fi
}

decode_bank() {	# decode_bank VALUE -> "lo hi" as physical base or "off"
	_v=$(( $1 ))
	for _f in $(( _v & 0x3ff )) $(( (_v >> 16) & 0x3ff )); do
		if [ $(( _f & 1 )) -eq 1 ]; then
			printf '%s ' "$(hex8 $(( (_f & 0x3fe) << 24 )))"
		else
			printf 'off(%s) ' "$(hex8 $_f)"
		fi
	done
}

verdict() {
	md_start=${MD_BLOCK%%:*}; md_size=${MD_BLOCK#*:}
	sh_start=${SH_BLOCK%%:*}; sh_size=${SH_BLOCK#*:}
	ishex "$md_start" && ishex "$md_size" && ishex "$sh_start" && ishex "$sh_size" || die "MD_BLOCK / SH_BLOCK must be 0xSTART:0xSIZE"

	echo "MODEM PRE-CHECK VERDICT   (LC1, LC2 of hw_port/modem/SCOPING.md; nothing was written, no modem firmware ran)"
	[ -n "$kernel_info" ] && echo "kernel $kernel_info   taken $time_info   cmdline flags: ${flags_info:-none}"
	echo

	# ---- collection
	lc1_data=ok; lc1_why=""
	[ $n_begin -eq 1 ] && [ $n_end -eq 1 ] || { lc1_data=bad; lc1_why="$lc1_why no complete BEGIN..END pair for the main pass (begin=$n_begin end=$n_end);"; }
	[ "$smc_st" = ok ] || { lc1_data=bad; lc1_why="$lc1_why TF-A read call $smc_st (a0=$smc_a0);"; }
	[ $mpu_ok -eq 32 ] || { lc1_data=bad; lc1_why="$lc1_why $mpu_ok of 32 regions read;"; }
	[ $mpu_refused -eq 0 ] || { lc1_data=bad; lc1_why="$lc1_why refused:$refused_list;"; }
	[ $mpu_bad -eq 0 ] || { lc1_data=bad; lc1_why="$lc1_why $mpu_bad unreadable MPU line(s);"; }
	[ $mpu_mismatch -eq 0 ] || { lc1_data=bad; lc1_why="$lc1_why $mpu_mismatch region(s) where the module's decode and this script's disagree;"; }
	if [ $n_end -eq 1 ] && [ "$end_lines" -ne "$main_lines" ]; then
		lc1_data=bad; lc1_why="$lc1_why module printed $end_lines lines, $main_lines collected (dmesg lost lines?);"
	fi

	lc2_data=ok; lc2_missing=""
	for _n in MD1_BANK0_MAP0 MD1_BANK0_MAP1 MD1_BANK0_MAP2 MD1_BANK0_MAP3 \
		  MD1_BANK1_MAP0 MD1_BANK1_MAP1 MD1_BANK1_MAP2 MD1_BANK1_MAP3 \
		  MD1_BANK4_MAP0 MD1_BANK4_MAP1 MD1_BANK4_MAP2 MD1_BANK4_MAP3 \
		  MD_HW_REMAP_LOCK MD_SRCCLKENA TOPAXI_PROTECTEN TOPAXI_PROTECTSTA1 \
		  TOPAXI_PROTECTEN_1 TOPAXI_PROTECTSTA1_1 \
		  PWR_STATUS PWR_STATUS_2ND MD1_PWR_CON EXT_BUCK_ISO; do
		[ -n "$(reg $_n)" ] || { lc2_data=bad; lc2_missing="$lc2_missing $_n"; }
	done

	echo "COLLECTION"
	if [ "$lc1_data" = ok ]; then
		echo "  LC1 data complete: TF-A read call served, 32 of 32 regions, $main_lines lines, decode cross-check ok"
	else
		echo "  LC1 data INCOMPLETE:$lc1_why"
		[ -n "$insmod_main" ] && echo "  insmod said: $insmod_main"
	fi
	if [ "$lc2_data" = ok ]; then
		echo "  LC2 data complete: $reg_count registers"
	else
		echo "  LC2 data INCOMPLETE, missing:$lc2_missing"
	fi
	echo

	# ---- LC1
	echo "LC1  EMI MPU regions   (permission codes per domain d0..d15: 0 open, 4 read-only, 5 forbidden, 6 open, 1 secure only; d0 = AP, d1 = modem, d2 = connectivity, d7 = modem hardware)"
	rule
	row "region" "read now" "stock" "meaning"
	rule
	free=""; nfree=0; nconf=0; absent=""
	_r=0
	while [ $_r -lt 32 ]; do
		eval "_st=\${R${_r}_st:-missing}"
		stock_region $_r
		if [ "$_st" != ok ]; then
			row "R$_r" "$_st" "${S_RANGE:-unused / not captured}" "not read: UNDECIDED"
		else
			eval "_sa=\$R${_r}_sa; _ea=\$R${_r}_ea; _a0=\$R${_r}_apc0; _a1=\$R${_r}_apc1; _rs=\$R${_r}_start; _re=\$R${_r}_end; _lk=\$R${_r}_lock; _dm=\$R${_r}_dom"
			if [ $(( $_sa | $_ea | $_a0 | $_a1 )) -eq 0 ]; then
				nfree=$((nfree + 1)); free="$free $_r"
				[ -n "$S_RANGE" ] && absent="$absent $_r"
			else
				nconf=$((nconf + 1))
				_now="$(hex8 "$_rs")-$(hex8 "$_re") L$_lk ${_dm%-?-?-?-?-?-?-?-?}"
				_d8="${_dm#?-?-?-?-?-?-?-?-}"
				[ "$_d8" = "5-5-5-5-5-5-5-5" ] || _now="$_now|$_d8"
				if [ -n "$S_RANGE" ]; then
					_stk="$S_RANGE $S_DOM"
					if [ "$(hex8 "$_rs")-$(hex8 "$_re")" = "$S_RANGE" ]; then
						_mean="same range as stock ($S_WHAT)"
					elif [ $_r -eq 31 ]; then
						_mean="region 31 is in use (on stock: $S_WHAT)"
					else
						_mean="differs from stock ($S_WHAT)"
					fi
				else
					_stk="unused / not captured"
					case $_r in
					26|29) _mean="WiFi port region, set by radio-up through TF-A (AP and connectivity open)" ;;
					*) _mean="not a stock modem region" ;;
					esac
				fi
				if [ $(( _re - _rs )) -ge $(( 0x3fffffff )) ]; then
					_mean="$_mean; CATCH-ALL (1 GiB or more), like stock region 31"
				fi
				row "R$_r" "$_now" "$_stk" "$_mean"
			fi
		fi
		_r=$((_r + 1))
	done
	rule
	row "unused regions" "$nfree:${free:- none}" "-" "free for a TF-A change (2 needed for the planned layout, 13 for a copy of the stock layout)"
	if [ -n "$absent" ]; then
		row "stock regions unset" "$absent" "13-24, 30: LK; 31: stock kernel; below 13: stock secure world" "expected: none of that software ran. The missing modem regions are not a blocker by themselves; X1 decides"
	fi

	check_block "modem block" "$md_start" "$md_size"; md_state=$BLK_STATE; md_note=$BLK_NOTE
	check_block "shared block" "$sh_start" "$sh_size"; sh_state=$BLK_STATE; sh_note=$BLK_NOTE
	row "modem block" "$md_start + $md_size: $md_state" "stock: R13-R22, R30 (and R31 outside)" "$md_note"
	row "shared block" "$sh_start + $sh_size: $sh_state" "stock: R23, R24 (R11 inside)" "$sh_note"
	rule

	if [ "$lc1_data" != ok ]; then
		LC1=UNDECIDED; lc1_text="the region data is incomplete: fix the collection first (decision table row D1)"
	elif [ "$md_state" = BLOCKED ] || [ "$sh_state" = BLOCKED ]; then
		LC1=BLOCKED; lc1_text="an existing region restricts a planned block: move the block (rerun with MD_BLOCK / SH_BLOCK) or the region must change in TF-A, which means a new tee1 and the user's consent (row D2)"
	elif [ "$md_state" = OPEN_BY_REGION ] && [ "$sh_state" = OPEN_BY_REGION ]; then
		LC1=UNDECIDED; lc1_text="unexpected: regions already open both blocks to the modem. This rests on the unproven rule that the lower region number wins; confirm with X1 (row D3)"
	else
		LC1=UNDECIDED; lc1_text="nothing is in the way, and nothing opens the blocks either. Whether the modem can reach uncovered DRAM is not something a read can tell: experiment X1 decides (row D3)"
	fi
	echo "LC1 verdict: $LC1 - $lc1_text"
	echo

	# ---- LC2
	echo "LC2  modem address remap, lock, power state"
	rule
	row "register" "read now" "stock" "meaning"
	rule
	LC2=UNDECIDED; lc2_text="register data incomplete (row D1)"
	if [ "$lc2_data" = ok ]; then
		lockv=$(reg MD_HW_REMAP_LOCK); lockbit=$(( ($lockv >> 16) & 1 ))
		if [ $lockbit -eq 0 ]; then
			_m="unlocked: the kernel may try to program the remap; the write itself is first proven in stage A"
		else
			_m="LOCKED: the remap cannot be changed until the next reset"
		fi
		row "REMAP_LOCK 0x10001F80" "$lockv  MD1 lock bit16=$lockbit" "0 before LK programs, 1 after (log 163-164)" "$_m"

		same=1; i=0
		for _s in 0x00b100af 0x00b500b3 0x00b900b7 0x00bd00bb; do
			_v=$(reg MD1_BANK0_MAP$i)
			[ $(( $_v )) -eq $(( $_s )) ] || same=0
			row "BANK0_MAP$i 0x1000130$(printf '%X' $((i * 4)))" "$_v -> $(decode_bank "$_v")" "$_s -> $(decode_bank $_s)(log 44-47)" "modem address $(hex8 $(( i * 0x4000000 ))) upward, two 32 MiB slots"
			i=$((i + 1))
		done
		bank1_on=0; i=0
		while [ $i -lt 4 ]; do
			_v=$(reg MD1_BANK1_MAP$i)
			[ $(( $_v & 0x10001 )) -eq 0 ] || bank1_on=1
			row "BANK1_MAP$i 0x1000131$(printf '%X' $((i * 4)))" "$_v -> $(decode_bank "$_v")" "not programmed by stock LK, no reference" "a slot that is not off maps DRAM into a third modem window: stage A must set or account for it"
			i=$((i + 1))
		done
		i=0
		for _s in 0x007b0079 0x007f007d 0x00830081 0x00770085; do
			_v=$(reg MD1_BANK4_MAP$i)
			[ $(( $_v )) -eq $(( $_s )) ] || same=0
			row "BANK4_MAP$i 0x1000132$(printf '%X' $((i * 4)))" "$_v -> $(decode_bank "$_v")" "$_s -> $(decode_bank $_s)(log 154-162)" "modem address $(hex8 $(( 0x40000000 + i * 0x4000000 ))) upward, two 32 MiB slots"
			i=$((i + 1))
		done

		_v=$(reg MD_SRCCLKENA)
		row "MD_SRCCLKENA 0x10001F0C" "$_v" "low byte 0x21 written by the stock kernel at modem power-on" "information for stage B"

		ps=$(reg PWR_STATUS); ps2=$(reg PWR_STATUS_2ND); pc=$(reg MD1_PWR_CON); iso=$(reg EXT_BUCK_ISO)
		md_on=0
		[ $(( $ps & 1 )) -eq 0 ] && [ $(( $ps2 & 1 )) -eq 0 ] || md_on=1
		# 0x0000000d: on, reset released, not isolated, clock not gated. This is
		# how the boot chain leaves the domain (SCOPING.md 8b).
		md_base=0
		[ $md_on -eq 1 ] && [ $(( $pc )) -eq 13 ] && md_base=1
		if [ $md_on -eq 0 ]; then
			_m="modem power domain is off"
		elif [ $md_base -eq 1 ]; then
			_m="modem power domain is ON: the state the boot chain leaves it in, no firmware runs; stage A switches it off first (row D6)"
		else
			_m="modem power domain is ON, but not in the state the boot chain leaves: stop and report (row D6)"
		fi
		row "SPM PWR_STATUS bit0" "$ps / 2nd $ps2 -> MD1 $( [ $md_on -eq 1 ] && echo ON || echo off )" "ON while Android runs the modem" "$_m"
		row "SPM MD1_PWR_CON" "$pc (rst_b=$(( $pc & 1 )) iso=$(( ($pc >> 1) & 1 )) on=$(( ($pc >> 2) & 1 )) on2=$(( ($pc >> 3) & 1 )) clk_dis=$(( ($pc >> 4) & 1 )))" "-" "off state expected: on=0 on2=0, iso=1, rst_b=0"
		row "SPM EXT_BUCK_ISO" "$iso (bit0=$(( $iso & 1 )))" "-" "bit0 = modem buck isolation, 1 expected while off"
		p0=$(reg TOPAXI_PROTECTSTA1); p1=$(reg TOPAXI_PROTECTSTA1_1)
		row "bus protection" "sta1=$p0 (bits 3,4,7: $(( ($p0 >> 3) & 1 ))$(( ($p0 >> 4) & 1 ))$(( ($p0 >> 7) & 1 ))) sta1_1=$p1 (bit6: $(( ($p1 >> 6) & 1 )))" "-" "1 = the bus between AP and modem is closed, expected while the modem is off"
		[ -n "$GENPD_LINE" ] && row "genpd summary" "$(echo "$GENPD_LINE" | tr -s ' ' | cut -c1-44)" "-" "Linux's own view of the md1 domain"
		rule

		if [ $lockbit -eq 0 ] && [ $md_on -eq 0 ]; then
			LC2=GO; lc2_text="remap unlocked and modem off: stage A may program the remap$( [ $bank1_on -eq 1 ] && echo '; BANK1 has live slots, stage A must point them at reserved memory too' ) (row D4)"
		elif [ $lockbit -eq 0 ] && [ $md_base -eq 1 ]; then
			LC2=GO; lc2_text="remap unlocked; the modem power domain is on the way the boot chain leaves it (MD1_PWR_CON 0x0000000d), with no firmware running: stage A begins with the power-down, then programs the remap (row D6)"
		elif [ $lockbit -eq 0 ]; then
			LC2=BLOCKED; lc2_text="the modem power domain is on in a state that is not the boot baseline (MD1_PWR_CON $pc, expected 0x0000000d): something has touched it. The stage A module will refuse; report (row D6)"
		elif [ $same -eq 1 ]; then
			LC2=BLOCKED; lc2_text="remap is locked, but at exactly the stock mapping: only the stock addresses can be used and the slots cannot be aliased; report before going on (row D5)"
		else
			LC2=BLOCKED; lc2_text="remap is locked at values that are not the stock mapping: nothing the kernel does can change it before the next reset (row D5)"
		fi
	else
		rule
	fi
	echo "LC2 verdict: $LC2 - $lc2_text"
	echo

	# ---- LC6 (iomem), informational
	if [ -n "$IOMEM_LINES" ]; then
		echo "MEMORY  are the planned blocks plain RAM today (/proc/iomem)"
		for _b in "modem:$md_start:$md_size" "shared:$sh_start:$sh_size"; do
			_lab=${_b%%:*}; _x=${_b#*:}; _bs=$(( ${_x%%:*} )); _be=$(( ${_x%%:*} + ${_x#*:} - 1 ))
			_inram=no; _inside=""
			_old_ifs=$IFS; IFS='
'
			for _l in $IOMEM_LINES; do
				IFS=$_old_ifs
				_rng=$(echo "$_l" | sed 's/^ *//; s/ .*//')
				_a=0x${_rng%%-*}; _z=0x${_rng#*-}
				if ishex "$_a" && ishex "$_z"; then
					case "$_l" in
					" "*)	# nested entry (kernel image, reserved ...)
						if [ $(( $_a )) -le $_be ] && [ $(( $_z )) -ge $_bs ]; then
							_inside="$_inside [$(echo "$_l" | sed 's/^ *//')]"
						fi ;;
					*"System RAM"*)
						if [ $(( $_a )) -le $_bs ] && [ $(( $_z )) -ge $_be ]; then _inram=yes; fi ;;
					*)	# top-level reserved
						if [ $(( $_a )) -le $_be ] && [ $(( $_z )) -ge $_bs ]; then
							_inside="$_inside [$_l]"
						fi ;;
					esac
				fi
				IFS='
'
			done
			IFS=$_old_ifs
			if [ "$_inram" = yes ] && [ -z "$_inside" ]; then
				echo "  $_lab block $(hex8 $_bs)-$(hex8 $_be): inside System RAM, nothing reserved in it -> a device tree reservation there is possible"
			else
				echo "  $_lab block $(hex8 $_bs)-$(hex8 $_be): inside one System RAM range: $_inram; entries inside:${_inside:- none} -> pick other addresses or look closer (row D7)"
			fi
		done
		echo
	fi

	# ---- opt-in EMI violation pass
	if [ $emi_pass -eq 1 ]; then
		mpus=$(reg EMI_MPUS); mput=$(reg EMI_MPUT); mput2=$(reg EMI_MPUT_2ND)
		echo "EMI MPU VIOLATION STATUS (opt-in pass)"
		if [ -z "$mpus" ] || [ -z "$mput" ] || [ -z "$mput2" ]; then
			echo "  not read"
		elif [ $(( $mpus )) -eq 0 ]; then
			echo "  EMI_MPUS=$mpus: no violation latched since reset"
		else
			echo "  EMI_MPUS=$mpus EMI_MPUT=$mput EMI_MPUT_2ND=$mput2: a violation is latched: master id $(hex8 $(( $mpus & 0xffff ))), region $(( ($mpus >> 16) & 0x1f )), domain $(( ($mpus >> 21) & 0xf )), address $(printf '0x%x' $(( (($mput2 & 0xf) << 32) + $mput + 0x40000000 ))) (decode as in vendor emi/submodule/mpu_v1.c:116-121)"
		fi
		echo "  per-domain status: d1=$(reg EMI_MPUD1_ST) d2=$(reg EMI_MPUD2_ST) d7=$(reg EMI_MPUD7_ST)"
		echo
	fi

	# ---- next step
	echo "NEXT STEP (decision table in SCOPING.md, section 8a)"
	if [ "$lc1_data" != ok ] || [ "$lc2_data" != ok ]; then
		echo "  D1: data incomplete. Nothing is decided. Fix the collection and run again."
	else
		[ "$LC1" = BLOCKED ] && echo "  D2: a region is in the way. Try other block addresses; if none works, TF-A must change: new tee1, USER CONSENT needed."
		[ "$LC1" = UNDECIDED ] && echo "  D3: LC1 does not block. Run experiment X1 (can drop WiFi until reboot; the orchestrator schedules it). X1 open -> stage A. X1 closed -> TF-A must change: new tee1, USER CONSENT needed."
		[ "$LC2" = GO ] && [ $md_on -eq 0 ] && echo "  D4: remap unlocked, modem off. Stage A may program it (stage_a kit: mode=remap; no modem firmware runs in stage A)."
		[ "$LC2" = GO ] && [ $md_on -eq 1 ] && echo "  D6: remap unlocked, modem domain on as left by the boot chain. Stage A (stage_a kit) switches it off first (mode=poweroff), then programs the remap (mode=remap); no modem firmware runs in stage A."
		[ "$LC2" = BLOCKED ] && echo "  D5/D6: remap locked, or modem domain in an unexpected state. Stop and report before any further step."
		echo "  Later, whatever the outcome: stage B starts modem firmware (USER CONSENT), stage F transmits (separate USER CONSENT)."
	fi
}

# ------------------------------------------------------------------- main

if [ -n "$PARSE" ]; then
	FILE=$PARSE
else
	collect
	FILE=$OUT
fi
parse_file "$FILE"
if [ -n "$PARSE" ]; then
	verdict
else
	verdict > "$OUT.verdict.txt"
	sync
	cat "$OUT.verdict.txt"
	echo
	echo "raw lines: $OUT    verdict: $OUT.verdict.txt"
fi
if [ "$lc1_data" = ok ] && [ "$lc2_data" = ok ]; then
	exit 0
fi
exit 2
