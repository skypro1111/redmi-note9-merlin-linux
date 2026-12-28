#!/bin/bash
# Builds the stage A device tree: the base tree the orchestrator RAM-boots for
# the hardware work, plus the two no-map reservations of mdresv.dtso.
#   in:   ../../../mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb (read only)
#   out:  out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-mdresv.dtb
#         out/mdresv.dtbo, out/dtb.log (the checks below)
# Checks written to out/dtb.log:
#   - the only difference between the two trees, as source, is the two nodes
#   - neither block overlaps a fixed reservation of the base tree
#   - neither block overlaps a non-RAM range of the running phone's memory map
#     (../precheck/test_runs/*.txt), which also has what U-Boot adds at boot
# Another base tree: BASE=/path/to/x.dtb ./build_dtb.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
BASE="${BASE:-$HERE/../../../mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb}"
[ -f "$BASE" ] || { echo "no base tree: $BASE"; exit 1; }
NAME="$(basename "$BASE" .dtb)-mdresv.dtb"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
	-v "$(dirname "$BASE")":/b:ro -v "$HERE/..":/m:ro -v "$HERE/out":/o \
	-e BASEF="$(basename "$BASE")" -e NAME="$NAME" \
	mt6768-radio-build bash -c '
set -e
L=/o/dtb.log
T=$(mktemp -d)
trap "cat $L" EXIT
{
echo "=== base: $BASEF  md5 $(md5sum /b/$BASEF | cut -d" " -f1)"
dtc -@ -q -I dts -O dtb -o /o/mdresv.dtbo /m/stage_a/mdresv.dtso
fdtoverlay -i /b/$BASEF -o /o/$NAME /o/mdresv.dtbo
echo "=== result: $NAME  md5 $(md5sum /o/$NAME | cut -d" " -f1)  $(stat -c %s /o/$NAME) bytes (base $(stat -c %s /b/$BASEF))"
dtc -q -s -I dtb -O dts /b/$BASEF > $T/base.dts
dtc -q -s -I dtb -O dts /o/$NAME > $T/new.dts
echo "=== difference between base and result, as sorted source (must be the two nodes, their two labels and their phandles)"
diff $T/base.dts $T/new.dts || true
echo "=== overlap check against the fixed reservations and the memory node of the base tree"
python3 - $T/base.dts <<PY
import re,sys
src=open(sys.argv[1]).read()
blocks=[("modem",0xae000000,0x08000000),("modem-shared",0x76000000,0x04000000)]
bad=0
# every node with a 4-cell reg inside /reserved-memory
rm=src[src.index("reserved-memory {"):]
depth=0; end=0
for i,c in enumerate(rm):
    if c=="{": depth+=1
    elif c=="}":
        depth-=1
        if depth==0: end=i; break
rm=rm[:end]
fixed=[]
for m in re.finditer(r"([\w,@-]+) \{[^{}]*?reg = <(0x[0-9a-f]+) (0x[0-9a-f]+) (0x[0-9a-f]+) (0x[0-9a-f]+)>", rm, re.S):
    fixed.append((m.group(1),(int(m.group(2),16)<<32)|int(m.group(3),16),(int(m.group(4),16)<<32)|int(m.group(5),16)))
print("fixed reservations in the base tree:", ", ".join("%s %#x+%#x"%f for f in fixed) or "none")
dyn=re.findall(r"([\w,@-]+) \{[^{}]*?size = <(0x[0-9a-f]+) (0x[0-9a-f]+)>", rm, re.S)
print("placed by the kernel at boot (no fixed address):", ", ".join("%s %#x"%(d[0],(int(d[1],16)<<32)|int(d[2],16)) for d in dyn) or "none")
for n,a,s in blocks:
    for fn,fa,fs in fixed:
        if a < fa+fs and fa < a+s:
            print("OVERLAP", n, "with", fn); bad=1
mem=re.search(r"memory@40000000 \{[^{}]*?reg = <([^>]+)>", src, re.S)
cells=[int(x,16) for x in mem.group(1).split()]
ma=(cells[0]<<32)|cells[1]; ms=(cells[2]<<32)|cells[3]
print("memory node: %#x + %#x"%(ma,ms))
for n,a,s in blocks:
    if not (ma <= a and a+s <= ma+ms):
        print("NOTE: %s is not inside the memory node as it is in the file (U-Boot fills the node in at boot)"%n)
# the memory map of the running phone (pre-check run of 2026-12-12): reservations
# that U-Boot and the kernel add at boot are not in the file, only there
import glob
for f in sorted(glob.glob("/m/precheck/test_runs/mdprecheck-*[0-9].txt")):
    n=0
    for line in open(f):
        if not line.startswith("IOMEM|"): continue
        m=re.match(r"IOMEM\|\s*([0-9a-f]+)-([0-9a-f]+) : (.*)", line)
        if not m: continue
        a0,a1,what=int(m.group(1),16),int(m.group(2),16),m.group(3).strip()
        if what=="System RAM": continue
        n+=1
        for bn,a,s in blocks:
            if a <= a1 and a0 < a+s:
                print("OVERLAP", bn, "with live range %x-%x %s"%(a0,a1,what)); bad=1
    print("live memory map %s: %d non-RAM ranges checked"%(f.split("/")[-1],n))
print("overlap check:", "FAILED" if bad else "ok")
sys.exit(bad)
PY
echo "=== the two nodes in the result"
dtc -q -I dtb -O dts /o/$NAME | grep -A4 "modem@ae000000 {\|modem-shared@76000000 {"
} > $L 2>&1
'
