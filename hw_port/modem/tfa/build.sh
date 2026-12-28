#!/bin/bash
# Builds the TF-A with the modem EMI MPU regions, in Docker, without touching
# /src/boot or mainline_boot/out. Nothing here touches the phone.
#   1. takes the pristine copy of the project's TF-A tree (/src/agents/modem/tfa/base,
#      made once from /src/boot/tfa) and checks it is commit f4a1e29 with no local change
#   2. builds it unchanged with the build stamp of the image that is on the phone
#      and compares the result with mainline_boot/out/atfsign.img (must be identical:
#      then the build is reproducible and the patch is the only difference)
#   3. applies apply_patch.py to a second copy, builds, packs into this phone's
#      own tee1 container exactly as mainline_boot/bootchain_build.sh does
# Results in out/: tee1-mdmpu.img (the new image), tee1-ref-rebuild.img,
# modem-regions.patch, build.log (the evidence), MD5SUMS.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
P="$HERE/../../.."
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w:ro -v "$HERE/out":/o \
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
[ -d $T/base ] || { echo "no $T/base"; exit 1; }
echo "base: $(git -C $T/base log -1 --format="%H %ad %s" --date=short)"
echo "project tree /src/boot/tfa: $(git -C /src/boot/tfa log -1 --format="%H")"
echo "local changes in base (must be none):"; git -C $T/base status --short | grep -v "^?? build" || true
echo "phone image per mainline_boot/out/SOURCES.txt: $(grep tfa /cur/SOURCES.txt)"
rm -rf $T/ref $T/mod; cp -a $T/base $T/ref; cp -a $T/base $T/mod
. /src/boot/venv/bin/activate

# the build stamp inside the image that is on the phone
python3 - <<PY > $T/stamp.txt
import re
d=open("/cur/atfsign.img","rb").read()
m=re.search(rb"Built : [0-9:]+, [A-Za-z]+ +[0-9]+ [0-9]+",d)
print(m.group(0).decode()[8:] if m else "")
PY
STAMP="$(cat $T/stamp.txt)"
echo "build stamp of the current image: [$STAMP]"

build() { # dir
	make -C $1 PLAT=mt6768 DEBUG=1 CROSS_COMPILE=aarch64-linux-gnu- BUILD_MESSAGE_TIMESTAMP="\"$STAMP\"" bl31 -j"$(nproc)" > $1.log 2>&1 || { tail -30 $1.log; exit 1; }
	grep -i -E "warning|error" $1.log | head -5 || true
}
echo "=== 1. unchanged tree"
build $T/ref
bash $T/atftools/pack-atf /stock/tee1.img $T/ref/build/mt6768/debug/bl31.bin /o/tee1-ref-rebuild.img
echo "bl31.bin $(stat -c %s $T/ref/build/mt6768/debug/bl31.bin) bytes"
if cmp -s $T/ref/build/mt6768/debug/bl31.bin /src/boot/tfa/build/mt6768/debug/bl31.bin; then echo "bl31.bin IDENTICAL to the project build /src/boot/tfa/build/mt6768/debug/bl31.bin (the one packed into the image on the phone)"; else echo "bl31.bin DIFFERS from the project build"; fi
bash $T/atftools/pack-atf /stock/tee1.img $T/ref/build/mt6768/debug/bl31.bin /tmp/again.img > /dev/null 2>&1
python3 - <<PY
def runs(a,b):
    d=[i for i in range(min(len(a),len(b))) if a[i]!=b[i]]; out=[]
    for i in d:
        if out and i-out[-1][1]<=16: out[-1][1]=i
        else: out.append([i,i])
    return len(d), ", ".join("0x%x-0x%x"%(x,y) for x,y in out)
ref=open("/o/tee1-ref-rebuild.img","rb").read(); cur=open("/cur/atfsign.img","rb").read(); again=open("/tmp/again.img","rb").read()
bl=open("$T/ref/build/mt6768/debug/bl31.bin","rb").read()
print("where the BL31 code sits in the image: offset 0x%x, %d bytes; same bytes at the same offset in the image on the phone: %s"%(ref.find(bl[:4096]), len(bl), cur[ref.find(bl[:4096]):ref.find(bl[:4096])+len(bl)]==bl))
print("rebuild vs image on the phone: %d bytes differ, at %s"%runs(ref,cur))
print("same input packed twice:        %d bytes differ, at %s (the signature is made with a fresh random value each time)"%runs(ref,again))
PY
if cmp -s /o/tee1-ref-rebuild.img /cur/atfsign.img; then echo "REBUILD IDENTICAL to mainline_boot/out/atfsign.img";
else echo "REBUILD DIFFERS from mainline_boot/out/atfsign.img in $(cmp -l /o/tee1-ref-rebuild.img /cur/atfsign.img | wc -l) bytes (sizes $(stat -c %s /o/tee1-ref-rebuild.img) / $(stat -c %s /cur/atfsign.img))"; fi

echo "=== 2. patched tree"
python3 /w/apply_patch.py $T/mod
git -C $T/mod diff > /o/modem-regions.patch
echo "patch: $(git -C $T/mod diff --stat | tail -1)"
build $T/mod
bash $T/atftools/pack-atf /stock/tee1.img $T/mod/build/mt6768/debug/bl31.bin /o/tee1-mdmpu.img
echo "bl31.bin $(stat -c %s $T/mod/build/mt6768/debug/bl31.bin) bytes (limit: BL31_LIMIT - BL31_BASE = $((0x4f000 - 0x1000)))"
echo "=== 3. what changed in the binary"
for d in ref mod; do echo "$d: text+data+bss $(aarch64-linux-gnu-size $T/$d/build/mt6768/debug/bl31/bl31.elf | tail -1 | tr -s " \t" " ")"; done
echo "new function and its only caller:"
aarch64-linux-gnu-nm $T/mod/build/mt6768/debug/bl31/bl31.elf | grep -i "mt6768_emi_mpu_init\|emi_mpu_fixed" || true
aarch64-linux-gnu-objdump -d $T/mod/build/mt6768/debug/bl31/bl31.elf | grep -E "\\s(b|bl)\\s+[0-9a-f]+ <mt6768_emi_mpu_init>" | head -6
echo "functions whose code differs between ref and mod (by size in the symbol table):"
for d in ref mod; do aarch64-linux-gnu-nm -S --size-sort $T/$d/build/mt6768/debug/bl31/bl31.elf | awk "{print \$4, \$2}" | sort > $T/$d.syms; done
diff $T/ref.syms $T/mod.syms | grep "^[<>]" | head -20 || true
echo "=== 4. container"
python3 - <<PY
import sys
a=open("/o/tee1-mdmpu.img","rb").read(); b=open("/cur/atfsign.img","rb").read(); s=open("/stock/tee1.img","rb").read()
print("sizes: new %d, current %d, stock partition image %d"%(len(a),len(b),len(s)))
print("first 0x200 bytes (container header) equal to current image:", a[:0x200]==b[:0x200])
PY
echo "=== result"
( cd /o && md5sum tee1-mdmpu.img tee1-ref-rebuild.img | tee MD5SUMS; md5sum /cur/atfsign.img /stock/tee1.img /stock/tee2.img )
echo "files in /src/boot newer than this build (must be none):"; find /src/boot -newer $T/stamp.txt -type f 2>/dev/null | head -5
echo "(end of list)"
} > $L 2>&1
'
