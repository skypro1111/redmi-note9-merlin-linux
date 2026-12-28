#!/bin/bash
# Build the two out-of-tree modules of this directory against the running server kernel
# (/src/out/linux-srv in the Docker volume mt6768_radio_src). Only an external module build
# (M=) is run; the kernel tree is not changed. Sources are copied to /src/agents/audio/build/.
# Run on the Mac:  ./build.sh      Result: out/*.ko and build.log here.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/cp:ro -v "$HERE/out":/mo \
	mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv; BD=/src/agents/audio/build
for d in mt6358_accdet mt6358_audprobe; do
	rm -rf $BD/$d && mkdir -p $BD/$d
	cp /cp/$d/*.c /cp/$d/Makefile $BD/$d/
	echo "=== building $d against $KO ($(cat $KO/include/config/kernel.release))"
	make -s -C /src/linux O=$KO ARCH=arm64 M=$BD/$d KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | { grep -v "^make\[" || true; }
	ls -la $BD/$d/*.ko
	strings $BD/$d/$d.ko | grep -E "^(vermagic|depends|description|import_ns)=" || true
	cp $BD/$d/*.ko /mo/
done' 2>&1 | tee "$HERE/build.log"
