#!/bin/bash
# Builds out/rootfs.img: Debian 13 (trixie) arm64 for the phone's userdata partition.
#   base       mmdebstrap, minimal + systemd, ssh, WiFi and server tools
#   overlay    rootfs/overlay (network, USB rescue link, connsys service, watchdog)
#   modem      ../hw_port/modem/product package (modem + mobile data units, not enabled)
#   secrets    rootfs/secrets (authorized_keys, root password, WiFi network with a hashed key)
#   modules    in-tree modules of both kernel builds + ../radio_port modules (signed, uncompressed)
#   firmware   the phone's own vendor firmware and WiFi calibration, at the paths the driver uses
# The image is 4 GiB; the filesystem grows to the whole partition on first boot.
# Not re-run since the first install: the later additions were made on the live system and
# mirrored here, so treat a fresh image as untested until it has booted once.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
R="$HERE/.."
docker run --rm --privileged --platform linux/arm64 \
  -v "$HERE":/proj -v "$R/radio_port/out":/radio:ro -v "$R/camera_port/out":/camera:ro -v "$R/hw_port":/hw:ro -v mt6768_radio_src:/src \
  -v "$R/device_backups/redmi/mainline_prep_20261211":/stock:ro debian:trixie-slim bash -c '
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get -qq update && apt-get -qq install -y mmdebstrap e2fsprogs kmod >/dev/null
RF=/tmp/rootfs
mmdebstrap --variant=minbase --components=main,non-free-firmware --include=\
systemd-sysv,systemd-timesyncd,systemd-resolved,udev,libubootenv-tool,bsdextrautils,binutils,bluez,docker.io,docker-compose,python3,systemd-zram-generator,iperf3,mesa-utils,libegl1,libgles2,libgl1-mesa-dri,libgbm1,dbus,kmod,e2fsprogs,openssh-server,\
iproute2,iputils-ping,wpasupplicant,iw,wireless-regdb,ca-certificates,curl,wget,nano,less,\
procps,psmisc,sudo,htop,usbutils,i2c-tools,v4l-utils,ethtool,rsync,zstd,xz-utils,file,\
netcat-openbsd,dnsutils,tmux,apt-utils,locales,tzdata,iptables,pciutils,lm-sensors,gpiod,python3-numpy,python3-pil,python3-gi,gir1.2-gtk-4.0,gir1.2-adw-1,python3-opengl,ffmpeg,alsa-utils,evtest,qemu-system-arm \
  trixie $RF http://deb.debian.org/debian > /tmp/mmdebstrap.log 2>&1 || { tail -30 /tmp/mmdebstrap.log; exit 1; }
cp -a /proj/rootfs/overlay/. $RF/
chown -R 0:0 $RF/etc/systemd $RF/usr/local/sbin $RF/usr/local/bin $RF/usr/local/share $RF/etc/fstab $RF/etc/hostname $RF/etc/hosts $RF/etc/ssh/sshd_config.d
# secrets
install -d -m 700 $RF/root/.ssh
install -m 600 /proj/rootfs/secrets/authorized_keys $RF/root/.ssh/authorized_keys
install -m 600 /proj/rootfs/secrets/wpa_supplicant-wlan0.conf $RF/etc/wpa_supplicant/wpa_supplicant-wlan0.conf
echo "root:$(cat /proj/rootfs/secrets/root_password.txt)" | chroot $RF chpasswd
# modules for both kernels, uncompressed: the first working one (/src/out/linux, modules in
# /radio/modules) and the server kernel (/src/out/linux-srv, /radio/modules-srv). The in-tree
# ones are staged by kernel_srv_build.sh / "make modules_install" in the mt6768-radio-build image.
mkdir -p $RF/lib/modules
for v in "" "-srv"; do
	[ -d /src/out/linux$v ] || continue
	KREL=$(cat /src/out/linux$v/include/config/kernel.release)
	S=/src/out/intree_modules; [ -n "$v" ] && S=/src/out/intree_modules_srv
	[ -d $S/lib/modules/$KREL ] || { echo "no staged modules for $KREL"; continue; }
	cp -a $S/lib/modules/$KREL $RF/lib/modules/
	mkdir -p $RF/lib/modules/$KREL/extra
	for f in /radio/modules$v/*.ko.gz; do gunzip -c $f > $RF/lib/modules/$KREL/extra/$(basename ${f%.gz}); done
	find $RF/lib/modules/$KREL -name "*.ko.gz" -exec gunzip -f {} \;
	rm -f $RF/lib/modules/$KREL/build $RF/lib/modules/$KREL/source
	depmod -b $RF $KREL
done
install -m 755 /radio/wmt_loader $RF/usr/local/bin/wmt_loader
install -m 755 /radio/stpbt_bridge $RF/usr/local/bin/stpbt_bridge
# camera modules of the server kernel: outside /lib/modules, loaded by camera-up (camera.timer)
CREL=$(cat /src/out/linux-srv/include/config/kernel.release)
mkdir -p $RF/usr/local/lib/camera/$CREL
cp /camera/modules-srv/*.ko $RF/usr/local/lib/camera/$CREL/
# main and macro sensors (used only by a device tree that has them: boot-hw.img)
cp /hw/cam_s5kgm1/out/s5kgm1.ko /hw/cam_uw_macro/out/gc02m1.ko /hw/cam_uw_macro/out/s5k4h7.ko $RF/usr/local/lib/camera/$CREL/
# our I2C bus driver (i2c2-4 in the boot-hw-perm tree; camera-up loads it first) and the focus coil
# driver (loaded only by a tree with the coil node, none installed yet)
cp /hw/i2c/out/i2c-mt6768.ko /hw/cam_integ/out/dw9719.ko $RF/usr/local/lib/camera/$CREL/
# fuel gauge and touchscreen modules, loaded by hw-up (hw-up.timer), one guard flag per group
mkdir -p $RF/usr/local/lib/hw/$CREL/gauge $RF/usr/local/lib/hw/$CREL/touch
cp /hw/gauge/out/mt6358_fg_lite.ko $RF/usr/local/lib/hw/$CREL/gauge/
cp /hw/display/out/novatek-nvt-ts-core.ko /hw/display/out/novatek-nvt-ts-spi.ko $RF/usr/local/lib/hw/$CREL/touch/
mkdir -p $RF/usr/local/lib/hw/$CREL/pmic_rst
cp /hw/pmic_rst/out/pmic_rst.ko $RF/usr/local/lib/hw/$CREL/pmic_rst/
mkdir -p $RF/usr/local/lib/hw/$CREL/imu
cp /hw/sensors/out/inv_sensors_timestamp.ko /hw/sensors/out/inv-icm42600.ko /hw/sensors/out/inv-icm42600-spi.ko $RF/usr/local/lib/hw/$CREL/imu/
# modem and mobile data (../hw_port/modem/product, package built by its package.sh): files for the
# server kernel in /usr/local/lib/modem/$CREL, units modem.timer/modem.service/mobile-data.service
# installed but NOT enabled (the user enables them). The NV copy (/var/lib/modem/nv-copy) is made on
# the phone by nvcopy.sh, never here.
if [ -x /hw/modem/product/out/pkg/install.sh ]; then sh /hw/modem/product/out/pkg/install.sh --root $RF --kernel $CREL; else echo "no modem package (hw_port/modem/product/package.sh)"; fi
install -m 755 /proj/tools/devmem $RF/usr/local/bin/devmem
mkdir -p $RF/lib/firmware $RF/data/nvram/APCFG/APRDEB $RF/data/misc/wifi
cp /stock/vendor_firmware/* $RF/lib/firmware/
# the name the in-tree touch driver asks for (panel tianma,tl065fvxm03-01)
cp /stock/vendor_firmware/novatek_ts_fw.bin $RF/lib/firmware/nt36672a_tl065fvxm03_01.bin
cp /stock/nvdata_aprdeb/aprdeb/WIFI /stock/nvdata_aprdeb/aprdeb/WIFI_CUSTOM /stock/nvdata_aprdeb/aprdeb/BT_Addr $RF/data/nvram/APCFG/APRDEB/
# system setup
echo "en_US.UTF-8 UTF-8" > $RF/etc/locale.gen; chroot $RF locale-gen >/dev/null; echo "LANG=C.UTF-8" > $RF/etc/default/locale
ln -sf /usr/share/zoneinfo/Europe/Kyiv $RF/etc/localtime
ln -sf /run/systemd/resolve/stub-resolv.conf $RF/etc/resolv.conf
: > $RF/etc/machine-id
chroot $RF systemctl enable systemd-networkd systemd-resolved systemd-timesyncd ssh usb-gadget connsys wpa_supplicant@wlan0 serial-getty@ttyGS0 boot-confirm.timer battery-care hwlog.timer hw-up.timer hw-up-touch.timer hw-up-imu.service backlight-dim pmic-cold-reset bluetooth-bridge bluetooth thermal-guard camera.timer 2>&1 | grep -v "^Created symlink" || true
chroot $RF systemctl mask systemd-networkd-wait-online.service 2>&1 | grep -v "^Created symlink" || true
date -u +"built %Y-%m-%d %H:%M UTC, kernel $KREL" > $RF/etc/merlin-release
du -sh $RF | cut -f1; ls $RF/lib/modules/$KREL/extra; find $RF/lib/modules/$KREL -name "*.ko" | wc -l
rm -f /proj/out/rootfs.img
mkfs.ext4 -q -L rootfs -d $RF /proj/out/rootfs.img 4G
ls -la /proj/out/rootfs.img
'
