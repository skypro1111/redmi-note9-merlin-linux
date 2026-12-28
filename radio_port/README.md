# WiFi/BT for the Redmi Note 9 (merlin) on the mt6768-mainline kernel

A forward port of MediaTek's own GPL connectivity stack (the phone's 4.14
drivers) to the mt6768-mainline kernel (`cleanup` branch, 7.4-rc5), built as
five out-of-tree modules. State on 2026-12-11: **builds clean, modules load-ready,
never run on hardware.**

## What is here

| Path | What |
|---|---|
| `kernel_build.sh` | builds the mainline kernel (`mt6768_defconfig`) in Docker |
| `modules_build.sh` | builds the five modules + `wmt_loader`, puts them in `out/` |
| `dtb_build.sh` | compiles the overlay and merges it onto the merlin device tree |
| `Kbuild` | top-level build file for the module tree |
| `fixups/port74.py` | every source change for the 7.4 kernel, as checked edits |
| `compat/` | headers force-included into the vendor code |
| `shim/` | our additions to the shim module (`port_emimpu.c`: EMI MPU through TF-A) |
| `userspace/wmt_loader.c` | replaces Android's wmt_loader + wmt_launcher |
| `mt6768-xiaomi-merlin-connsys.dtso` | btif, consys, wifi nodes and the two reserved regions |
| `baseline/port-baseline.bundle` | git bundle of the tree the fixups apply to |
| `refs/` | prior art used as the starting point (hataketsu/redmi9-lancelot-mainline) |
| `out/` | build results: `modules/*.ko.gz` (signed), `wmt_loader`, dtbo, merged dtb |

Sources and build output live in the Docker volume `mt6768_radio_src`
(`/src/linux`, `/src/port`, `/src/out`). The build image is `mt6768-radio-build`
(Debian trixie arm64). The baseline in `/src/port` is: merlin 4.14
`drivers/misc/mediatek/{connectivity,btif}` (crDroid 14.0) + the two lancelot
patches + the lancelot shim. To recreate it: `git clone baseline/port-baseline.bundle`.

`modules_build.sh` resets `/src/port` to that baseline on every run and layers
`Kbuild`, `compat/`, `shim/` and `fixups/port74.py` on top, so this folder is
the whole port.

## Modules, in load order

`wifiport_shim` (PMIC/clock-buffer/EMI MPU glue) -> `btif` (the UART-like link
to the connectivity MCU) -> `wmt_drv` (power, patch download, STP) ->
`wmt_chrdev_wifi` (/dev/wmtWifi switch) -> `wlan_drv_gen4m` (cfg80211 driver).

Then userspace: `wmt_loader` (WMT init, BTIF mode, patch list) ->
`wmt_loader --on` (CONNSYS power, MCU patch) -> `wmt_loader --wifi-on` (wlan0).
The ramdisk in `../mainline_boot` does all of this with `radio-up`.

## What changed for 7.4 (all in `fixups/port74.py`)

- procfs: handlers get kernel buffers now; copies are bounds-checked against the
  handler's own count, the one seq_file entry uses `proc_seq_ops`
- cfg80211: key and station ops take a wireless_dev and a key type; cookies for
  remain-on-channel and mgmt-tx are passed by value (**P2P/offchannel TX are
  not correct yet**, plain station mode does not use them)
- `ndo_do_ioctl` -> `ndo_siocdevprivate`, `class_create`, platform `remove`,
  syscore ops, `sched_set_fifo`, alarm timers, removed `strncpy`/`of_gpio.h`
- EMI MPU: the driver asks the project's TF-A for regions 26 and 29
- three prior-art experiment values became module parameters of `wmt_drv`:
  `port_addr0_pda`, `port_force_normal_patch`, `port_patch_frag_size`

## Reference: what a good power-on looks like (this phone, stock 4.14)

From `device_backups/redmi/mainline_prep_20261211/info/stock_connsys_power_cycle_dmesg.txt`
(CONNSYS powered off and on with our own `wmt_loader --off / --on` on Android):

- consys EMI block: 4 MiB, 16 MiB aligned (stock: 0xbe000000)
- chip id 0x6768, HW/FW version 0x8a00 (after ~8 polls of the version register)
- ROM patches copied into the EMI block at 0x080000 (bt), 0x140000 (wifi),
  0x000000 (mcu): the low byte of the header address is not part of the offset
- after reset release: 0x18002600 = 0x1d1e, 0x1800216c = 0x10241400, 0x18007104 = 0xb04
- MCU patch: 26 fragments of 1000 bytes, then calibration (~1.1 s), all within 1.3 s

## Not done / not verified

- nothing has run on the phone; the first run will need debugging
- Bluetooth: the stack exposes `/dev/stpbt`, not an HCI device. A bridge to
  BlueZ is the second phase
- GPS, FM: out of scope
- WiFi calibration (NVRAM): the driver reads `/data/nvram/APCFG/APRDEB/WIFI`;
  the phone's own file is saved in `device_backups/.../nvdata_aprdeb/`
