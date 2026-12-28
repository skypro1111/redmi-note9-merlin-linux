#!/bin/bash
# Build the out-of-tree camera modules against the finished mainline build (read-only use of
# /src/linux and /src/out/linux: only an M= external module build is run there).
# Run on the Mac:  scripts/build_modules.sh [subdir ...]     (default: all dirs under drivers/)
# KO=/src/out/linux-srv scripts/build_modules.sh   builds for the server kernel, into
# /src/camera/build-srv/ and out/modules-srv/ here (plain .ko files, to be loaded by hand).
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
SUB="${*:-$(cd "$HERE/drivers" && ls -d */ | tr -d /)}"
KO="${KO:-/src/out/linux}"; SFX=""; [ "$KO" = /src/out/linux ] || SFX="-${KO##*-}"
mkdir -p "$HERE/out/modules$SFX"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/cp:ro -v "$HERE/out/modules$SFX":/mo \
	-e SUB="$SUB" -e KO="$KO" -e BD="/src/camera/build$SFX" mt6768-radio-build bash -c '
set -e
for d in $SUB; do
	rm -rf $BD/$d && mkdir -p $BD/$d
	cp -r /cp/drivers/$d/. $BD/$d/
	echo "=== building $d"
	make -s -C /src/linux O=$KO ARCH=arm64 M=$BD/$d \
		KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\[" | tail -${TAIL:-60}
	ls -la $BD/$d/*.ko 2>/dev/null || echo "NO .ko produced in $d"
	cp $BD/$d/*.ko /mo/ 2>/dev/null || true
done'
