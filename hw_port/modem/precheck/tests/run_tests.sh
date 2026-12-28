#!/bin/bash
# Offline tests of the pre-check kit. Run on the Mac:  tests/run_tests.sh
# Everything runs in the build container, where /bin/sh is dash, like on the
# phone's Debian. Nothing here touches the phone or the kernel trees.
#   1. decode_test: the decode code of the module against the stock LK log
#   2. precheck.sh --parse on generated result files; the stock-like one
#      carries LK's own decode strings, so the script is checked against LK too
# Output: tests/out/ (fixtures, verdicts) and tests/out/test.log
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
REF="$(cd "$HERE/../ref" && pwd)"
mkdir -p "$HERE/tests/out"
docker run --rm --platform linux/arm64 -v "$HERE":/w:ro -v "$REF":/ref:ro -v "$HERE/tests/out":/o \
	mt6768-radio-build bash -c '
set -e
exec > >(tee /o/test.log) 2>&1
echo "=== shell under test: $(readlink -f /bin/sh), awk: $(readlink -f "$(command -v awk)")"
echo "=== 1. decode_test (module decode vs stock LK log)"
gcc -O2 -Wall -Wextra -o /tmp/decode_test /w/tests/decode_test.c
/tmp/decode_test /ref/stock_lk_modem_load.log
echo "=== 2. fixtures"
rm -f /o/fx_*.txt /o/v_*.txt
python3 -I /w/tests/gen_fixtures.py /ref/stock_lk_modem_load.log /o
fail=0
# t NAME EXPECTED_EXIT [env=..] -- pattern ... (a pattern starting with ! must NOT match)
t() {
	name=$1; want=$2; shift 2
	envs=""
	while [ "$1" != "--" ]; do envs="$envs $1"; shift; done
	shift
	v=/o/v_$name.txt
	if [ -n "$envs" ]; then v=/o/v_${name}_alt.txt; fi
	set +e
	env $envs /bin/sh /w/precheck.sh --parse /o/$name.txt > $v 2>&1
	rc=$?
	set -e
	ok=1
	[ $rc -eq $want ] || { ok=0; echo "   exit code $rc, expected $want"; }
	for pat in "$@"; do
		case "$pat" in
		!*) if grep -q -e "${pat#!}" $v; then ok=0; echo "   must not match: ${pat#!}"; fi ;;
		*) if ! grep -q -e "$pat" $v; then ok=0; echo "   missing: $pat"; fi ;;
		esac
	done
	if [ $ok -eq 1 ]; then echo "PASS $name$envs"; else echo "FAIL $name$envs"; fail=1; fi
}
t fx_mainline_expected 0 -- "LC1 data complete" "LC1 verdict: UNDECIDED - nothing is in the way" "LC2 verdict: GO" \
	"unused regions *| 29:" "  D3:" "  D4:" "!LC1 verdict: GO" "!BLOCKED -" "WiFi port region" \
	"modem block 0xae000000-0xb5ffffff: inside System RAM, nothing reserved" \
	"shared block 0x76000000-0x79ffffff: inside System RAM, nothing reserved"
t fx_stock_like 0 -- "LC1 verdict: BLOCKED" "LC2 verdict: BLOCKED - remap is locked, but at exactly the stock mapping" \
	"R13 .*same range as stock (LK: modem ROM)" "R30 .*same range as stock" "R24 .*same range as stock" \
	"R31 .*CATCH-ALL" "MD1 lock bit16=1" "!verdict: GO" "!disagree"
t fx_refused 2 -- "LC1 data INCOMPLETE" "TF-A read call refused (a0=0xffffffffffffffff)" "LC1 verdict: UNDECIDED" "  D1:" "!  D3:" "!  D4:"
t fx_truncated 2 -- "LC1 data INCOMPLETE" "20 of 32 regions" "LC2 data INCOMPLETE" "LC1 verdict: UNDECIDED" "LC2 verdict: UNDECIDED" "!verdict: GO" "  D1:"
t fx_catchall 0 -- "LC1 verdict: BLOCKED" "R31 .*CATCH-ALL" "modem:FORBIDDEN" "LC2 verdict: GO" "  D2:"
t fx_locked_wrong 0 -- "LC2 verdict: BLOCKED - remap is locked at values that are not the stock mapping" "!LC2 verdict: GO"
t fx_decode_mismatch 2 -- "disagree" "LC1 verdict: UNDECIDED" "  D1:"
t fx_small_blocker 0 -- "LC1 verdict: BLOCKED" "r10\[0xb0000000-0xb00fffff"
t fx_small_blocker 0 MD_BLOCK=0x90000000:0x08000000 -- "LC1 verdict: UNDECIDED - nothing is in the way" "modem block 0x90000000-0x97ffffff"
t fx_one_refused 2 -- "31 of 32 regions" "refused: r17(a0=0xfffffffffffffffd)" "LC1 verdict: UNDECIDED" "R17 *| refused"
t fx_md_on 0 -- "LC2 verdict: GO - remap unlocked; the modem power domain is on the way the boot chain leaves it" "MD1 ON" "  D6: remap unlocked" "!  D4:" "!BLOCKED -"
t fx_md_on_odd 0 -- "LC2 verdict: BLOCKED - the modem power domain is on in a state that is not the boot baseline" "  D5/D6:" "!LC2 verdict: GO"
cp /w/test_runs/mdprecheck-1797032393p6467.txt /o/real_20261212.txt
t real_20261212 0 -- "LC1 verdict: UNDECIDED - nothing is in the way" "LC2 verdict: GO - remap unlocked; the modem power domain is on the way the boot chain leaves it" "  D3:" "  D6: remap unlocked" "32 of 32 regions" "!BLOCKED -"
t fx_with_emi_vio 0 -- "a violation is latched" "region 29, domain 1, address 0xbe001000" "LC2 verdict: GO"
t fx_lost_lines 2 -- "dmesg lost lines" "LC2 data INCOMPLETE" "!verdict: GO"
t fx_open_then_catchall 0 -- "LC1 verdict: UNDECIDED - unexpected: regions already open both blocks" "!LC1 verdict: GO" "!LC1 verdict: BLOCKED" "higher-numbered regions restrict it"

echo "=== 3. live path with stand-ins for insmod, dmesg and uname (collection, tag filter, privacy)"
F=/tmp/fake; rm -rf $F /tmp/live; mkdir -p $F /tmp/live
VM=$(tr -c "[:print:]" "\n" < /w/out/mdprecheck.ko | sed -n "s/^vermagic=\([^ ]*\).*/\1/p" | head -n 1)
cat > $F/uname <<EOS
#!/bin/sh
echo "$VM"
EOS
cat > $F/insmod <<"EOS"
#!/bin/sh
# stand-in: remembers the tag and which pass was asked for, then fails like the real load
for a in "$@"; do case "$a" in tag=*) echo "${a#tag=}" > /tmp/fake/tag ;; emi_vio=1) touch /tmp/fake/emi ;; esac; done
echo "insmod: ERROR: could not insert module $1: No such device" >&2
exit 1
EOS
cat > $F/dmesg <<"EOS"
#!/bin/sh
TAG=$(cat /tmp/fake/tag)
echo "[    1.000000] random: crng init done"
echo "[   10.000000] mdprecheck: loading out-of-tree module taints kernel."
echo "[   10.000001] mdprecheck: BEGIN tag=OLD ver=1 pass=main"
echo "[   10.000002] mdprecheck: REG blk=infracfg_ao name=MD_HW_REMAP_LOCK addr=0x10001f80 val=0x00010000"
echo "[   10.000003] mdprecheck: END tag=OLD pass=main lines=1 (init now fails with ENODEV on purpose)"
echo "[   20.000000] wlan0: associated with aa:bb:cc:dd:ee:ff SSID=secretnet"
t=30
grep "^mdprecheck: " /o/fx_with_emi_vio.txt | grep -v "pass=emi_vio\|blk=cen_emi" | sed "s/tag=fx/tag=$TAG/" | while read -r l; do t=$((t+1)); echo "[   $t.000000] $l"; done
echo "[   99.000000] wlan0: something else aa:bb:cc:dd:ee:ff"
if [ -e /tmp/fake/emi ]; then
	grep "^mdprecheck: " /o/fx_with_emi_vio.txt | grep "pass=emi_vio\|blk=cen_emi" | sed "s/tag=fx/tag=$TAG/" | while read -r l; do echo "[  120.000000] $l"; done
fi
EOS
chmod +x $F/*
live() {  # live NAME EXPECTED_EXIT args... -- patterns
	name=$1; want=$2; shift 2; args=""
	while [ "$1" != "--" ]; do args="$args $1"; shift; done
	shift
	rm -f /tmp/fake/tag /tmp/fake/emi
	set +e
	( cd /tmp/live && PATH=$F:$PATH /bin/sh /w/precheck.sh --ko /w/out/mdprecheck.ko --out /tmp/live/$name.txt $args ) > /tmp/live/$name.stdout 2>&1
	rc=$?
	set -e
	cat /tmp/live/$name.stdout /tmp/live/$name.txt /tmp/live/$name.txt.verdict.txt > /o/live_$name.all.txt 2>/dev/null || true
	ok=1
	[ $rc -eq $want ] || { ok=0; echo "   exit code $rc, expected $want"; }
	for pat in "$@"; do
		case "$pat" in
		!*) if grep -q -e "${pat#!}" /o/live_$name.all.txt; then ok=0; echo "   must not match: ${pat#!}"; fi ;;
		*) if ! grep -q -e "$pat" /o/live_$name.all.txt; then ok=0; echo "   missing: $pat"; fi ;;
		esac
	done
	if [ $ok -eq 1 ]; then echo "PASS live $name$args"; else echo "FAIL live $name$args"; fail=1; fi
}
live main 0 -- "LC1 data complete" "LC1 verdict: UNDECIDED - nothing is in the way" "LC2 verdict: GO" \
	"INSMOD pass=main rc=1 msg=insmod: ERROR" "raw lines: /tmp/live/main.txt" \
	"!secretnet" "!aa:bb:cc" "!tag=OLD" "!MD1 lock bit16=1" "!EMI MPU VIOLATION" "!crng"
live emi 0 --with-emi-vio -- "LC2 verdict: GO" "a violation is latched" "INSMOD pass=emi_vio rc=1" "!secretnet" "!tag=OLD"
# wrong kernel: must refuse to load
cat > $F/uname <<"EOS"
#!/bin/sh
echo 6.1.0-other
EOS
live wrongkernel 1 -- "the running kernel is .6.1.0-other.: not loading it" "!INSMOD"
if [ $fail -eq 0 ]; then echo "=== result: ALL PASS"; else echo "=== result: FAILURES"; fi
exit $fail
'
