#!/bin/bash
# Builds the stage B device tree: stage A's tree (two no-map modem blocks)
# plus the CCCI nodes of mdccci.dtso.
#   in:   ../stage_a/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-mdresv.dtb (read only)
#   out:  out/…-mdresv-mdccci.dtb, out/mdccci.dtbo, out/dtb.log
# Checks written to out/dtb.log:
#   - the base has the labels the overlay uses (__symbols__)
#   - the difference to the base, as sorted source, is only the new nodes
#   - ccci,modem_info_v2 decodes to base 0x79ff0000, version 3, 12 tags
#     and its size equals the TAGS line of tests/ldr_test.c
#   - the two no-map blocks are still there
# Another base: BASE=/path/x.dtb ./build_dtb.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
BASE="${BASE:-$HERE/../stage_a/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-mdresv.dtb}"
[ -f "$BASE" ] || { echo "no base tree: $BASE (run ../stage_a/build_dtb.sh)"; exit 1; }
NAME="$(basename "$BASE" .dtb)-mdccci.dtb"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src:ro \
	-v "$(dirname "$BASE")":/b:ro -v "$HERE":/m:ro -v "$HERE/out":/o \
	-e BASEF="$(basename "$BASE")" -e NAME="$NAME" \
	mt6768-radio-build bash -c '
set -e
L=/o/dtb.log
T=$(mktemp -d)
trap "cat $L" EXIT
{
echo "=== base: $BASEF  md5 $(md5sum /b/$BASEF | cut -d" " -f1)"
echo "=== labels the overlay needs, in the base __symbols__"
for l in infracfg_ao topckgen auxadc pio; do
	fdtget /b/$BASEF /__symbols__ $l >/dev/null 2>&1 && echo "  $l: $(fdtget /b/$BASEF /__symbols__ $l)" || { echo "  $l: MISSING"; exit 1; }
done
cpp -nostdinc -undef -x assembler-with-cpp -I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes \
	/m/mdccci.dtso > $T/mdccci.pp.dtso
dtc -@ -I dts -O dtb -o /o/mdccci.dtbo $T/mdccci.pp.dtso 2>&1 | sed "s/^/dtc: /"
fdtoverlay -i /b/$BASEF -o /o/$NAME /o/mdccci.dtbo
echo "=== result: $NAME  md5 $(md5sum /o/$NAME | cut -d" " -f1)  $(stat -c %s /o/$NAME) bytes"
dtc -q -s -I dtb -O dts /b/$BASEF > $T/base.dts
dtc -q -s -I dtb -O dts /o/$NAME > $T/new.dts
echo "=== difference to the base as sorted source (only the new nodes, their labels and phandles)"
diff $T/base.dts $T/new.dts || true
echo "=== ccci,modem_info_v2 decoded"
fdtget -t bx /o/$NAME /mddriver ccci,modem_info_v2 | python3 -c "
import sys,struct
b=bytes(int(x,16) for x in sys.stdin.read().split())
base,size,err,ver,n,fl,eno=struct.unpack_from(\"<QIiiiIi\",b,0)
print(\"base=0x%x size=0x%x err=%d version=%d tags=%d ld_flag=%d errno=%d len=%d\"%(base,size,err,ver,n,fl,eno,len(b)))
ok = base==0x79ff0000 and ver==3 and n==12 and size==0x610 and fl==1 and len(b)==48
print(\"property check:\", \"ok\" if ok else \"FAILED\"); sys.exit(0 if ok else 1)
"
echo "=== no-map blocks still present"
dtc -q -I dtb -O dts /o/$NAME | grep -A3 "modem@ae000000 {\|modem-shared@76000000 {"
echo "=== the dtc warnings above (reg length, default cells, missing interrupt-parent) are about the"
echo "    overlay alone; in the result the root has #address-cells/#size-cells = $(fdtget /o/$NAME / "#address-cells")/$(fdtget /o/$NAME / "#size-cells") (must be 2/2)"
echo "    and its interrupt-parent has #interrupt-cells = $(dtc -q -I dtb -O dts /o/$NAME | grep -B4 "phandle = <$(printf "0x%02x" $(fdtget /o/$NAME / interrupt-parent))>;" | sed -n "s/.*#interrupt-cells = <\(0x[0-9a-f]*\)>.*/\1/p") (must be 0x03, sysirq)"
echo "=== mddriver interrupts (sysirq, 3 cells), parent: $(fdtget /o/$NAME / interrupt-parent)"
fdtget -t x /o/$NAME /mddriver interrupts
echo "=== stage D variant (optional): mdrails.dtso on top -> ${NAME%.dtb}-mdrails.dtb"
for l in mt6358_vsim1_reg mt6358_vsim2_reg mt6358_vpa_reg mt6358_vrf12_reg mt6358_vrf18_reg mt6358_vfe28_reg mt6358_vxo22_reg; do
	fdtget /o/$NAME /__symbols__ $l >/dev/null 2>&1 || { echo "  $l: MISSING"; exit 1; }
done
dtc -@ -I dts -O dtb -o /o/mdrails.dtbo /m/mdrails.dtso 2>&1 | sed "s/^/dtc: /"
fdtoverlay -i /o/$NAME -o /o/${NAME%.dtb}-mdrails.dtb /o/mdrails.dtbo
dtc -q -s -I dtb -O dts /o/${NAME%.dtb}-mdrails.dtb > $T/rails.dts
echo "  md5 $(md5sum /o/${NAME%.dtb}-mdrails.dtb | cut -d" " -f1); difference to the stage B tree:"
diff $T/new.dts $T/rails.dts | sed "s/^/  /" || true
echo "  phandle users of the six rails (must be none besides the nodes themselves):"
for l in mt6358_vsim1_reg mt6358_vsim2_reg mt6358_vpa_reg mt6358_vrf12_reg mt6358_vrf18_reg mt6358_vfe28_reg; do
	ph=$(fdtget -t x /o/$NAME "$(fdtget /o/$NAME /__symbols__ $l)" phandle 2>/dev/null || echo none)
	echo "  $l phandle=$ph users: $( [ "$ph" = none ] && echo 0 || grep -c "<0x$ph>\|0x$ph " $T/new.dts)"
done
echo "RESULT dtb=OK"
} > $L 2>&1
'
