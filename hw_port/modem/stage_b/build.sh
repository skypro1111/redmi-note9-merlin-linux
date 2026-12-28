#!/bin/bash
# Builds and tests everything of stage B/C that runs on the phone, in Docker,
# against the finished server kernel build (external module build only, in
# /src/agents/modem/stageb-build). Nothing in /src/linux or /src/out changes.
#   out/mdldr.ko (signed), out/mdctl, out/mdfsd (static aarch64)
#   out/build.log: compiler output, undefined symbols, the write accessors of
#   mdldr.c, the host tests (pwr_test, ldr_test against the md1img backup if
#   it is present, mdfsd --selftest, nvcopy_test with synthetic images)
# Run:  ./build.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
P="$(cd "$HERE/../../.." && pwd)"
IMG="$P/device_backups/redmi/mainline_prep_20261211/partitions/md1img.img"
mkdir -p "$HERE/out"
IMGMOUNT=()
[ -f "$IMG" ] && IMGMOUNT=(-v "$IMG":/img/md1img.img:ro)
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w:ro -v "$HERE/out":/o \
	-v "$HERE/../ccci/src/compat":/compat:ro -v "$HERE/../tfa/pccif2":/pc2:ro "${IMGMOUNT[@]}" \
	mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv
BD=/src/agents/modem/stageb-build
L=/o/build.log
rm -rf $BD && mkdir -p $BD
touch $BD/.stamp
sleep 1
cp /w/mdldr.c /w/mdrails.c /w/mdsmem.c /w/mdspm.c /w/mdpccif.c /w/mdsimwatch.c /w/mdcldma.c /w/mdldr_plan.h /w/Kbuild /compat/md1_pwr_seq.h $BD/
# the AMMS reply builder shared with TF-A pccif2 (host-tested there); only the include differs
sed "s|#include <stdint.h>|#include <linux/types.h>|" /pc2/amms_proto.h > $BD/amms_proto.h
{
echo "=== stage B build, kernel $(cat $KO/include/config/kernel.release)"
( cd $BD && sha256sum mdldr.c mdrails.c mdsmem.c mdspm.c mdpccif.c mdsimwatch.c mdcldma.c amms_proto.h mdldr_plan.h md1_pwr_seq.h Kbuild ) ; sha256sum /w/mdctl.c /w/mdfsd.c /w/mdrpcd.c /w/stageb.sh /w/nvcopy.sh /w/mdccci.dtso | sed "s|/w/||"
echo "=== make mdldr.ko (W=1, no KBUILD_MODPOST_WARN)"
make -s -C /src/linux O=$KO ARCH=arm64 M=$BD W=1 modules 2>&1 | grep -v "^make\[" || true
ls -la $BD/mdldr.ko
echo "vermagic: $(modinfo -F vermagic $BD/mdldr.ko)"
ls -la $BD/mdrails.ko $BD/mdsmem.ko $BD/mdspm.ko $BD/mdpccif.ko $BD/mdsimwatch.ko $BD/mdcldma.ko
echo "=== writes in mdsmem.c (must print nothing)"
gcc -fpreprocessed -dD -E -P $BD/mdsmem.c 2>/dev/null | grep -n -E "writel|iowrite|memcpy_toio|memset_io|regmap_write" || true
echo "=== register writes in mdrails.c (expect: only under apply/force_rf and in the rmmod undo)"
grep -n -E "regmap_write|regmap_update_bits|writel" $BD/mdrails.c || true
echo "=== register writes in mdspm.c (expect: do_mdsrc, do_mask, and the rmmod restore; all SPM 0x10006000)"
gcc -fpreprocessed -dD -E -P $BD/mdspm.c 2>/dev/null | grep -n -E "writel|iowrite|memcpy_toio|memset_io|regmap_write|regmap_update" || true
echo "=== undefined symbols of mdldr.ko"
nm -u $BD/mdldr.ko | awk "{print \$2}" | tr "\n" " "; echo
echo "=== register writes in mdldr.c (expect: k_wr, the remap writes, nothing else)"
grep -n -E "writel|iowrite|regmap_write|memset_io|memcpy_toio" $BD/mdldr.c | grep -v "^[0-9]*: \*" || true
echo "=== words that must not be in mdldr (comments stripped; must print nothing)"
for f in mdldr.c mdldr_plan.h md1_pwr_seq.h; do
	gcc -fpreprocessed -dD -E -P $BD/$f 2>/dev/null | grep -n -E "smccc|0x200[0-9a-fA-F]{5}\\b|regulator|clk_[a-z]|request_firmware|0x1020[0-9a-f]{4}|O_RDWR|O_WRONLY|kernel_write|vfs_write|0xf80[^)]*writel|M1_ON, 0, \"N[0-9]" | sed "s|^|$f:|" | grep -v "M1_ON, 0, \"N2\"\|M1_ON_2ND" || true
done
echo "=== (end of list)"
echo "=== user tools (static, aarch64)"
gcc -O2 -Wall -Wextra -static -o /o/mdctl /w/mdctl.c 2>&1
gcc -O2 -Wall -Wextra -static -o /o/mdfsd /w/mdfsd.c 2>&1
gcc -O2 -Wall -Wextra -static -o /o/mdrpcd /w/mdrpcd.c 2>&1
gcc -O2 -Wall -Wextra -static -o /o/mdsphpcm /w/mdsphpcm.c 2>&1
for b in mdctl mdfsd mdrpcd mdsphpcm; do echo "$b: $(readelf -h /o/$b | sed -n "s/ *Machine: *//p"), $(readelf -l /o/$b | grep -q INTERP && echo dynamic || echo static)"; done
echo "=== host test: power sequence model (tests/pwr_test.c)"
gcc -Wall -Wextra -I /compat -o $BD/pwr_test /w/tests/pwr_test.c && $BD/pwr_test | grep -v "^    "
echo "=== host test: loader plan (tests/ldr_test.c)"
gcc -O2 -Wall -Wextra -o $BD/ldr_test /w/tests/ldr_test.c
if [ -f /img/md1img.img ]; then
	echo "md1img backup md5 $(md5sum /img/md1img.img | cut -c1-32) (want 20bc36b246a1bd2321574efd82c4828f)"
	$BD/ldr_test /img/md1img.img --neg | grep -v "^PART "
else
	echo "SKIPPED: md1img backup not present"
fi
echo "=== host test: mdfsd --selftest"
gcc -O2 -Wall -o $BD/mdfsd_host /w/mdfsd.c && $BD/mdfsd_host --selftest | grep -E "SELFTEST|RESULT"
echo "=== host test: mdrpcd --selftest"
gcc -O2 -Wall -o $BD/mdrpcd_host /w/mdrpcd.c && $BD/mdrpcd_host --selftest | grep -E "SELFTEST|RESULT"
echo "=== host test: nvcopy.sh with synthetic images (tests/nvcopy_test.sh)"
command -v mke2fs >/dev/null || { apt-get -qq update >/dev/null 2>&1; apt-get -qq install -y e2fsprogs >/dev/null 2>&1; } || true
if command -v mke2fs >/dev/null; then bash /w/tests/nvcopy_test.sh 2>&1 | tail -6; else echo "SKIPPED: e2fsprogs not available in the build image"; fi
echo "=== offline test of the stageb.sh gates (tests/stageb_test.sh)"
bash /w/tests/stageb_test.sh 2>&1 | tail -12
echo "=== offline test of mobile_data.py against a fake modem (tests/mobile_data_test.py)"
if command -v python3 >/dev/null; then python3 /w/tests/mobile_data_test.py 2>&1 | grep -E "^FAIL|RESULT"; python3 /w/tests/mobile_mux_test.py 2>&1 | grep -E "^FAIL|RESULT"; python3 /w/tests/netprobe_test.py 2>&1 | grep -E "^FAIL|RESULT"; python3 /w/tests/mdspeech_test.py 2>&1 | grep -E "^FAIL|RESULT"; else echo "SKIPPED: no python3 in the build image"; fi
echo "=== writes in mdsimwatch.c and mdcldma.c (must print nothing)"
grep -n -E "writel|iowrite|regmap_write|regmap_update_bits|memcpy_toio|memset_io" $BD/mdsimwatch.c $BD/mdcldma.c || true
echo "=== register writes in mdpccif.c (expect: AP_CCIF1 ACK, CHDATA, TCHNUM only)"
grep -n -E "writel|iowrite|regmap_write" $BD/mdpccif.c || true
echo "=== files in the kernel source or build tree newer than the start of this build (must be none)"
find /src/linux $KO -newer $BD/.stamp -type f 2>/dev/null | head -20
echo "=== (end of list)"
cp $BD/mdldr.ko /o/mdldr.unsigned.ko
cp $BD/mdldr.ko /o/mdldr.ko
$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 /o/mdldr.ko
cp $BD/mdrails.ko /o/mdrails.ko
cp $BD/mdsmem.ko /o/mdsmem.ko
cp $BD/mdspm.ko /o/mdspm.ko
cp $BD/mdpccif.ko /o/mdpccif.ko
cp $BD/mdsimwatch.ko /o/mdsimwatch.ko
cp $BD/mdcldma.ko /o/mdcldma.ko
$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 /o/mdcldma.ko
$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 /o/mdsimwatch.ko
$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 /o/mdpccif.ko
$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 /o/mdspm.ko
$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 /o/mdsmem.ko
$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 /o/mdrails.ko
echo "=== signed; sha256 of the results"
( cd /o && sha256sum mdldr.ko mdldr.unsigned.ko mdrails.ko mdsmem.ko mdspm.ko mdpccif.ko mdsimwatch.ko mdcldma.ko mdctl mdfsd mdrpcd )
} > $L 2>&1
'
# the directory to copy to the phone as /root/modem/stage_b
D="$HERE/out/deploy"
rm -rf "$D" && mkdir -p "$D/ko"
cp "$HERE/out/mdldr.ko" "$HERE/out/mdctl" "$HERE/out/mdfsd" "$HERE/out/mdrpcd" "$HERE/out/mdsphpcm" "$HERE/out/mdrails.ko" "$HERE/out/mdsmem.ko" "$HERE/out/mdspm.ko" "$HERE/out/mdpccif.ko" "$HERE/out/mdsimwatch.ko" "$HERE/out/mdcldma.ko" "$HERE/stageb.sh" "$HERE/at_test.sh" "$HERE/sim_test.py" "$HERE/at.py" "$HERE/mobile_data.py" "$HERE/mobile_mux.py" "$HERE/netprobe.py" "$HERE/mdspeech.py" "$HERE/mobile-data.sh" "$HERE/datacheck.sh" "$HERE/nvcopy.sh" "$HERE/ccci_extract.py" "$D/"
cp "$HERE/../../gps_fm/scripts/vendor_extract.py" "$D/"
mkdir -p "$D/mm" && cp "$HERE/mm/77-mm-mtk-ccci-merlin.rules" "$D/mm/"
cp "$HERE/../precheck/out/mdprecheck.ko" "$D/"
cp "$HERE/../ccci/out/ko/"*.ko "$D/ko/"
chmod +x "$D/at_test.sh" "$D/sim_test.py" "$D/mobile_data.py" "$D/mobile_mux.py" "$D/mobile-data.sh" "$D/datacheck.sh" "$D/stageb.sh" "$D/nvcopy.sh" "$D/ccci_extract.py" "$D/mdctl" "$D/mdfsd" "$D/mdrpcd"
( cd "$D" && find . -type f | LC_ALL=C sort | xargs shasum -a 256 ) > "$HERE/out/deploy.sha256"
# run 2: an SMC the TF-A does not handle hangs EL3 (error print on a clock-gated UART0)
# run 12: the one exception is ccci_compat_stubs, which imports __arm_smccc_smc
# for the TF-A probe (SIP call count, safe on every image) and, only when that
# probe answers 0x500a (the pccif TF-A build), the 0x505 calls
echo "=== SMC/HVC instructions and smccc imports in the CCCI modules (all 0, except ccci_compat_stubs: smccc_imports=1 = __arm_smccc_smc)" >> "$HERE/out/build.log"
docker run --rm --platform linux/arm64 -v "$D/ko":/k:ro mt6768-radio-build bash -c 'bad=0; for f in /k/*.ko; do b=$(basename $f .ko); s=$(objdump -d $f | grep -cE "\ssmc\s|\shvc\s"); i=$(nm -u $f | grep -c arm_smccc); w=0; [ $b = ccci_compat_stubs ] && w=1; echo "$b.ko smc/hvc=$s smccc_imports=$i ($(nm -u $f | grep arm_smccc | awk "{print \$2}" | tr "\n" " "))"; [ $s = 0 ] && [ $i = $w ] || bad=1; [ $b = ccci_compat_stubs ] && { nm -u $f | grep arm_smccc | grep -qvx " *U __arm_smccc_smc" && bad=1; }; done; echo "RESULT smc_check=$([ $bad = 0 ] && echo PASS || echo FAIL)"' >> "$HERE/out/build.log"
echo "=== deploy directory out/deploy (sha256 list: out/deploy.sha256)" >> "$HERE/out/build.log"
cat "$HERE/out/deploy.sha256" >> "$HERE/out/build.log"
cat "$HERE/out/build.log"
