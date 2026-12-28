# Detailed Installation Guide — Redmi Note 9 (`merlin`, MT6768 Mainline Linux)

This guide covers building the **mainline TF-A + U-Boot bootchain**, **Linux 7.4-rc5 kernel**, **MediaTek CONNSYS WiFi/BT modules**, **all hardware drivers & DTBOs (cameras, LTE modem, fuel gauge, IMU, NFC, IR)**, **rescue initramfs**, and **Debian 13 rootfs**, plus flashing and rolling back to Stock Android.

> **Critical Safety Rule:** The Redmi Note 9 is a single-slot (A-only) device. Installing Debian flashes `lk`, `tee1`, `boot`, and reformats `userdata` (erasing Android). **Back up all stock partitions first** (`lk`, `tee1`, `boot`, `dtbo`, `preloader`, `nvram`, `nvdata`, `persist`, `protect1`, `protect2`). **Never modify `nvram`, `nvdata`, `persist`, or `protect*` (IMEI & calibration).**

---

## Prerequisites

- **Xiaomi Redmi Note 9 (`merlin`, MediaTek MT6768 / Helio G85)** with **unlocked bootloader** and preloader `<= 2023` (required for `lkpatcher --cert-bypass wrap`)
- Host PC/Mac with **Docker**, `fastboot`, [`mtkclient`](https://github.com/bkerler/mtkclient) (for BROM backup/unbrick), `python3`, `git`
- USB-C data cable

---

## 1. Build the Docker Toolchain Container

```bash
docker build --platform linux/arm64 -t mt6768-radio-build .
docker volume create mt6768_radio_src
```

---

## 2. Back Up Stock Partitions & Extract Firmware from Your Phone

No proprietary MediaTek/Xiaomi firmware blobs are distributed in this repo. Extract them from **your own** phone before flashing (via `mtkclient` or rooted Android):

```bash
mkdir -p ~/redmi_stock_backup/{partitions,firmware,nvdata_aprdeb}

# Dump stock partitions (using mtkclient or rooted adb):
# Required for rollback & bootchain wrapping: lk.img, tee1.img, boot.img, dtbo.img, preloader_raw.img
# Recommended backup (NEVER write): nvram.img, nvdata.img, persist.img, protect1.img, protect2.img, md1img.img

# Pull WiFi/BT/touch firmware from stock /vendor/firmware/:
#   WIFI_RAM_CODE_6768, ROMv4_be_patch_*.bin, soc1_0_*
#   nt36672a_tl065fvxm03_01.bin
# Pull WiFi NVRAM calibration:
#   /mnt/vendor/nvdata/APCFG/APRDEB/WIFI
```

---

## 3. Clone Upstream Kernel & CONNSYS Baseline into Docker Volume

```bash
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src mt6768-radio-build bash -c '
set -e
# 1. Mainline MT6768 Linux 7.4 kernel (cleanup branch)
git clone --depth=1 -b cleanup https://github.com/mt6768-mainline/linux.git /src/linux
'
```

For the **MediaTek CONNSYS WiFi/BT driver forward-port (`radio_port/`)**:
- Stage the GPL 4.14 `drivers/misc/mediatek/{connectivity,btif}` tree from crDroid 14.0 (`merlin`) + `radio_port/refs/lancelot-*.patch` into `/src/port` inside `mt6768_radio_src`.
- `radio_port/modules_build.sh` automatically layers `Kbuild`, `compat/`, `shim/`, and `fixups/port74.py` on top to compile all 5 kernel modules (`wifiport_shim`, `btif`, `wmt_drv`, `wmt_chrdev_wifi`, `wlan_drv_gen4m`) + `wmt_loader` + `stpbt_bridge` against Linux 7.4!

---

## 4. Build Bootchain (TF-A + U-Boot), Kernel, Drivers & DTBs

### 4.1 Bootchain (`tee1` + `lk`)
Point `boot/bootchain_build.sh` (`BK=...`) to your stock `partitions/` backup (`tee1.img` and `lk.img`), then run:
```bash
./boot/bootchain_build.sh
# Clones mt6768-mainline/{u-boot,arm-trusted-firmware,atftools} + R0rt1z2/lkpatcher
# Outputs: boot/out/atfsign.img (for tee1) and boot/out/uboot.img (for lk)
```

### 4.2 Mainline Server Kernel (`7.4-rc5`) + Modules
```bash
./boot/kernel_srv_build.sh         # -> boot/out/srv/Image.gz + in-tree modules
./radio_port/modules_build.sh srv  # -> radio_port/out/ (5 CONNSYS WiFi/BT modules + wmt_loader)
./radio_port/dtb_build.sh          # -> base CONNSYS DTB
```

### 4.3 Full Hardware DTBs & Out-of-Tree Drivers
```bash
./hw_port/build_hw_dtb.sh          # Cameras (front/depth/main/macro/uw), NFC
./hw_port/build_perm_dtb.sh        # + CSI-2 mux, i2c-mt6768, IR TX, ICM-40607 IMU
```
Optional subsystem module builds (see each directory's `NOTES.md` / `README.md`):
- **Cameras (ISP30/SENINF + sensors):** `camera_port/scripts/build_modules.sh`, `hw_port/cam_s5kgm1/build.sh`, `hw_port/cam_uw_macro/scripts/build_modules.sh`, `hw_port/i2c/`
- **Fuel Gauge (`mt6358_fg_lite`):** `hw_port/gauge/scripts/build.sh`
- **4G LTE Modem (`mdctl`/`mdldr`/`mdfsd`/`mdrpcd` + TF-A PCCIF):** `hw_port/modem/product/README.md`

### 4.4 Rescue Initramfs, Android `boot.img` & Debian 13 Rootfs
Configure your SSH keys & WiFi credentials first:
```bash
cp -r boot/rootfs/secrets.example boot/rootfs/secrets
chmod 700 boot/rootfs/secrets
# Edit boot/rootfs/secrets/{authorized_keys,wpa_supplicant-wlan0.conf,root_password.txt}
```
Then build:
```bash
./boot/initramfs_build.sh          # -> boot/out/initramfs.cpio.gz (Alpine RAM rescue)
./boot/bootimg_build.sh srv hw     # -> boot/out/srv/boot-hw-perm.img (or: srv hw-modem for 4G LTE)
./boot/rootfs_build.sh             # -> boot/out/rootfs.img (Debian 13 arm64 rootfs)
```

---

## 5. Flash Bootchain, Test via RAM Boot, and Install Debian

1. **Flash TF-A and U-Boot** (leaves U-Boot in `dev` profile — stops in fastboot on every reset):
   ```bash
   ./boot/flash_bootchain.sh
   ```
2. **Test kernel + Alpine rescue from RAM** (writes nothing to `boot` or `userdata`):
   ```bash
   ./boot/boot_ram.sh
   ./boot/pssh 'uname -a; lsblk'
   ```
3. **Flash Debian rootfs & permanent `boot` image:**
   ```bash
   fastboot flash userdata boot/out/rootfs.img
   fastboot flash boot boot/out/srv/boot-hw-perm.img
   ```
4. **Enable autonomous boot with 3-try fastboot failsafe:**
   ```bash
   ./boot/uboot_env_setup.sh auto
   fastboot continue
   ```
   On first boot, expand `userdata` (`resize2fs /dev/disk/by-partlabel/userdata`) and copy your extracted `/vendor/firmware/*` and `WIFI` NVRAM file into `/lib/firmware/` and `/data/nvram/APCFG/APRDEB/WIFI`.
   `boot-confirm.timer` resets U-Boot's `boot_try=0` once SSH + USB/WiFi are healthy; if 3 boots ever fail in a row, U-Boot drops automatically back to fastboot!

---

## 6. Install Touch Dashboard + Terminal UI & Persistent 4.10V Battery Care

On the booted Redmi Note 9:

```bash
apt-get update && apt-get install -y python3-pil python3-pyte fonts-dejavu-core fonts-dejavu-mono

install -m 755 ui/merlin-ui.py /usr/local/sbin/merlin-ui.py
install -m 644 ui/merlin-ui.service /etc/systemd/system/merlin-ui.service
install -m 644 ui/battery-care.timer /etc/systemd/system/battery-care.timer
install -m 644 ui/60-battery-care.rules /etc/udev/rules.d/60-battery-care.rules

systemctl disable --now getty@tty1.service screen-idle.service
udevadm control --reload-rules
systemctl daemon-reload
systemctl enable --now merlin-ui.service battery-care.timer
```

> **Why `battery-care.timer` + `60-battery-care.rules` matter:** `SMB1351` resets `constant_charge_voltage` back to `4.40V` whenever USB is unplugged/replugged. The timer + udev rule keep it locked at `4.10V` automatically for 24/7 operation.

### Optional: Automatic WiFi Failover Hotspot
```bash
nmcli con modify home-wifi connection.autoconnect yes connection.autoconnect-priority 20
nmcli con add type wifi ifname wlan0 con-name "FallbackHotspot" ssid "YOUR_HOTSPOT" \
  wifi-sec.key-mgmt wpa-psk wifi-sec.psk "YOUR_PASSWORD" \
  802-11-wireless.hidden yes connection.autoconnect yes connection.autoconnect-priority 15
```

---

## Known Quirks & Rolling Back to Stock Android

- **Watchdog reboot:** Rebooting relies on the hardware watchdog (`watchdog.stop_on_reboot=0` on cmdline + `RuntimeWatchdogSec` in systemd).
- **Backlight vs `fb0` blank:** Toggle only `/sys/class/backlight/ktd3137-backlight/brightness` (`0` / `400`); do **not** blank `/dev/fb0` or the in-cell Novatek touchscreen stops waking.
- **Enter U-Boot fastboot anytime:** Run `reboot-fastboot` from Debian, or clear U-Boot env at the last 16 KiB of `dtbo`.
- **Full rollback to Stock Android:** See [`boot/rescue/`](boot/rescue/) (`restore_stock_from_linux.sh`, `restore_stock_fastboot.sh`, `restore_stock_brom.sh`).
