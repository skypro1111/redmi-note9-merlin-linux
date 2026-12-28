#!/bin/bash
# Builds the mt6768-mainline boot chain for the Redmi Note 9 (merlin) from the
# project's sources, in Docker. Nothing here touches the phone.
#
#   TF-A   -> bl31.bin, packed into this phone's own tee1 image  -> out/atfsign.img (for partition tee1)
#   U-Boot -> u-boot.bin, put in place of LK in this phone's lk  -> out/uboot.img   (for partition lk)
#
# Both images are made from the stock tee1.img / lk.img dumped from this very
# phone (device_backups/redmi/mainline_prep_20261211/partitions), with
# lkpatcher's "wrap" certificate bypass, which needs a preloader from 2023 or
# older (this phone: 2022-03-24).
# Sources live in the Docker volume mt6768_radio_src under /src/boot.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
BK="$HERE/../device_backups/redmi/mainline_prep_20261211/partitions"
mkdir -p "$HERE/out"
docker build --platform linux/arm64 -q -t mt6768-boot-build - <<'DOCKER'
FROM mt6768-radio-build
RUN apt-get update && apt-get install -y --no-install-recommends swig python3-dev python3-setuptools python3-pip python3-venv libgnutls28-dev uuid-dev xxd && rm -rf /var/lib/apt/lists/*
DOCKER
docker run --rm --platform linux/arm64 --name mainline_bootchain \
  -v mt6768_radio_src:/src -v "$HERE":/proj -v "$BK":/stock:ro mt6768-boot-build bash -c '
set -e
git config --global --add safe.directory "*"
mkdir -p /src/boot && cd /src/boot
[ -d u-boot ]    || git clone -q --depth 1 https://github.com/mt6768-mainline/u-boot.git
[ -d tfa ]       || git clone -q --depth 1 https://github.com/mt6768-mainline/arm-trusted-firmware.git tfa
[ -d atftools ]  || git clone -q --depth 1 https://github.com/mt6768-mainline/atftools.git
[ -d lkpatcher ] || git clone -q --depth 1 https://github.com/R0rt1z2/lkpatcher.git
[ -d venv ] || python3 -m venv venv
. venv/bin/activate
pip install -q ./lkpatcher

echo "=== TF-A"
make -C tfa PLAT=mt6768 DEBUG=1 CROSS_COMPILE=aarch64-linux-gnu- bl31 -j"$(nproc)" > /src/boot/tfa.log 2>&1 || { tail -30 /src/boot/tfa.log; exit 1; }
ls -la tfa/build/mt6768/debug/bl31.bin
bash atftools/pack-atf /stock/tee1.img tfa/build/mt6768/debug/bl31.bin /proj/out/atfsign.img

echo "=== U-Boot"
make -C u-boot ARCH=arm CROSS_COMPILE=aarch64-linux-gnu- O=/src/boot/u-boot-out merlin_defconfig > /src/boot/uboot.log 2>&1
make -C u-boot ARCH=arm CROSS_COMPILE=aarch64-linux-gnu- O=/src/boot/u-boot-out -j"$(nproc)" >> /src/boot/uboot.log 2>&1 || { tail -30 /src/boot/uboot.log; exit 1; }
ls -la u-boot-out/u-boot.bin
python3 -m lkpatcher /stock/lk.img --replace-partition lk u-boot-out/u-boot.bin --cert-bypass wrap -o /proj/out/uboot.img

echo "=== result"
for d in u-boot tfa atftools lkpatcher; do echo "$d $(git -C $d log -1 --format="%H %ad" --date=short)"; done | tee /proj/out/SOURCES.txt
ls -la /proj/out; md5sum /proj/out/*.img | tee /proj/out/MD5SUMS
'
