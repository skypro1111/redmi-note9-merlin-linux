#!/bin/bash
# Development loop: sync src/ into the volume and build, keep going on errors.
# Output: out/dev.log . Not the evidence build (that is build.sh).
HERE="$(cd "$(dirname "$0")" && pwd)"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w \
	mt6768-radio-build bash -c '
KO=/src/out/linux-srv
BD=/src/agents/modem/ccci/build
mkdir -p $BD
rsync -a --delete --exclude="*.o" --exclude="*.ko" --exclude="*.cmd" --exclude="*.mod*" --exclude="Module.symvers" --exclude="modules.order" --exclude=".*" /w/src/ $BD/ 2>/dev/null || { rm -rf $BD; mkdir -p $BD; cp -a /w/src/. $BD/; }
make -k -j8 -C /src/linux O=$KO ARCH=arm64 M=$BD KBUILD_MODPOST_WARN=1 modules > /w/out/dev.log 2>&1
echo "exit=$?" >> /w/out/dev.log
'
L="$HERE/out/dev.log"
echo "errors: $(grep -c "error:" "$L")  warnings: $(grep -c "warning:" "$L")  $(tail -1 "$L")"
