#!/bin/bash
# Offline test of stageb.sh's gates, in a throw-away container (root, no
# phone): insmod, dmesg, md5sum, blockdev, modinfo are fakes that record what
# they were asked to do. Checks:
#   T1 start without /run/modem-consent -> refused, nothing loaded
#   T2 start with consent, but the checks fail (no device tree here)
#      -> refused, mdldr mode=load never loaded, no partition set read-only
#   T3 stop -> mdldr mode=off loaded, RESULT stop=ok
#   T4 check -> only mode=check/mdprecheck loaded, nothing else
#   T5 start after a kernel oops this boot (taint D) -> refused, nothing loaded
#   T6 start while an mdctl holder runs -> refused
#   T7 RAILS=apply without /run/modem-rf-consent -> refused before anything loads
#   T8 MDSRC_AT / SPMMASK_AT / SPMVRF18_AT / PCCIF: bad values refused; with SPM=off refused;
#      SPMVRF18_AT without /run/modem-rf-consent refused; nothing loads
#   T10 PCCIF=linux: poll 0 or missing mdpccif.ko refused, nothing loads
#   T9 PCCIF=arm with a TF-A that is not the pccif build: CHECK fails, refused,
#      only probes load; the pccif build is recognised; PCCIF=off only reports
set -u
SRC="$(cd "$(dirname "$0")/.." && pwd)"
W=$(mktemp -d); F=$W/fake; mkdir -p $F $W/sb/ko
cp "$SRC/stageb.sh" $W/sb/; chmod +x $W/sb/stageb.sh
for f in mdldr.ko mdprecheck.ko mdrails.ko mdspm.ko mdctl mdfsd; do : > $W/sb/$f; done
chmod +x $W/sb/mdctl $W/sb/mdfsd
for k in ccci_compat_stubs ccci_util_lib ccci_auxadc ccmni ccci_md_all ccci_ccif ccci_cldma; do : > $W/sb/ko/$k.ko; done
REC=$W/rec; : > $REC; KM=$W/kmsg; : > $KM
cat > $F/insmod <<EOF
#!/bin/bash
echo "insmod \$*" >> $REC
case "\$*" in
*mode=off*)   echo "x mdldr: RESULT result=ok writes=11 step=- why=-" >> $KM; echo "x mdldr: END" >> $KM ;;
*mode=check*) echo "x mdldr: RESULT result=not_ready mode=check writes=0" >> $KM ;;
*mdprecheck.ko*tag=*) echo "x mdprecheck: TFA sip_call_count=\${FAKE_SIPCOUNT:-0x9} build=\${FAKE_TFA:-other}" >> $KM ;;
esac
exit 1
EOF
cat > $F/dmesg <<EOF
#!/bin/bash
cat $KM
EOF
cat > $F/blockdev <<EOF
#!/bin/bash
echo "blockdev \$*" >> $REC; echo 0
EOF
cat > $F/modinfo <<'EOF'
#!/bin/bash
uname -r
EOF
cat > $F/md5sum <<'EOF'
#!/bin/bash
echo "00000000000000000000000000000000  -"
EOF
chmod +x $F/*
# /dev/kmsg marks go to the fake log
export PATH=$F:$PATH
sed -i "s|> /dev/kmsg|>> $KM|" $W/sb/stageb.sh
bad=0
t() { local name=$1 want=$2; shift 2; out=$("$@" 2>&1); echo "$out" | grep -q "$want" && echo "PASS $name" || { echo "FAIL $name"; echo "$out" | tail -5; bad=1; }; }

rm -f /run/modem-consent
t "T1 start without consent refused" "RESULT start=refused why=/run/modem-consent missing" $W/sb/stageb.sh start
grep -q insmod $REC && { echo "FAIL T1 loaded something"; bad=1; } || echo "PASS T1 nothing loaded"
mkdir -p /run; touch /run/modem-consent
: > $REC
t "T2 start with failing checks refused" "RESULT start=refused why=checks failed" env STAGEB_TAINTED=/dev/null $W/sb/stageb.sh start
grep -q "mode=load" $REC && { echo "FAIL T2 loader was loaded"; bad=1; } || echo "PASS T2 loader not loaded"
grep -q "setro" $REC && { echo "FAIL T2 setro ran"; bad=1; } || echo "PASS T2 no partition touched"
# T5: a kernel that already oopsed this boot (taint D) -> refused before any check
echo 128 > $W/tainted
: > $REC
t "T5 start after an oops refused" "why=the kernel already had an oops" env STAGEB_TAINTED=$W/tainted $W/sb/stageb.sh start
grep -q insmod $REC && { echo "FAIL T5 loaded something"; bad=1; } || echo "PASS T5 nothing loaded"
# T6: a live holder pid -> refused
sleep 30 & echo $! > /run/mdctl.pid
t "T6 start with a holder running refused" "why=an mdctl holder is already running" env STAGEB_TAINTED=/dev/null $W/sb/stageb.sh start
kill %1 2>/dev/null; rm -f /run/mdctl.pid
# T7: rail writes need their own consent, checked first in start (before the
# checks fail here anyway, so this only shows the order does not load apply)
: > $REC
out=$(STAGEB_TAINTED=/dev/null RAILS=apply $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "RESULT start=refused why=RAILS=apply needs /run/modem-rf-consent" && echo "PASS T7 RAILS=apply without rf consent refused for that reason" || { echo "FAIL T7 wrong refusal: $(echo "$out" | grep RESULT)"; bad=1; }
grep -q "insmod" $REC && { echo "FAIL T7 something loaded"; bad=1; } || echo "PASS T7 nothing loaded"
for c in "MDSRC_AT=abc|MDSRC_AT must be -1 or 0..600" "SPMMASK_AT=601|SPMMASK_AT must be -1 or 0..600" "SPMMASK_AT=-2|SPMMASK_AT must be -1 or 0..600" "SPMCCIF_AT=x1|SPMCCIF_AT must be -1 or 0..600" "SPM=foo|SPM must be sample or off" "PCCIF=on|PCCIF must be off, arm or linux" "PCCIF_POLL_MS=x|PCCIF_POLL_MS must be 0..99" "PCCIF_POLL_MS=100|PCCIF_POLL_MS must be 0..99" "SIMWATCH=2|SIMWATCH must be 0 or 1" "AT_TTY=2|AT_TTY must be 0 or 1"; do
	: > $REC
	out=$(env STAGEB_TAINTED=/dev/null "${c%%|*}" $W/sb/stageb.sh start 2>&1)
	echo "$out" | grep -q "why=${c#*|}" && echo "PASS T8 ${c%%|*} refused" || { echo "FAIL T8 ${c%%|*}: $(echo "$out" | grep RESULT)"; bad=1; }
	grep -q insmod $REC && { echo "FAIL T8 ${c%%|*} loaded something"; bad=1; }
done
: > $REC
out=$(STAGEB_TAINTED=/dev/null SPM=off MDSRC_AT=10 $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "why=MDSRC_AT/SPMMASK_AT/SPMVRF18_AT need SPM=sample" && echo "PASS T8 interventions without the sampler refused" || { echo "FAIL T8 SPM=off: $(echo "$out" | grep RESULT)"; bad=1; }
grep -q insmod $REC && { echo "FAIL T8 loaded something"; bad=1; } || echo "PASS T8 nothing loaded"
: > $REC
out=$(STAGEB_TAINTED=/dev/null SPMVRF18_AT=5 $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "why=SPMVRF18_AT needs /run/modem-rf-consent" && echo "PASS T8 SPMVRF18_AT without rf consent refused" || { echo "FAIL T8 SPMVRF18_AT: $(echo "$out" | grep RESULT)"; bad=1; }
grep -q insmod $REC && { echo "FAIL T8 vrf18 loaded something"; bad=1; } || echo "PASS T8 vrf18 nothing loaded"
# T9: PCCIF=arm on a TF-A that is not the pccif build: the check fails for that reason, nothing but probes loads
: > $REC
out=$(STAGEB_TAINTED=/dev/null PCCIF=arm $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "CHECK tfa build other (sip call count 0x9) FAIL (PCCIF=arm with PCCIF_POLL_MS=2 needs tee1-mdmpu-mdaes-pccif2" && echo "PASS T9 PCCIF=arm on an old TF-A fails its check" || { echo "FAIL T9: $(echo "$out" | grep "tfa build")"; bad=1; }
echo "$out" | grep -q "RESULT start=refused" && echo "PASS T9 start refused" || { echo "FAIL T9 not refused"; bad=1; }
grep -v "mode=check\|mdprecheck\|mdrails.ko$" $REC | grep -q insmod && { echo "FAIL T9 loaded more than the probes"; bad=1; } || echo "PASS T9 only probes loaded"
: > $REC
out=$(STAGEB_TAINTED=/dev/null PCCIF=arm FAKE_TFA=pccif2 FAKE_SIPCOUNT=0x500b $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "CHECK tfa build pccif2 (sip call count 0x500b) ok (PCCIF=arm PCCIF_POLL_MS=2)" && echo "PASS T9 pccif2 build recognised" || { echo "FAIL T9 pccif2: $(echo "$out" | grep "tfa build")"; bad=1; }
out=$(STAGEB_TAINTED=/dev/null PCCIF=arm FAKE_TFA=pccif FAKE_SIPCOUNT=0x500a $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "CHECK tfa build pccif (sip call count 0x500a) FAIL" && echo "PASS T9 v1 with polling refused" || { echo "FAIL T9 v1 poll: $(echo "$out" | grep "tfa build")"; bad=1; }
out=$(STAGEB_TAINTED=/dev/null PCCIF=arm PCCIF_POLL_MS=0 FAKE_TFA=pccif FAKE_SIPCOUNT=0x500a $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "CHECK tfa build pccif (sip call count 0x500a) ok (PCCIF=arm PCCIF_POLL_MS=0)" && echo "PASS T9 v1 FIQ-only accepted" || { echo "FAIL T9 v1 fiq: $(echo "$out" | grep "tfa build")"; bad=1; }
out=$(STAGEB_TAINTED=/dev/null $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "CHECK tfa build other (sip call count 0x9)$" && echo "PASS T9 PCCIF=off only reports the build" || { echo "FAIL T9 off: $(echo "$out" | grep "tfa build")"; bad=1; }
: > $REC
out=$(STAGEB_TAINTED=/dev/null PCCIF=linux PCCIF_POLL_MS=0 $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "why=PCCIF=linux needs PCCIF_POLL_MS >= 1" && echo "PASS T10 PCCIF=linux with poll 0 refused" || { echo "FAIL T10: $(echo "$out" | grep RESULT)"; bad=1; }
grep -q insmod $REC && { echo "FAIL T10 loaded something"; bad=1; } || echo "PASS T10 nothing loaded"
out=$(STAGEB_TAINTED=/dev/null PCCIF=linux $W/sb/stageb.sh start 2>&1)
echo "$out" | grep -q "why=PCCIF=linux needs mdpccif.ko" && echo "PASS T10 PCCIF=linux without mdpccif.ko refused" || { echo "FAIL T10 ko: $(echo "$out" | grep RESULT)"; bad=1; }
rm -f /run/modem-consent
: > $REC
t "T3 stop powers off via mdldr" "RESULT stop=ok" $W/sb/stageb.sh stop
grep -q "mdldr.ko mode=off" $REC && echo "PASS T3 mode=off used" || { echo "FAIL T3"; bad=1; }
: > $REC
t "T4 check reports" "RESULT check=not_ready" $W/sb/stageb.sh check
grep -v "mode=check\|mdprecheck\|mdrails.ko$" $REC | grep -q insmod && { echo "FAIL T4 loaded more than the probes"; bad=1; } || echo "PASS T4 only read-only probes"
grep -q "setro" $REC && { echo "FAIL T4 setro"; bad=1; } || echo "PASS T4 no setro"
rm -rf $W
echo "RESULT stageb_test=$([ $bad = 0 ] && echo PASS || echo FAIL)"
exit $bad
