#!/bin/bash
# Compile the three overlays of dts/ and test-apply them on the device tree
# the phone boots with cameras (mainline_boot/out/…-connsys-lpreset-camera.dtb,
# read only). Results go to out/dtb/ here; nothing outside this directory is
# written. dtc output on the merged trees is kept in out/dtb/build.log.
#   …-uwmacro-id.dtb   camera.dtb + merlin-cam-uw-macro   chip ID test; front, depth
#   …-macro.dtb        id tree + merlin-cam-macro-link    front, depth, macro
#   …-uw.dtb           id tree + merlin-cam-uw-swap       ultrawide, depth (macro not linked)
#   …-uw-macro.dtb     id tree + both                     ultrawide, depth, macro
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
BOOT_OUT="$HERE/../../mainline_boot/out"
mkdir -p "$HERE/out/dtb"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src \
	-v "$HERE":/w -v "$BOOT_OUT":/bootout:ro mt6768-radio-build bash -c '
set -euo pipefail
O=/w/out/dtb
DTC=/src/out/linux/scripts/dtc/dtc; [ -x $DTC ] || DTC=dtc
FDTOVERLAY=/src/out/linux/scripts/dtc/fdtoverlay; [ -x $FDTOVERLAY ] || FDTOVERLAY=fdtoverlay
BASE=/bootout/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-camera.dtb
N=merlin-camera
{
echo "=== $(date -u +%FT%TZ) base $(md5sum $BASE)"
for f in merlin-cam-uw-macro merlin-cam-macro-link merlin-cam-uw-swap; do
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P \
		-I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes \
		/w/dts/$f.dtso > $O/$f.pp.dtso
	echo "--- dtc $f.dtso"
	$DTC -@ -I dts -O dtb -Wno-unit_address_vs_reg -o $O/$f.dtbo $O/$f.pp.dtso
	rm $O/$f.pp.dtso
done
$FDTOVERLAY -i $BASE -o $O/$N-uwmacro-id.dtb $O/merlin-cam-uw-macro.dtbo
$FDTOVERLAY -i $O/$N-uwmacro-id.dtb -o $O/$N-macro.dtb $O/merlin-cam-macro-link.dtbo
$FDTOVERLAY -i $O/$N-uwmacro-id.dtb -o $O/$N-uw.dtb $O/merlin-cam-uw-swap.dtbo
$FDTOVERLAY -i $O/$N-macro.dtb -o $O/$N-uw-macro.dtb $O/merlin-cam-uw-swap.dtbo
for v in uwmacro-id macro uw uw-macro; do
	echo "--- merged $N-$v.dtb: dtc warnings (count, text)"
	$DTC -I dtb -O dts -o $O/$N-$v.dts $O/$N-$v.dtb 2>&1 | grep -v "^$" |
		sed "s/^[^:]*: //" | sort | uniq -c | sort -rn | head -30 || true
done
echo "--- base tree for comparison: dtc warnings"
$DTC -I dtb -O dts -o /dev/null $BASE 2>&1 | grep -v "^$" | sed "s/^[^:]*: //" | sort | uniq -c | sort -rn | head -30 || true
md5sum $O/*.dtb $O/*.dtbo
} 2>&1 | tee $O/build.log
'
