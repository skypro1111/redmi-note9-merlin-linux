#!/bin/bash
# Variant of build.sh (run 8 finding): the EMI MPU patch of build.sh PLUS one
# device-access change, the modem's (domain 1) right on INFRA_AO_AES_TOP_0
# (0x10016000) from FORBID to NO_SEC, which is what the stock ATF table has
# (stock tee1.img, devapc table at file offset 0x1d958, row 22 = 03 00 03 03 03 03).
# Every other row of the 151 is left as it is in our TF-A.
# Does not touch out/tee1-mdmpu.img or anything build.sh made; writes only
# out/mdaes/. Nothing here touches the phone.
#   out/mdaes/tee1-mdmpu-mdaes.img   the image
#   out/mdaes/mdaes.patch            git diff against the pristine tree (both changes)
#   out/mdaes/build.log, MD5SUMS
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
P="$HERE/../../.."
mkdir -p "$HERE/out/mdaes"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w:ro -v "$HERE/out/mdaes":/o \
	-v "$P/device_backups/redmi/mainline_prep_20261211/partitions":/stock:ro \
	-v "$P/mainline_boot/out":/cur:ro \
	-e PYTHONDONTWRITEBYTECODE=1 mt6768-boot-build bash -c '
set -e
git config --global --add safe.directory "*"
T=/src/agents/modem/tfa
L=/o/build.log
trap "cat $L" EXIT
{
echo "=== source"
[ -d $T/base ] || { echo "no $T/base (run build.sh once first)"; exit 1; }
echo "base: $(git -C $T/base log -1 --format="%H %ad %s" --date=short)"
echo "local changes in base (must be none):"; git -C $T/base status --short | grep -v "^?? build" || true
. /src/boot/venv/bin/activate
python3 - <<PY > $T/stamp.txt
import re
d=open("/cur/atfsign.img","rb").read()
m=re.search(rb"Built : [0-9:]+, [A-Za-z]+ +[0-9]+ [0-9]+",d)
print(m.group(0).decode()[8:] if m else "")
PY
STAMP="$(cat $T/stamp.txt)"
build() { make -C $1 PLAT=mt6768 DEBUG=1 CROSS_COMPILE=aarch64-linux-gnu- BUILD_MESSAGE_TIMESTAMP="\"$STAMP\"" bl31 -j"$(nproc)" > $1.log 2>&1 || { tail -30 $1.log; exit 1; }; grep -i -E "warning|error" $1.log | head -5 || true; }
B=plat/mediatek/mt6768/drivers/devapc/devapc.h
OLD="DAPC_INFRA_ATTR(\"INFRA_AO_AES_TOP_0\",                FORBID,    FORBID,    FORBID,    FORBID,    FORBID,    FORBID),"
NEW="DAPC_INFRA_ATTR(\"INFRA_AO_AES_TOP_0\",                FORBID,    NO_SEC,    FORBID,    FORBID,    FORBID,    FORBID), /* MD: NO_SEC as stock ATF */"

echo "=== 1. EMI MPU patch only (same as build.sh step 2), the comparison base"
rm -rf $T/m1 $T/m2; cp -a $T/base $T/m1
python3 /w/apply_patch.py $T/m1
build $T/m1
echo "=== 2. EMI MPU patch + modem AES_TOP_0 access"
cp -a $T/base $T/m2
python3 /w/apply_patch.py $T/m2
[ "$(grep -cF "$OLD" $T/m2/$B)" = 1 ] || { echo "anchor row not found exactly once"; exit 1; }
python3 -c "
import sys
p=sys.argv[1]; s=open(p).read(); s=s.replace(sys.argv[2],sys.argv[3],1); open(p,\"w\").write(s)" $T/m2/$B "$OLD" "$NEW"
git -C $T/m2 diff > /o/mdaes.patch
echo "patch: $(git -C $T/m2 diff --stat | tail -1)"
git -C $T/m2 diff -- $B
build $T/m2
bash $T/atftools/pack-atf /stock/tee1.img $T/m2/build/mt6768/debug/bl31.bin /o/tee1-mdmpu-mdaes.img
echo "=== 3. host test: bl31.bin of step 2 vs step 1 must differ in exactly one byte, 3 -> 0, inside the devapc table"
python3 - <<PY
a=open("$T/m1/build/mt6768/debug/bl31.bin","rb").read(); b=open("$T/m2/build/mt6768/debug/bl31.bin","rb").read()
d=[i for i in range(min(len(a),len(b))) if a[i]!=b[i]]
print("sizes", len(a), len(b), "differing bytes", len(d), ["0x%x: %02x -> %02x"%(i,a[i],b[i]) for i in d[:8]])
ok = len(a)==len(b) and len(d)==1 and a[d[0]]==3 and b[d[0]]==0
if ok:
    # the row in the new table: 6 bytes starting one before the changed byte (column d1)
    r=b[d[0]-1:d[0]+5]; print("row in the new binary:", r.hex(), "(want 030003030303)")
    ok = r.hex()=="030003030303"
    s=open("/stock/tee1.img","rb").read(); print("stock ATF row 22:", s[0x1d958+22*6:0x1d958+22*6+6].hex())
print("RESULT mdaes_bin_test=%s"%("PASS" if ok else "FAIL"))
PY
echo "=== result"
( cd /o && md5sum tee1-mdmpu-mdaes.img | tee MD5SUMS; md5sum /cur/atfsign.img )
echo "files in /src/boot newer than this build (must be none):"; find /src/boot -newer $T/stamp.txt -type f 2>/dev/null | head -5
echo "(end of list)"
} > $L 2>&1
'
