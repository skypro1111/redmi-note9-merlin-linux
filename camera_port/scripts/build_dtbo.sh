#!/bin/bash
# Compile dts/mt6768-xiaomi-merlin-camera.dtso and test-apply it on the merlin
# dtb built by the mt6768-mainline tree. Reads /src/linux and /src/out/linux,
# writes under /src/camera/build/dts in the Docker volume, dts/out here and
# ../mainline_boot/out/…-connsys-lpreset-camera.dtb (the tree to boot with cameras).
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$HERE/dts/out"
BOOT_OUT="$HERE/../mainline_boot/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE/dts":/dts -v "$BOOT_OUT":/bootout \
	mt6768-radio-build bash -c '
set -euo pipefail
B=/src/camera/build/dts
mkdir -p $B
DTC=/src/out/linux/scripts/dtc/dtc
[ -x $DTC ] || DTC=dtc
FDTOVERLAY=/src/out/linux/scripts/dtc/fdtoverlay
[ -x $FDTOVERLAY ] || FDTOVERLAY=fdtoverlay
cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P \
	-I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes \
	/dts/mt6768-xiaomi-merlin-camera.dtso > $B/camera.pp.dtso
$DTC -@ -I dts -O dtb -Wno-unit_address_vs_reg \
	-o $B/mt6768-xiaomi-merlin-camera.dtbo $B/camera.pp.dtso
for base in mt6768-xiaomi-merlin mt6768-xiaomi-merlin-nt36672a-ktd3137; do
	cp /src/out/linux/arch/arm64/boot/dts/mediatek/$base.dtb $B/$base.dtb
	$FDTOVERLAY -i $B/$base.dtb -o $B/$base-camera.dtb \
		$B/mt6768-xiaomi-merlin-camera.dtbo
	# Re-check the merged tree for dtc warnings (graph, phandles, regs)
	$DTC -I dtb -O dts -o $B/$base-camera.dts $B/$base-camera.dtb 2>&1 |
		grep -v "^$" | sort | uniq -c | sort -rn | head -40 || true
done
cp $B/mt6768-xiaomi-merlin-camera.dtbo $B/mt6768-xiaomi-merlin-camera.dts.tmp 2>/dev/null || true
rm -f $B/mt6768-xiaomi-merlin-camera.dts.tmp
cp $B/mt6768-xiaomi-merlin-camera.dtbo /dts/out/
# The device tree the phone boots (WiFi/BT nodes, long-press reset) + cameras
RUN=/bootout/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset
$FDTOVERLAY -i $RUN.dtb -o $RUN-camera.dtb $B/mt6768-xiaomi-merlin-camera.dtbo
md5sum $RUN-camera.dtb
cp $B/mt6768-xiaomi-merlin-nt36672a-ktd3137-camera.dts /dts/out/merged-check.dts
ls -la $B
'
