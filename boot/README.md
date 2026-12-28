# Native Debian server on the Redmi Note 9 (merlin, MT6768)

State on 2026-12-11: the phone boots Debian 13 by itself from its own flash,
on a mainline 7.4-rc kernel, with WiFi from our port of the MediaTek driver,
Docker and KVM. Android is not bootable until the stock partitions are put
back (see "Going back to Android").

## What is on the phone

| Partition | Content now | Stock copy |
|---|---|---|
| `lk` | U-Boot 2027.01-rc1 (`out/uboot.img`) | `device_backups/redmi/mainline_prep_20261211/partitions/lk.img` |
| `tee1` | mainline TF-A (`out/atfsign.img`) | `…/tee1.img` |
| `boot` | our kernel as an Android boot image with the full hardware device tree (`out/srv/boot-hw-perm.img`, md5 ef5aeafe…, tree from `../hw_port/build_perm_dtb.sh`: five cameras with the front/ultrawide switch, NFC, IR, motion sensor ICM-40607, i2c2-4 on our I2C driver). Earlier images to go back to: `out/srv/boot-hw-perm-v1.img` (md5 4ba0417a…, the same without the motion sensor), `out/srv/boot-camera.img` (md5 b98b185a…, front and depth cameras only), `out/srv/boot.img` (no cameras) | `…/boot.img` |
| `dtbo` | stock, except the last 16 KiB: U-Boot's saved environment | `…/dtbo.img` |
| `userdata` | Debian 13 root filesystem (ext4, 107 GiB). **Android's data and the old VM disk were erased, there is no copy.** | none |

Nothing else was written. `nvram`, `nvdata`, `persist`, `protect*` (IMEI,
calibration) are untouched and must stay that way.

## Access

- WiFi: `ssh -i ~/.ssh/id_ed25519 root@<phone-ip>`; the phone uses its own factory MAC
  (reserve its DHCP lease on your router if you want a fixed LAN IP).
- USB cable (rescue link, always on): `./pssh '<command>'` = ssh to
  172.16.42.1. The Mac gets its address from the phone.
- USB serial console: `/dev/cu.usbmodemmerlin1`, login root, password in
  `rootfs/secrets/root_password.txt` (ssh takes keys only).
- `hwstat` on the phone: battery, charger, temperatures, clocks, WiFi.

## Hardware that works under this system

| What | How to use it | State |
|---|---|---|
| WiFi (2.4 and 5 GHz) | `wlan0`, wpa_supplicant + systemd-networkd; `connsys.service` loads the port | works; 11-24 Mbit/s measured at -84 dBm, not yet measured near the router |
| Bluetooth | `hci0` through `bluetooth-bridge.service` (`../radio_port/userspace/stpbt_bridge.c`), BlueZ | controller up with the phone's own address, LE/classic scan finds devices; pairing and audio not tried |
| GPU | `/dev/dri/renderD128`, Mesa Panfrost (Mali-G52, OpenGL 3.1 / GLES) | `eglinfo` renders offscreen |
| Containers, VMs | Docker 26 (overlay2, cgroup v2), `/dev/kvm`, `qemu-system-aarch64` installed; `../hw_port/live/tools/kvm-guest-test` | hello-world and a networked container run; a KVM guest booted to a shell (2026-12-12) |
| Sensors | IIO: accelerometer + gyroscope ICM-40607 (`icm40607-accel`, `icm40607-gyro`; our variant of the mainline `inv_icm42600` driver, loaded by `hw-up imu`), `stk3337` (light/proximity), magnetometer AK09918, PMIC and SoC ADCs; `../hw_port/sensors/`, `../hw_port/live/tools/sensors_read.py` | accelerometer 9.95 m/s2 at rest, gyroscope clean (the mainline settings gave 20 deg/s of false rotation: fixed). The tree used to call the chip BMI160. Light sensor works; magnetometer works but the kernel reports a wrong scale (use raw x 0.15 uT) and its orientation is unproven; `batt_v` ADC channel times out (not needed). SAR sensor SX9325 at i2c1 0x28 probably present, no driver bound |
| Battery, charger | `hwstat`; `/var/log/hwlog.csv` every 10 min; charger float held at 4.1 V by `battery-care.service`. Fuel gauge: our module `mt6358_fg_lite` (`../hw_port/gauge/`), loaded by `hw-up.timer` 95 s after boot, power supply `mt6358-battery` (percentage, current, charge) | gauge works (percentage, current; coulomb count checked over 45 s only). Do not enable `CONFIG_BATTERY_MT6358`. Whether the charger really stops at 4.1 V shows only in the log over hours |
| Thermal, CPU clocks | 9 thermal zones, cpufreq with schedutil | works |
| Sound | card `mt6768sound`; `sound-setup speaker\|mic…` sets the mixer routes (the card has no default route), then `aplay`/`arecord` on `hw:mt6768sound,0` / `,3` | loudspeaker (CS35L41) and both microphones work. Earpiece and headphones are unproven (silent in a loop test), no jack detection |
| Other | torch LED, vibration motor (`../hw_port/live/tools/ff_pulse.py`), RTC, keys | vibration and RTC work; torch and keys need a person to look and press |
| Screen, touch | framebuffer console on the panel; backlight `/sys/class/backlight/ktd3137-backlight/brightness` (0..2047), set to 200 at boot by `backlight-dim.service`. Touch: in-tree Novatek driver built as modules, loaded by `hw-up.timer` with the stock firmware (`/lib/firmware/nt36672a_tl065fvxm03_01.bin`), input device `spi0.0` | the screen shows the framebuffer with the right colours: measured with the front camera (white/black and red/green/blue pictures change the room light accordingly), not yet confirmed by eye. Touch driver bound and firmware loaded; no finger has touched it yet |
| Cameras | App **Camera** in the Phosh grid (`/usr/local/bin/merlin-camera`, `org.merlin.Camera.desktop`; GTK4 + libadwaita, PyOpenGL): live preview debayered on the GPU, main / wide / front / depth (macro left out: switching to it hung a test kernel on 2026-12-13), shutter = next full frame developed like `camera-photo` into `~/Pictures`, torch via logind, rotate button per camera (saved in `~/.config/merlin-camera/settings.json`). The sensor stops while the screen is locked or the window is not focused. `camera.timer` loads the drivers 75 s after boot. `camera-photo front\|depth out.jpg` takes a picture (finds the exposure itself, half resolution). `camera-test front\|depth [pattern] [frames] [file]` streams raw frames; `BITS=8` in front of it selects 8-bit Bayer. For ffmpeg: first `BITS=8 camera-test front 0 1 none` (sets the pipeline, test pattern off), then `ffmpeg -f v4l2 -input_format bayer_grbg8 -video_size 4208x3120 -i /dev/video3 …` (depth: `bayer_bggr8`, `1600x1200`, `/dev/video4`). A stream has no exposure search: set `exposure`, `analogue_gain`, `vertical_blanking` by hand with `v4l2-ctl -d /dev/v4l-subdev2 -c …` (depth: `subdev1`); `camera-photo` leaves its last exposure and gain behind. Details in `../camera_port/NOTES.md` sections 10 to 15 | front OV13B10 (13 MP) and depth OV2680 (2 MP), raw Bayer through V4L2 at 30 fps, also both at once: 8-bit standard format or the 10-bit packed format of the hardware (decoder `../camera_port/tools/mtk_raw10_preview.py`). No ISP: no auto-exposure in a stream, no autofocus. The depth camera has only seen test patterns and darkness. Main S5KGM1 (50 MP sensor, 4000x3000 mode), macro GC02M1 and ultrawide S5K4H7 work too (see the next row), so far with test patterns and a dark scene only; the main camera runs with its phase detection stream off (`pdaf_off=1`, or `pdaf_off=0` with `mtk_seninf di_filter=2`). Focus coil DW9800W: driver `dw9719.ko` works by RAM boot, not linked in the installed tree |
| NFC, IR, rear cameras (main, macro, ultrawide) | in `boot` since 2026-12-12 02:40 Kyiv time. `camera-test front\|depth\|main\|macro\|uw`, `camera-photo <cam> out.jpg`; front and ultrawide share one port: `camera-test uw` switches it, `camera-up` leaves it on front. NFC: `nfc0` (neard or `nfc_poll`); IR: `/dev/lirc1` (`ir-ctl`) | NFC chip NXP SN100T answers and `nfc0` comes up (no tag tried); IR carrier 38 kHz measured at the pin (light not seen); main 4000x3000, macro 1600x1200, ultrawide 3264x2448 deliver test patterns, four cameras at once at 30 fps. Record of every test: `../hw_port/TEST_LOG.md` |
| Modem, mobile data | `modem.timer` → `modem.service` (modem on 150 s after boot), `mobile-data.service` (APN in `/etc/default/mobile-data`, `ccmni0`, route metric 700 below WiFi), `modem-status`; all **not enabled**: `systemctl enable modem.timer mobile-data.service`. Needs `boot-hw-perm-modem.img` in `boot` (192 MiB RAM reserved for the modem) and the NV copy (`nvcopy.sh` once). Details: `../hw_port/modem/product/README.md` | works by manual start (run 19, 2026-12-12): registration, PDN, DNS and TCP both ways; the current SIM is a walled garden (every HTTP gets a 302 to the operator's filter page). No ModemManager/Phosh indicator yet (`modem-status --waybar` for waybar); calls and SMS not done |
| GPS, FM, fingerprint, USB host | | fingerprint reader gives no answer; the rest in work |

## How it boots

U-Boot profile `auto` (`./uboot_env_setup.sh auto`): U-Boot loads the kernel
from `boot` and starts Debian about 15 s after a reset, with no computer.

Protection against a boot that no longer works: U-Boot counts starts in
`boot_try` and saves the number before it starts Linux. Debian sets it back to
0 once ssh runs and a USB host or a WiFi link is present
(`boot-confirm.timer`: 40 s after boot, then every minute). After three starts
in a row without that, the fourth stops in U-Boot fastboot. Tested with the
confirmation switched off.

Ways into U-Boot fastboot:

- from Debian: `reboot-fastboot`;
- three unconfirmed starts;
- holding the "Home Button" key (believed to be Volume Down) during a reset:
  **not tested**;
- from Debian, back to U-Boot's defaults (profile `dev`: fastboot after every
  reset): `dd if=/dev/zero of=/dev/disk/by-partlabel/dtbo bs=16384 seek=1023 count=1 conv=fsync`.

From fastboot, `fastboot continue` boots Debian.

Things that bite:

- `reboot` works only through the hardware watchdog (TF-A's reset does not
  reset). Keep `watchdog.stop_on_reboot=0` on the kernel cmdline and
  `RuntimeWatchdogSec` in systemd.
- U-Boot and Linux switch the PMIC's long-press reset off; the device trees
  with `-lpreset` in the name switch it back on in Linux (read back from the
  register, the key press itself is not tested). A phone that hangs with the
  watchdog still being fed needs its battery disconnected and reconnected.
- The kernel needs `clk_ignore_unused pd_ignore_unused` for the WiFi chip.
- `fastboot boot` makes U-Boot reset unless its `bootargs` variable is set
  (the scripts set it).
- After a RAM boot (`boot_emmc.sh`) do not reboot before `boot-confirm` has run
  (40 s after boot; `fw_printenv -n boot_try` must print 0): the way into
  fastboot is `boot_try=3`, and a reboot before the confirmation leaves the
  phone in fastboot again, which looks like a failed boot.
- After `env default -a` in U-Boot, reset before booting: the command also
  drops variables the board code sets at start.
- Never write a variable with `fw_setenv` into an empty U-Boot environment:
  U-Boot would load an environment with no boot command.
- The screen is dark under U-Boot. Under Linux it shows the console (measured
  with the front camera on 2026-12-12; the earlier "dark screen" was not a
  panel fault).
- The camera drivers are not in `/lib/modules` on purpose: `camera-up` loads
  them from `/usr/local/lib/camera/<kernel release>/` after the boot has been
  confirmed, and skips the load if the previous one did not finish
  (`/var/lib/camera/loading` left behind; remove it to try again). A new
  kernel needs the modules rebuilt (`../camera_port/scripts/build_modules.sh`)
  and copied there.
- The same holds for the fuel gauge and touch modules: `hw-up gauge|touch`
  (run by `hw-up.timer` 95 s after boot) loads them from
  `/usr/local/lib/hw/<kernel release>/<group>/`, one guard flag per group in
  `/var/lib/hw-up/`. A new kernel needs them rebuilt (`../hw_port/gauge/`,
  `../hw_port/display/`).
- With the kernel's own I2C driver, one transfer to a chip that is not
  powered can leave a camera bus dead until reboot (seen on i2c2: after one
  failed ID read of the ultrawide sensor every write to the main sensor timed
  out). So the sensor load order in `camera-up` matters, and `v4l2-ctl`
  returns 0 on a dead camera: `camera-test` returns 3 when fewer frames
  arrive than asked for.
- A camera reader slower than the sensor loses frames, it does not stall:
  gaps in the V4L2 sequence numbers are dropped frames.
- I2C on this kernel reports no NACK: `i2cdetect` shows every address as
  present on every bus, and a read from an absent chip returns made-up bytes.
  Trust only known content (a chip ID, an EEPROM).
- Do not read I2C controller registers with `devmem`: their clock is gated
  when the bus is idle and the read hangs the phone (seen once; it came back
  through the watchdog).

## Scripts

| Script | What it does |
|---|---|
| `bootchain_build.sh` | builds TF-A and U-Boot into the stock `tee1`/`lk` containers |
| `kernel_srv_build.sh` | builds the server kernel: `mt6768_defconfig` + `kernel/server.config` (overlayfs, nftables, KVM, pstore…) |
| `../radio_port/modules_build.sh srv` | builds the five WiFi modules against it |
| `kernel_srv_modules.sh` | packs all modules and unpacks them on the phone |
| `bootimg_build.sh [srv [camera\|hw\|hw-modem]]` | kernel + ramdisk + device tree → Android boot image (`srv hw-modem`: the `boot-hw-perm` tree + the modem nodes) |
| `boot_emmc.sh` | boots the installed Debian with a kernel sent from the Mac, writes nothing |
| `uboot_env_setup.sh dev\|auto` | writes U-Boot's saved settings |
| `reboot_debian.sh` | reboots Debian and waits for it |
| `rootfs_build.sh` | builds `out/rootfs.img` (Debian + `rootfs/overlay` + `rootfs/secrets`). The image on the phone was built before the later additions (Docker, fixed USB addresses, boot confirmation); those were installed on the live system and added to the overlay, and the script was **not re-run** since |
| `boot_ram.sh`, `radio_cycle.sh`, `fetch_journal.sh` | the Alpine ramdisk for debugging: boot it from RAM, stream logs, read the Debian journal from outside |
| `initramfs_build.sh`, `wifi_join.sh`, `ubcmd`, `pssh` | ramdisk build and helpers |

### A new kernel, safely

1. `./kernel_srv_build.sh`, `../radio_port/modules_build.sh srv`,
   `./kernel_srv_modules.sh`.
2. `KERNEL=out/srv/Image.gz ./boot_emmc.sh`: try it from RAM.
3. `./bootimg_build.sh srv camera` (plain `srv` = without the camera device tree), write `out/srv/boot-camera.img` to
   `/dev/disk/by-partlabel/boot` from Debian with `dd`, compare checksums.
4. One-shot trial, because step 2 does not show a start without U-Boot's USB
   setup: on the phone
   `fw_setenv bootcmd_trial 'setenv boot_profile dev; run bootcmd_auto'; fw_setenv boot_profile trial; systemctl reboot`.
   U-Boot saves profile `dev` before it starts Linux, so a failure ends in
   fastboot after one reset. When it comes up: `fw_setenv boot_profile auto`.

### The modem in `boot`

`boot-hw-perm-modem.img` is `boot-hw-perm.img` with the modem reservations and CCCI nodes in its
tree, and the same kernel, ramdisk and cmdline (`../hw_port/modem/product/build_boot.sh` checks
that). Without a modem start it only costs 192 MiB of RAM. Write it like a new kernel (step 3 above,
then the one-shot trial of step 4). Way back: `dd` `out/srv/boot-hw-perm.img` (md5 ef5aeafe…) to
`boot`; if the trial ends in fastboot, `DTB=out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-perm.dtb KERNEL=out/srv/Image.gz ./boot_emmc.sh`
and then the same `dd`.

The modem software: `../hw_port/modem/product/package.sh` builds the package, `install.sh` in it
installs it on the phone (or `rootfs_build.sh` into the image). Nothing is enabled by it.

### Camera modes and focus (2026-12-13)

Each sensor has a full-size mode for photos and a 2x2 binned full-field mode at 30 fps for the
preview; the driver picks the mode from the size given to `set_fmt` and sets link frequency,
blanking and exposure limits to match.

| Camera | Full size | Preview | Preview source |
|---|---|---|---|
| main S5KGM1 | 4000x3000, 576 MHz link | 2000x1500, 596 MHz link, frame length 6388 at line length 2514 | vendor `custom1_setting()`, generated by `../hw_port/cam_s5kgm1/tools/gen_tables.py` |
| ultrawide S5K4H7 | 3264x2448 | 1632x1224, same 350 MHz link and frame length 2530 | vendor `preview_setting()` (7 registers differ) |
| front OV13B10 | 4208x3120 | 2104x1560 (existing driver mode, 60 fps by default: `vertical_blanking=1636` gives 30) | mainline driver |

- `camera-photo`: each `CAMS` entry may have `preview=dict(size, code, bits, black, vblank_def,
  vblank_max, exp_min, exp_margin)`; `setup(c, bits, mode="preview")` sets up sensor, csi2-mux,
  seninf, CAMSV and video node for it (and the mode's `vblank_def`), `mode_cfg(c, "preview")` gives
  the entry with the preview keys applied. `mode=None` (default) is full size as before; depth and
  macro have no preview entry and stay at full size. The sensor must be stopped (STREAMOFF, buffers
  freed) before `setup()`. The main preview line is half as long as a full-size line, so exposure in
  lines doubles when going from preview to photo.
- S5KGM1: the reset and the 645-entry init table are sent only at the first stream start after
  power-up; while the sensor is still powered (1 s autosuspend) a start writes the mode table only.
- Switch time, `../camera_port/tools/cam_mode_test.py CAM full,preview,full` (STREAMOFF → setup →
  buffers + STREAMON → first complete frame): front 111-140 ms, 29.8 fps in both modes, colour bars
  identical. Main and ultrawide preview: built, not yet run on the phone.
- Focus coil: `out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-perm-modem-lens.dtb` =
  the modem tree plus `actuator@c` (DW9800W, `dongwoon,dw9800k`, vldo28 at 2.8 V) on i2c2 and
  `lens-focus` on the main sensor (`../hw_port/cam_integ/scripts/build_modem_lens_dtb.sh`, overlay
  `../hw_port/cam_integ/dts/merlin-cam-main-af.dtso`); driver `dw9719.ko` (mainline copy,
  `../hw_port/cam_integ/drivers/vcm`), entity `dw9719 2-000c`, `focus_absolute` 0..1023. The lens is
  powered only while its subdev node is open. With `lens-focus` a lens driver that does not bind
  leaves every camera without nodes. Ultrawide and front are fixed focus (no lens node in the stock
  tree); the stock `camera_main_three_af@18` (macro slot) is untested.
- Rebuild after a kernel change: `../camera_port/scripts/build_modules.sh` with
  `KO=/src/out/linux-srv` (front, depth, seninf, camsv, phy, v4l2-cci; `out/modules-srv/`), then
  `../hw_port/cam_s5kgm1/build.sh`, `../hw_port/cam_uw_macro/scripts/build_modules.sh`,
  `../hw_port/cam_integ/scripts/build_modules.sh`; copy the `.ko` files to
  `/usr/local/lib/camera/$(uname -r)/` and reboot (no unloading: the camsv/seninf unload path is
  broken). Check `modinfo -F vermagic` against `uname -r`.

## Going back to Android

`rescue/restore_stock_from_linux.sh --yes` from the running Debian,
`rescue/restore_stock_fastboot.sh` from U-Boot fastboot (not tested), or
`rescue/restore_stock_brom.sh` when nothing boots (mtkclient in `~/mtkclient`,
needs sudo, phone off + both volume keys + plug USB; reading `lk` that way was
checked against the backup). All three put back `lk`, `tee1`, `boot` and
`dtbo`. Android then needs "format data" in its recovery.

## Logs

`logs/` holds the dmesg and U-Boot console captures of each step, numbered in
order.
