#!/bin/bash
# Compile test of s5kgm1-merlin.dtsi: a COPY of camera_port's overlay with the
# fragment included is compiled and applied to the device tree the phone boots
# without cameras. Nothing outside this directory and /src/agents/cam_s5kgm1
# is written. Output: dts/out/ (test overlays, merged trees as dts) + check_dts.log
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
P="$(cd "$HERE/../../.." && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/dts \
	-v "$P/camera_port/dts":/cpdts:ro -v "$P/mainline_boot/out":/bootout:ro \
	mt6768-radio-build bash -c '
set -euo pipefail
B=/src/agents/cam_s5kgm1/dts
rm -rf $B && mkdir -p $B
DTC=/src/out/linux/scripts/dtc/dtc; [ -x $DTC ] || DTC=dtc
FDTOVERLAY=/src/out/linux/scripts/dtc/fdtoverlay; [ -x $FDTOVERLAY ] || FDTOVERLAY=fdtoverlay
cp /dts/s5kgm1-merlin.dtsi $B/
BASE=/bootout/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset.dtb
# full: sensor linked to seninf port 1; probe-only: sensor node alone
for v in full probe-only; do
	echo "######## variant: $v"
	cp /cpdts/mt6768-xiaomi-merlin-camera.dtso $B/test-$v.dtso
	[ $v = full ] || printf "\n#define S5KGM1_PROBE_ONLY\n" >> $B/test-$v.dtso
	printf "\n#include \"s5kgm1-merlin.dtsi\"\n" >> $B/test-$v.dtso
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P -I $B \
		-I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes \
		$B/test-$v.dtso > $B/test-$v.pp.dtso
	echo "=== dtc (overlay)"
	$DTC -@ -I dts -O dtb -Wno-unit_address_vs_reg -o $B/test-$v.dtbo $B/test-$v.pp.dtso
	echo "=== fdtoverlay on $(basename $BASE)"
	$FDTOVERLAY -i $BASE -o $B/merged-$v.dtb $B/test-$v.dtbo
	echo "=== dtc warnings of the merged tree"
	$DTC -I dtb -O dts -o $B/merged-$v.dts $B/merged-$v.dtb 2>&1 | grep -v "^$" | sort | uniq -c | sort -rn | head -40 || true
	cp $B/test-$v.dtbo $B/merged-$v.dts /dts/out/
	echo "=== nodes of the fragment in the merged tree"
	grep -n -E "camera@10 \{|regulator-cam-main-dvdd|i2c@11009000 \{|cam-main-pins \{|i2c2-pins \{|cam-main-dvdd-en-pins \{|seninf_in_main|main_out: " $B/merged-$v.dts
	echo "=== remote-endpoint properties inside the i2c2 node (full: 1, probe-only: 0): $(sed -n "/i2c2: i2c@11009000 {/,/^\t\t};/p" $B/merged-$v.dts | grep -c remote-endpoint)"
done
' 2>&1 | tee "$HERE/check_dts.log"
