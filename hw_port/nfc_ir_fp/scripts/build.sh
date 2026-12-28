#!/bin/bash
# Build everything of hw_port/nfc_ir_fp: device tree overlays (and test-apply them
# on the device tree the phone boots), the out-of-tree modules against the running
# kernel's build tree, and the static arm64 test tools.
# Reads /src/linux, /src/out/linux-srv and ../../mainline_boot/out (all untouched);
# writes only under /src/agents/nfc_ir_fp in the Docker volume and ../out here.
# Run on the Mac:  scripts/build.sh        (log: ../build.log)
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
BOOT_OUT="$HERE/../../mainline_boot/out"
RUN_DTB=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-camera.dtb
# the tree with everything that passed its phone test (hw_port/build_hw_dtb.sh); NFC is in it
HW_DTB=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w -v "$BOOT_OUT":/bootout:ro \
	-e RUN_DTB="$RUN_DTB" -e HW_DTB="$HW_DTB" mt6768-radio-build bash -c '
set -euo pipefail
A=/src/agents/nfc_ir_fp
KO=/src/out/linux-srv
mkdir -p $A/build /w/out/dtbo /w/out/modules /w/out/bin
echo "kernel release: $(cat $KO/include/config/kernel.release)"

echo "=== device tree overlays"
DTC=$KO/scripts/dtc/dtc; [ -x $DTC ] || DTC=dtc
FDTOVERLAY=$KO/scripts/dtc/fdtoverlay; [ -x $FDTOVERLAY ] || FDTOVERLAY=fdtoverlay
B=$A/build/dts; rm -rf $B; mkdir -p $B
cp /bootout/$RUN_DTB $B/run.dtb
md5sum $B/run.dtb
for f in /w/dts/*.dtso; do
	n=$(basename $f .dtso)
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -P \
		-I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes \
		$f > $B/$n.pp.dtso
	$DTC -@ -I dts -O dtb -Wno-unit_address_vs_reg -o $B/$n.dtbo $B/$n.pp.dtso
	$FDTOVERLAY -i $B/run.dtb -o $B/run+$n.dtb $B/$n.dtbo
	$DTC -I dtb -O dts -q -o $B/run+$n.dts $B/run+$n.dtb
	cp $B/$n.dtbo /w/out/dtbo/
	echo "ok: $n.dtbo applies on $RUN_DTB"
done
# the combinations that make sense on the phone (merlin-ir-pwm only adds
# input-enable; the opt-in clock change merlin-ir-pwm-26m is NOT in them)
$FDTOVERLAY -i $B/run.dtb -o $B/run+nfc+ir.dtb $B/merlin-nfc.dtbo $B/merlin-ir-pwm.dtbo
$FDTOVERLAY -i $B/run.dtb -o $B/run+nfc+ir+fp.dtb $B/merlin-nfc.dtbo $B/merlin-ir-pwm.dtbo $B/merlin-fp-spidev.dtbo
$DTC -I dtb -O dts -q -o /w/out/dtbo/merged-nfc-ir-fp.check.dts $B/run+nfc+ir+fp.dtb
# whole trees to try with mainline_boot/boot_emmc.sh (boots from RAM, writes nothing)
mkdir -p /w/out/dtb
cp $B/run+nfc+ir.dtb /w/out/dtb/${RUN_DTB%.dtb}-nfc-ir.dtb
cp $B/run+nfc+ir+fp.dtb /w/out/dtb/${RUN_DTB%.dtb}-nfc-ir-fp.dtb
cp $B/run+merlin-ir-pwm.dtb /w/out/dtb/${RUN_DTB%.dtb}-ir.dtb
# fingerprint diagnosis: only that overlay on the hw tree
cp /bootout/$HW_DTB $B/hw.dtb
md5sum $B/hw.dtb
$FDTOVERLAY -i $B/hw.dtb -o $B/hw+fpdiag.dtb $B/merlin-fp-diag.dtbo
$DTC -I dtb -O dts -q -o /w/out/dtbo/hw-fpdiag.check.dts $B/hw+fpdiag.dtb
cp $B/hw+fpdiag.dtb /w/out/dtb/${HW_DTB%.dtb}-fpdiag.dtb
echo "ok: merlin-fp-diag.dtbo applies on $HW_DTB"
echo "ok: nfc + ir-pwm (+ fp-spidev) apply together"

echo "=== modules"
for d in gpio-ir-tx merlin-probe; do
	rm -rf $A/build/$d; mkdir -p $A/build/$d
	cp -r /w/drivers/$d/. $A/build/$d/
	{ make -s -C /src/linux O=$KO ARCH=arm64 M=$A/build/$d \
		KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 || echo "MAKE FAILED in $d"; } |
		{ grep -v "^make\[" || true; } | tail -40
	ls -la $A/build/$d/*.ko
	cp $A/build/$d/*.ko /w/out/modules/
done
for k in /w/out/modules/*.ko; do
	echo "$(basename $k): vermagic $(modinfo -F vermagic $k 2>/dev/null || strings $k | grep -m1 vermagic=)"
done

echo "=== tools (static, arm64)"
python3 -I /w/scripts/gen_pinconf.py /src/linux > $A/build/mt6768_pinconf_tab.h
if cmp -s $A/build/mt6768_pinconf_tab.h /w/tools/mt6768_pinconf_tab.h; then
	echo "tools/mt6768_pinconf_tab.h matches the kernel source"
else
	cp $A/build/mt6768_pinconf_tab.h /w/tools/mt6768_pinconf_tab.h
	echo "tools/mt6768_pinconf_tab.h regenerated from the kernel source"
fi
for t in nfc_chipcheck nfc_poll irtx_measure mtk_pins fp_id fp_diag; do
	gcc -O2 -Wall -Wextra -Wno-unused-parameter -static -o /w/out/bin/$t /w/tools/$t.c
	echo "$t: $(stat -c %s /w/out/bin/$t) bytes,$(readelf -h /w/out/bin/$t | grep Machine: | cut -d: -f2), $(readelf -d /w/out/bin/$t | grep -c NEEDED || true) shared libraries"
done
echo "=== self-test of the netlink code in nfc_poll (this container has no NFC)"
/w/out/bin/nfc_poll -F nlctrl -G notify || true
/w/out/bin/nfc_poll || true
echo "=== done"
' 2>&1 | tee "$HERE/build.log"
