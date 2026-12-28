#!/bin/bash
# Offline tests of the stage A kit, in Docker (gcc, dash, mawk: what the phone has).
#   1. seq_test: mdstagea_seq.h against a register model (golden write trace,
#      guards, rollback, random states)
#   2. stagea.sh on result files made from the model's output, and its live
#      path with stand-ins for insmod, dmesg, uname, modinfo, id
# Output: tests/out/test.log, tests/out/*.txt. Run: tests/run_tests.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v "$HERE/..":/w:ro -v "$HERE/out":/o mt6768-radio-build bash -c '
T=$(mktemp -d); cd $T
fail=0
{
echo "=== 1. sequence against the register model"
gcc -O1 -Wall -Werror -o seq_test /w/tests/seq_test.c || { echo "FAIL compile"; fail=1; }
./seq_test || fail=1
for s in all check poweroff remap undo refused remap_on noack stuck; do
	./seq_test --show $s > /o/model_$s.log || { echo "FAIL model $s"; fail=1; }
done
echo "=== 2. stagea.sh --parse on files made from the model output (dash)"
mk() {	# scenario mode wifi-line
	{ echo "# mdstagea result file"; echo "INFO tag=T1"; echo "INFO mode=$2"
	  echo "mdstagea: BEGIN tag=T1 ver=1 mode=$2"; sed "s/^/mdstagea: /" /o/model_$1.log
	  echo "mdstagea: END tag=T1 mode=$2 (init now fails with ENODEV on purpose)"; echo "WIFI $3"; } > /o/fix_$1.txt
}
chk() {	# scenario want-rc want-verdict-prefix want-state
	dash /w/stagea.sh --parse /o/fix_$1.txt > /o/fix_$1.verdict.txt; rc=$?
	v=$(grep "^STAGE_A VERDICT:" /o/fix_$1.verdict.txt); s=$(grep "^STAGE_A STATE:" /o/fix_$1.verdict.txt)
	if [ $rc = $2 ] && [ "${v#STAGE_A VERDICT: $3}" != "$v" ] && [ "$s" = "STAGE_A STATE: $4" ]; then echo "PASS  parse $1: $v | $s"
	else echo "FAIL  parse $1: rc=$rc [$v] [$s]"; fail=1; fi
}
mk all all "before=up after=up";            chk all 0 "OK mode=all writes=19" "domain=off remap=stock lock=clear"
mk check check "before=up after=up";        chk check 0 "OK mode=check writes=0" "domain=on remap=zero lock=clear"
mk poweroff poweroff "before=up after=up";  chk poweroff 0 "OK mode=poweroff writes=11" "domain=off remap=zero lock=clear"
mk remap remap "before=up after=up";        chk remap 0 "OK mode=remap writes=8" "domain=off remap=stock lock=clear"
mk undo undo "before=up after=up";          chk undo 0 "OK mode=undo writes=8" "domain=off remap=zero lock=clear"
mk refused all "before=up after=up";        chk refused 3 "REFUSED, nothing written (MD1_PWR_CON is not 0x0000000d)" "domain=other remap=zero lock=clear"
mk remap_on remap "before=up after=up";     chk remap_on 3 "REFUSED, nothing written (the modem domain is not off" "domain=on remap=zero lock=clear"
mk noack all "before=up after=up";          chk noack 4 "FAILED at step P3 after 6 writes" "domain=on remap=zero lock=clear"
mk stuck all "before=up after=down DROPPED"; chk stuck 4 "FAILED at step P11 after 10 writes" "domain=other remap=zero lock=clear"
grep -q "^STAGE_A WIFI: before=up after=down DROPPED" /o/fix_stuck.verdict.txt && echo "PASS  wifi drop line" || { echo "FAIL wifi drop line"; fail=1; }
head -c 600 /o/fix_all.txt | grep -v "END" > /o/fix_cut.txt
dash /w/stagea.sh --parse /o/fix_cut.txt > /o/fix_cut.verdict.txt; rc=$?
[ $rc = 2 ] && grep -q "^STAGE_A VERDICT: INCOMPLETE" /o/fix_cut.verdict.txt && echo "PASS  parse cut file: INCOMPLETE" || { echo "FAIL parse cut file rc=$rc"; fail=1; }

echo "=== 3. live path of stagea.sh with stand-ins"
mkdir bin; export FAKE=$T/fake_dmesg; : > $FAKE
printf "[    1.000000] unrelated line\n[    2.000000] mdstagea: BEGIN tag=OLD ver=1 mode=all\n[    2.1] mdstagea: RESULT result=failed writes=3 step=P1 why=old run\n[    2.2] mdstagea: END tag=OLD mode=all\n" >> $FAKE
cat > bin/insmod <<X
#!/bin/sh
tag=; mode=
for a in "\$@"; do case "\$a" in tag=*) tag=\${a#tag=};; mode=*) mode=\${a#mode=};; esac; done
{ echo "[  100.000001] mdstagea: BEGIN tag=\$tag ver=1 mode=\$mode"
  sed "s/^/[  100.000002] mdstagea: /" /o/model_\$mode.log
  echo "[  100.000003] wifiport: something else"
  echo "[  100.000004] mdstagea: END tag=\$tag mode=\$mode (init now fails with ENODEV on purpose)"; } >> \$FAKE
echo "insmod: ERROR: could not insert module \$1: No such device" >&2; exit 1
X
printf "#!/bin/sh\ncat \$FAKE\n" > bin/dmesg
printf "#!/bin/sh\necho 7.4.0-test\n" > bin/uname
printf "#!/bin/sh\necho \"\${VERM:-7.4.0-test} SMP preempt\"\n" > bin/modinfo
printf "#!/bin/sh\necho 0\n" > bin/id
printf "#!/bin/sh\nexit 0\n" > bin/sleep
chmod +x bin/*; : > fake.ko
PATH=$T/bin:$PATH dash /w/stagea.sh all --ko $T/fake.ko --out /o/live_all.txt > /o/live_all.stdout; rc=$?
if [ $rc = 0 ] && grep -q "^STAGE_A VERDICT: OK mode=all writes=19" /o/live_all.stdout && ! grep -q "OLD\|unrelated\|wifiport" /o/live_all.txt && grep -q "^INSMOD rc=1 .*No such device" /o/live_all.txt; then echo "PASS  live all (only this run in the file)"; else echo "FAIL  live all rc=$rc"; fail=1; fi
PATH=$T/bin:$PATH VERM=7.4.0-other dash /w/stagea.sh all --ko $T/fake.ko --out /o/live_wrong.txt > /o/live_wrong.stdout; rc=$?
[ $rc = 1 ] && grep -q "not loading it" /o/live_wrong.stdout && [ ! -e /o/live_wrong.txt ] && echo "PASS  live wrong kernel: refused before insmod" || { echo "FAIL live wrong kernel rc=$rc"; fail=1; }
[ $fail = 0 ] && echo "STAGE A TESTS: ALL PASS" || echo "STAGE A TESTS: FAILURES"
} > /o/test.log 2>&1
cat /o/test.log
exit $fail
'
