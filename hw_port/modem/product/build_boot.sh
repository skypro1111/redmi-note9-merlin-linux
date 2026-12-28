#!/bin/bash
# Builds the permanent boot image with the modem device tree:
#   out/boot-hw-perm-modem.img = the kernel, ramdisk, cmdline and header of the boot image in
#   use (mainline_boot/out/srv/boot-hw-perm.img, unpacked, read only) + its device tree with the
#   two overlays the modem runs used: ../stage_a/mdresv.dtso (two no-map blocks, 192 MiB) and
#   ../stage_b/mdccci.dtso (CCCI nodes). Nothing else changes.
# Checks, written to out/boot.log (exit 1 if one fails):
#   - the unpacked kernel/ramdisk/dtb equal mainline_boot/out/srv/Image.gz, out/initramfs.cpio.gz,
#     out/...-hw-perm.dtb (so the base is what bootimg_build.sh srv hw makes)
#   - the new tree only ADDS lines to the base (sorted source diff has no "<" line)
#   - the new tree equals mainline_boot/out/...-hw-perm-modem.dtb (the tree RAM-booted in runs
#     1-19), reported, not required
#   - no node in the additions is bound by an in-tree driver of the running kernel source
#   - the two blocks overlap no fixed reservation of the base tree and no non-RAM range of the
#     phone's live memory map (../precheck/test_runs)
#   - the new image unpacks to the same kernel, ramdisk, cmdline and offsets as the old one,
#     and to the new tree
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
MB="$HERE/../../../mainline_boot/out"
M="$HERE/.."
mkdir -p "$HERE/out"
T="$HERE/out/work"; rm -rf "$T"; mkdir -p "$T"
L="$HERE/out/boot.log"; : > "$L"
# 1. unpack the boot image in use, and build the tree (mkbootimg is not in the radio image)
docker run --rm --platform linux/arm64 -v "$MB":/mb:ro -v "$T":/t debian:trixie-slim bash -c '
set -e; apt-get -qq update >/dev/null; apt-get -qq install -y mkbootimg >/dev/null 2>&1
unpack_bootimg --boot_img /mb/srv/boot-hw-perm.img --out /t/old --format mkbootimg > /t/old.args' >> "$L" 2>&1
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src:ro -v "$MB":/mb:ro -v "$M":/m:ro -v "$T":/t \
	mt6768-radio-build bash -c '
set -e
B=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-perm
bad=0
echo "=== boot-hw-perm.img $(md5sum /mb/srv/boot-hw-perm.img | cut -c1-32), unpacked:"
for p in "kernel srv/Image.gz" "ramdisk initramfs.cpio.gz" "dtb $B.dtb"; do
	set -- $p
	a=$(md5sum /t/old/$1 | cut -c1-32); b=$(md5sum /mb/$2 | cut -c1-32)
	[ "$a" = "$b" ] && echo "  $1 $a = out/$2 ok" || { echo "  $1 $a != out/$2 $b FAIL"; bad=1; }
done
dtc -@ -q -I dts -O dtb -o /t/mdresv.dtbo /m/stage_a/mdresv.dtso
cpp -nostdinc -undef -x assembler-with-cpp -I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes \
	/m/stage_b/mdccci.dtso > /t/mdccci.pp.dtso
dtc -@ -q -I dts -O dtb -o /t/mdccci.dtbo /t/mdccci.pp.dtso
fdtoverlay -i /t/old/dtb -o /t/resv.dtb /t/mdresv.dtbo
fdtoverlay -i /t/resv.dtb -o /t/$B-modem.dtb /t/mdccci.dtbo
echo "=== new tree $B-modem.dtb $(md5sum /t/$B-modem.dtb | cut -c1-32)"
o=$(md5sum /mb/$B-modem.dtb 2>/dev/null | cut -c1-32)
[ "$o" = "$(md5sum /t/$B-modem.dtb | cut -c1-32)" ] && echo "  = mainline_boot/out/$B-modem.dtb (the RAM-booted tree of runs 1-19) ok" \
	|| echo "  differs from mainline_boot/out/$B-modem.dtb (${o:-missing}): NOTE"
dtc -q -s -I dtb -O dts /t/old/dtb > /t/base.dts
dtc -q -s -I dtb -O dts /t/$B-modem.dtb > /t/new.dts
diff /t/base.dts /t/new.dts > /t/diff.txt || true
echo "  sorted source diff: $(grep -c "^>" /t/diff.txt) added, $(grep -c "^<" /t/diff.txt) removed lines"
[ "$(grep -c "^<" /t/diff.txt)" = 0 ] || { echo "  base lines removed or changed: FAIL"; bad=1; }
echo "=== compatibles added, and in-tree drivers that match them (must be none)"
for c in $(grep "^>" /t/diff.txt | grep -o "compatible = .*" | grep -o "\"[^\"]*\"" | tr -d \" | sort -u); do
	n=$(grep -rl --include=*.c "\"$c\"" /src/linux/drivers /src/linux/sound 2>/dev/null | head -3 | tr "\n" " ")
	echo "  $c: ${n:-none}"; [ -z "$n" ] || bad=1
done
echo "=== reservations"
python3 - /t/base.dts <<PY || bad=1
import re, sys, glob
src = open(sys.argv[1]).read()
blocks = [("modem", 0xae000000, 0x08000000), ("modem-shared", 0x76000000, 0x04000000)]
rm = src[src.index("reserved-memory {"):]
d = 0
for i, c in enumerate(rm):
    if c == "{": d += 1
    elif c == "}":
        d -= 1
        if d == 0: rm = rm[:i]; break
fixed = [(m.group(1), (int(m.group(2), 16) << 32) | int(m.group(3), 16), (int(m.group(4), 16) << 32) | int(m.group(5), 16))
         for m in re.finditer(r"([\w,@-]+) \{[^{}]*?reg = <(0x[0-9a-f]+) (0x[0-9a-f]+) (0x[0-9a-f]+) (0x[0-9a-f]+)>", rm, re.S)]
print("  fixed reservations of the base:", ", ".join("%s %#x+%#x" % f for f in fixed))
dyn = re.findall(r"([\w,@-]+) \{[^{}]*?size = <(0x[0-9a-f]+) (0x[0-9a-f]+)>", rm, re.S)
print("  placed at boot (size only):", ", ".join("%s %#x" % (x[0], (int(x[1], 16) << 32) | int(x[2], 16)) for x in dyn) or "none")
bad = 0
for n, a, s in blocks:
    for fn, fa, fs in fixed:
        if a < fa + fs and fa < a + s:
            print("  OVERLAP", n, "with", fn); bad = 1
for f in sorted(glob.glob("/m/precheck/test_runs/mdprecheck-*[0-9].txt")):
    k = 0
    for line in open(f):
        m = re.match(r"IOMEM\|\s*([0-9a-f]+)-([0-9a-f]+) : (.*)", line)
        if not m or m.group(3).strip() == "System RAM": continue
        k += 1
        a0, a1 = int(m.group(1), 16), int(m.group(2), 16)
        for n, a, s in blocks:
            if a <= a1 and a0 < a + s:
                print("  OVERLAP", n, "with live range %x-%x %s" % (a0, a1, m.group(3).strip())); bad = 1
    print("  live memory map %s: %d non-RAM ranges checked" % (f.split("/")[-1], k))
print("  RAM taken away: %d MiB (no-map)" % (sum(s for _, _, s in blocks) >> 20))
print("  overlap check:", "FAILED" if bad else "ok")
sys.exit(bad)
PY
cp /t/$B-modem.dtb /t/new.dtb
exit $bad' >> "$L" 2>&1 || { cat "$L"; echo "RESULT boot=FAILED (tree)"; exit 1; }
# 2. the image, with the exact arguments of the old one, then unpack it again and compare
docker run --rm --platform linux/arm64 -v "$T":/t debian:trixie-slim bash -c '
set -e; apt-get -qq update >/dev/null; apt-get -qq install -y mkbootimg >/dev/null 2>&1
cd /t
eval "set -- $(cat old.args)"
args=(); while [ $# -gt 0 ]; do case $1 in --dtb) args+=(--dtb new.dtb); shift 2;; *) args+=("$1"); shift;; esac; done
mkbootimg "${args[@]}" -o boot-hw-perm-modem.img
unpack_bootimg --boot_img boot-hw-perm-modem.img --out new --format mkbootimg > new.args
bad=0
echo "=== boot-hw-perm-modem.img $(md5sum boot-hw-perm-modem.img | cut -c1-32) $(stat -c %s boot-hw-perm-modem.img) bytes"
for f in kernel ramdisk; do cmp -s old/$f new/$f && echo "  $f identical ok" || { echo "  $f DIFFERS FAIL"; bad=1; }; done
cmp -s new/dtb new.dtb && echo "  dtb = the new tree ok" || { echo "  dtb wrong FAIL"; bad=1; }
sed -E "s/--(kernel|ramdisk|dtb) [^ ]*//g" old.args > a; sed -E "s/--(kernel|ramdisk|dtb) [^ ]*//g" new.args > b
cmp -s a b && echo "  header, offsets and cmdline identical ok" || { echo "  header differs FAIL"; diff a b; bad=1; }
exit $bad' >> "$L" 2>&1 || { cat "$L"; echo "RESULT boot=FAILED (image)"; exit 1; }
mv "$T/boot-hw-perm-modem.img" "$T/new.dtb" "$HERE/out/"
mv "$HERE/out/new.dtb" "$HERE/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-perm-modem.dtb"
cp "$T/diff.txt" "$HERE/out/dtb-diff.txt"
rm -rf "$T"
( cd "$HERE/out" && md5sum boot-hw-perm-modem.img mt6768-*-hw-perm-modem.dtb > MD5SUMS )
cat "$L"; cat "$HERE/out/MD5SUMS"
echo "RESULT boot=ok"
