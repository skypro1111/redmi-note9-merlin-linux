#!/bin/bash
# Compile the overlays of dts/ and apply them to the combined tree the orchestrator built
# (mainline_boot/out/...-connsys-lpreset-hw.dtb, read only). Results in out/dtb/ here; nothing
# outside this directory is written. Each merged tree is decompiled and checked by
# scripts/check_dtb.py (endpoint pairs, clock pin owner, hog, supplies); log: out/dtb/build.log.
#   ...-hw-mux.dtb      hw + merlin-cam-csi2-mux                      front and ultrawide through the mux
#   ...-hw-af-id.dtb    hw + merlin-cam-main-af (AF_PROBE_ONLY)       coil driver probe only, no mux
#   ...-hw-mux-af.dtb   hw + mux + merlin-cam-main-af                 everything
#   ...-hw-af.dtb       hw + merlin-cam-main-af                       coil linked to the main sensor, no mux
#   ...-hw-mux-af-id.dtb  hw + mux + merlin-cam-main-af (AF_PROBE_ONLY)  mux, coil driver probe only
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
BOOT_OUT="$HERE/../../mainline_boot/out"
mkdir -p "$HERE/out/dtb"
N=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src \
	-v "$HERE":/w -v "$BOOT_OUT":/bootout:ro -e N=$N mt6768-radio-build bash -c '
set -euo pipefail
O=/w/out/dtb
DTC=/src/out/linux/scripts/dtc/dtc; [ -x $DTC ] || DTC=dtc
FDTOVERLAY=/src/out/linux/scripts/dtc/fdtoverlay; [ -x $FDTOVERLAY ] || FDTOVERLAY=fdtoverlay
BASE=/bootout/$N.dtb
pp() { # source, output name, extra cpp flags
	cpp -nostdinc -undef -D__DTS__ $3 -x assembler-with-cpp -P \
		-I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes \
		/w/dts/$1.dtso > $O/$2.pp.dtso
	echo "--- dtc $1.dtso $3 -> $2.dtbo"
	$DTC -@ -I dts -O dtb -Wno-unit_address_vs_reg -o $O/$2.dtbo $O/$2.pp.dtso
	rm $O/$2.pp.dtso
}
{
echo "=== $(date -u +%FT%TZ) base $(md5sum $BASE)"
pp merlin-cam-csi2-mux merlin-cam-csi2-mux ""
pp merlin-cam-main-af merlin-cam-main-af ""
pp merlin-cam-main-af merlin-cam-main-af-id "-DAF_PROBE_ONLY"
$FDTOVERLAY -i $BASE -o $O/$N-mux.dtb $O/merlin-cam-csi2-mux.dtbo
$FDTOVERLAY -i $BASE -o $O/$N-af-id.dtb $O/merlin-cam-main-af-id.dtbo
$FDTOVERLAY -i $BASE -o $O/$N-af.dtb $O/merlin-cam-main-af.dtbo
$FDTOVERLAY -i $O/$N-mux.dtb -o $O/$N-mux-af.dtb $O/merlin-cam-main-af.dtbo
$FDTOVERLAY -i $O/$N-mux.dtb -o $O/$N-mux-af-id.dtb $O/merlin-cam-main-af-id.dtbo
$DTC -I dtb -O dts -o $O/$N.dts $BASE 2>/dev/null
for v in mux af-id af mux-af mux-af-id; do
	echo "--- merged $N-$v.dtb: dtc warnings (count, text)"
	$DTC -I dtb -O dts -o $O/$N-$v.dts $O/$N-$v.dtb 2>&1 | grep -v "^$" |
		sed "s/^[^:]*: //" | sort | uniq -c | sort -rn | head -30 || true
done
echo "--- base tree for comparison: dtc warnings"
$DTC -I dtb -O dts -o /dev/null $BASE 2>&1 | grep -v "^$" | sed "s/^[^:]*: //" | sort | uniq -c | sort -rn | head -30 || true
md5sum $O/*.dtb $O/*.dtbo
} 2>&1 | tee $O/build.log
'
O="$HERE/out/dtb"
{
echo "=== checks (scripts/check_dtb.py)"
rc=0
python3 "$HERE/scripts/check_dtb.py" "$O/$N.dts" || true     # the base: shows the one-owner check failing or not
python3 "$HERE/scripts/check_dtb.py" "$O/$N-mux.dts" mux || rc=1
python3 "$HERE/scripts/check_dtb.py" "$O/$N-af-id.dts" af-id || true
python3 "$HERE/scripts/check_dtb.py" "$O/$N-af.dts" af || true
python3 "$HERE/scripts/check_dtb.py" "$O/$N-mux-af.dts" mux af || rc=1
python3 "$HERE/scripts/check_dtb.py" "$O/$N-mux-af-id.dts" mux af-id || rc=1
echo "=== differences between the base and the mux tree (decompiled, phandle numbers aside)"
diff <(sed -E "s/<0x[0-9a-f]+>/<P>/g" "$O/$N.dts") <(sed -E "s/<0x[0-9a-f]+>/<P>/g" "$O/$N-mux.dts") | grep -E "^[<>]" | head -80 || true
echo "checks rc=$rc"
} 2>&1 | tee -a "$O/build.log"
