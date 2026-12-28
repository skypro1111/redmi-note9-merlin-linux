#!/bin/bash
# Builds an Android boot image (format v2) that U-Boot's Android boot method loads from the
# phone's `boot` partition: kernel + rescue ramdisk (skipped at boot) + device tree + cmdline.
#   ./bootimg_build.sh                  out/Image.gz      -> out/boot.img       first working kernel
#   ./bootimg_build.sh srv              out/srv/Image.gz  -> out/srv/boot.img   server kernel
#   ./bootimg_build.sh srv camera       same kernel, device tree with the cameras
#                                       (../camera_port/scripts/build_dtbo.sh) -> out/srv/boot-camera.img
#   ./bootimg_build.sh srv hw           same kernel, the full hardware tree -> out/srv/boot-hw-perm.img
#   ./bootimg_build.sh srv hw-modem     same, plus the modem nodes (192 MiB reserved) -> out/srv/boot-hw-perm-modem.img
HERE="$(cd "$(dirname "$0")" && pwd)"
SUB=""; [ "$1" = srv ] && SUB="srv/"
VAR=""; [ "$2" = camera ] && VAR="-camera"
# hw: the tree of ../hw_port/build_perm_dtb.sh (all cameras with the front/ultrawide switch, NFC, IR,
# i2c2-4 on our i2c-mt6768.ko) -> out/srv/boot-hw-perm.img
[ "$2" = hw ] && VAR="-hw-perm"
# hw-modem: the same tree + the modem reservations and CCCI nodes (../hw_port/modem/product/build_boot.sh
# builds and checks the same image from the boot-hw-perm.img in use) -> out/srv/boot-hw-perm-modem.img
[ "$2" = hw-modem ] && VAR="-hw-perm-modem"
docker run --rm --platform linux/arm64 -e SUB="$SUB" -e VAR="$VAR" -v "$HERE/out":/o debian:trixie-slim bash -c '
set -e; apt-get -qq update >/dev/null; apt-get -qq install -y mkbootimg >/dev/null 2>&1
mkbootimg --header_version 2 --kernel /o/${SUB}Image.gz --ramdisk /o/initramfs.cpio.gz \
  --dtb /o/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset${VAR}.dtb \
  --base 0x10000000 --kernel_offset 0x8000 --ramdisk_offset 0x1000000 --second_offset 0xf00000 \
  --tags_offset 0x100 --dtb_offset 0x1f00000 --pagesize 2048 \
  --cmdline "console=tty0 rdinit=/none root=PARTLABEL=userdata rootwait rw loglevel=4 watchdog.stop_on_reboot=0 clk_ignore_unused pd_ignore_unused" \
  -o /o/${SUB}boot${VAR}.img
ls -la /o/${SUB}boot${VAR}.img; md5sum /o/${SUB}boot${VAR}.img'
