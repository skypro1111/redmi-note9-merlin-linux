# Redmi Note 9 (`merlin`, MT6768) — Native Mainline Linux (Debian 13) Port

Native bare-metal **Debian 13 (Trixie) arm64** full hardware port for the **Xiaomi Redmi Note 9** (**`merlin`**, **MediaTek MT6768 / Helio G85**, 8-core Cortex-A75/A55, 4 GB RAM, 128 GB eMMC 5.1) running **mainline Linux 7.4-rc5** + **mainline TF-A & U-Boot 2027.01-rc1**.

Includes forward-ported MediaTek **CONNSYS WiFi/Bluetooth**, **4G LTE cellular modem** (`mdctl`/`mdfsd`/`mdrpcd`), **all 5 cameras** with GPU-debayered GTK4 app, custom **MT6358 fuel gauge** + **4.10V battery-care**, audio, IMU, NFC, IR transmitter, Docker, KVM, and a native `1080×2340` framebuffer **Touch Dashboard + PTY Terminal UI**.

---

## Hardware Support Matrix

| Subsystem | Driver / Implementation | Status |
|---|---|---|
| **CPU & DVFS** | Mainline MT6768 `cpufreq` (`schedutil`, 9 thermal zones, 60°C passive trip) | **Working** — 6× Cortex-A55 `500–1800 MHz`, 2× Cortex-A75 `850–2000 MHz`, CCI `1277 MHz` |
| **GPU** | `panfrost` (Mali-G52 MC2, OpenGL 3.1 / GLES) + `devfreq` (`simple_ondemand`) | **Working** — dynamic `299–1000 MHz` (32 OPPs) |
| **WiFi (2.4 / 5 GHz)** | Forward-ported MediaTek CONNSYS stack ([`radio_port/`](radio_port/): `wifiport_shim`, `btif`, `wmt_drv`, `wmt_chrdev_wifi`, `wlan_drv_gen4m` + `wmt_loader`) | **Working** — NetworkManager + automatic fallback hotspot support |
| **Bluetooth** | `stpbt_bridge` ([`radio_port/userspace/stpbt_bridge.c`](radio_port/userspace/stpbt_bridge.c)) + BlueZ (`hci0`) | **Working** (controller up, LE/classic scan) |
| **4G LTE Modem** | Custom MD1 loader + CCCI + NV/RPC daemons ([`hw_port/modem/`](hw_port/modem/): `mdctl`, `mdldr`, `mdfsd`, `mdrpcd`, `mobile_data`, TF-A PCCIF) | **Working** — registration, PDN (`ccmni0`), DNS & TCP both ways |
| **Cameras (All 5)** | Mainline ISP30/SENINF port ([`camera_port/`](camera_port/)) + sensors ([`hw_port/cam_*`](hw_port/)) + `i2c-mt6768.ko` + GTK4 GPU-debayer app (`merlin-camera`) | **Working** — Front `OV13B10` (13 MP), Depth `OV2680` (2 MP), Main `S5KGM1` (48/50 MP), Ultrawide `S5K4H7`, Macro `GC02M1` |
| **Display & Touch** | `mediatek-drm` (`1080×2340` FullHD+) + `ktd3137-backlight` + Novatek `nt36672a` SPI touch (`evdev`) | **Working** |
| **Touch Server Console** | [`ui/merlin-ui.py`](ui/merlin-ui.py) (`1080×2340` native `/dev/fb0` + `evdev` touch + `KEY_POWER`) | **Working** — live CPU/GPU/RAM/Battery/Services Dashboard + interactive `bash` PTY terminal with QWERTY keyboard (~13 MB RAM, 0% CPU asleep) |
| **Battery & 24/7 Care** | Custom [`mt6358_fg_lite`](hw_port/gauge/) fuel gauge + `smb1351-usb` + `battery-care.service`/`.timer` + `udev` rule + `charge-tune` | **Working** — holds **4.10V** float cap across USB replugs + adaptive input current tuning |
| **Audio** | `mt6768sound` + `CS35L41` speaker + dual mics (`sound-setup`) | **Working** (loudspeaker & mics) |
| **Sensors** | `ICM-40607` IMU (accel+gyro), `STK3337` light/prox, `AK09918` mag, PMIC/SoC ADCs | **Working** |
| **NFC & IR Blaster** | `NXP SN100T` (`nfc0`), PWM IR TX (`/dev/lirc1`, 38 kHz `ir-ctl`) | **Working** |
| **Containers & VMs** | Docker (`overlay2`, cgroup v2) + `/dev/kvm` + QEMU | **Working** |
| **Boot Safety** | U-Boot `boot_try` counter + `boot-confirm.timer` (auto-drops to fastboot after 3 unconfirmed boots) + hardware WDT | **Working** |

---

## Repository Layout

```text
├── boot/         # TF-A/U-Boot build scripts, kernel server.config, Alpine rescue initramfs, Debian 13 rootfs builder & overlay, rescue/rollback scripts
├── radio_port/   # MediaTek MT6768 CONNSYS WiFi/BT driver forward-port to Linux 7.4 (Kbuild, compat, shim, fixups/port74.py, wmt_loader, stpbt_bridge)
├── hw_port/      # Permanent DTB overlays & hardware drivers:
│   ├── modem/    #   MD1 LTE modem loader, CCCI, NV/RPC daemons, TF-A PCCIF patches
│   ├── gauge/    #   mt6358_fg_lite fuel gauge driver & battery DTBOs
│   ├── i2c/      #   Custom i2c-mt6768 driver for camera/peripheral buses
│   ├── sensors/  #   ICM-40607 IMU driver & DTBO
│   ├── cam_* /   #   S5KGM1, S5K4H7, GC02M1 sensor drivers, CSI-2 mux & lens focus
│   ├── display/  #   LCD bias & Novatek touch firmware tooling
│   ├── audio/    #   CS35L41 / MT6358 audio tools & WirePlumber config
│   ├── nfc_ir_fp/#   SN100T NFC & PWM IR transmitter DTBOs
│   └── usb_host/ #   USB host / OTG helpers
├── camera_port/  # MediaTek ISP30 / SENINF V4L2 mainline patches, DTBOs, raw10 decoder & tools
└── ui/           # Native 1080x2340 framebuffer Touch Dashboard + PTY Terminal UI & 4.10V battery-care timer/udev
```

---

## Getting Started

See **[INSTALL.md](INSTALL.md)** for the full build, flashing, verification, and Android rollback instructions, plus detailed component notes in [`boot/README.md`](boot/README.md), [`radio_port/README.md`](radio_port/README.md), [`hw_port/TEST_LOG.md`](hw_port/TEST_LOG.md), and [`camera_port/NOTES.md`](camera_port/NOTES.md).

---

## Upstream Projects & Credits

- `mt6768-mainline` — mainline Linux 7.4, TF-A, and U-Boot base for MT6768
- `hataketsu/redmi9-lancelot-mainline` — initial CONNSYS shim inspiration
- crDroid 14.0 (`merlin` 4.14 GPL kernel tree) — baseline source for the MediaTek CONNSYS forward-port

## License

Kernel drivers, patches, device tree overlays, and U-Boot/TF-A patches are licensed under **GPL-2.0-only** (see [LICENSE](LICENSE)). Userspace scripts and `merlin-ui.py` are provided under GPL-2.0-only / MIT compatible terms.

> **Disclaimer:** Installing native Linux on the Redmi Note 9 replaces `lk`, `tee1`, `boot`, and reformats `userdata` (erasing Android data). Always back up `lk`, `tee1`, `boot`, `dtbo`, `nvram`, `nvdata`, `persist`, and `protect*` before starting. **Never modify `nvram`/`nvdata`/`persist`/`protect*` (IMEI & calibration).**
