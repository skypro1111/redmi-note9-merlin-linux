#!/bin/bash
# Build i2c-mt6768.ko against the finished server kernel build (read-only use of
# /src/linux and /src/out/linux-srv: only an M= external module build is run).
# Run on the Mac: scripts/build.sh      -> out/i2c-mt6768.ko, out/build.log
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/w \
	mt6768-radio-build bash -c '
set -e
BD=/src/agents/i2c/build
rm -rf $BD && mkdir -p $BD
cp /w/driver/Kbuild /w/driver/i2c-mt6768.c $BD/
{
echo "# i2c-mt6768 against /src/out/linux-srv ($(cat /src/out/linux-srv/include/config/kernel.release)), $(date -u +%FT%TZ)"
echo "# make -C /src/linux O=/src/out/linux-srv ARCH=arm64 M=$BD KBUILD_MODPOST_WARN=1 W=1 modules"
make -C /src/linux O=/src/out/linux-srv ARCH=arm64 M=$BD \
	KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\["
ls -la $BD/*.ko
cp $BD/i2c-mt6768.ko /w/out/
modinfo /w/out/i2c-mt6768.ko | grep -E "^(vermagic|alias|parm|name|depends)"
echo "# md5: $(md5sum /w/out/i2c-mt6768.ko | cut -d" " -f1)  warnings: $(grep -c -i "warning" /w/out/build.log 2>/dev/null || true)"
} 2>&1 | tee /w/out/build.log
/src/linux/scripts/checkpatch.pl --no-tree -f --strict --ignore LONG_LINE,LINUX_VERSION_CODE,SPDX_LICENSE_TAG /w/driver/i2c-mt6768.c 2>/dev/null | tail -25 || true
'
