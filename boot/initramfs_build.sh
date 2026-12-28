#!/bin/bash
# Builds out/initramfs.cpio.gz: a small Alpine userspace for the first boots of
# the mainline kernel, with the radio modules, firmware and tools inside.
#   base      Alpine 3.19 aarch64: busybox, iw, wpa_supplicant, dropbear
#   overlay   initramfs/ next to this script (init, USB gadget, radio-up)
#   modules   ../radio_port/out/modules   (run ../radio_port/modules_build.sh first)
#   firmware  the phone's own vendor firmware from device_backups
#   NVRAM     the phone's own WiFi calibration file, where the driver looks for it
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
R="$HERE/.."
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
  -v "$HERE":/proj -v "$R/radio_port/out":/radio:ro \
  -v "$R/device_backups/redmi/mainline_prep_20261211":/stock:ro alpine:3.19 sh -c '
set -e
[ "$(uname -m)" = aarch64 ] || { echo "need an arm64 container"; exit 1; }
RF=/tmp/rootfs; mkdir -p $RF
apk -q --root $RF --initdb --keys-dir /etc/apk/keys --repositories-file /etc/apk/repositories \
    add alpine-baselayout busybox busybox-extras iw wpa_supplicant dropbear dropbear-scp
cp -a /proj/initramfs/. $RF/
ln -sf /bin/busybox $RF/sbin/init
mkdir -p $RF/lib/modules/radio $RF/lib/firmware $RF/data/nvram/APCFG/APRDEB $RF/data/misc/wifi $RF/root
for f in /radio/modules/*.ko.gz; do gunzip -c $f > $RF/lib/modules/radio/$(basename ${f%.gz}); done
cp /radio/wmt_loader $RF/usr/local/bin/ && chmod 755 $RF/usr/local/bin/wmt_loader
cp /stock/vendor_firmware/* $RF/lib/firmware/
cp /stock/nvdata_aprdeb/aprdeb/WIFI /stock/nvdata_aprdeb/aprdeb/WIFI_CUSTOM $RF/data/nvram/APCFG/APRDEB/
sed -i "s#^root:[^:]*:#root::#" $RF/etc/shadow
cd $RF && find . | cpio -o -H newc 2>/dev/null | gzip -9 > /proj/out/initramfs.cpio.gz
ls -la /proj/out/initramfs.cpio.gz; du -sh $RF; ls $RF/lib/modules/radio $RF/lib/firmware | head -40
'
