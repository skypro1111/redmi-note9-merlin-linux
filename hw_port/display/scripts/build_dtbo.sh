#!/bin/bash
# Compile dts/*.dtso and test-apply each on a COPY of the device tree the phone
# boots (../../mainline_boot/out/...-connsys-lpreset-camera.dtb, read only).
# Writes dts/out/ here and /src/agents/display/dts in the Docker volume.
# Nothing in mainline_boot/ is changed.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
BOOT_OUT="$HERE/../../mainline_boot/out"
mkdir -p "$HERE/dts/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE/dts":/dts -v "$BOOT_OUT":/bootout:ro \
	mt6768-radio-build bash -c '
set -euo pipefail
B=/src/agents/display/dts
rm -rf $B && mkdir -p $B
DTC=/src/out/linux-srv/scripts/dtc/dtc;        [ -x $DTC ] || DTC=dtc
FDTOVERLAY=/src/out/linux-srv/scripts/dtc/fdtoverlay; [ -x $FDTOVERLAY ] || FDTOVERLAY=fdtoverlay
RUN=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-camera
cp /bootout/$RUN.dtb $B/
for f in /dts/*.dtso; do
	n=$(basename $f .dtso)
	echo "=== $n"
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P \
		-I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes $f > $B/$n.pp.dtso
	$DTC -@ -I dts -O dtb -Wno-unit_address_vs_reg -o $B/$n.dtbo $B/$n.pp.dtso
	$FDTOVERLAY -i $B/$RUN.dtb -o $B/$RUN+$n.dtb $B/$n.dtbo
	$DTC -I dtb -O dts -o $B/$RUN+$n.dts $B/$RUN+$n.dtb 2>&1 | sort | uniq -c | sort -rn | head -20 || true
	cp $B/$n.dtbo /dts/out/
	cp $B/$RUN+$n.dts /dts/out/merged-check-$n.dts
	md5sum $B/$n.dtbo
done
'
ls -la "$HERE/dts/out"
