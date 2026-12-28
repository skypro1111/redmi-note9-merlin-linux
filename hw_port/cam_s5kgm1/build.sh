#!/bin/bash
# Build s5kgm1.ko against the finished server kernel build (read-only use of
# /src/linux and /src/out/linux-srv: only an M= external module build).
# Run on the Mac:  ./build.sh        -> out/s5kgm1.ko, build.log
# The cci_* symbols are resolved against the Module.symvers of camera_port's
# sensor build (v4l2-cci.ko), read only.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/out"
python3 "$HERE/tools/gen_tables.py" "$HERE/ref/s5kgm1sp_mipiraw_sensor.c" "$HERE/driver/s5kgm1_tables.h"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/w \
	mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv
BD=/src/agents/cam_s5kgm1/build
SYM=/src/camera/build-srv/sensors/Module.symvers
rm -rf $BD && mkdir -p $BD
cp /w/driver/Kbuild /w/driver/s5kgm1.c /w/driver/s5kgm1_tables.h $BD/
EXTRA=""; [ -f $SYM ] && EXTRA="KBUILD_EXTRA_SYMBOLS=$SYM" || EXTRA="KBUILD_MODPOST_WARN=1"
echo "=== make M=$BD O=$KO $EXTRA W=1"
make -C /src/linux O=$KO ARCH=arm64 M=$BD $EXTRA W=1 modules 2>&1 | grep -v "^make\["
ls -la $BD/*.ko
modinfo $BD/s5kgm1.ko | grep -E "^(vermagic|depends|alias|parm|description|license)"
/src/linux/scripts/checkpatch.pl --no-tree --strict -f $BD/s5kgm1.c 2>&1 | tail -25 || true
cp $BD/s5kgm1.ko /w/out/
md5sum /w/out/s5kgm1.ko
' 2>&1 | tee "$HERE/build.log"
