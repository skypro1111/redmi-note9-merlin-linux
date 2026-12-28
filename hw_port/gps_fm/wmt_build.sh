#!/bin/bash
# Rebuilds the radio port's module set with patches/radio_port-Kbuild-gps-fm-func-ops.patch
# applied, in a private copy (/src/agents/gps_fm/wmt/port in the volume): the same steps as
# radio_port/modules_build.sh srv, on "git archive HEAD" of /src/port instead of its work tree.
# radio_port and /src/port are only read.
#
# Result: out/wmt-try/wmt_drv.ko (signed, uncompressed: the form /lib/modules/<release>/extra
# holds on the phone) and out/wmt-try/compare.txt: every module of this build against
# radio_port/out/modules-srv, by defined symbols and their sizes.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
RP="$(cd "$HERE/../../radio_port" && pwd)"
mkdir -p "$HERE/out/wmt-try"
docker run --rm --platform linux/arm64 \
  -v mt6768_radio_src:/src -v "$RP":/rp:ro -v "$HERE":/w mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv; A=/src/agents/gps_fm/wmt; T=$A/port; L=$A/build.log
rm -rf $A; mkdir -p $T
git config --global --add safe.directory /src/port
git -C /src/port archive HEAD | tar -x -C $T
cp /rp/Kbuild $T/Kbuild
cp /rp/bt/Kbuild $T/connectivity/bt/mt66xx/legacy/Kbuild
cp /rp/compat/port_compat74.h $T/shim/include/
cp /rp/compat/linux/*.h $T/shim/include/linux/
[ -d /rp/shim ] && cp -r /rp/shim/. $T/shim/
python3 /rp/fixups/port74.py $T
# the one change
mkdir -p $A/p/radio_port && cp $T/Kbuild $A/p/radio_port/Kbuild
(cd $A/p && patch -p1 < /w/patches/radio_port-Kbuild-gps-fm-func-ops.patch) && cp $A/p/radio_port/Kbuild $T/Kbuild
make -k -C /src/linux O=$KO ARCH=arm64 M=$T -j"$(nproc)" modules > $L 2>&1 || true
echo "=== totals: errors=$(grep -c "error:" $L) undefined=$(grep -c "undefined!" $L) warnings=$(grep -c "warning:" $L)"
grep -E "error:|undefined!" $L | sort -u | head -20
[ "$(find $T -name "*.ko" | wc -l)" = 6 ] || { echo "not all six modules were built"; tail -5 $L; exit 1; }
rm -rf $A/staged
make -C /src/linux O=$KO ARCH=arm64 M=$T INSTALL_MOD_PATH=$A/staged INSTALL_MOD_DIR=radio modules_install >> $L 2>&1
mkdir -p $A/signed; find $A/staged -name "*.ko.gz" -exec cp {} $A/signed/ \; ; gunzip -f $A/signed/*.ko.gz
cp $A/signed/wmt_drv.ko /w/out/wmt-try/wmt_drv.ko
modinfo /w/out/wmt-try/wmt_drv.ko | grep -E "^(vermagic|depends|signer|parm)"
# which objects were compiled from sources that mention the two symbols at all
echo "=== objects whose sources mention CONFIG_MTK_COMBO_GPS / CONFIG_MTK_FMRADIO (from the .cmd dependency lists)"
grep -lE "config/MTK_COMBO_GPS|config/MTK_FMRADIO" $(find $T -name ".*.o.cmd") | sed "s#$T/##" | sort
{
echo "Defined symbols (name, type, size) of each module: this build against radio_port/out/modules-srv"
for m in wifiport_shim btif wmt_drv wmt_chrdev_wifi wlan_drv_gen4m bt_drv; do
	zcat /rp/out/modules-srv/$m.ko.gz > /tmp/old_$m.ko
	nm -S --defined-only /tmp/old_$m.ko | awk "{ if (NF==4) print \$4, \$3, \$2; else print \$3, \$2, \"-\" }" | sort > /tmp/old_$m.sym
	nm -S --defined-only $A/signed/$m.ko | awk "{ if (NF==4) print \$4, \$3, \$2; else print \$3, \$2, \"-\" }" | sort > /tmp/new_$m.sym
	if cmp -s /tmp/old_$m.sym /tmp/new_$m.sym; then
		echo "$m: identical ($(wc -l < /tmp/new_$m.sym) symbols)"
	else
		echo "$m: DIFFERENT"; diff /tmp/old_$m.sym /tmp/new_$m.sym | grep "^[<>]" | sed "s/^</  only in installed:/; s/^>/  only in new:      /"
	fi
done
echo "Exported symbols of wmt_drv: $(grep -c connectivity/common/wmt_drv /src/port/Module.symvers) in /src/port/Module.symvers, $(grep -c connectivity/common/wmt_drv $T/Module.symvers) in this build"
} > /w/out/wmt-try/compare.txt
cat /w/out/wmt-try/compare.txt
cp $L /w/out/wmt-try/build.log
'
