#!/bin/bash
# Build the out-of-tree modules of hw_port/display against the finished server
# kernel build. Read-only use of /src/linux and /src/out/linux-srv: only M=
# external module builds are run (same form as camera_port/scripts/build_modules.sh).
# Run on the Mac:  hw_port/display/scripts/build.sh
# Result: out/*.ko, out/build.log, out/modinfo.txt
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
KO="${KO:-/src/out/linux-srv}"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/w:ro -v "$HERE/out":/mo \
	-e KO="$KO" mt6768-radio-build bash -c '
set -e
BD=/src/agents/display/build
rm -rf $BD && mkdir -p $BD
cp -r /w/touch/nvt_intree /w/touch/nvt_vendorfix $BD/
cp -r /w/panel/dsi_dcs_peek $BD/
{
echo "kernel build tree: $KO  release: $(cat $KO/include/config/kernel.release)"
echo "kernel source HEAD: $(git -C /src/linux log --oneline -1 2>/dev/null)"
for d in nvt_intree nvt_vendorfix dsi_dcs_peek; do
	echo "=== building $d"
	EXTRA=""
	[ $d = nvt_vendorfix ] && EXTRA="KBUILD_EXTRA_SYMBOLS=$BD/nvt_intree/Module.symvers"
	make -s -C /src/linux O=$KO ARCH=arm64 M=$BD/$d $EXTRA \
		KBUILD_MODPOST_WARN=1 W=1 modules > $BD/$d.log 2>&1 && st=0 || st=$?
	grep -v "^make\[" $BD/$d.log || true
	echo "--- make exit status $st"
	ls -la $BD/$d/*.ko 2>/dev/null || echo "NO .ko produced in $d"
done
} 2>&1 | tee /mo/build.log
cp $BD/*/*.ko /mo/
cd /mo && for k in *.ko; do echo "== $k"; modinfo ./$k | grep -E "^(vermagic|depends|description|parm|alias|name):"; done > /mo/modinfo.txt
cd /mo && sha256sum *.ko > SHA256SUMS
'
ls -la "$HERE/out"
