#!/bin/bash
# Builds gps_drv.ko and fmradio_drv.ko (kernel/) against the server kernel's build tree
# /src/out/linux-srv, and the user-space tools (userspace/), all in Docker.
#
#   ./build.sh            both modules + tools
#   ./build.sh gps        only gps_drv.ko (+ tools)
#   ./build.sh fm         only fmradio_drv.ko (+ tools)
#
# Nothing outside /src/agents/gps_fm (in the volume) and this folder is written:
#   - vendor sources are copied from the read-only vendor tree /k/kernel (identical to the
#     copies in /src/port/connectivity: checked with diff -r);
#   - the radio port's headers are taken from the git baseline of /src/port with "git archive"
#     (radio_port/modules_build.sh runs "git clean" in the work tree at any time, the objects of
#     the commit do not change) plus radio_port/compat, mounted read-only;
#   - Module.symvers of the last radio_port build gives the wmt_drv symbols. If it is missing,
#     run radio_port/modules_build.sh srv first.
# Result: out/modules-srv/*.ko (signed, uncompressed), out/<tools>,
# out/mt6768-xiaomi-merlin-gps-fm.dtbo (from dts/), out/build.log.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
RP="$(cd "$HERE/../../radio_port" && pwd)"
MB="$(cd "$HERE/../../mainline_boot/out" && pwd)"
WHAT="${1:-gps fm}"
mkdir -p "$HERE/out/modules-srv"
docker run --rm --platform linux/arm64 -e WHAT="$WHAT" \
  -v mt6768_radio_src:/src -v merlin_kernel_src:/k:ro -v "$RP":/rp:ro -v "$HERE":/w -v "$MB":/mb:ro \
  mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv
A=/src/agents/gps_fm; B=$A/build; L=$A/build.log
V=/k/kernel/drivers/misc/mediatek/connectivity
mkdir -p $A; rm -rf $B; mkdir -p $B/snap $B/gps
git config --global --add safe.directory /src/port
git -C /src/port archive HEAD connectivity/common shim btif/common/inc | tar -x -C $B/snap
cp /rp/compat/port_compat74.h $B/snap/shim/include/
cp /rp/compat/linux/*.h $B/snap/shim/include/linux/
grep -q mtk_wcn_stp_send_data /src/port/Module.symvers || { echo "no wmt_drv symbols in /src/port/Module.symvers: run radio_port/modules_build.sh srv"; exit 1; }
grep -E "connectivity/common/wmt_drv|btif/common/btif|shim/wifiport_shim" /src/port/Module.symvers > $B/snap/Module.symvers
cp /w/kernel/Kbuild $B/Kbuild
cp $V/gps/stp_chrdev_gps.c $V/gps/fw_log_gps.c $V/gps/gps.h $B/gps/
cp /w/kernel/gps/Kbuild $B/gps/Kbuild
cp -r $V/fmradio $B/fm
rm -f $B/fm/Makefile; cp /w/kernel/fm/Kbuild $B/fm/Kbuild
python3 /w/kernel/fixups/port74_gps_fm.py $B
for w in gps fm; do case " $WHAT " in *" $w "*) ;; *) sed -i "/obj-m += $w\//d" $B/Kbuild;; esac; done
make -k -C /src/linux O=$KO ARCH=arm64 M=$B KBUILD_EXTRA_SYMBOLS=$B/snap/Module.symvers \
	KBUILD_MODPOST_WARN=1 -j"$(nproc)" modules > $L 2>&1 || true
echo "=== errors per file"
grep -E "error:" $L | sed -E "s#^(\./|$B/)##" | cut -d: -f1 | sort | uniq -c | sort -rn | head -30
echo "=== errors (deduplicated, first 60)"
grep -E "error:" $L | sed -E "s#^(\./|$B/)##" | sort -u | cut -c1-240 | head -60
echo "=== modpost / undefined symbols"
grep -E "ERROR: modpost|undefined!" $L | sort -u | head -40
echo "=== totals: errors=$(grep -c "error:" $L) undefined=$(grep -c "undefined!" $L) warnings=$(grep -c "warning:" $L)"
echo "=== built modules"; find $B -name "*.ko" -exec ls -la {} \;
cp $L /w/out/build.log
rm -f /w/out/modules-srv/*
if [ -n "$(find $B -name "*.ko")" ]; then
	# signed the way radio_port/modules_build.sh does it (modules_install), then uncompressed:
	# the phone keeps plain .ko files in /lib/modules/<release>/extra (mainline_boot/
	# kernel_srv_modules.sh gunzips them; modprobe on this Debian does not find .ko.gz)
	rm -rf $A/staged
	make -C /src/linux O=$KO ARCH=arm64 M=$B INSTALL_MOD_PATH=$A/staged INSTALL_MOD_DIR=extra modules_install >> $L 2>&1
	find $A/staged -name "*.ko.gz" -exec cp {} /w/out/modules-srv/ \;
	gunzip -f /w/out/modules-srv/*.ko.gz
	for m in /w/out/modules-srv/*.ko; do echo "--- $(basename $m)"; modinfo $m | grep -E "^(vermagic|depends|signer)"; done
fi
echo "=== user space"
for t in stpgps_bridge fmtool; do
	[ -f /w/userspace/$t.c ] || continue
	gcc -O2 -Wall -Wextra -static -o /w/out/$t /w/userspace/$t.c && ls -la /w/out/$t
done
echo "=== device tree overlay"
D=/w/dts/mt6768-xiaomi-merlin-gps-fm
cpp -nostdinc -undef -x assembler-with-cpp -I /src/linux/include -I /src/linux/scripts/dtc/include-prefixes $D.dtso > $B/gps-fm.dts
$KO/scripts/dtc/dtc -@ -I dts -O dtb -o /w/out/$(basename $D).dtbo $B/gps-fm.dts > $B/dtc.log 2>&1 || { cat $B/dtc.log; exit 1; }
echo "dtc: $(grep -c Warning $B/dtc.log) warnings"; ls -la /w/out/$(basename $D).dtbo
# merged onto the combined tree that goes into boot next (it carries the connsys overlay and
# the other hardware): out/<base>-gpsfm.dtb is the tree for a RAM boot. dts/dt_check.py looks
# for other users of GPIO73/GPIO94 in the base and for anything but additions in the result.
BASE=/mb/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb
M=/w/out/$(basename $BASE .dtb)-gpsfm.dtb
$KO/scripts/dtc/fdtoverlay -i $BASE -o $M /w/out/$(basename $D).dtbo && echo "merged onto $(basename $BASE)" || exit 1
$KO/scripts/dtc/dtc -q -I dtb -O dts -o $B/base.dts $BASE 2>/dev/null
$KO/scripts/dtc/dtc -q -I dtb -O dts -o $B/merged.dts $M 2>/dev/null
python3 /w/dts/dt_check.py $B/base.dts $B/merged.dts || { echo "DEVICE TREE CHECK FAILED"; exit 1; }
ls -la $M; sha256sum $BASE $M | sed "s#/mb/#mainline_boot/out/#; s#/w/#hw_port/gps_fm/#"
tail -3 $L
'
