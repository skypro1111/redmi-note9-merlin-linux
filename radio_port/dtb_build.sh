#!/bin/bash
# Compiles mt6768-xiaomi-merlin-connsys.dtso and merges it onto the merlin
# device tree that kernel_build.sh produced. Result, in the Docker volume:
#   /src/out/radio_dtb/mt6768-xiaomi-merlin-connsys.dtbo
#   /src/out/radio_dtb/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys.dtb
# and a copy of both in out/ next to this script.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/proj mt6768-radio-build bash -c '
set -e
K=/src/linux; D=$K/arch/arm64/boot/dts; O=/src/out/radio_dtb; mkdir -p $O
B=mt6768-xiaomi-merlin-nt36672a-ktd3137
cpp -nostdinc -I $K/include -I $D -I $K/scripts/dtc/include-prefixes -undef -D__DTS__ -x assembler-with-cpp \
    /proj/mt6768-xiaomi-merlin-connsys.dtso | dtc -@ -W no-avoid_default_addr_size -I dts -O dtb -o $O/mt6768-xiaomi-merlin-connsys.dtbo -
fdtoverlay -i /src/out/linux/arch/arm64/boot/dts/mediatek/$B.dtb -o $O/$B-connsys.dtb $O/mt6768-xiaomi-merlin-connsys.dtbo
cp $O/mt6768-xiaomi-merlin-connsys.dtbo $O/$B-connsys.dtb /proj/out/
ls -la $O/*.dtbo $O/$B-connsys.dtb
'
