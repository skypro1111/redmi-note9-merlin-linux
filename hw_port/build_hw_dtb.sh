#!/bin/bash
# Builds the device tree with everything that passed its phone test:
#   base (connsys, lpreset) + cameras front/depth + main S5KGM1 + ultrawide (bound, not linked)
#   + macro GC02M1 linked + NFC.
# Output: mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb
# The overlays are the ones the agents built and that were RAM-booted one by one (TEST_LOG.md).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; P="$(cd "$HERE/.." && pwd)"
N=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/h:ro -v "$P/mainline_boot/out":/o \
	mt6768-radio-build bash -c '
set -euo pipefail
F=/src/out/linux/scripts/dtc/fdtoverlay; [ -x $F ] || F=fdtoverlay
D=/src/out/linux/scripts/dtc/dtc; [ -x $D ] || D=dtc
$F -i /o/'$N'.dtb -o /tmp/hw.dtb \
	/h/cam_s5kgm1/dts/out/test-full.dtbo \
	/h/cam_uw_macro/out/dtb/merlin-cam-uw-macro.dtbo \
	/h/cam_uw_macro/out/dtb/merlin-cam-macro-link.dtbo \
	/h/nfc_ir_fp/out/dtbo/merlin-nfc.dtbo
$D -I dtb -O dts -o /tmp/hw.dts /tmp/hw.dtb 2>/dev/null
for n in "camera@10 {" "camera@2d {" "camera@37 {" "camera@36 {" "nfc@28 {"; do printf "%-14s %s\n" "$n" "$(grep -c "$n" /tmp/hw.dts)"; done
echo "seninf endpoints: $(sed -n "/csi@1a040000 {/,/^\t\t};/p" /tmp/hw.dts | grep -c remote-endpoint)"
cp /tmp/hw.dtb /o/'$N'-hw.dtb; md5sum /o/'$N'-hw.dtb'
