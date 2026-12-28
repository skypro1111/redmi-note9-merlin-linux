# GPS and FM radio of the MT6631 combo chip under mainline Linux — agent `gps_fm`

Offline work. Sections 1-9 were written before anything ran on the phone; the orchestrator's
first run on the phone and what it changed are in **section 10** (in short: both modules load and
their devices appear, but switching GPS or FM on failed inside `wmt_drv`, which radio_port builds
without the GPS and FM entries of its function table; one build flag line fixes it). Every
statement below is marked by how it is known: **read** (in the vendor source, the stock device tree or a backup file, with file and
line), **built** (compiled or merged here, with the check), or **assumed**.

Paths: `V/` = `/k/kernel/drivers/misc/mediatek/connectivity/` (the phone's stock 4.14 kernel
source; `gps/` and `fmradio/` there are byte-identical to the copies in `/src/port/connectivity`,
checked with `diff -rq`). `B/` = `device_backups/redmi/mainline_prep_20261211/`.
"Stock DT" = `B/info/stock_running.dtb` decompiled with dtc (line numbers of that text).

## 1. Result in short

| part | state |
|---|---|
| GPS kernel side: `/dev/stpgps` (raw GPS channel + power-on through WMT) | `gps_drv.ko` **built**; **on the phone:** loads, `/dev/stpgps` appears, GPS function-on through WMT works with the rebuilt `wmt_drv` of section 10 (11.1). No byte has crossed the data channel yet |
| GPS low-noise amplifier (GPIO94) | device tree overlay **built**; merged tree for a RAM boot on the combined `-hw` base in `out/` (11.5), not booted; without it the amplifier stays off (as it is today) |
| First proof without sky | `stpgps_bridge fwtick`: the GPS firmware answers a control command with its tick counter. **Passed on the phone** (three advancing ticks, 11.1) |
| Position fix | **Not delivered, and not possible with a small bridge.** The chip sends no NMEA; the position is computed on the host by MediaTek's closed `libmnl.so` inside `mnld`. Two ways forward in section 2.5; the first (opengps-mtk) is prepared as a runnable tree with a stepwise test in `engine/` (11.4), unproven on this chip, and waits for the phone's `libmnl.so` (`scripts/vendor_extract.py`, 11.3) |
| FM control: `/dev/fm` (power, tune, RSSI, RDS, antenna switch) | `fmradio_drv.ko` **built**; **on the phone:** power-up, chip id 0x6631, patch and coefficient download, RSSI read, band scan (no station without an antenna) with the rebuilt `wmt_drv` (11.1, 11.2) |
| FM sound | leaves the chip as I2S inside the SoC into the audio front end (not analogue into the PMIC codec). Mainline has the input DAI but no route to it: patch in `patches/`, **compile-checked**, needs a kernel rebuild (no module-only or device-tree-only way: 11.6) |
| FM antenna | wired headset = "long" antenna; a built-in "short" antenna with an LNA switch on GPIO73 also exists on this phone |

## 2. GPS

### 2.1 Stock data path, kernel side (all read)

The GPS core is part of the connsys block; the host reaches it through the same BTIF + STP
link as Bluetooth, on its own STP channel.

- `V/gps/stp_chrdev_gps.c` is the whole kernel driver: a character device `/dev/stpgps`, static
  major 191 (line 48), class and node "stpgps" (1162-1165).
  - `GPS_open` (999-1060): `mtk_wcn_wmt_func_on(WMTDRV_TYPE_GPS)` (1014), registers the reset
    callback, `mtk_wcn_stp_register_event_cb(GPS_TASK_INDX, GPS_event_cb)` (1033), wake lock.
    Returns `-ENODEV` if WMT cannot switch GPS on or STP is not ready, `-EPERM` during a whole-chip
    reset.
  - `GPS_write` (223-280): `mtk_wcn_stp_send_data(buf, n, GPS_TASK_INDX)` (244); `-ENOSPC` when
    the STP window is full. `GPS_read` (282-345): `mtk_wcn_stp_receive_data(…, GPS_TASK_INDX)`
    (304, 325), blocking on `GPS_wq` unless `O_NONBLOCK`. `GPS_TASK_INDX` is 2
    (`V/common/common_main/include/stp_exp.h:47`). The kernel never looks into the bytes.
  - `GPS_close`: `mtk_wcn_wmt_func_off(WMTDRV_TYPE_GPS)` (1083).
  - ioctls are bare numbers (58-72, handler 711-886): 7 HW version, 8 FW version (both from WMT's
    cached chip info, `mtk_wcn_wmt_ic_info_get`), 10 RTC flag (always 0, lines 210-221),
    11 co-clock flag, 13 WMT status, 14/15 wake lock, 16 LNA pin number, 17 `GPS_FWCTL`
    (compiled out on stock, `V/gps/gps.h:33`), 18/19 hardware suspend/resume, 20 wait for reset.
- GPS power-on inside WMT, `V/common/common_main/core/wmt_func.c`:
  - `wmt_func_gps_on` (518-558): needs the WMT configuration (`if (!pConf) return -1`, 525-526).
    In co-clock mode with a host LNA it switches the `GPS_PALDO` on (531-535), which is the
    **VCN28** LDO: `V/common/common_main/platform/wmt_plat_alps.c:1627-1629` →
    `consys_hw_vcn28_ctrl`, `V/common/common_main/platform/mt6768.c:877-895`, regulator "vcn28"
    at 2.8 V.
  - `wmt_func_gps_pre_ctrl` (390-504): GPS_SYNC (408; on this SoC a no-op. Host side: only a
    log line, `wmt_plat_alps.c:1332-1337`. Chip side: `WMT_IC_PIN_GSYNC` goes to
    `mtk_wcn_soc_gps_sync_ctrl`, `core/wmt_ic_soc.c:1873-1894`, which writes chip register
    0x80050078 only when the chip's options have `OPT_GPS_SYNC` and always returns 0; MT6768's
    options, `platform/mt6768.c:1467-1480`, do not have it), then the LNA: with `wmt_gps_lna_enable == 0` the **host pin** is
    driven (447-461) through `wmt_plat_soc_gps_lna_ctrl` (`wmt_plat_alps.c:1351-1425`).
  - then the WMT "function on" command for GPS: `wmt_core_func_ctrl_cmd(WMTDRV_TYPE_GPS, on)`
    (`wmt_func_gps_ctrl`, wmt_func.c:381-387).
- The values that pick these branches on this phone, `B/vendor_firmware/WMT_SOC.cfg`:
  `wmt_gps_lna_pin=0`, `wmt_gps_lna_enable=0` (host pin), `co_clock_flag=1`.
- **LNA enable GPIO = GPIO94.** Stock DT: `consys@18002000` has `pinctrl-names = "default",
  "gps_lna_state_init", "gps_lna_state_oh", "gps_lna_state_ol"` (line 4050); the states
  `gpslna@0/1/2` are `pinmux = <0x5e00>` = pin 94, function 0 (GPIO), driven low / high / low
  (1281-1310). The driver reads the pin number from child `pins_cmd_dat` of the node behind
  `pinctrl-1` (`V/common/common_main/platform/mtk_wcn_consys_hw.c:381-392`) and selects the
  states by name; if the pinctrl handle or a state is missing it returns 0 without driving
  anything (`wmt_plat_alps.c:1380-1402`).
- **Clock.** Co-clock: GPS runs on the 26 MHz that the PMIC clock buffer already feeds to
  connsys for WiFi and Bluetooth; there is no separate GPS TCXO supply to switch. The GPS NVRAM
  file `B/nvdata_aprdeb/aprdeb/GPS` (54 bytes) has "/dev/stpgps" at offset 0, `01` at 0x14,
  26,000,000 at 0x18, 0 at 0x1c and 0xff at 0x20; with the field order that MediaTek's `mnld`
  reads (see 2.2) these are the device name, a flag, `gps_tcxo_hz`, `gps_tcxo_ppb` and
  `gps_tcxo_type`. The struct definition itself is not in our trees: the offsets are **assumed**
  from the order of use.
- **Firmware / EMI.** The kernel side downloads nothing for GPS: GPS-on is the three steps above.
  The connsys MCU patch that the radio port already loads is shared. `gps_emi.c` (a shared
  memory window for "MNL offload") is built only with `CONFIG_MTK_GPS_EMI`
  (`V/Kconfig:374`, `V/gps/Makefile`), which `arch/arm64/configs/merlin_defconfig` does not set
  (lines 146-155 have `CONFIG_MTK_COMBO_GPS=y`, `CONFIG_MTK_GPS_SUPPORT=y` only). So stock does
  not use offload; nothing of it is ported.
- GPS firmware control through WMT (used for the first proof): WMT command `01 32 len_lo len_hi`
  + payload, reply read back (`V/common/common_main/core/wmt_core.c:3583-3655`,
  exported as `mtk_wmt_gps_mcu_ctrl`, `core/wmt_exp.c:789`). Opcodes in `V/gps/gps.h:53-62`
  (2-5 sleep/stop, 6 log configuration, 7 loopback test). `gps.h:25-35` enables this for
  `CONFIG_MACH_MT6768`, so the firmware of this SoC has it. The driver itself uses opcode 6 in
  `GPS_fwlog_ctrl_inner` (`stp_chrdev_gps.c:487-545`): 17 bytes out; in the reply bytes 2-5 are
  the firmware tick (535-540), and bytes 0 and 1 are "fw_status, 0 is okay" and the opcode
  (named so in `GPS_hw_suspend_ctrl`, 582-583).

### 2.2 Stock data path, user space

- `B/info/getprop.txt`: `mnld`, `agpsd`, `gnss_service`, `lbs_hidl_service` run on stock. The
  vendor partition is not in our backups, so this phone's `mnld` binary was not read.
- What `mnld` does is known from MediaTek's own published sources for earlier chips of the same
  family, which use the same `/dev/stpgps` and the same ioctl numbers:
  - `mnl_process_6620.c` (github.com/Nu3001/hardware_mediatek, MT6620/MT6628): opens the device
    as `dsp_fd` (812), fills `hw_Clock_Freq = gps_tcxo_hz`, `u1ClockType = gps_tcxo_type` from
    NVRAM (777-788) and calls the closed `mtk_gps_mnl_run()` with the device name as
    `dsp_port_name` (850). `$PMTK…` commands go **to the library**, not to the chip (1511).
  - `mnld.c` (github.com/lbule/android_hardware_mediatek, `gps/mnl/mnl_aosp/mnld/src/`, MT6630
    and SoC chips): the same: `dsp_fd = open(mnl_config.dev_dsp)` (2144), ioctls 7 and 8 for the
    chip revision (2274-2280), `mtk_gps_mnl_run()` (2467); NMEA comes **out of the library**
    through the callback `sys_nmea_output_to_app` (559).
- So: the chip is a "DSP" (correlators and tracking loops with their own firmware); the
  position, the NMEA sentences and the PMTK command set live in `libmnl.so` on the host. There is
  no PMTK command that makes the chip print NMEA, because the chip does not speak PMTK.
  **Read** for MT6620/28/30 and the SoC generation before this one; **assumed** for the MT6631 in
  MT6768. It fits what is on this phone (an NVRAM file that names `/dev/stpgps` and carries TCXO
  parameters only a host engine needs; no offload in the kernel), but the phone's own `mnld` and
  `libmnl.so` were not inspected. Live check 3 in section 7 settles it.
- The wire protocol between `libmnl` and the chip is not in any MediaTek source. The one public
  description found is the open project **opengps-mtk** (github.com/pminervini/opengps-mtk,
  GPL-2.0-or-later, Python + numpy, about 2600 lines, commit c759ebd): frames
  `AA F0 | len | type | payload | checksum | AA 0F`, a configuration message `FE08`, a 61440-byte
  GPS-core firmware that the host downloads at every start (44 × `FE0C`, cut out of the device's
  own `libmnl.so`), start `FE05` → `FE42`, then per-second aiding and measurement messages, with
  its own position solver and NMEA output on a pty. Its author reports fixes on one device, an
  MT6750 tablet with MT6625L RF, and says other chips are untested. For this phone that makes it
  a **lead, not a fact**: neither the framing nor the firmware download is known to be the same on
  the MT6631.
- Searches (Google through gsearch, zone `gps_fm`): the two source trees and opengps-mtk above
  were found; queries for a postmarketOS/mainline port of `mnld`, and for the HAL↔mnld socket
  interface source, returned nothing. No captcha or consent page.

### 2.3 What mainline has today

- The radio port's `wmt_drv` already contains all of 2.1 except the character device: it exports
  `mtk_wcn_stp_send_data/receive_data/register_event_cb/is_ready/is_rxqueue_empty`,
  `mtk_wcn_wmt_func_on/off`, `mtk_wmt_gps_mcu_ctrl`, `mtk_wmt_get_gps_lna_pin_num`
  (`/src/port/Module.symvers`). Nothing in `V/common` is switched by `CONFIG_MACH_*`.
  **Corrected after the phone run:** the exports are there, but the code behind
  `mtk_wcn_wmt_func_on(GPS)` and `(FM)` is not: radio_port's build leaves `CONFIG_MTK_COMBO_GPS`
  and `CONFIG_MTK_FMRADIO` undefined, and with that `wmt_func.h` compiles the GPS and FM
  entries out of the function table. No C code changes, but one line of `radio_port/Kbuild`
  does (section 10).
- VCN28 is wired in radio_port's overlay (`vcn28-supply = <&mt6358_vcn28_reg>`,
  `radio_port/mt6768-xiaomi-merlin-connsys.dtso:86`), and the boot log has neither
  "Regulator_get VCN_2V8 fail" nor a "supply vcn28 not found, using dummy regulator" line for
  consys (`mainline_boot/logs/35_step1_boot.dmesg.txt`, `36_gps_fm.dmesg.txt`). The line "turn on
  vcn28 for fm/gps usage in co-clock mode" (35: 1464-1468) shows the co-clock path is taken; it
  is printed whether or not the regulator handle is valid, so it is not the evidence for the
  regulator. Live check 6 in section 7 closes this.
- **Missing: the LNA pin.** The same log, line 1442: `mtk_wmt_probe(405):cannot find consys
  pinctrl.` radio_port's overlay left the pinctrl states out on purpose (GPS was out of scope).
  With that, GPS powers on but the amplifier is never enabled.
- `WMT_SOC.cfg` is in the Debian image (`mainline_boot/rootfs_build.sh:58` copies all of
  `B/vendor_firmware/` to `/lib/firmware`), and the co-clock log line shows it is read.

### 2.4 What is delivered for GPS

- `kernel/gps/` → **`gps_drv.ko`**: the vendor `stp_chrdev_gps.c` + `fw_log_gps.c`, built from
  fresh copies with `kernel/fixups/port74_gps_fm.py` (every edit asserts that it matched):
  `class_create()` with one argument; a `do_div()` by a floating constant; `GPS_FWCTL_SUPPORT`
  defined directly (stock: by `CONFIG_MACH_MT6768`); and two additions that are **not in the
  stock build**:
  - ioctl 17 `COMBO_IOC_GPS_FWCTL` enabled (stock leaves it compiled out): the only way to get an
    answer from the GPS firmware without `libmnl` and without sky;
  - a `poll()` method (the vendor driver has none, so `select()` with a timeout does not work on
    it); written like the one in the Bluetooth character device of the same stack
    (`V/bt/mt66xx/legacy/stp_chrdev_bt.c:289-311`).
  Flags as in the stock `V/gps/Makefile` legacy branch: `-DSOC_CO_CLOCK_FLAG=1
  -DWMT_CREATE_NODE_DYNAMIC=1 -DREMOVE_MK_NODE=0`. Depends on `wmt_drv`.
- Both new modules are compiled against the radio port's headers but not together with
  `wmt_drv.ko`, and the kernel has no `MODVERSIONS`, so a mismatch would not be caught at load
  time. Checked by reading: the radio port's work tree has no modified tracked header (only the
  two untracked compat headers, which `build.sh` copies from `radio_port/compat`); the
  definitions that change shared headers are the same as those `wmt_drv` is built with
  (`/src/port/connectivity/common/Makefile:42-51`: `CONFIG_MTK_WCN_ARM64`, `WMT_IDC_SUPPORT=0`,
  `MTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT`); and the calls across the module boundary pass only
  integers, buffers and callbacks, no shared structure.
- `dts/mt6768-xiaomi-merlin-gps-fm.dtso` → `out/mt6768-xiaomi-merlin-gps-fm.dtbo`: the three LNA
  states on GPIO94 with the state names, order and child name the driver wants, attached to the
  existing consys node. **Built**: 0 dtc warnings, merges with fdtoverlay onto
  `mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb` (first checked
  on the `-camera` tree, now on the combined one, section 11.5); GPIO94 is
  referenced nowhere else in that DTB (the keypad uses GPIO93). The same change as a patch to
  radio_port's own overlay: `patches/radio_port-dtso-gps-lna-fm.patch` (use one or the other).
  Stock's `slew-rate = <0/1>` is the direction flag of the old MediaTek binding and is dropped:
  with the mainline binding `output-low` / `output-high` set level and direction
  (`drivers/pinctrl/pinconf-generic.c:200-202` → `PIN_CONFIG_LEVEL`, handled in
  `drivers/pinctrl/mediatek/pinctrl-paris.c` by writing the output register and then the
  direction register). The state parser there takes any child node name, needs `pinmux`, and
  accepts pin 94 function 0 (`pinctrl-mtk-mt6768.h:878-884`): **read**; that the pin really goes
  high is test step G4.
  **Risk to keep in mind when booting with the overlay:** the driver core binds pinctrl before the
  consys probe, and a state that fails to parse (`-EINVAL`) makes the probe fail, which takes WiFi
  and Bluetooth, the remote access, with it. Reading the parser says ours pass, but only a boot
  shows it: boot the new DTB with the previous one kept as the fallback, and look at `wlan0`
  first.
- `userspace/stpgps_bridge.c` → `out/stpgps_bridge` (static arm64): `info`, `fwtick`, `fwctl`,
  `listen`, `send`, `frame`, `pty`, `nmea-pty` (described at the top of the file). The frame
  encoder was checked against the reference encoder of opengps-mtk on a payload with both escape
  bytes (identical output), and `nmea-pty` was run in a container (valid sentence passed to the
  pty, garbage dropped). Everything that touches `/dev/stpgps` is untested.

### 2.5 The smallest path to a position fix

Host-side computation is unavoidable (2.2). The kernel module, the LNA and the raw channel are
the small part and are done; the engine is the large part. Two candidates, in the order I would
try them:

**A. opengps-mtk on top of `gps_drv.ko`.** It needs exactly what is delivered here (a working
`/dev/stpgps`, the front end powered, the LNA on) plus the GPS-core firmware cut out of this
phone's `libmnl.so`. Steps: get `libmnl.so` (live check 3); look for the firmware in it
(`fwextract.py` searches for a 16-byte head and accepts only known SHA-256 sums, so a new sum has
to be added after looking at what it finds); `fwload.py --listen 10` is then the protocol-level
proof (configuration `FE08` answered by `FE31`, firmware accepted, `FE42` = core running). If the
MT6631 answers differently, the differences have to be worked out from a capture of stock
`mnld`, which is not possible while Android does not boot. Unknowns: whether the MT6631 core
speaks this protocol at all; the `FE08` clock fields (the project found them by trial for a
26 MHz co-clock device, which this phone also is); GLONASS/Galileo/BeiDou. The code is a
third party's and young (one author, one device): read it before running it as root. With
`--download` it fetches broadcast ephemeris from an IGS server; it sends nothing about the device.
`stpgps_bridge frame fe08 …` can send the first message by hand, but a wrong message to the GPS
core can make the firmware assert, and a connsys assert resets the whole chip (WiFi and Bluetooth
drop and come back). Do that only when a WiFi drop is acceptable.

**B. Stock `mnld` + `libmnl.so` in an Android user-space container.** The vendor partition was
never written (`mainline_boot/README.md`: only lk, tee1, boot, the tail of dtbo and userdata were),
so the binaries should still be in `super`. They are bionic programs: they need Android's
linker and libraries from `system`, the property area, and `mnld` expects its start/stop commands
and delivers positions and NMEA over local sockets to the GNSS HAL. A small program would have to
play the HAL's part and copy the NMEA into `stpgps_bridge nmea-pty` for gpsd. The kernel has no
binder (`CONFIG_ANDROID_BINDER_IPC` is not set); whether this phone's `mnld` needs binder (for
NVRAM or AGPS) can only be seen from the binary. This path keeps MediaTek's engine and all
constellations, but its size is unknown until the binary is read; everything in this paragraph
about the sockets is from memory of MediaTek's sources for other chips, not checked.

Not done on purpose: writing a position engine here, or sending guessed protocol messages in
the default test path.

### 2.6 First proof and fix: what counts

1. **Chip version / firmware reply, no sky**: `stpgps_bridge info` (GPS on through WMT, connsys
   HW/FW version 0x8a00 as in `mainline_boot/logs/05_run2_wifi_scan_ok.full_dmesg.txt:7674-7675`
   — this value comes from WMT's cache, so it proves only the power-on path) and
   `stpgps_bridge fwtick -n 3`: three replies `00 06 <tick>` from the GPS firmware with the tick
   advancing. That is a reply produced by the GPS part of the firmware at the time of the test.
2. **A valid sentence / a fix**: only with an engine from 2.5.

## 3. FM radio

### 3.1 Control path (read)

- Build selection: `V/Makefile:72-76` sets `CFG_FM_CHIP_ID=6768`, `CFG_FM_CHIP=mt6631`;
  `V/fmradio/Makefile` gives `-DMT6631_FM -DCFG_FM_CHIP_ID=0x6768 -DCFG_FM_CONNAC2=0` and the
  objects `chips/mt6631/pub/{mt6631_fm_lib,mt6631_fm_rds}.o`, `core/*.o`, `plat/legacy_wmt.o`.
  `merlin_defconfig`: `CONFIG_MTK_FMRADIO=y`, `CONFIG_MTK_FM_CHIP="MT6631_FM"`.
- Transport: only WMT/STP exports, no GPIO, no interrupt, no register mapping of its own
  (`V/fmradio/plat/legacy_wmt.c`: send/receive on `FM_TASK_INDX` 64-74, function on/off 89/98).
  Chip registers ("0x62", "0x9B") and connsys registers ("0x8102600C") are all written by commands
  to the firmware over STP. Hardware generation: chip id query 0x6768 → `FM_CONNAC_1_2`
  (`legacy_wmt.c:204-240`).
- User interface: `/dev/fm`, ioctl magic 0xf5 (`V/fmradio/inc/fm_ioctl.h:20`): POWERUP 0,
  POWERDOWN 1, TUNE 2, SEEK 3, SETVOL 4, MUTE 6, GETRSSI 7, SCAN 8, RW_REG 12, RDS_ONOFF 18,
  ANA_SWITCH 30, GET_HW_INFO 40, PRE_SEARCH 45, RESTORE_SEARCH 46, SOFT_MUTE_TUNE 63. RDS data
  is `read()` from the device.
- Power-up (`core/fm_main.c:405-470` → `chips/mt6631/pub/mt6631_fm_lib.c`): WMT function on for
  FM (`mt6631_pwron`, 248; in WMT this also takes VCN28 in co-clock mode, `wmt_func.c:717-743`),
  then `mt6631_PowerUp` (1027-1165): reads FM register 0x62 as the chip id and resets if it is not
  0x6631 (1113-1125); ROM version from register 0x83 (582-621); patch and coefficient download
  (939-986). Tune: `mt6631_SetFreq` (1265). RSSI: register `FM_RSSI_IND` 0x6C, converted to dBm
  (1634-1650). Volume table of 16 steps (1652). Note `FM_IOCTL_GETCHIPID` returns a constant
  (`mt6631_get_chipid`, 270-273): it proves nothing; `GET_HW_INFO` after power-up does.
- Files loaded with `request_firmware()` (`core/fm_patch.c:35`): `mt6631_fm_v1_patch.bin`,
  `mt6631_fm_v1_coeff.bin` (table at `mt6631_fm_lib.c:46-50`, chosen by ROM version) and
  `fm_cust.cfg` (`core/fm_config.c:29`). All three are in `B/vendor_firmware/` and therefore in
  `/lib/firmware` of the Debian image. `fm_cust.cfg`: RSSI thresholds −225 (long and short),
  de-emphasis 50 µs, 26 MHz.

### 3.2 Antenna

- Two antenna types in the driver: `FM_ANA_LONG` 0 and `FM_ANA_SHORT` 1
  (`inc/fm_interface.h:47-48`). `mt6631_SetAntennaType` (`mt6631_fm_lib.c:278-296`) sets bit 4 of
  FM register 0x61 (`ANTENNA_TYPE`, `chips/mt6631/inc/mt6631_fm_reg.h:49`) and, a Xiaomi addition,
  switches a GPIO: `#define FM_LAN_ENABLE 398 /* ana swtich gpio73 */`
  (`core/fm_module.c:1435`), high for the short antenna (1437-1453). 398 is GPIO73 in the stock
  numbering (pin controller of 187 lines at the top of 512 legacy numbers: base 325). Stock DT has
  no entry for it; `getprop`: `persist.vendor.connsys.fm_short_antenna_support=1`.
- So this phone has a built-in short antenna with an LNA/switch on **GPIO73**, and the "long"
  antenna input. That the long antenna is the wired headset's ground/shield is the usual MediaTek
  design and what the stock FM application asks for, but no line of code names the headset:
  **assumed**, to be confirmed by the user (RSSI with and without a headset plugged in).

### 3.3 How the sound leaves the chip (read)

- Not analogue. The power-up sequence ends with "set audio output I2S TX mode": FM register 0x9B
  = 0xF9AB and connsys registers 0x81024064/58/54 (`mt6631_fm_lib.c:1157-1164`); the audio
  configuration for this chip type is `FM_AUD_I2S`, pad `FM_I2S_PAD_CONN`
  (`core/fm_config.c:446-452`).
- On the SoC side the vendor sound driver has a "connsys I2S" input with an asynchronous
  sample-rate converter: `sound/soc/mediatek/mt6768/mt6768-dai-i2s.c` in the vendor tree (DAI
  "CONNSYS_I2S", 1048-1054; setup 770-880, register `AFE_CONNSYS_I2S_CON` and `AFE_ASRC_2CH_CON*`).
  Routes: to capture memory interfaces UL2 and UL3 (`mt6768-afe-pcm.c:1314, 1333, 1338, 1347`,
  routes 1483-1489), and for listening without the CPU: "Hostless FM" → hardware gain 1 → the
  PMIC codec DAC (`mt6768-dai-hostless.c:63-79`, `mt6768-dai-hw-gain.c:17-23`). Machine driver
  back end "CONNSYS_I2S" with a dummy codec (`mt6768-mt6358.c:677-684`).
- The I2S between connsys and the audio front end is inside the SoC: no pins, no device tree
  entry.

### 3.4 The mainline mt6768 sound driver: what is there, what is missing

In `/src/linux/sound/soc/mediatek/mt6768/` (read):

- present: the DAI "CONNSYS_I2S" (`mt6768-dai-i2s.c:850-859`), its `hw_params`/`trigger` with the
  ASRC setup (634-717, same register writes as the vendor driver), the input widget and route
  (322, 513), the interconnect numbers `I_CONNSYS_I2S_CH1/CH2` (`mt6768-interconnection.h:36-37`)
  and the registers (`mt6768-reg.h`: `AFE_CONN5_1` 0x914, `AFE_CONN6_1` 0x918, `AFE_CONN32_1`
  0x980, `AFE_CONN33_1` 0x984, `AFE_CONNSYS_I2S_CON` 0xc78);
- **missing 1**: no mixer switch connects `I_CONNSYS_I2S_CH1/CH2` to any capture memory
  interface (`mt6768-afe-pcm.c`: UL2 mixers 303-331, UL3 333-345, routes 402-416);
- **missing 2**: no back-end dai-link for the DAI in the machine driver (`mt6768-mt6358.c`, links
  222-285);
- **missing 3** (only for direct playback): no hardware-gain DAI and no "Hostless FM" front end.

`patches/mainline-sound-mt6768-connsys-i2s-fm.patch` adds 1 and 2 (four switches, four routes,
one dai-link; 27 added lines). Clocks were compared too: neither the vendor nor the mainline driver
has a clock gate, power-down bit or DAPM supply of its own for the connsys input or its ASRC (no
match for either in `mt6768-afe-clk.c` of both trees), and the register writes of `hw_params` and
`trigger` are the same in both, so no fourth item was found. **Built**: `git apply --check` passes on `/src/linux`, and a copy
of the patched directory compiles without warnings against `/src/out/linux-srv`. Not applied (the
driver is built in, the tree is read-only for me). With it, FM sound is a normal capture stream:
enable `UL2_CH1 CONNSYS_I2S_CH1 Switch` and `UL2_CH2 CONNSYS_I2S_CH2 Switch`, record from
"Capture_2" at 44100 or 48000 Hz, play it to whatever output the sound setup already has
(`arecord | aplay`, or a PipeWire loopback). Whether the ASRC locks and samples arrive is
**not proven** until it is tried (test step F4). The driver's audio info reports the chip as I2S
master at 32 kHz (`fm_config.c:446-452`) while the SoC-side DAI is declared for 44.1/48 kHz; the
converter sits between the two, as on stock.

### 3.5 What is delivered for FM

- `kernel/fm/` → **`fmradio_drv.ko`**: the whole vendor `fmradio` tree for MT6631, with these
  edits (`kernel/fixups/port74_gps_fm.py`, all in `core/fm_module.c`): `class_create()` argument;
  platform `.remove` returning void; `/proc/fm` handlers in this kernel's `proc_ops` form; and
  the GPIO73 switch taken from the device tree (node `compatible = "mediatek,mt6631-fm"`,
  property `lna-gpios`) instead of legacy GPIO number 398. Without the node the module still loads
  and warns; stock would refuse to load. Depends on `wmt_drv`. RDS code is included unchanged.
- The overlay in `dts/` also adds that node (`lna-gpios = <&pio 73 GPIO_ACTIVE_HIGH>`); GPIO73 is
  not referenced elsewhere in the booted DTB.
- `userspace/fmtool.c` → `out/fmtool`: `probe`, `scan`, `play`. Untested on hardware.

## 4. Build

`./build.sh` (Docker, image `mt6768-radio-build`): takes headers from the git baseline of
`/src/port` (`git archive`, so radio_port's `git clean` cannot disturb it) and
`radio_port/compat`, symbols from `/src/port/Module.symvers`, vendor sources from `/k`; builds in
`/src/agents/gps_fm/build` with `make -C /src/linux O=/src/out/linux-srv M=…`; signs with
`modules_install` into a private staging directory and uncompresses the result (the phone keeps
plain `.ko` files: `mainline_boot/kernel_srv_modules.sh` gunzips the radio modules, and modprobe
there did not find a `.ko.gz`). Last run: `errors=0
undefined=0 warnings=41` (missing prototypes, one `isspace` redefinition, one misleading
indentation around a log line in vendor code), `out/build.log`. Both modules: `depends: wmt_drv`,
`vermagic: 7.4.0-rc5-next-20261203mt6768-srv1+ SMP preempt mod_unload aarch64`, signed with the
build tree's key like the radio port's.

| file | what |
|---|---|
| `out/modules-srv/gps_drv.ko`, `fmradio_drv.ko` | signed, uncompressed modules for `/lib/modules/<release>/extra/` |
| `out/wmt-try/wmt_drv.ko` | radio_port's `wmt_drv` rebuilt with the GPS and FM function ops (section 10), signed, uncompressed; `compare.txt` and `build.log` next to it |
| `wmt_build.sh` | builds that module (radio_port's steps on a private copy of `/src/port`) |
| `patches/radio_port-Kbuild-gps-fm-func-ops.patch` | the same change for `radio_port/Kbuild` |
| `scripts/wmt_try.sh` | one-boot trial of the rebuilt `wmt_drv` on the phone, and a guarded test runner (section 10.5) |
| `out/stpgps_bridge`, `out/fmtool` | static arm64 tools |
| `out/mt6768-xiaomi-merlin-gps-fm.dtbo` | overlay to merge into the boot DTB |
| `scripts/test_gps_fm.sh` | the test steps below, for the phone |
| `out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-gpsfm.dtb` | the combined `-hw` tree plus the overlay, for a RAM boot (11.5); `dts/dt_check.py` is the check the build runs on it |
| `scripts/vendor_extract.py` | copies the old ROM's GPS files out of `super`, read-only, for the phone (11.3) |
| `engine/` | opengps-mtk: `upstream/` untouched, `opengps/` the running copy, `merlin.patch`, and the wrapper `gps-engine-test` (11.4) |
| `tests/` | offline tests of the extraction script and the engine tools: `run.sh` (container without network), `run_blockdev.sh` (privileged container, loop devices), `Dockerfile` of the test image |
| `patches/radio_port-dtso-gps-lna-fm.patch` | the overlay folded into radio_port's own (alternative) |
| `patches/mainline-sound-mt6768-connsys-i2s-fm.patch` | sound route for FM, for `/src/linux` |

Changes outside my directory that the orchestrator would have to make: merge the overlay into the
boot DTB (or apply the radio_port patch and rebuild its overlay); apply the sound patch and
rebuild the kernel; if GPS/FM should come up at boot, add `modprobe gps_drv` / `modprobe
fmradio_drv` after `connsys-up` (not needed for the tests: the script loads them); apply
`patches/radio_port-Kbuild-gps-fm-func-ops.patch` to radio_port and reinstall `wmt_drv` (section
10; my earlier statement that radio_port needs no change was wrong). radio_port's C code and
`wmt_loader` need no change (`wmt_loader` already sets the STP mode that carries FM and GPS on
the common link: `STP_MODE_ARG = 0x03 | (2 << 4)`, `radio_port/userspace/wmt_loader.c:58`, FM
mode 2 = `WMT_FM_COMM`, `core/wmt_lib.c:671-678`).

## 5. Test plan (orchestrator, on the phone as root, after `connsys-up`)

The GPS and FM steps need a `wmt_drv` with the GPS and FM function ops: section 10.5 says how to
try it for one boot. Copy `out/` to the phone, then `scripts/test_gps_fm.sh install <dir>`. Each step prints PASS/FAIL.
Steps G1-G3 and F1-F2 need no device tree change and no kernel rebuild. The script clears nothing
in the kernel log (it writes one marker line per test and reads what follows it).

| step | command | pass | fail means |
|---|---|---|---|
| P | `test_gps_fm.sh pre` (also the first thing to run after a boot with the overlay) | firmware files present, `wmt_drv` loaded, `wlan0` there; reports whether the DT has the LNA states and the sound controls, and the state of pins 94 and 73 | no `wlan0` after an overlay boot: consys did not probe, go back to the previous DTB |
| G1 | `test_gps_fm.sh gps` (part 1) | `/dev/stpgps` appears, major 191 | module did not load: `dmesg` |
| G2 | (part 2) `stpgps_bridge info` | exit 0; dmesg `WMT turn on GPS OK!`; HW version 0x8a00, co-clock 1 | `ENODEV`: WMT refused GPS on (dmesg shows which of VCN28 / function-on command failed) |
| G3 | (part 3) `stpgps_bridge fwtick -n 3` | three lines `GPS firmware answered: status 0, opcode 6, fw_tick N`, N advancing, `PASS` | `EFAULT`: no reply to WMT command `01 32` (dmesg `GPS_fwctl: st=…`); the firmware of this chip may not implement opcode 6, then try `stpgps_bridge fwctl 07 …` only with advice |
| G4 | (part 4, needs the overlay; skipped without it) pin 94 read from the pin controller's debugfs `pins` file | `PASS: GPS LNA enable (GPIO94) is driven high while GPS is on`, then `PASS: GPIO94 is low again after GPS off`; `info` prints `GPS LNA pin: GPIO94` | states not applied: look at the `pinmux-pins` owner line; do not use `gpioget` on the pin (it would turn it into an input) |
| G5 | `test_gps_fm.sh gpsraw` | information only: does the core send anything unasked (file `/root/gps_raw.bin`) | — |
| G6 | engine: the five steps of `engine/gps-engine-test` (section 11.4); the last one with the phone at a window | per step in 11.4; the last: `PASS: position fix` | per step in 11.4 |
| F1 | `test_gps_fm.sh fm` | `/dev/fm` appears; `chip id 0x6631 (read from FM register 0x62), … ROM v1, patch 0x0` (0 is what this phone's coefficient file gives, section 11.2); an RSSI value; `PASS` | `Failed to load firmware`: files; `fm sys error`: chip did not answer |
| F2 | `test_gps_fm.sh fmscan` (headset plugged in) or `fmscan -s` (built-in antenna, needs the overlay) | `PASS: tuner measures and at least one station is received` (a step the driver marks as a station, or 10 dB above the band's median); with `-s` also the two GPIO73 lines of 11.5 | `PASS: tuner measures` + `FAIL: no station received`: no antenna (the result of the first run without a headset); `FAIL: the same RSSI on every frequency`: tuner not measuring |
| F3 | user: compare `fmscan` with and without the headset | stations clearly stronger with it | long antenna is not the headset |
| F4 | after the sound patch: `test_gps_fm.sh fmrec 101.5` (a local station) | `/root/fm.wav` about 1.9 MB with non-zero samples; the user hears the station | all zero: ASRC/I2S not running, compare `AFE_CONNSYS_I2S_CON`/`AFE_ASRC_2CH_CON0` with the vendor sequence |

Closing the devices switches the functions off again; no test leaves GPS or FM powered.

## 6. Kernel configuration

Nothing new is needed for the modules, the tools or a pty for gpsd (`CONFIG_UNIX98_PTYS=y`,
`CONFIG_FW_LOADER=y`, `CONFIG_GPIO_CDEV=y`, `CONFIG_SND_SOC_MT6768=y`,
`CONFIG_SND_SOC_MT6768_MT6358=y` are set). Not set and relevant only to path B of 2.5:
`CONFIG_ANDROID_BINDER_IPC`. `CONFIG_PPS` is not set (gpsd works without it).
The sound patch is a source change, not an option.

## 7. Live checks needed (read-only commands for the live agent)

1. `ls -l /lib/firmware/WMT_SOC.cfg /lib/firmware/mt6631_fm_v1_patch.bin /lib/firmware/mt6631_fm_v1_coeff.bin /lib/firmware/fm_cust.cfg`
2. `gpioinfo | grep -E 'line +(73|94):'` and `grep -E '^pin (73|94) ' /sys/kernel/debug/pinctrl/*/pinmux-pins`
   — both lines unclaimed before the overlay.
3. The stock GPS user space, from the untouched `super` partition, read-only: now a script,
   `scripts/vendor_extract.py` (section 11.3; it mounts nothing and needs no device-mapper). Answers: is the 61440-byte firmware
   head `fb417bf3fb41c982fb414681fb412681` in `libmnl.so` (path A), which libraries and sockets
   `mnld` needs (path B), and closes the "assumed for MT6631" in 2.2.
4. `aplay -l; arecord -l; amixer -c 0 controls | grep -iE 'UL2|UL3|CONNSYS'` — the capture device
   number of "Capture_2" and the control names before/after the sound patch.
5. After `modprobe gps_drv`: `dmesg | grep -E 'GPS|gps' | tail -40`.
6. VCN28 really switched by GPS/FM on: while `stpgps_bridge listen -t 20` runs in another shell,
   `grep -i -A3 vcn28 /sys/kernel/debug/regulator/regulator_summary` — the consys device
   (`18002000.consys`) listed as a consumer of the VCN28 LDO with the use count one higher than
   with GPS off, 2800 mV.
7. Before arming the one-boot trial (section 10.5):
   `modprobe -c | grep -E '^(install|options) (wmt_drv|btif|wifiport_shim)'` prints nothing.

## 8. Only the user can do

- Put the phone at a window or outside for the fix (step G6), 15 minutes or more for a cold start.
- Plug in a wired headset for F2/F3, and say whether the station is audible in F4.
- Decide about path B if it comes to that: it means running MediaTek's closed binaries from the
  phone's own vendor partition in a container.

## 9. Open risks

- The first function-on of GPS and of FM on this port is itself untried: if the firmware does
  not answer the command, WMT asks it to assert and resets the whole chip
  (`wmt_core.c:483-488`). Whether that reset brings WiFi back on this port has never been seen;
  `scripts/wmt_try.sh guarded` reboots the phone if it does not.
- A malformed message on the raw GPS channel, or an unsupported FWCTL opcode, may make the connsys
  firmware assert; WMT then resets the whole chip and WiFi/Bluetooth reconnect. The default test
  steps send only what the stock driver itself sends (function on/off, FWCTL opcode 6).
- GPS on and FM on both use VCN28 and the 26 MHz buffer that WiFi/Bluetooth already hold; no new
  regulator or clock is touched, but FM/GPS activity next to WiFi on mainline is untried
  (desense handling in the vendor GPS driver is empty for MT6768, `stp_chrdev_gps.c:944-995`).
- `wmt_func_fm_on` dereferences the WMT configuration without a NULL check (`wmt_func.c:722`):
  FM power-up without `WMT_SOC.cfg` would oops. The file is in the image and is read at boot.
- The pin configuration of GPIO94 through the mainline pin controller, and the ASRC lock on the
  FM I2S, are the two places where "compiles" says nothing; steps G4 and F4 are their tests.
- opengps-mtk on an MT6631 is unproven; if its protocol does not match, a fix needs either
  path B or reverse engineering with a stock capture that cannot be made while Android is not
  bootable.

## 10. After the first phone run: the function table of `wmt_drv`

`PT/` below = the tree the trial module was built from: `/src/port` at its git HEAD plus
radio_port's layers (`/src/agents/gps_fm/wmt/port/connectivity/common/common_main/` in the
volume). `core/wmt_core.c`, `core/wmt_func.c`, `core/wmt_ctrl.c` and `platform/wmt_plat_alps.c`
have the same line numbers there as in `V/`; `platform/mt6768.c`, `core/wmt_ic_soc.c` and
`platform/mtk_wcn_consys_hw.c` do not (the port's baseline is a newer drop), so those three are
cited from `PT/`.

### 10.1 What the phone showed (orchestrator's run; permanent boot, kernel srv1)

- `pre`: all PASS/INFO: pins 73 and 94 unclaimed, `WMT_SOC.cfg` read, co-clock type 1.
- `gps`: `/dev/stpgps` (191,0) appears. Opening it: `wmt-exp: OPID(3) type(2) start`, then
  `WMT-CORE: ops for type(2) not found`, `type(0x2) function on failed, ret(-5)`,
  `GPS_open: WMT turn on GPS fail!`.
- `fm`: `/dev/fm` appears, `fm_cust.cfg` loaded, then `mt6631_pwron: WMT turn on FM Fail!`,
  ioctl POWERUP returns ENODEV.
- WiFi and hci0 stayed up through both.
- The kernel log of that run: `mainline_boot/logs/36_gps_fm.dmesg.txt` (GPS 1737-1757, FM
  1826-1843).
- `install` copied `.ko.gz`; modprobe did not find them. Fixed: plain signed `.ko` now.

### 10.2 Cause (read)

- `PT/core/include/wmt_func.h:43-55`: `CFG_FUNC_FM_SUPPORT` is 1 only with
  `IS_ENABLED(CONFIG_MTK_FMRADIO)`, `CFG_FUNC_GPS_SUPPORT` and `CFG_FUNC_GPSL5_SUPPORT` only with
  `IS_ENABLED(CONFIG_MTK_COMBO_GPS)`. BT, WiFi and ANT are switched on unconditionally there,
  which is why those worked.
- `PT/core/wmt_core.c:51-90`: the table `gpWmtFuncOps[]` gets its `[WMTDRV_TYPE_FM]` (59) and
  `[WMTDRV_TYPE_GPS]` (65) entries under those switches; `opfunc_func_on` (1277-1362) finds a NULL
  entry and logs "ops for type(%d) not found" (1343), result -5.
- `radio_port/Kbuild` passes `-DCONFIG_MTK_COMBO -DCONFIG_MTK_COMBO_CHIP_CONSYS_6768
  -DCONFIG_MTK_BTIF -DCONFIG_MTK_COMBO_WIFI -DCONFIG_MTK_CONNSYS_DEDICATED_LOG_PATH`; neither of
  the two. The stock kernel has both: `CONFIG_MTK_COMBO_GPS=y`, `CONFIG_MTK_FMRADIO=y` in
  `merlin_defconfig`. No source file is missing: `wmt_func.c` is compiled already, its GPS and FM
  parts are just preprocessed away.
- My first report said radio_port needs no change. I had checked the exported symbols and the
  `CONFIG_MACH_*` switches, not this table.

### 10.3 The fix, and what has to be rebuilt

One line in `radio_port/Kbuild` (`patches/radio_port-Kbuild-gps-fm-func-ops.patch`, apply with
`patch -p1` from the project root, then `radio_port/modules_build.sh srv`):

    subdir-ccflags-y += -DCONFIG_MTK_COMBO_GPS=1 -DCONFIG_MTK_FMRADIO=1

(`IS_ENABLED()` needs the value 1, a bare `-D…` would also give 1; `=1` says it.)

`wmt_build.sh` does radio_port's build with that patch on a private copy and puts the signed,
uncompressed module into `out/wmt-try/wmt_drv.ko`. Last run: `errors=0 undefined=0`, six modules
built; `vermagic 7.4.0-rc5-next-20261203mt6768-srv1+ SMP preempt mod_unload aarch64`,
`depends: btif,wifiport_shim`, signed with the build tree's key, the three `port_*` parameters of
radio_port present.

**Only `wmt_drv.ko` has to be replaced.** `wifiport_shim`, `btif`, `wmt_chrdev_wifi`,
`wlan_drv_gen4m`, `bt_drv` stay as installed. Checked three ways (`out/wmt-try/compare.txt`):

1. Which compiled objects have the two symbols anywhere in their sources or headers (kbuild's
   dependency lists, `.*.o.cmd`): four, all inside `wmt_drv`: `core/wmt_core.o`,
   `core/wmt_func.o`, `common_detect/drv_init/gps_drv_init.o`, `fm_drv_init.o`. Nothing in the
   WiFi or Bluetooth driver sees them, and `CFG_FUNC_*` occurs only in `wmt_core.c`,
   `wmt_func.c`, `wmt_func.h` (table entries, functions, `extern` lines: no struct member).
2. Every defined symbol (name, type, size) of each module of the new build against the set in
   `radio_port/out/modules-srv`: the five other modules are identical (132, 388, 119, 5719, 134
   symbols). `wmt_drv` differs only by the added GPS/FM functions and tables
   (`wmt_func_gps_ops`, `wmt_func_fm_ops`, `wmt_func_gps_on`, `wmt_func_fm_on`, `gCmbPinCtrl`, …)
   and the size of `do_gps_drv_init` / `do_fm_drv_init`.
3. The exported symbols of `wmt_drv`: the same 108 names.

The two `drv_init` functions that change are not called in this build: they belong to the
built-in mode, and the port runs "kernel object mode" (`MTK_WCN_REMOVE_KO` 0;
`mainline_boot/logs/35_step1_boot.dmesg.txt:1389`). So the change in behaviour is exactly: GPS
and FM function on/off exist.

### 10.4 The function-on paths, followed to the end (read)

What `gps_drv` and `fmradio_drv` take from `wmt_drv` (undefined symbols of the built modules
against the export list): GPS: `mtk_wcn_wmt_func_on/off`, `mtk_wcn_wmt_msgcb_reg/unreg`,
`mtk_wcn_stp_send_data/receive_data/register_event_cb/is_ready/is_rxqueue_empty`,
`mtk_wmt_gps_mcu_ctrl`, `mtk_wmt_gps_suspend_ctrl`, `mtk_wmt_get_gps_lna_pin_num`,
`mtk_wcn_wmt_co_clock_flag_get`, `mtk_wcn_wmt_ic_info_get`, `mtk_wcn_wmt_assert`,
`connsys_log_*`. FM: `mtk_wcn_wmt_func_on/off`, `mtk_wcn_wmt_msgcb_reg`,
`mtk_wcn_stp_send_data/receive_data/register_event_cb`, `mtk_wcn_wmt_chipid_query`,
`mtk_wcn_wmt_ic_info_get`. All exported by the installed and the new module alike.

Both functions go the way Bluetooth already goes on this port (`mtk_wcn_wmt_func_on` →
`PT/core/wmt_exp.c:127-185` → the WMT thread → `opfunc_func_on`), then their own `func_on`:

**GPS**, `wmt_func_gps_on` (`wmt_func.c:518-558`), in order:

| step | code | what it needs | on this phone |
|---|---|---|---|
| configuration | `if (!pConf) return -1` (525); `wmt_conf_get_cfg`, `PT/core/wmt_conf.c:655-661`, is NULL unless the file was read | `/lib/firmware/WMT_SOC.cfg` | read (`pre` PASS) |
| VCN28 on | 531-535 → `wmt_plat_soc_paldo_ctrl` (`wmt_plat_alps.c:1616-1640`) → `PT/platform/mtk_wcn_consys_hw.c:758` → `consys_hw_vcn28_ctrl`, `PT/platform/mt6768.c:1784-1802`: `regulator_set_voltage(2.8 V)`, `regulator_enable`; errors are logged, never returned | regulator "vcn28" | `vcn28-supply` is in radio_port's overlay and the boot log has no "Regulator_get VCN_2V8 fail"; the log line "turn on vcn28 for fm/gps usage in co-clock mode" prints either way, so the proof is `regulator_summary` while GPS is on (section 7, check 6). A dead VCN28 would not fail function-on: it would leave the LNA supply off |
| GPS_SYNC, host | `WMT_CTRL_GPS_SYNC_SET` (408) → `wmt_ctrl_gps_sync_set` (`wmt_ctrl.c:1085-1100`, always 0) → `wmt_plat_soc_gps_sync_ctrl` (`wmt_plat_alps.c:1332-1337`) | nothing | logs "host gps sync pin not defined!!!" (normal) |
| GPS_SYNC, chip | `ic_pin_ctrl(WMT_IC_PIN_GSYNC)` (419) → `mtk_wcn_soc_gps_sync_ctrl`, `PT/core/wmt_ic_soc.c:1945-1966` | nothing: MT6768 has no `OPT_GPS_SYNC` (`PT/platform/mt6768.c:2438-2451`), so no register is written ("gen3(6631) CONSYS can not access reg:0x80050078 … may cause bus hang", comment at 1950) and 0 is returned, which also keeps the register fallback (`gCmbPinCtrl`, 421-438) from running | logs "This chip no need to sync GPS and MODEM!" (normal) |
| LNA | `wmt_gps_lna_enable=0` in `WMT_SOC.cfg` → "host pin used for gps lna" (449) → `wmt_ctrl_gps_lna_set` (`wmt_ctrl.c:1103-1118`, always 0) → `wmt_plat_soc_gps_lna_ctrl` (`wmt_plat_alps.c:1351-1425`) | consys pinctrl states `gps_lna_state_init/oh/ol` | without my overlay: "get consys pinctrl fail" (1382), returns 0, GPS still switches on, amplifier off. With it: GPIO94 high |
| function-on command | `wmt_func_gps_ctrl` → `wmt_core_func_ctrl_cmd(WMTDRV_TYPE_GPS, on)`, `wmt_core.c:442-520`: WMT packet type 1 (command), opcode 6, length 2, parameters `02 01`; expected event: opcode 6, length 1, status 0. Sent only when `wmt_gps_suspend_ctrl == 0` (549): that field is not a key of `WMT_SOC.cfg` (`PT/core/wmt_conf.c:130-150`) and is set only by the suspend operation, so it is 0 | the connsys firmware (the ROM patch radio_port already loads) | **not known until it runs**: no host-side condition is left |
| after | `opfunc_utc_time_sync` (`wmt_core.c:1361`, 3302): the same command Bluetooth-on already sends | — | — |

Then `GPS_open` (`V/gps/stp_chrdev_gps.c:999-1060`): "WMT turn on GPS OK!", `mtk_wcn_stp_is_ready`
(true while WiFi/Bluetooth run), event callback on STP channel 2, wake lock, and
`GPS_handle_desense` (944-997), which is empty for MT6768 (only MT6739/6580/6765/6761 have code
there). The LNA call at 1011-1013 is under `CONFIG_GPS_CTRL_LNA_SUPPORT`, not set here (the LNA
goes through WMT as above). Nothing else on the host.

**FM**, `wmt_func_fm_on` (`wmt_func.c:717-743`):

| step | code | what it needs | on this phone |
|---|---|---|---|
| configuration | `pConf->co_clock_flag` (722), no NULL check | `WMT_SOC.cfg` | read; without it this would oops |
| VCN28 on | 724-728, `FM_PALDO` → the same `consys_hw_vcn28_ctrl` as GPS; skipped when GPS holds it (bit `WMT_GPS_ON` of `gGpsFmState`) | regulator "vcn28" | as for GPS |
| function-on command | `wmt_core_func_ctrl_cmd(WMTDRV_TYPE_FM, on)` (733): parameters `01 01` | firmware | **not known until it runs** |

There is no pin or I2S call in this path: `wmt_func_fm_on` does not touch `WMT_IC_PIN_AUDIO` or
the host I2S pins (the FM sound path is inside the SoC, section 3.3). After "WMT turn on FM OK!"
(`V/fmradio/chips/mt6631/pub/mt6631_fm_lib.c:248-257`) everything is FM's own traffic on STP
channel 1 (`FM_TASK_INDX`, `PT/include/stp_exp.h:46`): `mt6631_PowerUp` (1028-1168) writes host
registers through FM commands, reads the chip id (must be 0x6631, 1113-1125), loads
`mt6631_fm_v1_patch.bin` / `mt6631_fm_v1_coeff.bin` (present, `pre` PASS), digital init, fine
tune. From `wmt_drv` it uses only the eight exports listed above.

What can still fail, and how it shows:

| kernel log | meaning |
|---|---|
| `WMT-CORE: ops for type(N) not found` | the old `wmt_drv` is running (trial not loaded) |
| `WMT firwmare no rx event, trigger f/w assert. sub-driver type:N` (`wmt_core.c:485`) | the firmware did not answer function-on; WMT makes it assert and resets the whole chip: WiFi and Bluetooth drop and, if the reset works on this port, come back |
| `WMT-CORE: wmt_func_ctrl_cmd, 0 != status(S)` (514) | the firmware answered and refused; no reset, `open` returns ENODEV |
| `WMT do VCN28 PMIC on fail!` | regulator; function-on continues |
| `fm sys error, reset hw, chip_id = …` | FM function is on but the FM part did not answer with 0x6631 |

### 10.5 Trying the rebuilt `wmt_drv` for one boot, WiFi as the fallback

Nothing installed is replaced and `connsys-up` is not edited. `scripts/wmt_try.sh arm FILE` copies
the trial module to `/var/lib/wmt-try/` and writes `/etc/modprobe.d/zz-wmt-try.conf` with
`install wmt_drv /usr/local/sbin/wmt-try-once`. At the next boot the `modprobe wmt_drv` of
`connsys-up` runs that helper instead of loading `/lib/modules/<release>/extra/wmt_drv.ko`. The
helper **first deletes the conf file and syncs** (so the boot after this one is on the installed
set whatever happens; if it cannot delete it, it does not try at all), starts a one-shot timer
(below) and then `insmod`s the trial file; if `insmod` fails it loads the installed module in the
same boot. `wmt_chrdev_wifi`,
`wlan_drv_gen4m` and `bt_drv` are the installed ones and bind to whichever `wmt_drv` is loaded.
Four minutes after the helper started, the timer reboots the phone if there is no `wlan0`
interface; it is set before `insmod`, so it also covers a module load that hangs or oopses. A boot
that hangs harder than that costs one of U-Boot's three unconfirmed boots (`boot_try`), and the
next one is already back on the installed module.

Nothing loads `wmt_drv` before `connsys-up`: its only module aliases are `sdio:` ids of discrete
MediaTek combo chips (`modinfo -F alias`), the other radio modules have none, and the image has no
`modules-load.d` entry. If something did (root still read-only), the helper would load the
installed module and leave the trial armed: `status` then shows "armed" together with "no trial
ran", and the kernel log has "wmt-try: cannot remove".

The signed plain `.ko` files (`wmt_drv.ko` here, `gps_drv.ko` and `fmradio_drv.ko` in
`out/modules-srv`) have not been loaded on the phone yet (the first run used the unsigned build
outputs). They are signed the same way as radio_port's installed modules (`modules_install`
against the same build tree); if `insmod` refuses the trial file, the helper falls back.

On the phone, as root (files from `out/wmt-try/` and `scripts/`):

    sh wmt_try.sh arm /root/gps_fm/wmt_drv.ko     # "install wmt_drv /usr/local/sbin/wmt-try-once", "armed for the next boot only"
    systemctl reboot
    # after the boot:
    sh wmt_try.sh status
    dmesg | grep wmt-try
    sh wmt_try.sh guarded sh /root/gps_fm/test_gps_fm.sh gps;  tail -f /root/wmt_try_guarded.log
    sh wmt_try.sh guarded sh /root/gps_fm/test_gps_fm.sh fm;   tail -f /root/wmt_try_guarded.log

`guarded` runs the test detached from the ssh session and, if `wlan0` was up before the test and
is not up again 60 s after it, saves the last 150 kernel log lines to the log file and reboots
(into the installed set). Use it for the first GPS and the first FM function-on.

| check | pass | fail |
|---|---|---|
| trial loaded | `status`: "this boot: the TRIAL wmt_drv was loaded" and "running wmt_drv HAS the GPS/FM function ops"; dmesg "wmt-try: one-boot trial of /var/lib/wmt-try/wmt_drv.ko" | "the trial failed to load, the installed wmt_drv is running": `dmesg` has the insmod error |
| WiFi stack unchanged | `wlan0: up`, the usual address; `hciconfig hci0` UP RUNNING (bluetooth-bridge.service active) | no `wlan0`: the guard reboots after 4 minutes; report the dmesg of that boot if reachable over USB |
| GPS function on | `PASS: GPS function switched on and off through WMT`, `PASS: driver log: WMT turn on GPS OK!`; kernel log in this order: `OPID(3) type(2) start`, `turn on vcn28 for fm/gps usage in co-clock mode`, `host gps sync pin not defined!!!`, `This chip no need to sync GPS and MODEM!`, (`get consys pinctrl fail` without the overlay), `OPID(3) type(2) ok`, `WMT turn on GPS OK!`. (`host pin used for gps lna` is an info line of the `[WMT-FUNC]` tag, of which the boot log shows only warnings: it may not print.) | one of the lines of the table in 10.4 |
| GPS firmware talks | `PASS: GPS firmware tick read three times and advancing` | `EFAULT` from `fwtick` with GPS on = this firmware does not answer FWCTL opcode 6: GPS on is still proven by the line above; then `test_gps_fm.sh gpsraw` |
| FM | `PASS: FM powered up, chip id 0x6631 read from the chip, RSSI read`; kernel log `WMT turn on FM OK!`, `pwr on seq ok` | table in 10.4 |
| after the tests | `wlan0` up, hci0 up, `wmt_try.sh status` | — |

The next reboot is on the installed module by itself (`wmt_try.sh status` then says "the installed
wmt_drv (no trial ran)"). To make the change permanent: apply the Kbuild patch, run
`radio_port/modules_build.sh srv` and `mainline_boot/kernel_srv_modules.sh` as usual; only
`wmt_drv.ko` differs from what is installed.

### 10.6 Proven and not proven

- **Read:** the cause (10.2), every step of both function-on paths and what each needs (10.4).
- **Built and compared:** the new `wmt_drv.ko`; that no other module changes (10.3).
- **Checked here without a phone:** `wmt_try.sh arm` with the real kmod in a container:
  `modprobe -n -v wmt_drv` shows `install /usr/local/sbin/wmt-try-once` after `btif` and
  `wifiport_shim`, and the plain `insmod extra/wmt_drv.ko` again after `disarm`; the helper's
  paths (trial loaded; trial fails → installed module; conf file cannot be deleted → installed
  module; guard timer started before `insmod`; guard without `wlan0` → reboot) with stand-ins
  for `insmod`/`modprobe`/`systemd-run`/`systemctl`.
- **Not proven** (when this section was written; the first item and the helper under the real
  boot have since passed on the phone, 11.1): that the firmware accepts function-on for GPS
  (type 2) and FM (type 1) on this port; that a whole-chip reset recovers WiFi here; the helper under the real boot (systemd
  timer, root file system writable when `connsys-up` runs: `connsys.service` is ordered after
  `local-fs.target`).
- Live check before arming (read-only): `modprobe -c | grep -E '^(install|options) (wmt_drv|btif|wifiport_shim)'`
  should print nothing (the image has no `/etc/modprobe.d` entries of its own;
  `options wmt_drv …` lines, if any, are passed on by the helper).


## 11. After the second phone run: engine, vendor files, merged device tree, FM corrections

### 11.1 What the phone showed (orchestrator's run with the rebuilt `wmt_drv`, one-boot trial)

Both first proofs pass. GPS: "WMT turn on GPS OK!", firmware tick 2373250 → 2406755 → 2440306;
the LNA step logged "get consys pinctrl fail" (no overlay yet, as expected). FM: "WMT turn on FM
OK!", chip id 0x6631 from register 0x62, eco 0x8a00, power-on sequence ok, RSSI -110 dBm at
100.0 MHz. `gpsraw`: 0 bytes in 20 s. WiFi and Bluetooth stayed up; the trial removed itself.
So proven on the phone: section 10's cause and fix, GPS and FM function-on, WMT's FWCTL path
to the GPS firmware, the FM register path. Not yet seen: one byte on the GPS data channel
(STP channel 2) in either direction.

### 11.2 FM: the scan's unit, and the two version numbers

- `FM_IOCTL_SOFT_MUTE_TUNE` returns the chip's signed 10-bit RSSI reading unconverted
  (`mt6631_soft_mute_tune`, `chips/mt6631/pub/mt6631_fm_lib.c:1913-1935`, `*rssi = RSSI`);
  `FM_IOCTL_GETRSSI` converts it: `mt6631_GetCurRSSI`, same file 1634-1643,
  `dBm = (reading * 6) >> 4`. `fmtool scan` printed the reading with "dBm" behind it. Fixed: it
  prints `-93 dBm (reading -246)`. The run without a headset, converted: -93 … -111 dBm, the
  floor being the `-110` of the single probe.
- The scan's verdict is now two lines: "the tuner measures" (values differ across the band) and
  "reception", which is the driver's own station test and nothing else: RSSI, PAMD, ATDC, MR,
  PRX and soft-mute gain against the thresholds of `fm_cust.cfg` (same file 1923-1933), the
  test the stock scan uses. Exit 0 only with at least one such step, 3 without. The first run
  reported no step marked, so it reads `NO STATION` under this rule. How many steps stand 10 dB
  (27 reading units) above the band's median is printed as information only: the 18 dB spread
  of that run without an antenna shows that level alone cannot tell a station from a spur.
- `fmtool` now sets the antenna back to "long" before power-down when `-s` was used: the driver
  drives the short-antenna switch only in `mt6631_SetAntennaType` (same file 278-294), so
  without that GPIO73 would stay high after the tool exits.
- "ROM version: v0" in the driver log is the register value (`mt6631_get_rom_version`,
  942-946); the driver adds 1 afterwards (line 982) and that is what `fmtool` prints ("ROM v1")
  and what selects `mt6631_fm_v1_*.bin`. "Patch version: 0x00000000" is bytes 38-39 of the
  **coefficient** file (984-986; the vendor's own comment: "to be confirmed"); in this phone's
  `mt6631_fm_v1_coeff.bin` those two bytes are `00 00` (`xxd -s 32 -l 16`:
  `6b40 7400 7840 0000 0004 0600 ab2a 0601`). So 0 is this file's value, not a failed
  download; both files were loaded (`mainline_boot/logs/38_wmt_try.dmesg.txt:2091-2100`). The
  "expected non-zero" in step F1 was my assumption and is removed.

### 11.3 Reading the old vendor partition: `scripts/vendor_extract.py`

What the kernel could mount (`/src/out/linux-srv/.config`): `CONFIG_EXT4_FS=y`,
`CONFIG_BLK_DEV_LOOP=y`, `CONFIG_BLK_DEV_DM=y`, `CONFIG_FUSE_FS=y`; **`CONFIG_EROFS_FS` is not
set**, and whether this ROM's vendor image is ext4 or EROFS is not known. The script therefore
mounts nothing at all: it opens `super` `O_RDONLY`, parses the LP metadata itself, copies the
extents of `vendor` into an image file under `/root/gps_fm/work`, and unpacks that file with
`debugfs -R "rdump …"` (ext4, e2fsprogs) or `fsck.erofs --extract` (EROFS, package
`erofs-utils`, probably not installed: `--list` already shows which of the two it is, and the
full run stops with exit 3 before copying anything and names the package).

Refusals (exit 1, nothing written): `--super` is not a block device; its partition label
(`PARTNAME` in sysfs) is not `super`; the device or anything stacked on it appears in
`/proc/self/mountinfo`; no valid LP geometry; no metadata slot whose SHA-256 checksums hold;
`vendor` does not start with a file-system signature; not enough free space (twice the image
for ext4, five times for EROFS, plus 256 MiB).

LP layout: AOSP `system/core/fs_mgr/liblp/include/liblp/metadata_format.h` (read through the
browser tool): geometry at byte 4096, copy at 8192, magic 0x616c4467; metadata slots from
12288, backups after all primaries; header magic 0x414C5030, v10.0-10.2; partition entry 52
bytes, extent 24 bytes (sectors of 512 bytes, target type 0 = linear). Primary and backup are
both verified and compared.

File choice is by name, not by path. Checked against a published vendor file list for this
phone (`merlin-vendor.mk`, branch 14, github.com/SingkoLab/vendor_xiaomi_merlin; 1380 vendor
files): the rule picks 55, among them `bin/mnld`, `bin/mtk_agpsd`, `bin/lbs_hidl_service`,
`lib/libmnl.so` **and** `lib64/libmnl.so` (that tree is Android 14; the phone's own vendor,
Android 11, has only the 32-bit one: section 12), `lib64/libDR.so`, `lib(64)/hw/gps.default.so`,
`lib64/lbs_hidl_service-impl.so`, `etc/MNL_Config.xml`, `etc/slp_conf`, `etc/gnss/*`,
`etc/init/init.gps_drv.rc`, `etc/security/cacerts_supl/*`, and nothing unrelated. That list
has no `vendor/etc/gps/` directory and no separate GPS firmware file. Added to the names: the
shared libraries the picked programs name in `DT_NEEDED`, as far as vendor has them, `.rc`
files that mention a GPS service, and `build.prop`.

Run (phone, root; first line touches nothing but reads the table):

    python3 /root/gps_fm/vendor_extract.py --list
    python3 /root/gps_fm/vendor_extract.py

Expected output of `--list`: `LP geometry (primary …): ok`, `(backup …): ok`, one line per
metadata slot `primary ok v10.x, backup ok v10.x, primary vs backup: identical`, then the
table `partition attr group bytes content extents`, with `vendor` (no slot suffix expected on
this phone) showing `ext4` or `erofs` under content, and `RESULT: list only, nothing copied`.
Expected output of the full run: `image: …/vendor.img, N bytes, sha256 …`, `unpacked N files`,
`ro.vendor.build.fingerprint = …`, `ro.vendor.build.date = …` (30 Dec 2023 according to the
saved `getprop`), the list of copied files with sizes and reasons, the `DT_NEEDED` lists, `work
files removed`, and the last line `RESULT: mnld found, libmnl found, N files in
/root/gps_fm/vendor_files` (N about 55-70). In that directory: `vendor/<path>` (the files),
`MANIFEST.txt` (sha256, size, path, reason), `needed.txt`, `vendor_filelist.txt` (every path
in vendor), `lp_layout.txt`, `vendor_build.prop`. Copy the whole directory to
`hw_port/gps_fm/vendor_files/`. A few minutes; work space on the root file system for the
duration: twice the size of `vendor` (five times if EROFS), checked before the copy starts.

Tested here (`tests/run.sh`, container without network): an independent LP writer
(`tests/mk_fake_super.py`) builds a super around ext4 and compressed EROFS images, one extent
and two extents in reversed order, header v1.0 and v1.2, primary copy damaged; list and
extract give the planted files, the symlinks and the `DT_NEEDED` closure; the refusals for a
plain file, an empty image and a missing file-system signature. The block-device branch has its own run (`tests/run_blockdev.sh`, privileged container): on
read-only loop devices over GPT disks, list and extract through a partition labelled `super`
(size read from the device, also through a symlink as `by-partlabel` is), refusal of another
label, of a whole disk, and of a device that is mounted read-only. **Not testable here:** the
real table of this phone.

### 11.4 The engine: opengps-mtk on this phone

Source: github.com/pminervini/opengps-mtk, GPL-2.0-or-later, commit c759ebd, Python 3 + numpy.
`engine/upstream/` is the untouched tree, `engine/opengps/` the copy that runs,
`engine/merlin.patch` the difference in the two upstream files that changed, `engine/gps-engine-test`
the wrapper. It was written on an MT6755 tablet (MT6625L radio); nothing in it knows the MT6631.

**How it drives `/dev/stpgps`, checked against `gps_drv` (line numbers: vendor
`gps/stp_chrdev_gps.c`, which the port compiles):**

| engine call (`opengps/fwload.py` `class Chip`) | driver side | result |
|---|---|---|
| `os.open(path, O_RDWR)` | `GPS_open` 999: GPS function on through WMT | same as `stpgps_bridge`; proven on the phone |
| `os.write(fd, frame)`, whole frame in one call, retry on `ENOSPC` | `GPS_write` 223-281 takes up to 16384 bytes (`STP_GPS_BUFFER_SIZE`, 118-122) and hands them to `mtk_wcn_stp_send_data` as **one STP packet**; the packet header has 12 bits of length (`common_main/core/stp_core.c:2691-2692`); `-ENOSPC` when STP took nothing (window of 7, `stp_core.h:125`) | upstream's longest frame is 2812 bytes on the wire (1400-byte firmware chunk, every `AA`/`DE` doubled): legal, and still one write as upstream proved it on the tablet. **Changed** only in that a frame over 4095 bytes would be split instead of going out with a wrong length (`GPS_WRITE_MAX` sets another limit) |
| `select()` then `os.read(fd, 4096)` on a blocking fd | vendor driver has no `.poll`; the port adds `GPS_poll` (`kernel/fixups/port74_gps_fm.py:47-65`) on `GPS_wq`, readable when the channel's RX queue is not empty; `GPS_read` 282-373 returns `-EAGAIN` on an empty queue only with `O_NONBLOCK`, otherwise sleeps | with a wrong `poll` a blocking read would hang the engine. **Changed:** the device is opened `O_NONBLOCK` and every wait ends in a read attempt whatever `select()` said; bytes are counted by "announced by select" / "not announced" and printed (`transport:` line), which tests `GPS_poll` on the phone for the first time |
| `ioctl(fd, 11)` co-clock flag, `ioctl(fd, 10)` RTC flag (printed only) | `COMBO_IOC_CO_CLOCK_FLAG` 776-781 and `COMBO_IOC_RTC_FLAG` 770-775 return the value as the result | numbers match; informational |
| 9, 7, 8 are named in the source, not called | 782-803, 750-769 (7 and 8 write an `int` to the pointer argument) | `handshake.py` reads 7 and 8 with a buffer |

Not used by the engine: FWCTL (17), wake lock (14/15), LNA pin (16): the LNA is switched by
the driver itself at open/close once the overlay is in.

**What has to be adapted for the MT6631, in the order the phone can answer it:**

1. *Does the GPS ROM of this chip speak this protocol at all?* `gps-engine-test handshake`
   sends upstream's `FE08` configuration frame and waits for `FE31`. It needs no firmware file.
   The earlier `gpsraw` result (silence for 20 s) fits upstream's description (the ROM waits
   for the host) but proves nothing either way.
2. *The configuration.* `opengps/gpscfg.py` builds the 106-byte `FE08` payload from values
   measured on the tablet; the clock fields are u16[28] = 25999 (26 MHz), u16[29] = 3, u16[30] =
   1 (co-clock). This phone's GPS NVRAM file (`device_backups/…/nvdata_aprdeb/aprdeb/GPS`, 54
   bytes) has 26,000,000 at 0x18 and the driver's co-clock flag is compiled in
   (`kernel/gps/Kbuild:7`), so the same values are the first thing to try; the real ones are
   whatever this phone's `libmnl.so` sends, which needs the library (`GPS_CONFIG=file` passes
   another payload to every step).
3. *The firmware image.* Upstream cuts 61440 bytes out of the tablet's `libmnl.so` at a 16-byte
   head and accepts one SHA-256 only (`opengps/fwextract.py`). This phone's library is another
   build for another chip: `gps-engine-test fw` runs that first, and if it refuses, runs
   `opengps/fwfind.py`, which lists every place the head occurs with section, covering symbol
   and size, distance to the next one and checksums, and writes nothing. Choosing an image, or
   finding that the MT6631 needs none (the core's code may be in the chip's ROM/patch), is the
   work that needs `vendor_files/`. Nothing is downloaded into the chip on a guess: `boot` and
   `sky` take the file as an explicit argument.
4. *The messages after the start* (`FE00/FE10/FE01/FE02/FE03` per epoch, the crystal model
   constants in `ogps.py`, GPS L1 only) are the tablet's. Unknown for this chip until step 3
   works.
5. *This kernel:* nothing. *The phone:* `apt-get install python3-numpy` for the last step only.

**The wrapper** (`engine/gps-engine-test`; copy `engine/` to `/root/gps_fm/engine/`):

| step | what it does | pass line | no-sky / sky |
|---|---|---|---|
| `check` | python, numpy, `/dev/stpgps`, GPS ops in the running `wmt_drv`, LNA states in the device tree | `PASS` per item, `INFO` for numpy/LNA | — |
| `handshake` | open, listen 1 s, `FE08` up to 4 times | `PASS: the GPS boot ROM answered FE08 with FE31` | **first no-sky criterion**; on failure it says which: no byte back / bytes but no frame / frames but no `FE31`, with the counters, the first bytes and the kernel lines |
| `fw LIBMNL.SO` | known image → `engine_run/gps_core.bin`; else the candidate report | `PASS: a known firmware image was cut out` or `INFO: candidates found` | — |
| `boot FW [secs]` | `FE08`, 44 × `FE0C`, start, listen | `PASS: firmware download: every chunk acknowledged`, `PASS: core start: FE42 received`, `PASS: the core keeps talking: N epoch/status messages` (FE2C + FE42, at least one per two seconds) | **second no-sky criterion** (indoors, LNA off: epoch and status frames still come) |
| `sky FW [secs]` | the engine, cold start, default 300 s | `PASS: engine: core brought up…`, `PASS: no-sky criterion: N one-second epochs`, the satellite table (system, number, best C/N0, locked), `satellites reported: N, …`, and `PASS: position fix` | with sky view and the LNA (overlay): satellites with C/N0 ≥ 30 dB-Hz within a minute, a fix within about 15 minutes of a cold start (upstream's figures for the tablet) |

The position is printed only on request: `GPS_SHOW_POSITION=1 gps-engine-test sky …` (or
`… summary` afterwards) adds the engine's last fix line and the median of the run. Without it
the wrapper prints "position fix: YES/no"; the engine's own output (`console.txt`), its log and
the NMEA file stay in `/root/gps_fm/engine_run/` on the phone, mode 600. This is a deviation
from "prints a position" taken for privacy: the reports of these runs travel further than the
phone. Nothing is fetched from the network unless `GPS_DOWNLOAD=1` (upstream's
`--download`: the day's broadcast orbits from the IGS server at BKG). The chip-touching steps
should run as `wmt_try.sh guarded sh …/gps-engine-test handshake` (output in
`/root/wmt_try_guarded.log`).

**Tested here** (`tests/test_engine.sh` in the container, no network): upstream's 17 tests pass
against the patched copy; `merlin.patch` is exactly the difference; against a stand-in chip on
a pty (`tests/fake_gps_chip.py`, which answers as upstream's README describes the tablet):
handshake pass, and the two failure diagnoses (silent chip, wrong framing); the firmware search
reports two planted candidates and writes nothing; `boot` delivers 44 intact chunks; a
2812-byte frame leaves as one write and a 4412-byte one as 4095 + 317; a read error (what a
whole-chip reset gives) ends in a diagnosis with the counters, not a traceback; `boot` fails
with the right line against a core that starts and goes quiet and against a silent chip; `sky`
for 6 s prints the three planted satellites and no position-like number; with planted fix
lines the summary counts them and shows them only with `GPS_SHOW_POSITION=1`. **This proves the tools, not the chip:** the stand-in
was written from the same description as the engine. A pty also has a correct `poll`, so
`GPS_poll` is first exercised on the phone.

### 11.5 Device tree on the combined base

`build.sh` now merges the overlay onto
`mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb`
(sha256 e85ac3cd…44a3) and writes
`out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-gpsfm.dtb` (96191 bytes, sha256
fafdf403…1e76) for a RAM boot. `dts/dt_check.py` (run by the build, fails it otherwise):

- users of GPIO73 and GPIO94 in the base, looked for as pinmux cells, as `<&pio N …>` in any
  property (gpios, interrupts-extended), as `interrupts` under the pin controller, and as hogs:
  **none** (the same search finds the known users of GPIO93/165/179, so it does see them);
- merged against base: 20 properties added, 0 changed, 0 removed. Added: three pin groups
  under the pin controller (GPIO94, function 0, low / high / low), `pinctrl-names` and
  `pinctrl-0..3` on `consys@18002000` (which had none), the `/fm-radio` node with
  `lna-gpios = <&pio 73 0>`, three `__symbols__`.

Pass lines after the RAM boot (first `test_gps_fm.sh pre`: `wlan0` must be there, since the
consys node gained a default pin state):

- `test_gps_fm.sh gps`: `PASS: GPS LNA enable (GPIO94) is driven high while GPS is on`, then
  `PASS: GPIO94 is low again after GPS off`; the kernel log no longer has "get consys pinctrl
  fail"; `stpgps_bridge info` prints `GPS LNA pin: GPIO94`.
- `test_gps_fm.sh fmscan -s`: `antenna: short (built-in, LNA switch on)`,
  `PASS: FM short-antenna LNA switch (GPIO73) is driven high during the scan`,
  `PASS: GPIO73 is low again after the scan`, `PASS: tuner measures …`; and, if the built-in
  antenna exists on this board, `PASS: tuner measures and at least one station is received`.
  `FAIL: no station received` with both GPIO lines passing means the switch works and nothing
  is behind it (or no station is in reach): compare with a headset scan.
  The pin is read from the pin controller's debugfs `pins` file (mode, direction, output level).

### 11.6 FM sound without a kernel build: no

Checked in `/src/linux/sound/soc/mediatek/mt6768/`: the `CONNSYS_I2S` back-end DAI exists in
the AFE (`mt6768-dai-i2s.c:850`), but (a) the UL2/UL3 mixers have no connsys input and are
`static const` tables in the built-in AFE (`mt6768-afe-pcm.c:303-345`, routes 392-427), (b)
the card's links are a fixed array with no connsys link (`mt6768-mt6358.c:157-290`) and the
driver reads no routing from the device tree, (c) a second card cannot borrow the DAI: a
component binds to one card (`sound/soc/soc-component.c:1550-1552`) and a back end without a
front end has no PCM, (d) both drivers are built in (`CONFIG_SND_SOC_MT6768=y`,
`CONFIG_SND_SOC_MT6768_MT6358=y`), so a patched copy cannot be loaded beside them. So: queue
`patches/mainline-sound-mt6768-connsys-i2s-fm.patch` for the next kernel build. Both options
are tristate (`sound/soc/mediatek/Kconfig:74-92`); building them as modules in that kernel
would make later sound changes module-only.

### 11.7 Other changes, checks, risks

- `userspace/stpgps_bridge.c`: `frame`/`pty` now write at most 4095 bytes per call (same
  reason as the engine). Rebuilt; `./build.sh`: errors=0 undefined=0 warnings=41, overlay 0
  warnings.
- Test image `gps-fm-test` (Debian trixie + python3, numpy, pytest, e2fsprogs, erofs-utils) was
  built on the Mac's Docker for `tests/run.sh` (`tests/Dockerfile`; `docker build -t
  gps-fm-test tests/`); delete with `docker rmi gps-fm-test`.
- On the phone: `apt-get install erofs-utils` only if the script asks for it; `python3-numpy`
  for `gps-engine-test sky`.
- Live checks (read-only), in order: `vendor_extract.py --list`; `gps-engine-test check`.
- Only the user: sky view for `sky`; a wired headset for `fmscan` without `-s`.
- Risks: the handshake is the first data ever written to the GPS channel on this port; a frame
  the ROM rejects could end in a firmware assert and a whole-chip reset (WiFi and Bluetooth
  drop and are meant to come back; `wmt_try.sh guarded` reboots if they do not). The new
  default pin state on the consys node is applied at consys probe: it is empty, as on stock,
  but it is new for this kernel's probe path, hence the RAM boot first. If `libmnl.so` does not
  contain the head pattern, the engine route needs reverse engineering of this phone's library
  before anything can be downloaded into the chip, and the alternative is the vendor daemon in
  a container (path B of 2.5).

## 12. After the vendor files came back: the firmware image and the configuration of this phone

Source of everything in this section: `vendor_files/vendor/lib/libmnl.so` (ELF32 ARM, Thumb-2,
4472564 bytes, sha256 `770905431c7865c9db69c9eb595296137b95e08ba23c105ec18b797c5b849d70`) and
`vendor_files/vendor/bin/mnld` (ELF32, 604116 bytes), vendor build
`Redmi/merlin/merlin:11/RP1A.200720.011/V12.5.4.0.RJOMIXM`. There is **no `lib64/libmnl.so`**:
mnld and libmnl are 32-bit only. Addresses below are virtual addresses in `libmnl.so` unless
"mnld" is written (`.rodata`: file offset = address - 0x2000; `.data`/`.got`: address - 0x3000).
The binaries were disassembled (`objdump -d -M force-thumb`, in the test container without
network) and read; nothing of them was run on a CPU. Two arithmetic helpers were run in an
instruction emulator on the Mac itself (the Unicorn Python module is installed there, not in
the container) with every outside call replaced (12.3).

### 12.1 The `fw` step on the Mac copy, and where the image really is

`gps-engine-test fw` as delivered in round 3: `fwextract.py` knew no image; `fwfind.py` found
the 16-byte head `fb417bf3...2681` four times (file offsets 1809222, 2950036, 3195828, 3531748).
**None of these is this phone's image**: they are images of other chips (the library carries
33 images with a header, one per chip and revision), and the MT6768 image differs from that head in
its fourth byte, so a head search cannot find it. The image was located from the code:

| what | where in `libmnl.so` |
|---|---|
| chip selection inside `_BootDSP_UART_V2` (log tag "BotUrV2", strings "BINFO(): ..."): the two numbers x = config+44, y = config+52 | 0x98dc-0xa4d2 |
| y == 0xFFFF6768: if (x & 0xffff) != 0x1d0 -> "MT6768_WARNING(default)"; else if the CN0 factory-test flag (byte at 0x574bd6) is 1..7 -> "MT6765_E1_CW DSP"; else "MT6768_E1 DSP" | 0x9f40-0x9f68 |
| "MT6768_E1 DSP": image pointer 0x1e94c6, length 63890 (0xf992) | 0xbc46-0xbc68 |
| "MT6768_WARNING(default)": the same pointer and length | 0xb9b8-0xb9d6 |
| mnld sets x = 0x1d0, y = 0xffff6768 when `persist.vendor.connsys.chipid` is "0x6768" (the saved getprop of this phone has 0x6768) | mnld 0x2bd56-0x2bd68 |
| the CN0 flag is set next to the log "Enrty CN0 mode" and cleared again (factory test, `$PMTK001,809`); other writers were not searched for. With it set the library would load another image (0x2087ea), which the engine never does | 0x354f6, 0x357a6 |

So both MT6768 branches load **file offset 0x1e74c6, 63890 bytes**: an 8-byte header
`c5 7c 00 80 04 80 7b 00` (code size 0x7cc5 words = 63882 bytes, start address 0x8000, exec
address 0x8004, cipher key 123) and 63882 bytes of code beginning `fb 41 7b f8 fb 41 22 83`.
sha256 of header + code `8e2eb1c2e65c3321ffc133bf7ef619a8c2c82926b1e183dc432a573dd6758165`, of
the code alone `065aca38ea66c88b179525844a5ff121e36234284caaa50f62dcb1ce81ff3523`. The same
bytes sit a second time at 0x1d9b34 ("MT6765_E1"). The header is copied byte by byte at
0xa936-0xa98c, and the code pointer is image + 8 (0xa956).

### 12.2 What FE08 really carries, and how the image is cut (read)

The first message of the download is FE08 with 53 words (`movs r0,#8; movs r1,#53`, 0xb1a0-0xb1a4;
buffer built at 0xab6a-0xaf90), the same 106 bytes as opengps-mtk's `gpscfg.py`. Upstream's
"needed to start, meaning unknown" words are the image header:

| word | value for this phone | meaning, and where it is set |
|---|---|---|
| 0 | 0x1a | sub-command (0xab82, 0xab9c) |
| 1 | 0 | host state / next message index, 0 in stage 1 (0xab72-0xab76) |
| 2 | 0 | baud-rate code in the high byte, 0 for 115200 (0x984a-0x98ce) |
| 3, 4 | 451, 677 | from the reference clock: f * 0x91a2b3c5 >> 47 and f * 0x1b4e81b5 >> 44 for f = 26000000 (0x93e2-0x93fe) |
| 7 | 0x7cc5 | code size in 16-bit words, from the image header |
| 8, 9, 10 | 0x8000, 0x8004, 123 | start address, exec address, cipher key, from the image header |
| 11 | 49 | number of FE0C messages (0xaaee-0xab02) |
| 14 | 5 | constant (0xab88, 0xac68) |
| 15..28 | 157 15471 35208 1186 F 220 193 40 19036 30 14277 40 19036 25999 | clock/PLL words, function 0x9240 (12.3); F (word 19) is a flag word |
| 29 | constellation code & 15 | global 0x574c3e, set from the GNSS mode table at 0x32b56-0x32bb4: mode 0 (GPS+GLONASS, also the default entry) -> 3, mode 3 (GPS only) -> 5, mode 2 -> 7, mode 6 (GPS+GLONASS+Galileo+BeiDou) -> 23 & 15 = 7 |
| 30 | 1 | 1 when config byte 23 is 0xFE = co-clock (0xa554-0xa586) |
| 31..48 | 40 255 128 71 100 80 216 80 187 3 60 111 137 136 2 251 1 0 | RF table row for the clock frequency, function 0x9170, table at 0x1564b0 (12.3) |
| 49 | 0x0a00 + LNA pin = 0x0a5e | for a chip of capability level 4 that is not the MT6632: low byte = config+88, high byte 10 (0xaed6-0xaf48). The MT6768 is level 4 (table at 0x445c08, entry 9). mnld fills config+88 from `ioctl(fd, 16)` = `COMBO_IOC_GET_GPS_LNA_PIN` (mnld 0x2b1a6-0x2b1ea), which is the pin of the device tree's `gps_lna_state_*` = 94 (2.2) |
| 50 | 0 | 1 only for the MT6761 (0xaf4c-0xaf64) |
| 51 | 1 | 3 when the deep-stop helper 0x2a2cc says yes, 1 otherwise (0xaf68-0xaf7c) |
| 52 | 0x4f4e | constant (0xaf80-0xaf90) |

The cutting of the code (stage 1 loop 0xa9b6-0xaa9e, stage 2 0xb470-0xb6dc): pieces of 1400
bytes; for each piece the bytes 0xAA and 0xDE (the two that the framing escapes) are counted;
a piece with 14 or more of them is sent as two messages of 700 bytes (table entries 1,1;
0xa9f0-0xaa04, 0xb4d4-0xb4e2); the last piece is split only if its length plus its count
exceeds 1413 (0xaa40-0xaa4c). More than 254 messages is an error. Each FE0C is the u16 index
(from 1) followed by the bytes, unchanged (0xb4f4-0xb524, sent with id 12 at 0xb560-0xb562);
the chip's answer must carry the same index before the next one goes out (0xb5e8-0xb600), up
to five tries with a doubling wait. For the MT6768 image: 46 pieces, three of them (5, 6, 35)
with 21, 47 and 14 such bytes, so **49 messages**; for opengps-mtk's MT6755 image no piece
reaches 14, so 44 messages of 1400 bytes, exactly what upstream sends.

The image goes through the same serial channel as everything else (packet builder 0x4d6cc,
generic sender 0x1d564 with type `0xfe00 | id`). `libmnl.so` has no reference to
`/dev/gps_emi`; only mnld opens it (strings "mnld_gps_emi_init"), and the vendor driver behind
it (`gps/gps_emi.c`) has no firmware ioctl and is not built for merlin (2.1). The download does
not need EMI.

### 12.3 The clock words: emulated, and checked against the tablet's published values

Words 3, 4, 15..28 come from function 0x9240 (floating-point PLL arithmetic on the crystal
frequency), words 31..48 from function 0x9170 (picks one of ten 72-byte rows at 0x1564b0 by
frequency). Both are pure arithmetic. Instead of transcribing them they were run in the Unicorn
CPU emulator on the Mac (scratch tool, not delivered): the library's segments mapped into an
empty address space, no operating system behind it, and every call that leaves the two
functions replaced: the log function returns, `floor`/`ceil` are Python's, the crystal
frequency getter 0x4b800 returns a value given on the command line, any other PLT address
stops the run. Results:

- 26000000 Hz, no stored crystal value: words 3, 4 = 451, 677; 15..28 = 157 15471 35208 1186 0
  220 193 40 19036 30 14277 40 19036 25999; 31..48 as in the table above.
- Cross-check: opengps-mtk's `gpscfg.py` has the words a stock tablet sent (200 15471 33609
  1511 0 210 183 40 19032 30 14274 40 19032 25999). The emulated function gives **exactly these
  fourteen words for a crystal frequency of 26000041 Hz** (run: 26000040 gives 33648 in the
  third word, 26000041 gives 33609), and words 31..48 are equal for 26 MHz. So the function
  is the one that produced the tablet's words. Why the tablet's frequency was 41 Hz above
  nominal is assumed, not read: a stored measured value is the likely source (see below).
- The first argument of 0x9240 only lands in word 19; the clock type does not change the words.

What this leaves open: the getter 0x4b800 (used in the co-clock case, 0x92a4-0x92ca) first
asks 0xf0cf4 for a value (not read; taken to be stored calibration, absent on a first start),
otherwise takes config+28, or 26000000 if that is zero (0x4b824-0x4b834), and then, depending
on a global (0x44450c) modulo 3 and on 0xf0c84 (not read), adds +910 or -910 Hz (constants at
0x4b8a0/0x4b8a8) or nothing. No store to config+28 was found in mnld, so 26 MHz is the
library's default, **assumed** to be what applies here. For reference the emulator gives
for 26000910 Hz: 200 15470 65257 1511 0 210 183 40 18943 30 14207 40 18943 25999, and for
25999090 Hz: 150 15472 5161 1133 0 210 183 40 19128 30 14346 40 19128 25998. The engine sends
the nominal set. On the tablet upstream measured that words 15..28 may even be zero ("tuning"),
so the choice is not expected to decide whether the core starts; not proven for this firmware.

### 12.4 `MNL_Config.xml`, mnld, clock type

- `vendor/etc/MNL_Config.xml`: GLP config 1 / setting 1; CAIC config 0 (L1 1560000000, L5
  1170000000); GnssMode config 0 / setting 6; Bluesky config 1 / setting 1. The mode number of
  the table in 12.2 is config+60 after the adjustments at 0x32ac2-0x32c70; that it is the XML
  "setting", whether `<config>0</config>` switches the entry off
  (`mtk_gps_get_MNL_Config_XML_param` not read), and the constellation names (taken from the
  masks 3, 1, 0x33, 0x3f stored next to the codes) are **inferred**. If mode 6 applies, stock
  sends word 29 = 7. The engine decodes GPS L1 only and sends 3, the table's default entry and
  the value proven on the tablet.
- Clock type: for "0x6768" mnld reads one byte through an ioctl of `/dev/stpgps` (request
  number not read; `COMBO_IOC_CO_CLOCK_FLAG` fits) and maps it: 0x11 and 0x41 -> "GPS coclock,
  buffer 1/4" = config byte 23 = 0xFE; 0x30 -> "TCXO, buffer 3" = 0xFF; 1 -> "GPS coclock,
  buffer 2, coTMS" (mnld 0x2a8f2-0x2a9d4). `WMT_SOC.cfg` of this phone has `co_clock_flag=1`
  (2.2), so the last case and word 30 = 1. The store behind that message was not followed
  (assumed 0xFE like the other co-clock cases). `handshake` prints the flag the driver gives.
- Word 19 bit 2 depends on a byte of mnld's configuration (config+40) that was not found being
  written; 0 is sent. Word 51 = 3 needs deep-stop mode, which the engine does not use.
- After the last FE0C the library returns to its caller; the start command (opengps-mtk:
  `FE05 32 00 00 01 00`, answered by FE42) was **not** re-read in this library. There are
  senders of id 5 at 0x10f2a2 and 0x10f2be whose payload was not decoded.

### 12.5 Engine changes (all tested offline; `tests/run.sh`)

- `engine/opengps/fwimage.py` (new): table keyed by the library's sha256 (offset, length, image
  sha256), the image header, the cutting rule of 12.2, and the profile by image sha256.
- `fwextract.py`: a known library is cut at the recorded offset and the result checked against
  the recorded sha256; the file written is header + code (63890 bytes). The MT6755 path is
  unchanged.
- `gpscfg.py`: `build(minimal, image, profile, lna_pin)`. Profile "mt6768" = the table of 12.2;
  the header words always come from the image when one is given. `build()` without arguments
  is byte for byte upstream's (tested), also with a 61440-byte image without header.
- `fwload.py`, `ogps.py`: `prepare()` reads the image, takes the LNA pin from ioctl 16 (94 from
  the device tree when the ioctl gives none), prints the image and the configuration it will
  send, and the FE0C loop sends `image.pieces`. `--profile` and a hex file override.
- `handshake.py`: without `--fw` it now sends the MT6768 configuration with the header of this
  phone's image (`gpscfg.MT6768_HEADER`, equal to what the image file gives: tested). Before,
  it announced the tablet's image (0x7800 words, 44 messages).
- `fwfind.py`: also lists every image that has the 8-byte header (33 in this library), says
  which one the code selects when the library is known, and prints all chip names (the old
  pattern only matched `MT66xx`).
- `tests/fake_gps_chip.py` reports the header it was told and count, order, size and sha256 of
  what arrived. New test lines: the cutting rule on synthetic pieces; the phone's library ->
  image -> 49 messages announced and delivered, sha256 as recorded; the handshake's header.
- `engine/merlin.patch` regenerated (four upstream files differ: fwload, gpscfg, fwextract, ogps).

### 12.6 Order of the phone steps, and what each does to the chip

All as root; steps that talk to the chip under `sh wmt_try.sh guarded ...` (log
`/root/wmt_try_guarded.log`). They need the rebuilt `wmt_drv` and `gps_drv`.

In this order (the same as the wrapper's own numbering):

| step | command | what it does to the chip |
|---|---|---|
| check | `gps-engine-test check` | nothing is sent. `modprobe gps_drv` (creates `/dev/stpgps`), reads `/proc/kallsyms` and the device tree |
| handshake | `guarded gps-engine-test handshake` | open = GPS function on through WMT (GPS part powered, GPIO94 driven if the device tree has the LNA states); read-only ioctls 11, 7, 8, 16; 1 s listening; FE08 up to four times (106 bytes: the table of 12.2, needs no firmware file); close = GPS function off. No FE0C: nothing is loaded. PASS line: "the GPS boot ROM answered FE08 with FE31" |
| fw | `gps-engine-test fw <vendor_files>/vendor/lib/libmnl.so` | nothing; reads the library, writes `$GPS_RUN/gps_core.bin` (63890 bytes, mode 600). Expected: "MT6768_E1 DSP ... 63890 bytes at offset 1995974", "49 FE0C messages (6 of 700 bytes), sha256 065aca38..." |
| boot | `guarded gps-engine-test boot /root/gps_fm/engine_run/gps_core.bin 10` | as handshake, then 49 FE0C (63882 bytes into the GPS core's memory from address 0x8000), FE05 start, 10 s listening only, close = GPS off. PASS lines: every chunk acknowledged; FE42 received; the core keeps talking |
| sky | `guarded gps-engine-test sky /root/gps_fm/engine_run/gps_core.bin 300` | as boot, then the engine's own messages for 300 s (FE08 sub-commands 0x18, 0x06, 0x10 and its channel requests, all as opengps-mtk sends them to the MT6755 firmware); writes its log, NMEA and console output into `$GPS_RUN` (mode 600) |

Persistence: the protocol has no flash command; the image is addressed to 0x8000 in the core's
memory, and the stock loader sends it at every GPS start unless its deep-stop mode kept the
core alive (0x9618, "DeepStopMode"). Nothing in these steps writes the phone's storage outside
`$GPS_RUN`, and none touches nvram/nvdata/persist. That the core is back in its boot ROM after
GPS off **on this chip** is not proven by reading; it shows on the phone: `handshake` run
again after `boot` must get FE31 again.

What can go wrong in each talking step: a message the ROM or the firmware does not accept can
make it assert; WMT then resets the whole chip and WiFi/Bluetooth drop for some seconds (the
guard reboots if wlan0 is not back in 60 s). `handshake` is the smallest such risk and answers
whether the protocol is right at all; `boot` is the first to depend on the words of 12.2/12.3;
`sky` additionally depends on the message formats of another firmware build (the MT6755
image is 61440 bytes, this one 63882): expect differences there first.

### 12.7 `wmt_drv`: keep mode instead of another trial

Preference: **install it for every boot through `wmt_try.sh install`**, not by replacing the
file. The engine work needs many sessions and several reboots; the module has passed a full
boot and both function-on proofs (11.1). `install` leaves
`/lib/modules/<release>/extra/wmt_drv.ko` untouched and loads the copy
`/var/lib/wmt-try/wmt_drv.keep.ko` through a modprobe install hook at every boot. A marker
file is written before the module is loaded and removed when wlan0 appears (within four
minutes); a boot that starts with the marker still there loads the installed module and
removes the hook. So a bad boot costs one reboot and can never loop. A reboot by hand before
the confirmation also counts as a failed boot (`wmt_try.sh status` says whether the boot is
confirmed), and so does a reboot by the `guarded` watchdog: wait for "this boot is confirmed"
before any guarded step. `wmt_try.sh uninstall` ends it.

    sh /root/gps_fm/wmt_try.sh install /root/gps_fm/wmt_drv.ko ; reboot
    sh /root/gps_fm/wmt_try.sh status     # "this boot: the KEPT wmt_drv", "this boot is confirmed"

Tested: `tests/test_wmt_keep.sh` runs the generated helper over sequences of boots with
stand-ins for modprobe/insmod/systemd-run (good boot, boot without WiFi, boot that never
reached the confirm job, insmod failure, marker not writable). **Not tested on the phone**;
the hook mechanism itself (modprobe install line, insmod from the helper) is the one the
one-boot trial used there successfully. The dry run found one real fault (a failed `: >`
redirection ends dash), fixed. The lasting solution is still the Kbuild change of 10.3 at the
next integration of the radio modules, after which `uninstall`.

### 12.8 Proven, read, assumed

- Proven by test (offline): the extractor cuts the recorded bytes from the phone's library;
  the cutting rule; 49 messages reach a stand-in chip whole and in order; upstream's MT6755
  path is unchanged; keep-mode decisions.
- Read from the code of this phone's library: the image and its selection, the meaning of
  every FE08 word in the table of 12.2, the cutting rule, index and acknowledgement of FE0C.
- Computed by emulation and cross-checked against published tablet values: words 3, 4, 15..28,
  31..48.
- Assumed although the code path was read: the inputs mnld gives the library that could not
  be traced to a store: config+28 (reference clock; 26 MHz default taken, drives words 3, 4,
  15..28), config+32 (baud rate; word 2 = 0 as on the tablet, while mnld's data also holds
  921600, which would make it 0x0100), the high byte of word 30 (register r6 at 0xa57e, taken
  as 0), word 19 = 0, word 51 = 1. And that opengps-mtk's MT6755 image has no piece with 14
  escape bytes: inferred from its 44-message capture, the image itself is not here.
- Assumed: the outer framing (AA F0 ... AA 0F, escapes, checksum) and FE31/FE32/FE42 as in
  opengps-mtk (constants 0xfe32 at 0xa074 and the escape pair 0xAA/0xDE in the stuffing count
  agree, the frame builder itself was not read); the start command FE05; nominal crystal
  frequency; word 19 = 0; word 29 = 3 being acceptable to this firmware; everything the engine
  sends after the start.
- Not proven at all: that this chip's ROM answers. No byte has come from the GPS core yet
  (11.1: 0 bytes in 20 s, which is what a ROM waiting for the host would do).

Live checks added by this section (read-only): `ioctl 16` value (printed by `handshake` as
"LNA pin from ioctl 16"); `getprop`-equivalent facts are already in the saved stock dump.
