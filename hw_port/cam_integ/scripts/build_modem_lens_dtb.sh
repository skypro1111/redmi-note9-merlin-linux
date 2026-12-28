#!/bin/bash
# The tree RAM-booted with the modem kernel (Image-sph.gz) plus the focus coil of the main camera:
#   mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-perm-modem.dtb
#   + dts/merlin-cam-main-af.dtso (full variant: actuator@c on i2c2, lens-focus on camera@10,
#     vldo28 fixed at 2.8 V)
#   -> mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-perm-modem-lens.dtb
# and prints the difference of the two trees (dtc -s), which must be the lens and nothing else.
# Run on the Mac: scripts/build_modem_lens_dtb.sh   (log: out/dtb/build-modem-lens.log)
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
MB="$(cd "$HERE/../../mainline_boot/out" && pwd)"
B=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-perm-modem
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src:ro -v "$HERE":/w -v "$MB":/mb \
	-e B=$B mt6768-radio-build bash -c '
set -e
T=$(mktemp -d)
cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P \
	-I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes \
	/w/dts/merlin-cam-main-af.dtso > $T/af.pp.dtso
dtc -@ -q -I dts -O dtb -o $T/af.dtbo $T/af.pp.dtso
fdtoverlay -i /mb/$B.dtb -o $T/new.dtb $T/af.dtbo
echo "=== base $B.dtb $(md5sum /mb/$B.dtb | cut -c1-32)"
dtc -q -s -I dtb -O dts /mb/$B.dtb > $T/old.dts
dtc -q -s -I dtb -O dts $T/new.dtb > $T/new.dts
echo "=== diff (dtc -s), - base, + new"
diff -u $T/old.dts $T/new.dts | grep -E "^[-+@]" | grep -v "^[-+][-+]" || true
cp $T/new.dtb /mb/$B-lens.dtb
echo "=== new $B-lens.dtb $(md5sum /mb/$B-lens.dtb | cut -c1-32)"
' 2>&1 | tee "$HERE/out/dtb/build-modem-lens.log"
