# Screen and touchscreen of the Redmi Note 9 (merlin) under mainline Linux

Agent `display`, offline. Written 2026-12-12. Nothing here was run on the phone.

## 1. Result in short

- **Hardware of this unit** (from the stock dumps): panel Tianma FHD+ with a
  Novatek NT36672A (display and touch in one chip), backlight chip Kinetic
  KTD3137 at i2c0 0x36, LCD bias chip at i2c0 0x3e, touch over SPI0 CS0. The
  booted device tree variant (`nt36672a-ktd3137`) is the right one.
- **Dark screen**: no single cause can be named offline. The drivers bind, the
  backlight chip answered with its ID, the display pipeline delivers frames and
  no error is logged, so the cause is in something no log shows. Section 5
  lists every difference to the vendor code that could do it, ranked, in two
  branches. Which branch applies is decided by one look at the screen
  (does the backlight glow or not), so the test plan starts there.
  The one difference I would bet on first if the backlight turns out to work:
  mainline runs the DSI clock lane non-continuous, the vendor continuous.
- **Touchscreen**: the driver for exactly this chip is already in the kernel
  tree and the device tree node is already in the booted DTB. There is no touch
  input device only because `CONFIG_TOUCHSCREEN_NOVATEK_NVT_TS_SPI` is not set.
  Built here as out-of-tree modules for the running kernel, plus a second
  variant that follows the stock driver where the in-tree one differs. The chip
  needs its firmware sent after every power-up; the stock firmware file is in
  the backup and passes all checks of the mainline loader.
- Delivered: 4 kernel modules (built, not run), 5 test scripts for the phone,
  6 candidate patches for built-in drivers (apply cleanly, not built: they need
  a kernel build), 1 optional device tree overlay (compiles and applies).

## 2. Sources

| What | Where |
|---|---|
| Stock dumps | `device_backups/redmi/mainline_prep_20261211/info/`: `proc_cmdline.txt`, `stock_running.dtb`, `stock-i2c.txt`, `stock-spi.txt`, `getprop.txt`, four dmesg captures |
| Stock firmware files | `device_backups/redmi/mainline_prep_20261211/vendor_firmware/` |
| Stock LK image | `device_backups/redmi/mainline_prep_20261211/partitions/lk.img` (strings only) |
| Vendor kernel | Docker volume `merlin_kernel_src`, `/k/kernel/...` |
| Mainline kernel | `/src/linux` at 00a2742ca, build tree `/src/out/linux-srv` (7.4.0-rc5-next-20261203mt6768-srv1+) |
| U-Boot | `/src/boot/u-boot` at 53997626 |
| Booted device tree | `mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-camera.dtb` |
| Mainline boot logs | `mainline_boot/logs/` |
| KTD3137 datasheet | rev 04a, April 2019, kinet-ic.com (public PDF) |

The four stock dmesg captures start at 779 s or later after boot. None of
them has a single line about the panel, the backlight or the touch driver. So
the identity of the parts rests on the kernel command line, the device tree
and the vendor source, not on stock boot messages.

Not available: the postmarketOS wiki page for this phone (bot check refused
the browser pane) and the mt6768-mainline project page (404). So I could not
learn whether the screen works for other people with this tree.

## 3. Which parts this unit has

"Proven" = read from a dump of this phone or from a log of this phone.
"Inferred" = follows from source code or a datasheet.

| Fact | Evidence | Proven / inferred |
|---|---|---|
| Panel driver chosen by stock LK: `nt36672A_fhdp_dsi_vdo_tianma_lcm_drv` | `proc_cmdline.txt`: `LCM_name=nt36672A_fhdp_dsi_vdo_tianma_lcm_drv` | proven |
| That name = Tianma module, NT36672A, 1080x2340, video mode | `/k/kernel/drivers/misc/mediatek/lcm/nt36672A_fhdp_dsi_vdo_tianma/nt36672A_fhdp_dsi_vdo_tianma.c` :106-107, :242, :535; driver listed in `mt65xx_lcm_list.c:51` | inferred from source |
| Backlight chip is a KTD3137 with ID register 0x18 | `proc_cmdline.txt`: `bklic=24` (24 = 0x18). Stock LK has the strings `bkl_i2c_read`, `bkl_hw_init`, `:bklic=`. The vendor driver refuses unless `bkl_id == 24` (`leds/mt6768/ktd3136_bl.c:1045`), `mtk_leds.c:258-259` routes brightness to `ktd3137_brightness_set` for 24. Datasheet: register 0x00 reads 0x18 | proven (value), inferred (that LK read it from register 0x00) |
| KTD3137 answers at i2c0 0x36 under mainline | `mainline_boot/logs/01_first_boot_plain_dtb.dmesg.txt:4970-4982`: `ktd3137 0-0036` bound; the driver binds only if register 0x00 reads 0x12 or 0x18 (`drivers/video/backlight/ktd3137.c:192-198` of the tree). U-Boot's copy of the driver has the same check and U-Boot's I2C driver does see NACKs; its video device came up (`logs/10,11,13`: `Out: serial,vidconsole`) | proven |
| KTD3137 I2C address 0x36 although the stock DT node is `ktd@37` | vendor forces `client->addr = 0x36` (`ktd3136_bl.c:1049`) | inferred from source, confirmed by the row above |
| Alternative backlight chip LM3697 (same address, `bklic=1`) is not fitted | `drivers/mfd/ti-lmu.c:183-190` probes only if `bkl_id == 1`; cmdline says 24 | proven by cmdline |
| KTD3137 enable pin (HWEN) = GPIO160 | LCM source comment `//static unsigned BKL = 485; //gpio160` (:54, GPIO base 325); stock DT `lm3697@36 { enable-gpios = <&pio 160 0> }` (the other chip for the same footprint). The stock KTD node has no `ktd,hwen-gpio`, so the stock kernel never drives it (`ktd3136_bl.c:158`, :518): LK does, or the pin is tied high | inferred |
| LCD bias chip at i2c0 0x3e | stock DT `i2c@11007000/lcd_bias@3e`, compatible `mediatek,lcd_bias`; driver `lcm/ocp2131_bias.c:121` | proven (node), presence of the chip not proven |
| Bias chip is TPS65132 compatible | the stock driver writes 0x00 = 0x0f, 0x01 = 0x0f, 0xff = 0x80 (`ocp2131_bias.c:98-100`): that is the TPS65132 register set (VPOS, VNEG, store to EEPROM) and 0x3e is the TPS65132 address (the mainline binding example uses it) | inferred |
| Bias enables: ENP = GPIO169, ENN = GPIO165; LCD reset = GPIO45 | LCM source :51-53; stock DT `mtkfb` pinctrl: reset pinmux 0x2d00 | inferred from source, GPIO45 proven by the stock DT |
| `lcd_bias_ic=I5` on the cmdline | no consumer in the vendor kernel; LK string `read lcd_bias_id = %d` | meaning unknown |
| Touch controller on SPI0 CS0, driver `NVT-ts-spi` | `stock-spi.txt`: `spi0.0 modalias spi:NVT-ts-spi`; stock DT `spi@1100a000/novatek@0` | proven |
| Touch IRQ GPIO1 rising edge, reset GPIO92, SPI 8 MHz mode 0 | stock DT: `novatek,irq-gpio = <&pio 1 0x2001>`, `novatek,reset-gpio = <&pio 92 0>`, `spi-max-frequency = 8000000`; `NT36xxx_HOSTDL_SPI/nt36xxx.h:53`, `nt36xxx.c:1655-1656` | proven (DT), inferred (source) |
| Touch firmware for this panel: `novatek_ts_fw.bin` | `nt36xxx.c:1142-1160` picks by `LCM_name=`: this panel gives `is_ft_lcm = 0`, which loads `BOOT_UPDATE_FIRMWARE_NAME` (`nt36xxx.h:93`) | inferred from source + proven cmdline |

One loose end: the stock running DT still has
`atag,videolfb-lcmname = "hx83112b_fhdp_dsi_cmd_auo_rt5081_drv"`. That is the
default written in the source DTS (`arch/arm64/boot/dts/mediatek/merlin.dts:39-40`),
not a detection result; LK reports the detected panel on the command line. I
did not trace how the vendor framebuffer driver reconciles the two.

## 4. Display: vendor against mainline, item by item

Vendor files (all under `/k/kernel/drivers/misc/mediatek/`):
LCM = `lcm/nt36672A_fhdp_dsi_vdo_tianma/nt36672A_fhdp_dsi_vdo_tianma.c`,
KTD = `leds/mt6768/ktd3136_bl.c`, BIAS = `lcm/ocp2131_bias.c`,
DSI = `video/mt6768/dispsys/ddp_dsi.c`.
Mainline files (under `/src/linux/`): PANEL =
`drivers/gpu/drm/panel/panel-novatek-nt36672a.c`, BL =
`drivers/video/backlight/ktd3137.c`, MDSI = `drivers/gpu/drm/mediatek/mtk_dsi.c`,
PHY = `drivers/phy/mediatek/phy-mtk-mipi-dsi-mt8183.c`, DTS =
`arch/arm64/boot/dts/mediatek/mt6768-xiaomi-merlin.dts`, DTSO-P =
`...-merlin-nt36672a.dtso`, DTSO-B = `...-merlin-ktd3137.dtso`.
The booted DTB was decompiled and compared: its panel, backlight, touch,
regulator and pin nodes are the same as these sources, and no other node uses
GPIO 1, 45, 92, 160, 165 or 169.

### 4.1 Power, reset, init

| Item | Vendor | Mainline | Same? |
|---|---|---|---|
| 1.8 V I/O rail | none handled (always on) | `vddio-supply = mt6358_vio18` (DTSO-P:19) | same in effect |
| Bias enable pins | ENP = GPIO169, ENN = GPIO165 (LCM:51-52) | two `regulator-fixed`, GPIO169 / GPIO165, named 5.5 V (DTS:94-116) | same pins |
| Bias voltage | I2C at every boot: reg 0x00 = 0x0f, 0x01 = 0x0f (5.5 V), then stored in the chip with 0xff = 0x80 (BIAS:98-100) | **no I2C access to 0x3e at all**; the voltage is whatever the chip starts with | **different** |
| Bias on order | ENP, 3 ms, ENN, 5 ms (LCM:291-299) | `regulator_bulk_enable` of vddio, vddpos, vddneg (PANEL:103), start-up delays 3 ms / 5 ms (DTS:103, :115); the bulk call switches them at about the same time | nearly |
| Reset | high 5 ms, low 10 ms, high 15 ms (LCM:340-349) | low 200 ms, high 200 ms (PANEL:113-116) | longer, harmless |
| DSI lanes when reset is released | DSI is up (lanes in LP-11) before `lcm_init_power` / `lcm_init` run | lanes are raised only when the first init command is sent, 200 ms after reset release: the panel bridge is pre-enabled before the DSI bridge (`prepare_prev_first` is not set in PANEL; MDSI:863 `mtk_dsi_lane_ready` in the DSI pre-enable and MDSI:1156 in the transfer) | **different** (Linux only: U-Boot raises the lanes first, `u-boot/drivers/video/mediatek/mtk_dsi.c:606`) |
| Init commands | `FF 25, FB 01, 05 04, 66 48, FF 10, FB 01, 35 00, 51 FF, 53 24, 55 00` (LCM:141-152) | same bytes (PANEL:467-481) | same |
| Sleep out / display on | 0x11, 120 ms, 0x29, 20 ms (LCM:153-156) | 0x11, 70 ms, 0x29, 120 ms (PANEL:483-486) | **shorter wait after 0x11** |
| Off | 0x28, 20 ms, 0x10, 120 ms; ENN off, 2 ms, ENP off (LCM:135-138, :306-325) | 0x28, 50 ms, 0x10, 120 ms; reset low; regulators off (PANEL:73-97, :727-733) | same in effect |

### 4.2 DSI link

| Item | Vendor | Mainline | Same? |
|---|---|---|---|
| Mode | video, sync pulse (LCM:242) | `MIPI_DSI_MODE_VIDEO \| MIPI_DSI_MODE_VIDEO_SYNC_PULSE` (PANEL:920) | same |
| Lanes, format | 4, RGB888 (LCM:249, :254) | 4, RGB888 (PANEL:922-923) | same |
| Timing | V: sync 2, back 8, front 10; H: sync 10, back 60, front 60 (LCM:262-269) | same (PANEL:879-893) | same |
| **Clock lane** | **continuous**: `cont_clock = 1` (LCM:281; the non-continuous variant is under `#if 0`), which clears `HSTX_CKLP_EN` (DSI:1121, :1156) | **`MIPI_DSI_CLOCK_NON_CONTINUOUS`** (PANEL:921), which sets `HSTX_CKLP_EN` (MDSI:387-388) | **different** |
| Lane rate | PLL_CLOCK 550 = 1100 Mbit/s per lane (LCM:273), no spread spectrum (:271) | pixel clock 171336 kHz x 24 / 4 = 1028 Mbit/s (MDSI:710), no spread spectrum | **different** |
| Init commands sent in | low power mode: the LCM's `push_table` (LCM:188-218) goes through `DSI_set_cmdq_V2`, which sets CONFG 2 or 0, never the HS bit 0x08 (DSI:2771, :2809) | low power mode (`MIPI_DSI_MODE_LPM`, PANEL:921; MDSI:1091-1092 sets HSTX only without that flag) | same |
| Rest of DSI_TXRX_CTRL | virtual channel 0, lanes 0xF, EoT packet sent (`DIS_EOT` 0), no null packets, max return size 0 (DSI:1111-1156) | lanes 0xF, EoT packet sent (`MIPI_DSI_MODE_NO_EOT_PACKET` not set), other fields 0 (MDSI:376-394) | same; the clock lane bit above is the only difference in this register |
| MIPI TX PLL sequence | PLL_CON4, LANE_CON, lane switches off, PLL_PWR, ISO, PCW = rate x div x 2^24 / 26 MHz, POSDIV, PLL_EN (DSI:1410-1505) | same steps (PHY:47-87, :134-157) | same |
| MIPITX_LANE_CON value | 0x3FFF0180, 1 ms, 0x3FFF0080 (DSI:1416-1420); every MediaTek vendor driver of this PHY generation writes these | 0x00000180, 30-100 us, 0x000000C0 (PHY:140-142): bits 29:16 cleared, bit 6 set | **different**, meaning of the bits not documented in the vendor headers |
| Lane swap | none (`lane_swap_en` not set by the LCM; DSI:1278) | none | same |
| Impedance calibration | refilled from a backup (DSI:1396-1407) | no nvmem cell: `can't get nvmem_cell_get, ignore it` in the log, defaults used | different, usual on boards without the cell |
| Display path | OVL0_2L, OVL0, RDMA0, COLOR, CCORR, AAL, GAMMA, DITHER, DSI (`ddp_path.c:63-72`) | OVL0, OVL0_2L, RDMA0, COLOR, CCORR, AAL, GAMMA, DITHER, DSI | order of the two overlays swapped; routing table `drivers/soc/mediatek/mt6768-mmsys.h` not checked against the vendor register by register |

Not compared number by number: the D-PHY timing registers (both sides compute
them from the lane rate with their own formulas).

### 4.3 Backlight (KTD3137, i2c0 0x36)

Register meaning from the datasheet: 0x02 mode (bits 7:3 full-scale current =
5 mA + 0.8 mA x code, bit 0 backlight on), 0x03 control, 0x04/0x05 brightness
(3 low bits / 8 high bits), 0x06 PWM and channels (bit 7: 0 = PWM dimming input
used, 1 = ignored; bits 5:3 hysteresis; bits 2..0 enable channel 3, 2, 1),
0x07 on/off ramp, 0x08 transition ramp, 0x0a fault flags.

| Item | Vendor (KTD) | Mainline (BL) | Same? |
|---|---|---|---|
| Bus, address | i2c0, 0x36 (:1049) | i2c0, 0x36 (DTSO-B:17) | same |
| Enable pin | not driven by the kernel (no `ktd,hwen-gpio` in the stock DT) | GPIO160 high at probe, 150 us wait (BL:178-185, DTSO-B:18) | mainline does more |
| ID check | none in the kernel; `bklic=24` from LK | reg 0x00 must be 0x12 or 0x18 (BL:192-198) | - |
| 0x03 control | 0x20 + 0x08 + 0x40 + 0x04 + 0x02 = 0x6E from the stock DT values `ovp-level 32, inductor-current 2600, switching-frequency 1000, linear_ramp 1, linear_backlight 1` (:452-463) | 0x6E (BL:92-96) | same |
| **0x06 PWM / channels** | masked write, mask 0x9B value 0x1B, twice (:305 for `bl-channel = 2`, :325 for "PWM mode off"): channels 1 + 2 on, **bit 7 = 0**, channel 3 bit left as it was (chip default 1) | **0x9B** (BL:57-60, :99): channels 1 + 2 on, channel 3 off, **bit 7 = 1** | **different** in bit 7 and channel 3 |
| 0x07 ramp | 0x00 (stock DT `turn-on-ramp 0, turn-off-ramp 0`), 0x44 when switching off (:570) | 0x44 (BL:103) | cosmetic |
| 0x08 transition ramp | 0x03 (:1094) | 0x00 (BL:107) | cosmetic |
| 0x02 mode | 0xA9 when on = 21.8 mA + on (:582), 0x98 when off (:572) | 0x99 = 20.2 mA + on (BL:111-112, :133-135; DTSO-B:19) | 7 % less current |
| Brightness | 11 bit: 0x04 = low 3 bits, 0x05 = high 8 bits; values 3..4 raised to 5 (:647-660) | same split (BL:122-128), 2047 at probe (DTSO-B:20, BL:209-212, :224) | same |
| Brightness path | I2C to the KTD3137 (`mtk_leds.c:258-259`); the panel's own brightness stays at 0x51 = 0xFF | I2C to the KTD3137; panel `backlight = <&backlight>` | same |

About bit 7 of register 0x06. The datasheet (table 10 and the text "Backlight
PWM Dimming") says 0 = PWM dimming enabled (default), 1 = disabled, and that
with PWM disabled the duty is taken as 100 %. The vendor driver's function is
named the other way round (`ktd3137_pwm_mode_enable(false)` clears the bit).
If the datasheet is right, the stock phone runs with the PWM input in use (it
must be held high by the panel's LEDPWM output or by the SoC's DISP_PWM pin)
and mainline does not depend on that pin at all: fine. If the vendor naming is
right, mainline switches the dependence on, and whether the pin is high under
mainline is unknown (the SoC `pwm@1100e000` node is disabled). I trust the
datasheet, but the test costs one I2C write, so it is in the plan.

U-Boot's backlight driver (`u-boot/drivers/video/ktd3137_backlight.c`) writes
the same register values as the Linux one and its panel driver the same init
sequence and delays (`u-boot/drivers/video/panel-novatek-nt36672a.c`).

## 5. What could leave the screen dark, ranked

### 5.1 What the logs of this phone already prove

- KTD3137 answered with a valid ID in Linux and in U-Boot (section 3).
- Linux went through a full panel power-up: 0.63 s pass between
  `Initialized mediatek` and the framebuffer console in every log (e.g.
  `logs/22_camera_timer_load.dmesg.txt` 0.6546 s to 1.285 s), which is the
  3 + 5 + 200 + 200 + 70 + 120 ms of the panel sequence.
- No DSI error (`polling dsi wait not busy timeout`), no command timeout, no
  `flip_done timed out`, no `could not acquire mutex` in any Linux log: the
  pipeline produces frames and vblank interrupts. This says nothing about
  whether the panel receives them: DSI writes are not acknowledged.
- The 10 IOMMU faults at 0.65 s are not a cause. Every faulting address
  (0xfee02c00 ... 0xff602c00) lies inside the framebuffer U-Boot handed over
  (`framebuffer@fee00000`, 0xfee00000-0xff7a3fff, `logs/01...:4`). They come
  from overlay 0 (larb 0 port 0) still reading U-Boot's picture at the moment
  the IOMMU is switched on. They also show that U-Boot's pipeline was running.
- `consoleblank` defaults to 0 in this kernel (`drivers/tty/vt/vt.c:182`), so
  the console does not blank by itself. The kernel command line has
  `console=tty0 loglevel=4`: with a working screen there would be at least the
  IOMMU error lines and a login prompt on it.
- Linux switches the bias rails off at regulator probe (the fixed regulators
  have no `regulator-boot-on`) and powers the panel up from scratch about
  0.4 s later. So what U-Boot did or failed to do does not carry over.

### 5.2 Branch A: the backlight is off (no glow at all, `20_backlight.sh blink` shows nothing)

| Rank | Difference / cause | Also true in U-Boot | Test |
|---|---|---|---|
| A1 | Register 0x06 bit 7: mainline 1, vendor 0 (section 4.3) | yes | `20_backlight.sh reg06 0x1b` |
| A2 | A latched LED fault (open string, over voltage): the boost stops until the backlight bit is toggled. Channel 3 is switched off by mainline and left on by the vendor; if the LED strings are not on channels 1 + 2, mainline drives an open channel | yes | fault flags in register 0x0a (`10_readonly.sh`), then `reg06 0x1f`, `reg06 0x9f` |
| A3 | HWEN is not really high (GPIO160 is inferred) | yes | pin dump: `160:` must show direction 1, output 1; register 0x00 must read 0x18 |
| A4 | Software switched it off (brightness 0, `bl_power` not 0, display pipeline disabled) | - | `10_readonly.sh`: backlight and DRM sections |

Not causes: the 20.2 / 21.8 mA difference and the ramp registers.

Branches A and B are linked through the KTD3137's PWM input. The stock phone
runs with bit 7 of register 0x06 clear and its backlight works, so on stock
something holds the PWM pin high. Most likely that is the panel's LEDPWM
output, which the init sequence switches on (0x51 = 0xFF, 0x53 = 0x24); the
stock DT has no pin node that muxes the SoC's DISP_PWM pin (GPIO43), which
speaks for the panel. The wiring is inferred. `20_backlight.sh pwmprobe`
(reg 0x06 = 0x9b against 0x1b) therefore also says whether the panel took its
init commands, without any DSI read:

| 0x9b | 0x1b | Meaning |
|---|---|---|
| lit | lit | PWM pin high: the panel is initialised. If the picture is black, look at the HS side (B2) |
| lit | dark | PWM pin low: the panel is not driving it, so most likely not initialised (B3, B4) |
| dark | lit | bit 7 works the other way round than the datasheet says: A1, patch 0005. The dark backlight then also depends on the panel |
| dark | dark | a real backlight fault: A2 to A4 |

### 5.3 Branch B: the backlight works but the picture is black

| Rank | Difference / cause | Also true in U-Boot | Test |
|---|---|---|---|
| B1 | Nothing to see: an empty console | no | `30_picture.sh white`, `bars` |
| B2a | Clock lane non-continuous, vendor continuous (section 4.2). A confirmed register difference in the host: `HSTX_CKLP_EN` | yes | patch 0002 |
| B2b | MIPITX_LANE_CON written without the bits every vendor driver sets | yes | patch 0004 |
| B2c | Lane rate 1028 instead of 1100 Mbit/s | yes | patch 0006 |
| B3a | Reset released with the DSI lanes low; lanes rise only with the first command (section 4.1) | no | patch 0001 |
| B3b | 70 ms instead of 120 ms after sleep out | yes | patch 0003 |
| B4a | Bias rails absent or at the wrong voltage: enable pins not really driven, or the chip's start-up voltage is not 5.5 V because nobody programs it | yes | pin dump (165, 169), bias registers, then the two `i2cset` writes of section 8 step 6, then the overlay |
| B4b | Panel held in reset (GPIO45) | yes | pin dump |

`40_dcs_peek.sh` tells B2 (panel reports "display on", 0x0a = 0x9c), B3 (panel
answers, but is not in display-on state) and B4 (no answer) apart, with the
limit that the read path of the mainline DSI driver is itself unproven on this
SoC, so "no answer" is weaker evidence than an answer.

The same dark screen under U-Boot and Linux speaks for a cause they share
(marked "yes"). It is not proof: U-Boot has a message of its own,
`mtk_mutex_acquire() could not acquire mutex 0` (`logs/10,11,13`), which Linux
never prints, so U-Boot may be dark for its own reason. Fix Linux first; it
does not depend on U-Boot's display.

## 6. Touchscreen

### 6.1 What it is and what it needs

- Novatek NT36672A, the same chip that drives the panel. Bus SPI0 (controller
  `spi@1100a000`), chip select 0, mode 0, 8 bits, 8 MHz, CS setup 230 ns
  (stock DT; `nt36xxx.c:150-156`, :1655-1656).
- Interrupt GPIO1, rising edge (`nt36xxx.h:53`, stock DT). Reset GPIO92,
  active low (`nt36xxx.h:81`, stock DT).
- Supplies: none of its own. The stock touch node has `vtouch-supply = vldo28`,
  but the Novatek driver never asks for a regulator (no regulator call in
  `NT36xxx_HOSTDL_SPI/`); only other touch drivers in the tree use `vtouch`.
  The touch part runs from the panel's rails (inferred), so the panel must be
  powered.
- **Firmware: needed after every power-up.** The touch part has no flash
  ("host download"). The stock driver sends it at boot
  (`nt36xxx.c:1817` queues `Boot_Update_Firmware`, last function of
  `nt36xxx_fw_update.c`), at every resume (`nt36xxx.c:2213-2214`) and after a
  firmware crash (:1348-1349).
- Firmware source: stock `/vendor/firmware/novatek_ts_fw.bin`, saved as
  `device_backups/redmi/mainline_prep_20261211/vendor_firmware/novatek_ts_fw.bin`
  (118784 bytes, sha256 8b022898fdca61c604b29be8bd847aed603b9933e3be938ecdee5538ced8d15c).
  The mainline device tree asks for the name `nt36672a_tl065fvxm03_01.bin`
  (DTSO-P:57), so the file has to be copied to
  `/lib/firmware/nt36672a_tl065fvxm03_01.bin`.
  `novatek_ts_g6_fw.bin` and `novatek_ts_72d_fw.bin` are for other panels
  (`nt36xxx.c:1142-1160`); the `*_mp.bin` files are factory test firmware.

### 6.2 Mainline driver

`drivers/input/touchscreen/novatek-nvt-ts-spi.c` + `novatek-nvt-ts-core.c` in
the kernel tree, compatible `novatek,nt36672a-ts`; the node is in the booted
DTB (`spi@1100a000/touchscreen@0`: irq GPIO1 rising, reset GPIO92 active low,
8 MHz, CS setup 230 ns, firmware name, `panel = <&panel>`). `mtk-spi` is bound
to the controller (`logs/01...:4266`). Not enabled in the kernel config
(`/src/out/linux-srv/.config:2519-2520`): that is the whole reason there is no
touch input device.

The driver sends the firmware at probe, reads the firmware's parameter block
(width, height, touch count, interrupt type, chip ID byte) and fails the probe
if width > 4096, height >= 4096, more than 10 touches or the chip ID byte is
not 0x00 (`novatek-nvt-ts-core.c:283-289`). Being a "panel follower", it sends
the firmware again each time the panel is switched on, and it asserts the
touch reset when the panel goes off.

Compared with the stock driver:

| Item | Stock | In-tree | Same? |
|---|---|---|---|
| SPI framing: page select `FF, addr>>15, addr>>7`, then `addr & 0x7f` with bit 7 = write, one dummy byte on reads | `nt36xxx.c:294-304`, :228-254, `nt36xxx.h:180-183` | `novatek-nvt-ts-spi.c:303-378` | same |
| Memory map (event buffer 0x21C00, boot ready 0x3F10D, CRC enable 0x3F30E, ILM/DLM length 0x3F118 / 0x3F130, destination 0x3F128 / 0x3F12C, golden checksum 0x3F100 / 0x3F104) | `nt36xxx_mem_map.h:127-158` | `:404-422` | same |
| SWRST 0x3F0FE, SPI_RD_FAST 0x3F310 | stock DT `novatek,swrst-n8-addr`, `novatek,spi-rd-fast-addr` | `:406-407` | same |
| Download: bootloader reset (0x69), partitions in 63 KiB pieces, CRC registers, CRC enable, 0xAE, boot ready | `nt36xxx_fw_update.c` `nvt_download_firmware_hw_crc` | `:204-301` | same order |
| Firmware header parsing | `nvt_bin_header_parser` | `:20-47`, :238-262 | same layout |
| Touch record: id = byte0 >> 3, x = b1 << 4 \| b3 >> 4, y = b2 << 4 \| b3 & 0xf | `nt36xxx.c:1394-1404` | `novatek-nvt-ts-core.c:44-65` | same |
| Engineering reset address | 0x7FFF80 (`nt36xxx.c:93`, :423) | 0x3FFF6 (`:16`, :58) | **different** |
| Dummy byte of a read | ignored | must be 0xFF, else the read fails (`:360-363`) | **stricter** |
| CRC length write | 2 bytes for this chip (`hw_crc = 1`) | 3 bytes (`:174`): the third lands on 0x3F11A and 0x3F132 | **different** |
| "Firmware started" check | reset state 0xA0 to 0xAF accepted (`nt36xxx.c:564-590`) | exactly 0xA0 within 100 ms (`:291-298`) | **stricter** |
| Chip ID read (6 bytes at 0x1F64E) | yes (`nt36xxx.c:1496-1548`) | no | missing |
| Firmware crash recovery, gestures, checksum of touch data | yes | no | not needed to get touch working |

The four differences in bold may or may not matter on this chip. So two builds
are delivered: the in-tree source unchanged, and `vendorfix` = the same file
with these four brought back to the stock behaviour and the chip ID logged
(`touch/nvt-ts-spi-vendorfix.diff` is the whole difference). Try the in-tree
one first: it is what a kernel with the config option set would contain.

### 6.3 Checked offline

- `touch/nvt_fw_parse.py` reads the stock firmware the way the mainline loader
  does: ILM at 0x100 (0xea53 bytes, to SRAM 0), DLM at 0x11f00 (0x97 bytes),
  13 info entries of which 6 carry data, overlay off. Every "start + size + 1
  <= file size" check passes. ILM size fits in 16 bits (matters for the 2 byte
  length). Version byte pair at 0x1a000 is 1d / e2, sum 0xff, as the stock
  driver demands. End flag "NVT" at 0x1b000.
- The regmap in the in-tree driver formats the register number in native byte
  order (`drivers/base/regmap/regmap.c:1148-1161`), which is what the driver's
  `*(u32 *)reg_buf` expects.
- All kernel symbols the modules need are exported by the running kernel
  (`Module.symvers`: `devm_drm_panel_add_follower`, `drm_is_panel_follower`,
  `touchscreen_*`, `input_mt_*`, regmap, `request_firmware`, `spi_sync`).

## 7. Delivered files

All under `hw_port/display/`.

| Path | What | State |
|---|---|---|
| `out/novatek-nvt-ts-core.ko`, `out/novatek-nvt-ts-spi.ko` | in-tree touch driver, unchanged source (`touch/nvt_intree/`), built with `-DDEBUG` so its detection line shows | built for 7.4.0-rc5-next-20261203mt6768-srv1+, no warning; not run |
| `out/nvt-ts-spi-vendorfix.ko` | stock-behaviour variant of the SPI part (`touch/nvt_vendorfix/`), parameters `eng_rst_addr`, `strict_status` | built; not run |
| `out/dsi_dcs_peek.ko` | read-only DCS reads from the bound panel (`panel/dsi_dcs_peek/`) | built; not run |
| `out/build.log`, `out/modinfo.txt`, `out/SHA256SUMS` | build record | - |
| `scripts/build.sh` | rebuilds the modules (same form as `camera_port/scripts/build_modules.sh`; works in `/src/agents/display/build`) | run twice, same checksums |
| `scripts/phone/10_readonly.sh` ... `50_touch.sh` | test scripts for the phone | shell syntax checked; the picture generator and the event decoder were run on test data in the build container; not run on the phone |
| `panel/patches/0001` ... `0006` | candidate changes to built-in drivers, one idea each | apply cleanly to the tree's files (`patch --dry-run`); not compiled |
| `dts/mt6768-xiaomi-merlin-lcd-bias-tps65132.dtso` | optional overlay: bias chip under the tps65132 driver | compiles; applies on a copy of the booted DTB (`scripts/build_dtbo.sh`, result in `dts/out/`) |
| `touch/nvt_fw_parse.py` | firmware layout check | run on the stock files |

Nothing outside `hw_port/display/` and `/src/agents/display/` was written.

## 8. Test plan

Install (changes nothing that runs):

```
ssh/scp to the phone, as root:
  mkdir -p /usr/local/lib/display/$(uname -r)
  copy  out/*.ko                  -> /usr/local/lib/display/$(uname -r)/
  copy  scripts/phone/*.sh        -> /usr/local/lib/display/
  copy  device_backups/redmi/mainline_prep_20261211/vendor_firmware/novatek_ts_fw.bin
                                  -> /lib/firmware/nt36672a_tl065fvxm03_01.bin
  apt-get install -y i2c-tools    (only if i2cget is missing)
```

Steps, in order. "Eyes" / "finger" = the user must be at the phone.

**Step 1, read-only: `bash 10_readonly.sh | tee /root/display_ro.txt`**

| Section | Pass | If not |
|---|---|---|
| DRM connector | `connected`, `enabled`, `On`, `1080x2340` | pipeline is off: nothing below is valid until it is on |
| DRM state | crtc `active=1` | same |
| backlight | brightness 2047, actual 2047, `bl_power` 0 | A4 |
| KTD3137 registers | `00: 18`, `02: 99`, `03: 6e`, `04: 07`, `05: ff`, `06: 9b`, `07: 44`, `08: 00`, `0a: 00` | 00 not 18: the chip is not answering now (A3). 0a not 00: fault, A2. Others: the writes did not land |
| bias chip | 0x0f, 0x0f | another value 0x00..0x14: the chip starts at 4.0 V + 0.1 V x value, B4a. 0xff or changing values: no such chip answering |
| pins | `045`, `160`, `165`, `169`: mux 0, direction 1, output 1 | the pin is not driven: A3 (160), B4a (165, 169), B4b (45) |
| touch | `spi0.0 driver: none`, firmware checksum matches | - |

The chip ID 0x18 at register 0x00 and the bias values are the "known content"
checks. `i2cdetect` is useless on this kernel.

**Step 2, eyes: `bash 20_backlight.sh blink`** in a dark room. The glass goes
dark and lit eight times. Seen: branch B. Not seen: branch A.

**Step 2b, eyes, in both branches: `bash 20_backlight.sh pwmprobe`.** Register
0x06 = 0x9b for 6 s, then 0x1b for 6 s, twice; it ends on 0x9b again. Note
"lit" or "dark" for each value and read the result in the table of section
5.2. The script also prints the fault flags and the state of pin 43.

**Step 3, eyes: `bash 30_picture.sh white`, then `bars`.** White screen, then
eight colour bars over a checkerboard: the display works, the "dark screen"
was an empty console (B1); go to step 7. Nothing: go on.

**Step 4: `bash 40_dcs_peek.sh`.** Loads `dsi_dcs_peek.ko` (refuses if the
pipeline is off), prints 14 reads, unloads. Pass for "panel alive":
`read 0a: 9c`, `read 52: ff`, `read 54: 24`. The script prints how to read
other outcomes. The picture blinks during the reads.

**Step 5, branch A only, eyes after each line** (each is undone by `restore`
or a reboot; nothing is stored in the chip):

```
bash 20_backlight.sh reg06 0x1b     # the stock value: bit 7 clear
bash 20_backlight.sh reg06 0x1f     # all three channels, bit 7 clear
bash 20_backlight.sh reg06 0x9f     # all three channels, bit 7 set
bash 20_backlight.sh restore
```

If 0x1b lights it: make it permanent with patch 0005 (and the same change in
U-Boot's `drivers/video/ktd3137_backlight.c`). Enabling channel 3 on a board
without a third LED string can latch a fault and stop the boost; the script
toggles the backlight bit after each write, which clears it.
As soon as any value lights the backlight, leave it there and go back to
step 3 (is there a picture?).

**Step 6, branch B, one change at a time:**

1. Power-cycle the panel without a reboot, then repeat steps 3 and 4:
   `echo 4 > /sys/class/graphics/fb0/blank; sleep 2; echo 0 > /sys/class/graphics/fb0/blank`
   (do not run step 4 while it is blanked: the script refuses anyway).
   Warning: this is the first time the display switch-off path of this kernel
   runs on this phone (DSI, MIPI TX, panel, regulators off and on again). If
   it hangs, the phone comes back through the watchdog. Run it when a reboot
   is tolerable, and with the ssh session over WiFi or USB, not on the screen.
2. If step 4 gave no answer or the bias registers were not 0x0f: write the
   stock voltages (volatile, the two values of `ocp2131_bias.c:98-99`; do NOT
   write register 0xff, that stores to the chip's EEPROM):
   `i2cset -y 0 0x3e 0x00 0x0f; i2cset -y 0 0x3e 0x01 0x0f`, read them back
   (0x0f = the chip is there), then the power cycle of point 1, then steps 3, 4.
   If that helps, use the overlay.
3. Kernel patches, each alone, in this order (needs a kernel build by the
   orchestrator; all in `panel/patches/`):
   panel reports display-on (0a = 9c): 0002, 0004, 0006;
   panel answers but is not on: 0001, 0003;
   no answer and the pins and bias are right: 0001, then 0002.
   After each: steps 2-4 again, eyes.

**Step 7, touch (works without a picture, but the panel must be powered,
i.e. the connector `On`):**

```
bash 50_touch.sh load intree        # or: load vendorfix
bash 50_touch.sh events 15          # finger: touch the four corners, then drag
bash 50_touch.sh unload
```

Pass for `load`: a line `Detected <W>x<H> touchscreen with <N> max touches`
(read back from the running firmware: it proves the chip took the firmware,
checked its CRC, started it and answers), an input node, no `failed` line.
Expected numbers: 1080x2340 and 10. They come from the stock driver's defaults
(`nt36xxx.h:71-73`) and the stock DT (`tpd-resolution = <1080 2340>`), not from
a dump, and I did not find them as constants in the firmware file; other
plausible numbers still mean a working link. With `vendorfix` also
`trim id 0a|0b .. .. 72 66 03` (or another row printed in the message): the
chip ID, read before any firmware is sent.
Pass for `events`: interrupt count above 0, X between 0 and 1079 and Y between
0 and 2339 matching the corners touched. The script lists the usual failure
lines and what each means. If `intree` fails, `unload` and try `vendorfix`.

**Optional, from U-Boot** (fastboot mode, `mainline_boot/ubcmd`; U-Boot's I2C
driver sees NACKs, so this is a true scan):
`./ubcmd i2c dev 0`, `./ubcmd i2c probe` (expected to include 36 and 3e),
`./ubcmd i2c md 0x36 0 0xb`, `./ubcmd i2c md 0x3e 0 4`. Eyes: does the screen
show U-Boot's text while the phone sits in fastboot mode.

## 9. Kernel config

- Needed to have the touch driver in the kernel instead of out-of-tree modules:
  `CONFIG_TOUCHSCREEN_NOVATEK_NVT_TS_SPI=m` (or `=y`; it selects
  `CONFIG_TOUCHSCREEN_NOVATEK_NVT_TS_CORE` and `CONFIG_REGMAP`). With `=y` the
  firmware file must be in the root file system before the driver probes
  (it defers with the panel, but there is no retry if the file is missing).
- Already set and used: `DRM_MEDIATEK`, `DRM_PANEL_NOVATEK_NT36672A`,
  `BACKLIGHT_KTD3137`, `PHY_MTK_MIPI_DSI`, `REGULATOR_FIXED_VOLTAGE`,
  `REGULATOR_TPS65132` (for the overlay), `SPI_MT65XX`, `INPUT_EVDEV`,
  `I2C_CHARDEV`, `DEBUG_FS`, `FW_LOADER`, `MODULES` (signatures not forced).
- Nothing else is missing. The six patches touch built-in drivers
  (`=y`), so each needs a kernel build; I built none.

## 10. Live checks needed (exact commands)

All inside the scripts; for reference, the read-only ones:

```
cat /sys/class/drm/card*-DSI-*/{status,enabled,dpms,modes}
cat /sys/class/backlight/ktd3137-backlight/{brightness,actual_brightness,bl_power}
cat /sys/kernel/debug/regmap/0-0036/registers
i2cget -f -y 0 0x3e 0x00; i2cget -f -y 0 0x3e 0x01; i2cget -f -y 0 0x3e 0x03
grep -E "^pin (1|32|33|34|35|43|44|45|92|160|165|169) \(" /sys/kernel/debug/pinctrl/*/pins
grep -E -A2 "lcd_bias" /sys/kernel/debug/regulator/regulator_summary
cat /sys/kernel/debug/gpio
systemctl is-active getty@tty1
```

Do not use `devmem` on the DSI (0x14014000), MIPI TX (0x11c80000) or I2C
blocks and do not read the clock debugfs for this.

## 11. Checks only the user can do

1. In a dark room: does the glass glow at all, and does it blink during
   `20_backlight.sh blink`? (decides branch A or B)
2. After `30_picture.sh white` / `bars`: white, then bars and checkerboard?
3. After each `reg06` write of step 5: lit or not?
4. After each kernel patch: picture or not?
5. `50_touch.sh events`: touch the four corners and drag.
6. Optional: is there text on the screen while the phone is in U-Boot's
   fastboot mode?

## 12. Not verified, open risks

- Nothing was run on the phone. Every module is "built", not "works".
- Whether the backlight is off or only the picture is missing is unknown; the
  ranking in section 5 is by code difference, not by observation.
- GPIO160 as the backlight enable and the TPS65132 compatibility of the bias
  chip are inferred.
- `dsi_dcs_peek.ko` uses the read path of the mainline DSI driver, which has
  not been exercised on MT6768 here. While it runs the driver stops and
  restarts the video stream; if the stream does not come back, the power cycle
  of step 6.1 restores it. It refuses to run when the panel is not enabled; do
  not use `force=1`.
- The touch driver has never run on this SPI controller in this kernel (SPI0
  is bound but unused so far). The in-tree driver's stricter checks may fail
  where the stock driver passes; the `vendorfix` variant exists for that.
- The touch modules are loaded by hand, like the camera ones. For loading at
  boot they must come after the panel is on and after the root file system
  (firmware) is there.
- Patch 0004 changes a function shared with MT8183; it is a test, not
  something to send upstream as it is. Patch 0006 raises the refresh rate to
  64 Hz as a side effect.
- The overlay makes the bias regulators depend on I2C writes that this kernel
  cannot confirm (no NACK); check by reading the registers back.
- U-Boot's dark screen was not analysed beyond the comparison of its drivers;
  its `could not acquire mutex 0` message is unexplained.
