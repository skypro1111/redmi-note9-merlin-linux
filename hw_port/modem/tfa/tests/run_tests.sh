#!/bin/bash
# Host test of the EMI MPU driver: the unchanged file and the patched file, each
# compiled against the register model in mpu_test.c. Run after ../build.sh
# (it needs the two trees in the volume). No phone, no hardware.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src:ro -v "$HERE":/t:ro -v "$HERE/out":/o mt6768-radio-build bash -c '
set -e
T=/src/agents/modem/tfa; D=plat/mediatek/mt6768/drivers/emi_mpu
cd /tmp
for v in base mod; do
	[ -f $T/$v/$D/emi_mpu.c ] || { echo "no $T/$v: run build.sh first"; exit 1; }
	gcc -O1 -Wall -Wno-unused-but-set-variable $([ $v = mod ] && echo -DPATCHED) -I/t/stubs -I$T/$v/$D -o mpu_$v /t/mpu_test.c
	./mpu_$v > /o/$v.txt || true
done
echo "source under test: base $(md5sum < $T/base/$D/emi_mpu.c | cut -c1-12), patched $(md5sum < $T/mod/$D/emi_mpu.c | cut -c1-12)"
echo "--- unchanged driver"; grep -E "^(PASS|FAIL|TFA)" /o/base.txt
echo "--- patched driver"; grep -E "^(PASS|FAIL|TFA|WRITE|STATE)" /o/mod.txt
f=0
grep -q "ALL PASS" /o/base.txt || f=1; grep -q "ALL PASS" /o/mod.txt || f=1
grep "^POOL" /o/base.txt > /tmp/pb; grep "^POOL" /o/mod.txt > /tmp/pm
if cmp -s /tmp/pb /tmp/pm; then echo "PASS wifi-pool-at-every-address: $(wc -l < /tmp/pb) addresses, the patched driver answers as the unchanged one ($(grep -c "r26=0 r29=0" /tmp/pb) accepted, the others refused by both: $(grep -v "r26=0 r29=0" /tmp/pb | cut -d" " -f2 | tr "\n" " "))";
else echo "FAIL wifi-pool-at-every-address"; diff /tmp/pb /tmp/pm | head; f=1; fi
grep "^STATE after-wifi r=2[69]" /o/base.txt > /tmp/sb; grep "^STATE after-wifi r=2[69]" /o/mod.txt > /tmp/sm
if cmp -s /tmp/sb /tmp/sm && [ -s /tmp/sb ]; then echo "PASS wifi-regions-identical-to-unchanged-driver"; else echo "FAIL wifi-regions-identical-to-unchanged-driver"; f=1; fi
[ $f = 0 ] && echo "TFA HOST TESTS: ALL PASS" || { echo "TFA HOST TESTS: FAILED"; exit 1; }
' 2>&1 | tee "$HERE/out/run.log"
