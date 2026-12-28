#!/bin/bash
# Build the two modules of this directory against the finished server kernel build
# (/src/out/linux-srv, read only: only M= external module builds run there):
#   drivers/vcm      -> out/dw9719.ko       focus coil of the main camera (mainline file + dw9719.diff)
#   drivers/mtk-isp  -> out/mtk-seninf.ko   camera_port's seninf + the di_filter parameter
#                                           (seninf-di-filter.diff; mtk-camsv is built too but not
#                                           copied: its source is unchanged)
# Build directory in the Docker volume: /src/agents/cam_integ/build.
# The cci_* symbols of dw9719 come from camera_port's v4l2-cci.ko; its Module.symvers
# (/src/camera/build-srv/sensors) is passed so that modpost resolves them.
# Run on the Mac: scripts/build_modules.sh      -> out/*.ko, out/build.log
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src \
	-v "$HERE":/w mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv
BD=/src/agents/cam_integ/build
SYM=/src/camera/build-srv/sensors/Module.symvers
[ -f $SYM ] || { echo "missing $SYM (build camera_port sensors for srv first)"; exit 1; }
rm -rf $BD && mkdir -p $BD/vcm $BD/mtk-isp
cp /w/drivers/vcm/dw9719.c /w/drivers/vcm/Kbuild $BD/vcm/
cp /w/drivers/mtk-isp/*.c /w/drivers/mtk-isp/*.h /w/drivers/mtk-isp/Kbuild $BD/mtk-isp/
{
echo "=== $(date -u +%FT%TZ) kernel $(cat $KO/include/config/kernel.release)"
echo "=== vcm"
make -C /src/linux O=$KO ARCH=arm64 M=$BD/vcm KBUILD_EXTRA_SYMBOLS=$SYM W=1 modules 2>&1 | grep -v "^make\["
echo "=== mtk-isp"
make -C /src/linux O=$KO ARCH=arm64 M=$BD/mtk-isp KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\["
echo "=== result"
for m in $BD/vcm/dw9719.ko $BD/mtk-isp/mtk-seninf.ko; do
	ls -la $m
	modinfo $m | grep -E "^(vermagic|depends|alias|parm|description|license):"
done
echo "=== symbols dw9719.ko needs from v4l2-cci.ko: $(nm -u $BD/vcm/dw9719.ko | grep cci_ | awk "{print \$2}" | tr "\n" " ")"
echo "=== checkpatch (changed files)"
/src/linux/scripts/checkpatch.pl --no-tree --strict -f $BD/vcm/dw9719.c 2>&1 | tail -4 || true
/src/linux/scripts/checkpatch.pl --no-tree --strict -f $BD/mtk-isp/mtk_seninf.c 2>&1 | tail -4 || true
} 2>&1 | tee /w/out/build.log
cp $BD/vcm/dw9719.ko $BD/mtk-isp/mtk-seninf.ko /w/out/
md5sum /w/out/*.ko | tee -a /w/out/build.log
'
