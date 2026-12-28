#!/bin/bash
# Compile dts/merlin-i2c-vnd.dtso in several variants and apply each to the
# combined device tree of everything that passed its phone test
# (../../mainline_boot/out/…-connsys-lpreset-hw.dtb, built by
# ../build_hw_dtb.sh; read only here).
# Writes only into out/ here:
#   out/i2c-vnd-<variant>.dtbo   the overlay
#   out/<base>-i2c-<variant>.dtb the merged tree to RAM-boot
#   out/dtb-<variant>.diff       decompiled merged tree against the base
# Variants: i2c4 (front, depth, macro cameras), mch (the three multi-channel
# buses 2 3 4: all cameras and NFC), all (0 1 2 3 4 7).
# Also kept: the i2c4 variant on the camera-only tree (…-lpreset-camera.dtb),
# the tree of the first phone runs (TEST_LOG.md).
# Run on the Mac: scripts/build_dtbo.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
BOOT_OUT="$HERE/../../mainline_boot/out"
BASE=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w -v "$BOOT_OUT":/bootout:ro \
	-e BASE="$BASE" mt6768-radio-build bash -c '
set -euo pipefail
B=/src/agents/i2c/dts
mkdir -p $B
DTC=/src/out/linux-srv/scripts/dtc/dtc
[ -x $DTC ] || DTC=dtc
FDTOVERLAY=/src/out/linux-srv/scripts/dtc/fdtoverlay
[ -x $FDTOVERLAY ] || FDTOVERLAY=fdtoverlay
OLDBASE=${BASE%-hw}-camera
build() {
	BASE=$1; name=$2; shift 2
	$DTC -I dtb -O dts -o $B/base.dts /bootout/$BASE.dtb 2>/dev/null
	defs=""
	for n in "$@"; do defs="$defs -DMOVE_I2C$n"; done
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P $defs \
		/w/dts/merlin-i2c-vnd.dtso > $B/$name.pp.dtso
	$DTC -@ -I dts -O dtb -Wno-unit_address_vs_reg -Wno-reg_format \
		-Wno-avoid_default_addr_size -Wno-pci_device_reg -Wno-pci_device_bus_num \
		-Wno-simple_bus_reg -Wno-i2c_bus_reg -Wno-spi_bus_reg \
		-Wno-avoid_unnecessary_addr_size -Wno-unique_unit_address \
		-o /w/out/i2c-vnd-$name.dtbo $B/$name.pp.dtso
	$FDTOVERLAY -i /bootout/$BASE.dtb -o /w/out/$BASE-i2c-$name.dtb \
		/w/out/i2c-vnd-$name.dtbo
	$DTC -I dtb -O dts -o $B/$name.dts /w/out/$BASE-i2c-$name.dtb 2>$B/$name.warn || true
	tag=$name; [ "${BASE%-camera}" = "$BASE" ] || tag=camera-$name
	diff -u $B/base.dts $B/$name.dts > /w/out/dtb-$tag.diff || true
	echo "== $BASE + $name: $(grep -c "^[-+][^-+]" /w/out/dtb-$tag.diff) changed lines, $(wc -l < $B/$name.warn) dtc warnings"
	md5sum /w/out/$BASE-i2c-$name.dtb
}
build $BASE i2c4 4
build $BASE mch 2 3 4
build $BASE all 0 1 2 3 4 7
build $OLDBASE i2c4 4
'
