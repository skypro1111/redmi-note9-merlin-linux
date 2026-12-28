#!/bin/bash
# Build s5k4h7.ko and gc02m1.ko against the finished server kernel build
# (/src/out/linux-srv, read only: only an M= external module build runs there).
# Build directory in the Docker volume: /src/agents/cam_uw_macro/build.
# The cci_* symbols come from camera_port's v4l2-cci.ko; its Module.symvers
# (/src/camera/build-srv/sensors) is passed so that modpost resolves them.
# Run on the Mac: scripts/build_modules.sh      -> out/*.ko, out/build.log
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src \
	-v "$HERE":/w mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv
BD=/src/agents/cam_uw_macro/build
SYM=/src/camera/build-srv/sensors/Module.symvers
[ -f $SYM ] || { echo "missing $SYM (build camera_port sensors for srv first)"; exit 1; }
rm -rf $BD && mkdir -p $BD
cp /w/drivers/*.c /w/drivers/Kbuild $BD/
{
echo "=== $(date -u +%FT%TZ) kernel $(cat $KO/include/config/kernel.release)"
make -C /src/linux O=$KO ARCH=arm64 M=$BD KBUILD_EXTRA_SYMBOLS=$SYM \
	KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\["
echo "=== result"
ls -la $BD/*.ko
for m in $BD/*.ko; do
	echo "--- $(basename $m)"
	modinfo $m | grep -E "^(vermagic|depends|alias|description|license):"
done
echo "=== symbols the modules need from v4l2-cci.ko"
for m in $BD/*.ko; do
	echo "$(basename $m): $(nm -u $m | grep -E "cci_" | awk "{print \$2}" | tr "\n" " ")"
done
} 2>&1 | tee /w/out/build.log
cp $BD/*.ko /w/out/
md5sum /w/out/*.ko | tee -a /w/out/build.log
'
