#!/bin/bash
# Run-12 finding: with tee1-mdmpu-mdaes-pccif (v1) flashed and the responder
# armed, the modem's AMMS INIT sat in AP_CCIF1 RCHNUM bit 0 for the whole run
# and the EL3 FIQ never came (irq0 = 0). v2 = tee1-mdmpu-mdaes PLUS pccif2/:
# everything of v1, and
#   - op POLL (0x505 sub 0x100 op 5): serves RCHNUM from the SMC path; the
#     kernel calls it every few ms while the responder is wanted, so the
#     answer no longer depends on FIQ delivery;
#   - op GICDIAG / SELFTEST / ROUTE / COUNTERS2: GIC + CPU interface snapshot,
#     software-pend test of the FIQ path, 1-of-N vs fixed routing, counters;
#   - SIP_SVC_CALL_COUNT = 0x500b (v1 0x500b, older 9).
# Writes only out/mdpccif2/ (and /src/agents/modem/tfa/p6). Nothing else.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
P="$HERE/../../.."
mkdir -p "$HERE/out/mdpccif2"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w:ro -v "$HERE/out/mdpccif2":/o \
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
STAMP="$(cat $T/stamp.txt)"
build() { make -C $1 PLAT=mt6768 DEBUG=1 CROSS_COMPILE=aarch64-linux-gnu- BUILD_MESSAGE_TIMESTAMP="\"$STAMP\"" bl31 -j"$(nproc)" > $1.log 2>&1 || { tail -30 $1.log; exit 1; }; echo "warnings: $(grep -c -i warning $1.log || true)"; grep -i -E "warning|error" $1.log | head -5 || true; }
B=plat/mediatek/mt6768/drivers/devapc/devapc.h
OLD="DAPC_INFRA_ATTR(\"INFRA_AO_AES_TOP_0\",                FORBID,    FORBID,    FORBID,    FORBID,    FORBID,    FORBID),"
NEW="DAPC_INFRA_ATTR(\"INFRA_AO_AES_TOP_0\",                FORBID,    NO_SEC,    FORBID,    FORBID,    FORBID,    FORBID), /* MD: NO_SEC as stock ATF */"
mdaes_tree() {
	rm -rf $1; cp -a $T/base $1
	python3 /w/apply_patch.py $1 > /dev/null
	[ "$(grep -cF "$OLD" $1/$B)" = 1 ] || { echo "anchor row not found exactly once"; exit 1; }
	python3 -c "
import sys
p=sys.argv[1]; s=open(p).read(); s=s.replace(sys.argv[2],sys.argv[3],1); open(p,\"w\").write(s)" $1/$B "$OLD" "$NEW"
}

echo "=== 1. mdaes tree again (p4), the comparison base"
mdaes_tree $T/p4
build $T/p4
echo "=== 2. mdaes + pccif2 (p6)"
mdaes_tree $T/p6
python3 /w/pccif2/apply_pccif.py $T/p6 /w/pccif2
build $T/p6
( cd $T && diff -ruN -x build -x "*.log" p4 p6 > /o/mdpccif2.patch ) || true
echo "files changed p4 -> p6:"; grep "^diff " /o/mdpccif2.patch | sed "s|.*p6/||"
bash $T/atftools/pack-atf /stock/tee1.img $T/p6/build/mt6768/debug/bl31.bin /o/tee1-mdmpu-mdaes-pccif2.img > /dev/null

echo "=== 3. host tests"
R=PASS
echo "--- 3a. AMMS replies vs stock disassembly"
gcc -O2 -Wall -Wextra -Werror -I/w/pccif2 -o /tmp/test_amms /w/pccif2/test_amms.c
/tmp/test_amms || R=FAIL
echo "--- 3b. p4 bl31.bin = bl31 inside the flashed out/mdaes/tee1-mdmpu-mdaes.img"
python3 - <<PY || R=FAIL
import struct,sys
img=open("/w/out/mdaes/tee1-mdmpu-mdaes.img","rb").read()
assert img[:4]==bytes.fromhex("88168858") and img[8:11]==b"atf" and img[0x200:0x204]==b"EET "
n=struct.unpack_from("<I",img,0x200+0x14)[0]
b=img[0x440:0x440+n]
p4=open("$T/p4/build/mt6768/debug/bl31.bin","rb").read()
ok = b==p4
print("p4 bl31", len(p4), "bytes; mdaes image payload", n, "bytes; identical:", ok)
sys.exit(0 if ok else 1)
PY
echo "--- 3c. the new image carries p6 bl31.bin; every other partition identical to the mdaes image"
python3 - <<PY || R=FAIL
import struct,sys
def parts(d):
    out=[];i=0
    while True:
        j=d.find(bytes.fromhex("88168858"),i)
        if j<0: return out
        sz=struct.unpack_from("<I",d,j+4)[0]; out.append((d[j+8:j+40].split(b"\0")[0],j,sz)); i=j+4
a=open("/w/out/mdaes/tee1-mdmpu-mdaes.img","rb").read(); n=open("/o/tee1-mdmpu-mdaes-pccif2.img","rb").read()
p6=open("$T/p6/build/mt6768/debug/bl31.bin","rb").read()
pa,pn=parts(a),parts(n); ok=[x[0] for x in pa]==[x[0] for x in pn]
print("partitions:", [(x[0].decode(),hex(x[2])) for x in pn])
atf=n[pn[0][1]+0x200:pn[0][1]+0x200+pn[0][2]]
pl=struct.unpack_from("<I",atf,0x14)[0]
same=(atf[:4]==b"EET " and pl==len(p6) and atf[0x240:0x240+pl]==p6)
ok&=same; print("p6 bl31", len(p6), "bytes = atf payload (", pl, "bytes):", same)
for (na,ja,sa),(nn,jn,sn) in zip(pa[1:],pn[1:]):
    if na in (b"cert1",b"cert2"): continue
    same=a[ja:ja+0x200+sa]==n[jn:jn+0x200+sn]; ok&=same; print(" ", na.decode(), "identical:", same)
sys.exit(0 if ok else 1)
PY
echo "--- 3d. no print reachable from the FIQ handler, the 0x505 handler or the SiP default"
aarch64-linux-gnu-objdump -d $T/p6/build/mt6768/debug/bl31/bl31.elf > /tmp/p6.dis
aarch64-linux-gnu-nm $T/p6/build/mt6768/debug/bl31/bl31.elf > /tmp/p6.nm
python3 - <<PY || R=FAIL
import re,sys
dis=open("/tmp/p6.dis").read()
funcs={}; cur=None
for line in dis.splitlines():
    m=re.match(r"^([0-9a-f]+) <([^>]+)>:",line)
    if m: cur=m.group(2); funcs[cur]=[]; continue
    if cur and "\t" in line: funcs[cur].append(line)
def callees(f):
    s=set()
    for l in funcs.get(f,[]):
        m=re.search(r"\s(bl|b)\s+[0-9a-f]+ <([^>+]+)>",l)
        if m and m.group(2)!=f: s.add(m.group(2))
    return s
BAD=re.compile(r"^(tf_log|tf_printf|printf|vprintf|tf_vprintf|putchar|puts|console_|tf_log_newline|__assert)")
# panic() = backtrace(); console_flush(); el3_panic() - terminal, never a
# runtime print on a live system; assert() only in this DEBUG=1 build
TERM={"do_panic","panic","plat_panic_handler","__assert","el3_panic","backtrace","console_flush"}
ok=True
for root in ("pccif_fiq_handler","mt6768_ccci_sip_handler","mt6768_sip_unknown","mt6768_pccif_init"):
    seen=set(); todo=[root]; bad=set(); asserts=set()
    while todo:
        f=todo.pop()
        if f in seen: continue
        seen.add(f)
        for c in callees(f):
            if c in TERM: asserts.add(f+"->"+c); continue
            if BAD.match(c): bad.add(f+"->"+c); continue
            todo.append(c)
    print("%-26s reaches %3d functions; prints: %s; assert/panic edges (DEBUG=1 build only): %s"%(root,len(seen),sorted(bad) or "none",sorted(asserts) or "none"))
    ok&= root in funcs and not bad
# the SiP handler: no direct print left, the old string gone from it
ph=funcs.get("mediatek_plat_sip_handler",[])
pr=[l for l in ph if re.search(r"<(tf_log|printf)",l)]
print("mediatek_plat_sip_handler direct print calls:", len(pr)); ok&= not pr
sys.exit(0 if ok else 1)
PY
echo "--- 3e. the FIQ path uses the Group 0 interface; console scope; SIP call count marker"
echo "icc_iar0_el1 reads: $(grep -c "mrs.*s3_0_c12_c8_0\|mrs.*icc_iar0_el1" /tmp/p6.dis)  icc_eoir0_el1 writes: $(grep -c "msr.*s3_0_c12_c8_1\|msr.*icc_eoir0_el1" /tmp/p6.dis)"
grep -q "console_set_scope(&console, CONSOLE_FLAG_BOOT | CONSOLE_FLAG_CRASH);" $T/p6/plat/mediatek/mt6768/bl31_plat_setup.c && echo "runtime console: off" || { echo "runtime console still on"; R=FAIL; }
aarch64-linux-gnu-objdump -d $T/p4/build/mt6768/debug/bl31/bl31.elf > /tmp/p4.dis
python3 - <<PY || R=FAIL
import re,sys
def cc(elf_dis):
    d=open(elf_dis).read(); m=re.search(r"<sip_smc_handler>:\n(.*?)\n\n",d,re.S); return m.group(1) if m else ""
a,b=cc("/tmp/p4.dis"),cc("/tmp/p6.dis")
old9="#0x9" in a and "#0x500b" not in a; new="#0x500b" in b
print("sip_smc_handler: mdaes build answers call count 9:", old9, "; pccif2 build answers 0x500b:", new)
sys.exit(0 if (old9 and new) else 1)
PY
echo "--- 3g. v2 SMC paths of the real mt_pccif.c on the host (POLL with the run-11b INIT, SELFTEST, ROUTE, GICDIAG)"
gcc -O2 -Wall -Wextra -Werror -I/w/pccif2/hosttest/inc -I/w/pccif2 -o /tmp/test_poll /w/pccif2/hosttest/test_poll.c /w/pccif2/mt_pccif.c
/tmp/test_poll || R=FAIL
echo "--- 3h. the v1 responder files (pccif/ = what is flashed, 7a839cd8), for the record"
( cd /w && md5sum pccif/mt_pccif.c pccif/mt_pccif.h pccif/amms_proto.h )
echo "--- 3i. GICD_CTLR.EnableGrp0 (run-12 cause): props macro of the platform, and the v2 fix"
grep -n "define PLAT_MTK_G1S_IRQ_PROPS" $T/p4/plat/mediatek/mt6768/include/platform_def.h
grep -c "mmio_setbits_32(MT_GIC_BASE + GICD_CTLR, GICD_CTLR_G0 | GICD_CTLR_E1NWF);" $T/p6/plat/mediatek/mt6768/drivers/pccif/mt_pccif.c | grep -qx 1 && echo "v2 sets EnableGrp0 + E1NWF in mt6768_pccif_init: yes" || { echo "v2 GICD_CTLR fix missing"; R=FAIL; }
python3 - <<PY || R=FAIL
import re,sys
d=open("/tmp/p6.dis").read()
m=re.search(r"<mt6768_pccif_init>:\n(.*?)\n\n",d,re.S)
body=m.group(1) if m else ""
ok=bool(re.search(r"mov\s+x0, #0xc000000\s.*\n.*#0x81\b",body))
print("mt6768_pccif_init: GICD base 0xc000000, then #0x81 (Grp0|E1NWF) for the set-bits write:", ok)
sys.exit(0 if ok else 1)
PY
echo "--- 3f. size"
END=$(grep " __BL31_END__" /tmp/p6.nm | cut -d" " -f1)
echo "p6 __BL31_END__=0x$END, BL31_LIMIT=0x4ce4f000"; [ $((16#$END)) -le $((16#4ce4f000)) ] || R=FAIL
echo "RESULT mdpccif2_host_tests=$R"
echo "=== result"
( cd /o && md5sum tee1-mdmpu-mdaes-pccif2.img | tee MD5SUMS; md5sum /w/out/mdaes/tee1-mdmpu-mdaes.img /w/out/tee1-mdmpu.img )
echo "files in /src/boot newer than this build (must be none):"; find /src/boot -newer $T/stamp.txt -type f 2>/dev/null | head -5
echo "(end of list)"
} > $L 2>&1
'
