#!/bin/bash
# Offline tests of x1.sh in Docker (dash, mawk): the verdict for hand-made
# result files, and the live path with stand-ins for systemctl, iw, dmesg, id,
# connsys-up and the pre-check kit. The "closed" files are a prediction of what
# a closed MPU would look like; no such run exists.
# Output: tests/out/test.log. Run: tests/run_tests.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v "$HERE/..":/w:ro -v "$HERE/out":/o mt6768-radio-build bash -c '
T=$(mktemp -d); cd $T; fail=0
Z26="mdprecheck: MPU r=26 st=ok sa=0x00000000 ea=0x00000000 apc0=0x00000000 apc1=0x00000000 start=0x040000000 end=0x04000ffff lock=0 dom=0-0-0-0-0-0-0-0-0-0-0-0-0-0-0-0"
Z29="mdprecheck: MPU r=29 st=ok sa=0x00000000 ea=0x00000000 apc0=0x00000000 apc1=0x00000000 start=0x040000000 end=0x04000ffff lock=0 dom=0-0-0-0-0-0-0-0-0-0-0-0-0-0-0-0"
S26="mdprecheck: MPU r=26 st=ok sa=0x00007e00 ea=0x00007e3f apc0=0x00b6da28 apc1=0x00b6db6d start=0x0be000000 end=0x0be3fffff lock=0 dom=0-5-0-5-5-5-5-5-5-5-5-5-5-5-5-5"
S29="mdprecheck: MPU r=29 st=ok sa=0x00007f00 ea=0x00007f40 apc0=0x00b6da28 apc1=0x00b6db6d start=0x0bf000000 end=0x0bf40ffff lock=0 dom=0-5-0-5-5-5-5-5-5-5-5-5-5-5-5-5"
LA26="SHIM|wifiport: EMI MPU region 26: left alone (emimpu=0)"
LA29="SHIM|wifiport: EMI MPU region 29: left alone (emimpu=0)"
OP26="SHIM|wifiport: EMI MPU region 26: 0x00000000be000000 + 0x400000 open for AP and CONN"
V0="mdprecheck: REG blk=cen_emi name=EMI_MPUS addr=0x102191f0 val=0x00000000"
# domain 2, region 31, master id 0x0123: (2<<21)|(31<<16)|0x123
V2="mdprecheck: REG blk=cen_emi name=EMI_MPUS addr=0x102191f0 val=0x005f0123"
V1="mdprecheck: REG blk=cen_emi name=EMI_MPUS addr=0x102191f0 val=0x003f0123"
VT="mdprecheck: REG blk=cen_emi name=EMI_MPUT addr=0x102191f8 val=0xbe000000"
mk() { name=$1; shift; printf "%s\n" "# x1 result file" "$@" > /o/fix_$name.txt; }
chk() {	# name rc verdict-word
	dash /w/x1.sh --parse /o/fix_$1.txt > /o/fix_$1.verdict.txt; rc=$?
	v=$(grep "^X1 VERDICT:" /o/fix_$1.verdict.txt)
	if [ $rc = $2 ] && [ "${v#X1 VERDICT: $3 (}" != "$v" ] && [ $(grep -c "^X1 VERDICT:" /o/fix_$1.verdict.txt) = 1 ]; then echo "PASS  $1: $v"
	else echo "FAIL  $1: rc=$rc [$v]"; fail=1; fi
}
UP="CONNSYS state=active"; DN="CONNSYS state=failed"
WY="WLAN present=yes operstate=up"; WN="WLAN present=no operstate=none"
mk open "ARMED way=1 cmdline=yes param=N" "$UP" "$LA26" "$LA29" "$WY" "LINK connected=yes" "SCAN bss=7" "$Z26" "$Z29" "$V0" "$VT"
chk open 0 OPEN
mk open_novio "ARMED way=1 cmdline=yes param=N" "$UP" "$LA26" "$LA29" "$WY" "LINK connected=no" "SCAN bss=3" "$Z26" "$Z29"
chk open_novio 0 OPEN
mk open_way2 "ARMED way=2 cmdline=no param=N" "$UP" "$LA26" "$LA29" "$WY" "LINK connected=yes" "SCAN bss=0" "$Z26" "$Z29" "$V0"
chk open_way2 0 OPEN
mk closed "ARMED way=1 cmdline=yes param=N" "$DN" "$LA26" "$WN" "LINK connected=no" "SCAN bss=0" "$Z26" "$Z29" "$V2" "$VT"
chk closed 3 CLOSED
mk closed_early "ARMED way=1 cmdline=yes param=N" "$DN" "$WN" "LINK connected=no" "SCAN bss=0" "$Z26" "$Z29" "$V2" "$VT"
chk closed_early 3 CLOSED
mk closed_novio "ARMED way=1 cmdline=yes param=N" "$DN" "$LA26" "$WN" "LINK connected=no" "SCAN bss=0" "$Z26" "$Z29"
chk closed_novio 3 CLOSED-UNCONFIRMED
mk dead_noviolation "ARMED way=1 cmdline=yes param=N" "$DN" "$LA26" "$WN" "LINK connected=no" "SCAN bss=0" "$Z26" "$Z29" "$V0"
chk dead_noviolation 4 UNCLEAR
mk dead_otherdomain "ARMED way=1 cmdline=yes param=N" "$DN" "$LA26" "$WN" "LINK connected=no" "SCAN bss=0" "$Z26" "$Z29" "$V1" "$VT"
chk dead_otherdomain 4 UNCLEAR
mk up_violation "ARMED way=1 cmdline=yes param=N" "$UP" "$LA26" "$LA29" "$WY" "LINK connected=yes" "SCAN bss=5" "$Z26" "$Z29" "$V2" "$VT"
chk up_violation 4 UNCLEAR
mk up_blind "ARMED way=1 cmdline=yes param=N" "$UP" "$LA26" "$LA29" "$WY" "LINK connected=no" "SCAN bss=0" "$Z26" "$Z29" "$V0"
chk up_blind 4 UNCLEAR
mk not_armed "ARMED way=1 cmdline=no param=Y" "$UP" "$OP26" "$WY" "LINK connected=yes" "SCAN bss=7" "$S26" "$S29" "$V0"
chk not_armed 2 INVALID
mk option_ignored "ARMED way=1 cmdline=yes param=Y" "$UP" "$OP26" "$WY" "LINK connected=yes" "SCAN bss=7" "$S26" "$S29"
chk option_ignored 2 INVALID
mk not_loaded "ARMED way=1 cmdline=yes param=missing" "CONNSYS state=inactive" "$WN" "LINK connected=no" "SCAN bss=0" "$Z26" "$Z29"
chk not_loaded 2 INVALID
mk regions_set "ARMED way=1 cmdline=yes param=N" "$UP" "$LA26" "$LA29" "$WY" "LINK connected=yes" "SCAN bss=7" "$S26" "$Z29"
chk regions_set 2 INVALID
mk no_readback "ARMED way=1 cmdline=yes param=N" "$UP" "$LA26" "$LA29" "$WY" "LINK connected=yes" "SCAN bss=7"
chk no_readback 2 INVALID
: > /o/fix_empty.txt; chk empty 2 INVALID

echo "=== live path with stand-ins"
mkdir -p bin kit sys/module sys/class/net run
cat > kit/precheck.sh <<X
#!/bin/sh
out=; while [ \$# -gt 0 ]; do [ "\$1" = --out ] && out=\$2; [ "\$1" = --with-emi-vio ] && emi=1; shift; done
{ echo "$Z26"; echo "mdprecheck: MPU r=8 st=ok sa=0x00003ff0 ea=0x00003ffb apc0=0x00b6db6d"; echo "$Z29"; [ -n "\$emi" ] && echo "$V0"; } > \$out
X
: > kit/mdprecheck.ko
printf "#!/bin/sh\necho 0\n" > bin/id
printf "#!/bin/sh\nexit 0\n" > bin/sleep
printf "#!/bin/sh\n[ \"\$1\" = is-active ] && echo \${FAKE_CONNSYS:-active}\n" > bin/systemctl
cat > bin/iw <<X
#!/bin/sh
case "\$*" in *link*) echo "Connected to (address not shown)";; *scan*) printf "BSS a\n\tSSID: x\nBSS b\n";; esac
X
cat > bin/dmesg <<X
#!/bin/sh
echo "[   10.1] wifiport: EMI MPU region 26: left alone (emimpu=0)"
echo "[   10.2] something unrelated"
echo "[   11.1] wifiport: EMI MPU region 29: left alone (emimpu=0)"
X
chmod +x bin/* kit/precheck.sh
echo "console=tty0 root=PARTLABEL=userdata wifiport_shim.emimpu=0 rw" > cmdline
mkdir -p sys/module/wifiport_shim/parameters sys/class/net/wlan0
echo N > sys/module/wifiport_shim/parameters/emimpu; echo up > sys/class/net/wlan0/operstate
export X1_CMDLINE_FILE=$T/cmdline X1_SYSFS=$T/sys X1_RUNDIR=$T/run
PATH=$T/bin:$PATH dash /w/x1.sh --dir $T/kit --with-emi-vio --out /o/live_open.txt > /o/live_open.stdout 2>&1; rc=$?
if [ $rc = 0 ] && grep -q "^X1 VERDICT: OPEN (" /o/live_open.stdout && grep -q "^ARMED way=1 cmdline=yes param=N" /o/live_open.txt && ! grep -q "unrelated\|r=8\|SSID" /o/live_open.txt; then echo "PASS  live way 1: OPEN"; else echo "FAIL  live way 1 rc=$rc"; fail=1; fi
# way 2 refused when the shim is already loaded
PATH=$T/bin:$PATH dash /w/x1.sh --start --dir $T/kit --out /o/live_w2busy.txt > /o/live_w2busy.stdout 2>&1; rc=$?
[ $rc = 1 ] && grep -q "already loaded" /o/live_w2busy.stdout && [ ! -e $T/run/modprobe.d/x1-emimpu.conf ] && echo "PASS  live way 2 refused: shim already loaded, nothing written" || { echo "FAIL live way 2 busy rc=$rc"; fail=1; }
# way 2: shim not loaded yet; the stand-in connsys-up fails (predicted closed case)
rm -rf sys/module/wifiport_shim sys/class/net/wlan0
cat > bin/connsys-up <<X
#!/bin/sh
grep -q "options wifiport_shim emimpu=0" $T/run/modprobe.d/x1-emimpu.conf || exit 9
mkdir -p $T/sys/module/wifiport_shim/parameters; echo N > $T/sys/module/wifiport_shim/parameters/emimpu
echo "wlan0 did not appear" >&2; exit 1
X
chmod +x bin/connsys-up
echo "console=tty0 systemd.mask=connsys.service" > cmdline
X1_CONNSYS_UP=$T/bin/connsys-up PATH=$T/bin:$PATH dash /w/x1.sh --start --dir $T/kit --out /o/live_w2.txt > /o/live_w2.stdout 2>&1; rc=$?
if [ $rc = 3 ] && grep -q "^X1 VERDICT: CLOSED-UNCONFIRMED (" /o/live_w2.stdout && grep -q "^ARMED way=2 cmdline=no param=N" /o/live_w2.txt && grep -q "^CONNSYS state=failed(rc=1)" /o/live_w2.txt; then echo "PASS  live way 2: start through /run/modprobe.d, failed start reported"; else echo "FAIL  live way 2 rc=$rc"; fail=1; fi
[ $fail = 0 ] && echo "X1 TESTS: ALL PASS" || echo "X1 TESTS: FAILURES"
exit $fail
' > "$HERE/out/test.log" 2>&1 || { cat "$HERE/out/test.log"; exit 1; }
cat "$HERE/out/test.log"
