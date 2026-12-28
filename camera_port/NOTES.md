# Redmi Note 9 (merlin, MT6768) camera port to mainline: notes

Written 2026-12-11, updated the same day after register dumps of the stock system were taken with the
front and the rear main camera streaming (section 9). Nothing here has run on hardware under mainline:
every driver and the device tree below are compile-tested only. "verified" = read from this phone or from source code;
"inferred" = reasoned, needs a hardware test.

## 1. Sensors on THIS phone (verified)

Source of identity: `/proc/driver/camera_info` on the running stock kernel (which variant probed),
downstream drivers in `drivers/misc/mediatek/imgsensor/src/mt6768/camera_project/k69v1_64/`
(crDroid 4.14 tree, `CONFIG_ARCH_MTK_PROJECT="k69v1_64"`), stock live DT (`dts/stock_running.decompiled.dts`),
and the HAL custom table in `/vendor/lib64/libcameracustom.so` (decoded by `scripts/dump_custom_cfg.py`).

| idx | role | downstream name | real chip (ID reg = value) | I2C bus / 7-bit addr | CSI port (seninf) | lanes | MCLK pin / clock | reset GPIO |
|---|---|---|---|---|---|---|---|---|
| 0 | rear main 48 MP | s5kgm1sp_mipi_raw | Samsung S5KGM1 (0x0000 = 0x08D1) | i2c2 / 0x10 | CSI1, 4D1C (SENINF3) | 4 | GPIO100 CMMCLK1 / camtg1_sel, 24 MHz | GPIO102 |
| 1 | front 13 MP | ov13b10_mipi_raw | OmniVision OV13B10 (0x300a..c = 0x560D42) | i2c4 / 0x36 | CSI2, 4D1C (SENINF5), through MIPI switch | 4 | GPIO108 CMMCLK2 / camtg2_sel, 26 MHz downstream | GPIO109 |
| 2 | rear ultrawide 8 MP | s5k4h7yx_mipi_raw | Samsung S5K4H7 (0x0000 = 0x487B) | i2c2 / 0x2d | CSI2, 4D1C (SENINF5), through MIPI switch | 4 | GPIO108 CMMCLK2 (shared with front), 24 MHz | GPIO7 |
| 3 | rear depth 2 MP mono | ov2180_mipi_raw | OV2680-compatible (0x300a..b = 0x2680; driver adds 2 to get its 0x2682) | i2c4 / 0x10 | CSI0A, 2D1C half (SENINF1) | 1 | GPIO99 CMMCLK0 / camtg_sel, 24 MHz | GPIO101 |
| 4 | rear macro 2 MP | gc02m1_macro_mipi_raw | GalaxyCore GC02M1 (0xf0/0xf1 = 0x02E0) | i2c4 / 0x37 | CSI0B, 2D1C half (SENINF2) | 1 | GPIO111 CMMCLK3 / camtg3_sel, 24 MHz | GPIO112 |

Notes
- The postmarketOS wiki list is wrong on roles: ov13b10 is the FRONT camera, s5k4h7 is the rear
  ultrawide, "ov2180" is the depth sensor (an OV2680-family chip), gc02m1 is the macro.
- I2C addresses in the stock DT (`camera_main@20`, `camera_sub@6c` ...) are placeholders / 8-bit
  write IDs. The table above uses the driver `i2c_addr_table` first entry >> 1. Not probed live
  (sensors are unpowered while the camera is closed).
- EEPROMs (stock DT): i2c2 0x50 (main), i2c2 0x51 (ultrawide), i2c4 0x51 (front), i2c4 0x50 (macro/"main_three").
  Main AF VCM: i2c2 0x0c (downstream lens drivers enabled: DW9800W, CN3927, DW9714V). `main_three_af` i2c4 0x18.
- CSI port: HAL table gives `port` = 1, 2, 2, 3, 4 for idx 0..4; enum is PORT_0=0, PORT_1=1, PORT_2=2,
  PORT_0A=3, PORT_0B=4 (mt8183 HAL header, and confirmed by disassembling `SeninfDrvImp::getCSIpara`
  in this phone's `libcam.halsensor.so`: port 3 -> seninf1 + 2D1C mode on CSI0, port 4 -> seninf2).
- MCLK: HAL table `mclk` = 1, 2, 2, 0, 3 matches the pinctrl states of the stock DT
  (GPIO100/108/108/99/111 function 1 = CMMCLK1/2/2/0/3). CMMCLKn = top clock CAMTGn mux (inferred naming,
  standard MediaTek convention; mux parents in mainline: 26M, 24M, 52M, 48M, 13M, 12M, 6M. No 19.2 MHz).

### Power (verified from stock DT `kd_camera_hw1` + `imgsensor_cfg_table.c` power sequences)

| idx | DOVDD 1.8 V | AVDD | DVDD | other | power-on order (delay ms) |
|---|---|---|---|---|---|
| 0 s5kgm1 | mt6358 vcamio | GPIO178 high (switched rail) | GPIO179 high (switched rail) | AFVDD = mt6358 vldo28 | MCLK, DOVDD, AVDD, DVDD(2), AFVDD(5), RST low(5), RST high(1) |
| 1 ov13b10 | mt6358 vcamio | GPIO178 high (same GPIO as main AVDD) | mt6358 vcamd 1.2 V | MIPI switch | RST low(1), DOVDD(5), AVDD(5), DVDD(5), MCLK(5), RST high(5) |
| 2 s5k4h7 | mt6358 vcamio | mt6358 vcama1 2.8 V | mt6358 vcamd 1.2 V | MIPI switch | MCLK(2), RST low(1), AVDD(1), DVDD(1), DOVDD(1), RST high |
| 3 ov2180 | mt6358 vcamio | mt6358 vcama2 2.8 V | "GPIO" with no pin defined (internal/unused) | | RST low(1), AVDD(1), DOVDD(1), RST high(1), MCLK(5) |
| 4 gc02m1 | mt6358 vcamio | mt6358 vcama2 2.8 V | none | AFVDD = vldo28 | RST low, DOVDD(1), AVDD, AFVDD, RST high(1), MCLK(1) |

- MIPI switch (front <-> ultrawide share CSI2): GPIO3 = enable, active low; GPIO4 = select,
  low = front (ov13b10), high = ultrawide (s5k4h7). From `platform_power_sequence[]`.
- All reset GPIOs are active-low resets (driven low first, then high to run).

## 2. SoC camera blocks (verified from stock DT / iomem)

| block | address | IRQ (SPI) | mainline today |
|---|---|---|---|
| camsys clocks | 0x1a000000 | | `mediatek,mt6768-camsys` present |
| larb3 | 0x1a002000 | | present |
| CAM A/B/C (P1 raw ISP) | 0x1a003000/4000/5000 | 250/251/252 | no driver |
| seninf | 0x1a040000, 0x8000 long (the vendor HAL mmaps 0x8000; the stock DT lists only 4 pages) | none in stock DT | no driver |
| camsv1..4 | 0x1a050000/1000/2000/3000 | 258/259/256/257 | no driver |
| CSI D-PHY analog 0A/0B/1A/1B/2A/2B | 0x11c10000 + n*0x1000 | | only as `mediatek,mt6768-mipiNx` syscon clock gates (bit 1 of reg 0x80) |
| imgsys (DIP, pass2) | 0x15020000 | | clocks only |

Checks that settle the IP generation (all verified by reading code, none on hardware):
- SENINF: the register writes of the vendor HAL (`SeninfDrvImp::setSeninfTopMuxCtrl`, `setSeninfMuxCtrl`,
  `setSeninfCSI2`, disassembled from this phone's `/vendor/lib64/libcam.halsensor.so`) use the layout of
  the LKML/BayLibre `mtk_seninf` driver: TOP_MUX_CTRL 0x08 (4-bit field per MUX, 6 MUX), per-input blocks
  0x1000 apart, MUX block at +0xd00, PHY_SENINF_CTL_CSI0/1/2 at 0x1c/0x20/0x24, SENINF_CTRL +0x200.
- CSI D-PHY: same analog block as mainline `phy-mtk-mipi-csi-0-5.c` (MT8365), same clock-mode, EQ and
  bandgap fields. The HAL sequence differs from that driver in three points (section 9): ANA40 is written
  on CSI0A only, an offset calibration follows the bandgap, termination codes come from efuse. CSI0 is the
  C/D-PHY combo type, CSI1 and CSI2 are D-PHY only. 4D1C: clock on CSIxA_L2. 2D1C: clock on L1 of the half. The disassembly these statements rest on is saved
  in `refs/hal-disasm/`.
- CAMSV: NOT the MT8365 "ISP 3.0" layout. MT6768 is ISP 5.0 class (FBC_IMGO_CTL1/CTL2 + ENQ_ADDR), with its
  own offsets inside the page (downstream `cameraisp/src/mt6768/camera_isp.c`): MODULE_EN 0x10, FMT_SEL 0x14,
  INT_EN 0x18, INT_STATUS 0x1c, SW_CTL 0x20, IMGO_FBC 0x2c, CLK_EN 0x30, PAK 0x4c, FBC_IMGO_CTL1 0x110,
  CTL2 0x114, ENQ_ADDR 0x118, SPECIAL_FUN_EN 0x218, IMGO BASE 0x220 / XSIZE 0x230 / YSIZE 0x234 /
  STRIDE 0x238 / CON 0x23c / CON2 0x240 / CON3 0x244, TG SEN_MODE 0x500 / VF_CON 0x504 / GRAB_PXL 0x508 /
  GRAB_LIN 0x50c / PATH_CFG 0x510, FH_EN 0xe00. MT8183 has the same blocks at other offsets (top 0x510,
  TG 0x230, IMGO 0x20).
- P1 raw ISP (CAM A/B): downstream it is programmed from the vendor HAL through `camera_isp.c`; there is no
  open driver for this generation without the HAL (MT8183's P1 driver needs SCP firmware). Not a first target.

## 3. What can be reused (state on 2026-12-11)

| what | state | link |
|---|---|---|
| "Add Mediatek ISP3.0" (seninf + camsv, MT8365), BayLibre | v8, 2025-01-22, last review replies April 2025, NOT merged (mainline 7.4-rc5 has no `drivers/media/platform/mediatek/isp`). Does not build on 7.4 as posted (3 API changes) | https://lore.kernel.org/all/20250122-add-mtk-isp-3-0-support-v8-0-a3d3731eef45@baylibre.com/ |
| CSI-2 RX PHY `phy-mtk-mipi-csi-0-5` | in mainline, MT8365 only, 4D1C only, wants its own `reg` | `drivers/phy/mediatek/phy-mtk-mipi-csi-0-5.c` |
| MediaTek AIoT 5.15 kernel: seninf with SENINF_50 paths and `mtk_camsv50_hw.c` (MT8183) | vendor tree, never posted upstream; used here as the reference for the ISP 5.0 CAMSV sequence | https://github.com/via-edge-ai/linux (branch mtk_yocto_4.0.17_v24.0), `drivers/media/platform/mtk-isp/` |
| MT8183 seninf RFC (ChromeOS) | 2020, abandoned | https://lore.kernel.org/all/20200708104023.3225-1-louis.kuo@mediatek.com/ |
| ISP 7.x camsys (MT8188) | v2 2025-07-07, under review, different generation, not useful here | lore, "isp_7x seninf unit" |
| Community: MT8183 seninf + CAMSV on top of v8, reported working on a Chromebook (raw 8-bit Bayer, libcamera software ISP). Closest relative of MT6768 with hardware results. Not checked by me beyond reading its notes and code | out of tree, 2026-10 | https://github.com/vpavlin/mt8183-camera |
| Community: MT8183 P1 + seninf forward port (needs SCP) | out of tree | https://github.com/Tinnci/mt8183-isp50-port |
| Sensor ov13b10 (front) | mainline, but ACPI IDs only and 19.2 MHz only: needs the patch in `patches/0001` | `drivers/media/i2c/ov13b10.c` |
| Sensor ov2680 (depth "ov2180") | mainline, OF, 24 MHz, 1 lane: usable as is (config option off today) | `drivers/media/i2c/ov2680.c` |
| Sensors s5kgm1 (main), s5k4h7 (ultrawide), gc02m1 (macro) | no mainline driver, nothing on linux-media (lore search). Downstream register tables exist in the crDroid tree; s5kjn1/s5k3m5 in mainline are the closest Samsung templates | |
| MT6768 camera work upstream or in the mt6768-mainline project | none found (lore, GitHub code search) | |

Findings of the MT8183 community port, as hints for MT6768 (same IP family). Checked against the stock dumps
where possible: CAM2/CAM3 feed the first two CAMSV (same on MT6768, section 9); PAK 0/1/2 = RAW8/10/12
(RAW8 = 0 seen on MT6768); PAK cannot be switched off and 10/12 bit use MediaTek LSB-first packing (not
checked); reading camsys registers with the CAM domain off can hang the bus. One hint does NOT apply:
on MT8183 SENINF_PCLK_EN|SENINF2_PCLK_EN must be set in SENINF_TOP_CTRL, on MT6768 the stock system
streams with SENINF_TOP_CTRL at 0x80000000.

## 4. What is prepared here (compile-tested when written; hardware results in sections 10 and 11)

Built against the finished mt6768-mainline build (7.4.0-rc5, gcc 14.2, `make M=`), W=1, no warnings,
no unresolved symbols. `scripts/build_modules.sh` rebuilds everything into `/src/camera/build/` in the
Docker volume `mt6768_radio_src`.

| file | what | result |
|---|---|---|
| `drivers/mtk-csi-phy/phy-mtk-mipi-csi-mt6768.c` | new PHY driver, `mediatek,mt6768-csi-rx`. Uses the existing `mipi_rx_csiNa/b` syscon nodes (regmap) and their gate clocks, so the mainline dtsi is untouched. `#phy-cells = <1>`: 0 = 4D1C, 1 = A half, 2 = B half. Does the offset calibration of the stock system; optional `mediatek,hsrt-codes` | `phy-mtk-mipi-csi-mt6768.ko` |
| `drivers/mtk-isp/mtk_seninf.c` | LKML v8 seninf ported to 7.4 + `mediatek,mt6768-seninf` (4 inputs, CSI2 control register, 2D1C halves, MUX 2..5 in 4-pixel mode with identity CAM mux, stock register values) | `mtk-seninf.ko` |
| `drivers/mtk-isp/mtk_camsv_*.c` | LKML v8 camsv ported to 7.4 + `mediatek,mt6768-camsv`: ISP 5.0 register set with the values of the stock dump (4-pixel mode), one buffer enqueued at a time through FBC_IMGO_ENQ_ADDR, completion on SW_PASS1_DON | `mtk-camsv.ko` |
| `patches/0002-mtk-isp-v8-to-v7.4-and-mt6768.diff` | the two rows above as a diff against unmodified v8 (`lkml_isp30_v8/`) | |
| `patches/0001-media-i2c-ov13b10-OF-match-and-24MHz-clock.patch` | OF match `ovti,ov13b10`, accept a 24 MHz clock (PLL values 0x0303=0x01, 0x0305=0x46, 0x0325=0x50, computed) | built as `ov13b10_merlin.ko` |
| `drivers/sensors/ov2680.c`, `v4l2-cci.c` | unmodified mainline copies, built because the options are off in the current config | `ov2680.ko`, `v4l2-cci.ko` |
| `dts/mt6768-xiaomi-merlin-camera.dtso` | overlay: 3 PHY nodes (with this unit's termination codes), seninf, camsv1..4, front ov13b10 and depth ov2680 on i2c4, regulators, pins, MIPI switch hogs. `scripts/build_dtbo.sh` compiles it and applies it with fdtoverlay on both built merlin dtbs; dtc reports nothing on the merged trees | `dts/out/mt6768-xiaomi-merlin-camera.dtbo` |
| `config/camera.config` | config fragment | |

Known gaps in this code (by design or not yet decided):
- 10-bit capture is written in MediaTek packed format (bytesperline = width * 10 / 8), but the video node
  still advertises `V4L2_PIX_FMT_SBGGR10` as v8 does. Mainline has no MTISP fourcc. For libcamera's software
  ISP the practical format is 8-bit (PAK RAW8); selecting PAK from the capture format instead of the sensor
  bus format is not implemented yet.
- Pixel mode: seninf MUX and CAMSV run in 4-pixel mode, the only CAMSV configuration seen working on this
  phone (section 9). That capture was 8 bit; the first target is 10 bit, and the PAK values for 10 and
  12 bit in this mode (0x21, 0x22) are a combination of two verified halves, not seen as such.
- bytesperline is aligned to 8 bytes in 4-pixel mode. The stock sample (620 pixels -> 624 bytes) fits an
  alignment of 16 just as well. The two give the same result for the 4208 and 4160 wide OV13B10 modes at
  10 bit (5264, 5200) and differ for 2104 (2632 vs 2640): use a full-width mode for the first frame.
- The stock CAMSV uses a frame header buffer (DMA_FH_EN = 1, FH base address); this driver switches it off
  as the MT8183 code does for its plain path.
- No DT binding documents, no video-mux for the front/ultrawide switch (fixed to front by GPIO hogs).

## 5. Route and order of work

Route: sensor -> CSI D-PHY -> seninf -> CAMSV -> /dev/videoN (raw Bayer). No P1 ISP, no vendor blobs.
libcamera "simple" pipeline + software ISP afterwards.

1. Kernel: add `drivers/`, `patches/0001` and `config/camera.config` to the build. `CONFIG_OF_OVERLAY` is
   off, so the overlay cannot be loaded at run time: add `mt6768-xiaomi-merlin-camera.dtbo` to the
   `mt6768-xiaomi-merlin-nt36672a-ktd3137-dtbs :=` list in `arch/arm64/boot/dts/mediatek/Makefile`
   (the tree already composes the panel and backlight overlays this way).
2. On the phone under mainline: check that the CAM power domain and larb3 come up, then probe order:
   PHY, seninf, camsv, i2c4. First hardware test = I2C only: both sensors must answer with their chip ID
   (proves supplies, reset GPIOs, MCLK pin and CAMTG clock). This needs no CSI at all.
3. CAMSV alone: the v8 seninf has no test pattern generator (the AIoT and community trees have the
   register sequence, the community port reports it gives no data on MT8183), so there is no
   sensor-less test. Read back the CAMSV registers after `VIDIOC_STREAMON` and watch the IRQ counter instead.
4. Front ov13b10 (4 lanes, CSI2, the mode all reused code was written for), with the sensor's own test
   pattern first: first real frame via `media-ctl` + `v4l2-ctl --stream-mmap`. Route the front sensor to
   the CAMSV path that is verified on stock, seninf pad 2 -> pad 5 (MUX3 -> CAMSV@1a051000):
   done by the driver's default routes (section 11); `media-ctl -R` is not available on this kernel.
   Unknowns left to iterate on here: IOMMU port, clock gates, 10-bit PAK value.
   The media graph only completes when every device with an enabled endpoint has probed (two sensors,
   four CAMSV). If the depth sensor does not probe, set `status = "disabled"` on `camera@10` in the
   overlay: the seninf driver skips endpoints of disabled devices, and the front path no longer depends on it.
5. Depth ov2680 on CSI0A: first user of the 2D1C code, which no reference has run.
6. Then: 8-bit PAK output + libcamera software ISP; video-mux for the MIPI switch; drivers for gc02m1
   (small), s5k4h7 and s5kgm1 (48 MP quad-Bayer, the largest piece) from the downstream register tables;
   AF VCM (DW9800W-class at i2c2 0x0c), EEPROMs (at24).

## 6. Blockers and unknowns

| item | status |
|---|---|
| Front camera path runs on hardware (section 11); depth path and the other three sensors do not yet | fact, 2026-12-11 |
| No mainline driver for main s5kgm1, ultrawide s5k4h7, macro gc02m1 | verified (tree + lore) |
| LKML seninf/camsv series is stalled since April 2025, so this stays out of tree | verified |
| CAMSV on MT6768 uses a different register layout than every existing open driver | offsets and register values verified by the stock dump (section 9); the write order is that of MT8183 code |
| CAM MUX wiring: seninf MUX2..5 -> CAM2..5 -> CAMSV at 0x1a050000..0x1a053000 | MUX3 -> CAMSV@1a051000 verified by the stock dump, the other three by analogy **Update: MUX2 -> CAMSV@1a050000 and MUX3 -> CAMSV@1a051000 both capture on mainline (sections 11, 12); MUX4/5 untested.** |
| Data lane order in the seninf lane mux (MIPI_RX_CON24, seninf block +0x824): 0xc9 for 4D1C ports (seninf endpoint `clock-lanes = <2>; data-lanes = <1 3 0 4>`), identity 0xe4 for the 2D1C halves (`clock-lanes = <1>; data-lanes = <0>`) | 4D1C verified by the stock dump on CSI1 and CSI2; 2D1C from the HAL disassembly only |
| Which larb3 M4U port the CAMSV DMA uses (overlay lists CAM_SOC0..2) | the listed set works (section 11); which single port is needed is not narrowed down |
| Which camsys gate (CAMSV0/1/2) belongs to which CAMSV instance (overlay enables all three) | all three on works; the mapping is not narrowed down |
| Which 26 MHz apmixed gate (MIPIC0/MIPIC1) feeds which CSI port (overlay enables both) | both on works; not narrowed down. Ports 1 and 2 also need the CSI0A CSR gate (section 12) |
| Voltage of the GPIO178 analog rail (front + main AVDD) and of GPIO179 (main DVDD) | unknown, only the enable GPIOs are verified |
| Buffer control: FBC_IMGO_CTL1 = 0x00418000 with addresses through ENQ_ADDR | verified by the stock dump and kernel log (stock keeps 2 buffers enqueued, this driver 1) |
| 2D1C (CSI0A/CSI0B) path | PHY side verified for CSI0B by the stock dump (left configured: clock mode on L1, no shared clock); seninf side (top control 0x1c, lane mux) from the HAL disassembly only. The depth, macro and ultrawide cameras could not be opened on stock **Update: CSI0A works on hardware with the depth sensor (section 11); CSI0B untested.** |
| ov13b10 at 24 MHz instead of the stock 26 MHz | computed from the PLL register encoding; the stock driver holds the same 0x0303/0x0305 values and a commented "0x50" for 0x0325, but runs at 26 MHz. Untested **Update: works, 29.8 fps at 4208x3120 (section 12).** |
| "ov2180" behaves as an ov2680 beyond the chip ID (mono sensor, mainline driver reports Bayer) | inferred **Update: streams and its test patterns are correct; a lit real scene has not been captured yet.** |
| Full ISP (3A, P1/DIP hardware) | not feasible without writing a P1 driver from the HAL; software ISP is the realistic path |

## 7. Needed from the phone

Done on stock Android: register dumps with the front and rear main cameras streaming (`stock_dumps/`,
section 9). Still useful from stock, if a camera app that can open them is found: the same dump with the
depth, macro or ultrawide camera streaming (2D1C seninf side, MIPI switch position); a `dmesg` from a cold
boot for the imgsensor probe lines; the camsys clock gate register (0x1a000000) while a CAMSV captures.
Never read these blocks with the camera closed (CAM power domain off can hang the SoC).

Once the phone runs mainline: steps 2 to 5 of section 5, in that order, with `dmesg`,
`media-ctl -p`, `/sys/kernel/debug/clk/clk_summary`, `/sys/kernel/debug/regulator/regulator_summary`.

## 8. Files

- `scripts/stock_cam_pins.py`: pin/function table from the stock DT. `scripts/dump_custom_cfg.py`: HAL sensor
  table decoder. `scripts/build_modules.sh`, `scripts/build_dtbo.sh`: builds (Docker, volume
  `mt6768_radio_src`, writes only under `/src/camera`).
- `lkml_isp30_v8/`: the v8 series as fetched from lore. `refs/`: reference copies (AIoT 5.15, mainline PHY
  and sensors). `dts/stock_running.decompiled.dts`: stock live device tree.
- `stock_dumps/`: register dumps of the stock system (taken with `tools/camreg_dump.c` through
  `/dev/camera-isp`). `scripts/dump_show.py <dir> <block> [lo hi]` prints the non-zero words and what changed
  between the two passes. `refs/hal-disasm/`: vendor HAL functions these notes rely on.

## 9. Stock register dumps, 2026-12-11: what they settle

Two sessions on the stock system: front OV13B10 (4208x3120) and rear main S5KGM1 (4000x3000), preview
streaming, two passes each. In both, the image goes through the P1 raw pipe (seninf MUX0 -> CAM A). In the
rear session one CAMSV also captures the sensor's PDAF stream (620x736, 8 bit): that is the only live
CAMSV configuration from this phone. Naming: the capturing CAMSV is at 0x1a051000 = `camsv1.pass*.txt` =
"CAMSV1" in the kernel log = `camsv2@1a051000` in the stock device tree and in the overlay.

| item | result | evidence (register = value) |
|---|---|---|
| CSI port -> seninf input | confirmed | front: TOP_MUX_CTRL 0x08 = 0x00043214 (MUX0 <- SENINF5), SENINF5 block live at +0x4000; rear: 0x00042212 (MUX0 and MUX3 <- SENINF3), block at +0x2000 |
| Clock lane and 4D1C mode per port | confirmed | PHY_SENINF_CTL_CSI2 0x24 = 0x80000200 (front), PHY_SENINF_CTL_CSI1 0x20 = 0x80000200 (rear): lane mux enable, CK_SEL_1 = 2, DPHY_MODE = 0 |
| Lane mux 4D1C | confirmed | MIPI_RX_CON24 +0x824 = 0xc9000000 on the active input in both sessions; 0xe4000000 on idle inputs |
| Lane mux / top control for 2D1C | open | no 2D1C camera could be opened; 0x1c was 0 |
| CSI-2 receiver settings | confirmed, 3 corrections | CSI2_CTL 0xa00 = 0x0209617f, LNRD_TIMING 0xa08 = 0x1500, RESYNC_MERGE 0xa74 = 3, DPHY_SYNC 0xb20 = 0x001dff00, SPARE0 0xa20 = 0xfffffffe, DGB_SEL 0xa18 = 0x8000001a, SENINF_CTRL 0x200 = 1, CTRL_EXT 0x204 = 0x40: all as the driver writes. Different: HS_TRAIL 0xa40 = 0x1b (driver had 8), DPCM 0xa0c = 0 (driver wrote 0x80), TG1 0x604/0x614 left at reset |
| SENINF_TOP_CTRL pixel clock bits | contradicted | 0x00 = 0x80000000 in both sessions: the stock system never sets PCLK_EN bits or clears MUX_LP_MODE |
| seninf MUX settings | confirmed, 1 correction, 1 choice | MUX0 (P1) 0xd00 = 0xa6df8180, 0xd3c = 0x101: enable, source 8, FIFO 0x1f/0x1b/2 as the driver writes, 2-pixel. MUX3 (CAMSV) 0xd00 = 0xa6dfa080, 0xd3c = 0x111: 4-pixel mode, source 0xa = virtual channel (PDAF). Correction: MUX_SPARE 0xd2c = 0x000e2000 = reset (driver wrote 0x000c2000). Choice: the driver's 2-pixel set was not shown wrong (the P1 pipe uses it), but the only CAMSV capture seen is 4-pixel, so the driver now uses 4-pixel |
| seninf MUX -> CAMSV wiring | confirmed for MUX3 | TOP_CAM_MUX_CTRL 0x10 = 0x76543210, MUX3 enabled, and the CAMSV at 0x1a051000 capturing the same frame size: MUX3 size register +0xd14 = 0x026c02e0, CAMSV TG frame size 0x538 = 0x026c02e1 (620 x 736). So MUX3 -> CAM3 -> CAMSV@1a051000. MUX2/4/5 by analogy |
| CAMSV register offsets | confirmed | every offset taken from the downstream source holds a plausible live value at 0x1a051000 (below); 0x3c reads the version 0x20150120 |
| CAMSV enable / format | confirmed, 3 corrections + the 4-pixel values | MODULE_EN 0x10 = 0x40000015, CLK_EN 0x30 = 0x00008005, FMT_SEL 0x14 = 0 (RAW8), SPECIAL_FUN_EN 0x218 = 0x61000000, IMGO_CON 0x23c = 0x80000080, CON3 0x244 = 0x00020002, VF_CON 0x504 = 1, XSIZE/YSIZE = bytes-1/lines-1, GRAB = size << 16: as the driver. Corrections: CON2 0x240 = 0x00040004 (driver had 0x00020002), PATH_CFG 0x510 = 0 (driver wrote 0x1000), DMA_RSV 0x470/0x484 = 0 (driver wrote 0xffffffff to 0x484). 4-pixel values adopted with the MUX mode: TG_SEN_MODE 0x500 = 0x00012003 (2-pixel: 0x00010003), PAK 0x4c = 0x20 (2-pixel: 0x10), STRIDE 0x238 = 0x01070270 (2-pixel: 0x0103....) |
| CAMSV buffer control | confirmed | FBC_IMGO_CTL1 0x110 = 0x00418000, CTL2 0x114 counting (0x00383a02 -> 0x003c3e02), ENQ_ADDR 0x118 / CUR_ADDR 0x11c hold buffer addresses; kernel log shows SOF/DON pairs with FBC_CNT 2 -> 1; INT_EN 0x18 = 0x001304b1 includes SW_PASS1_DON (bit 20) |
| CAMSV 10/12-bit PAK value, frame without frame header | open | stock captured 8 bit with a frame header (0xe00 = 1) |
| 2-pixel pairing (not used by the driver any more) | confirmed on the P1 pipe | CAM A TG_SEN_MODE 0x500 = 0x00010003 with MUX0 in 2-pixel mode |
| PHY 4D1C settings | confirmed, 2 corrections | active port: ANA00 = 0x00001a4e (A) / 0x0000124e (B), ANA18 = 0x88518851, ANA1C = 0x00008851, ANA24 = 0x40000000, ANA80 = 2, ANAA8 = 7. Different, now fixed: ANA40 = 0 on CSI1/CSI2 (driver wrote 0x90; 0x90 is the reset value on CSI0A only); bit 0 of each lane field in ANA18/ANA1C is set = offset calibration, completion flags in ANA48 (0x38 = three lanes done), which the driver did not do |
| PHY 2D1C settings | confirmed for the PHY of CSI0B | rear session, CSI0B left configured: ANA00 = 0x00800102 (clock mode on L1, no CKSEL), ANA18/1C/20 = 0x88508851/0x88518850/0x88518850, ANA24 = 0x40000000, ANA48 = 0x2029; CSI0A untouched (0x00800002) |
| PHY termination codes | new | ANA08/ANA0C hold per-pin codes 0x0c/0x0d (reset 0x10), written by the HAL from efuse (`SeninfDrvImp::Efuse`). This unit: CSI0 A 0x0d0d0c0c/0x0d0d, B 0x0d0d0d0d/0x0d0d; CSI1 A 0x0d0d0c0c/0x0d0d, B 0x0d0d0d0d/0; CSI2 A 0x0d0d0c0c/0x0d0d, B 0x0d0d0d0d/0x1414. Applied through the optional `mediatek,hsrt-codes` property |
| PHY clock gates | partly | CSR_CSI_EN (ANA80 bit 1) is set on all six halves in both sessions: stock enables every gate, the overlay only those of the port in use. The 26 MHz apmixed gates and the camsys gates were not dumped: still open |
| IOMMU port of the CAMSV | open | not visible in these blocks |
| CAMSV count | confirmed | 0x1a054000 and 0x1a055000 read all zero: four instances |

Not touched by the driver and left as they are: the CSI-2 interrupt enables (0xa10 = 0xfdffffff, 0xb10 = 0x1e,
written by the HAL; the driver has no seninf interrupt handler).


## 10. Hardware run 1, 2026-12-11: I2C only

How it was run: RAM boot (`KERNEL=out/srv/Image.gz DTB=out/…-connsys-lpreset-camera.dtb ./boot_emmc.sh`),
sensor modules loaded by hand from `/root/cam/` (`v4l2-cci`, `ov13b10_merlin`, `ov2680`), nothing in
`/lib/modules`, `boot` untouched. Logs: `mainline_boot/logs/14_camera_i2c_probe.dmesg.txt` (bus dead),
`15_camera_i2c_ch1.dmesg.txt` (bus on channel 1).

| Check | Result |
|---|---|
| i2c4 with the mainline `reg` (base 0x11011000) | FAIL: every transfer times out after 2 s, IRQ count stays 0 |
| i2c4 with base 0x11011100 (channel 1) | PASS: front EEPROM (0x51) returns the same 8 bytes on 5 reads: `01 07 14 04 1d 0f 2d 18` |
| `ov13b10_merlin` on 4-0036 (clean bus) | PASS: driver bound, which includes its chip ID check (0x560D42) |
| `ov2680` on 4-0010 (clean bus) | PASS: driver bound, which includes its chip ID check (0x2680) |

So supplies (vcamio, vcamd, vcama2, GPIO178 rail), both reset GPIOs, both MCLK pins and the CAMTG clocks
are right for these two sensors. Nothing of CSI, seninf or CAMSV has run yet.

What was learned about the I2C controller:
- i2c2, i2c3 and i2c4 are multi-channel (stock DT `ch_offset_default = <0x100>`, `ch_offset_ccu = <0x200>`).
  Offset 0 is a shadow register set; the vendor driver does init and soft reset there and transfers on
  channel 1. The overlay now moves the base of i2c4 to channel 1, and the mainline driver works unchanged.
  The main and ultrawide sensors sit on i2c2, which will need the same.
- The mainline driver reports no NACK on this SoC, on any bus: `i2cdetect` shows every address as present
  on buses 0 and 7 as well. A read from an absent chip returns made-up bytes in 10 ms. A fast answer
  therefore proves nothing; only known content does (chip ID, EEPROM).
- On i2c4 the transfer after one to an absent address times out once (2 s, −110), then the driver
  re-initialises and the bus works again. My first channel-1 probe failed for that reason: I had poked the
  unpowered sensor addresses with `i2cget` just before loading the drivers.
- Not done: the vendor's channel handling (ACK bits read at completion, FIFO clear with the MCH bit,
  RESUME_ARBIT on the shadow START, MCU_INTR). Plan if it is needed: a copy of `i2c-mt65xx.c` as an
  out-of-tree module with its own compatible, bound to the camera buses only.
- Do not read the I2C register blocks with `devmem`: the bus clock is gated when idle, and that read hung
  the phone (it came back by itself through the watchdog and the normal boot).

## 11. Hardware run 2, 2026-12-11: first frames from the front camera

Same way of running (RAM boot with the camera device tree, modules by hand: `scripts/phone/cam_load.sh`,
then `scripts/phone/cam_test.sh front|depth <pattern> <frames>`). Log: `mainline_boot/logs/17_camera_first_stream.dmesg.txt`.

| Check | Result |
|---|---|
| PHY, seninf, 4 CAMSV probe; media graph | PASS after one fix: 10 links, both sensors and four video nodes |
| Front OV13B10, 4208x3120, sensor colour bars (`test_pattern=1`) | PASS: 2 frames, 8 bars white/yellow/cyan/green/magenta/red/blue/black, values 0 and 1023, all rows equal (`captures/2026-12-11_front_ov13b10_test_pattern.png`) |
| Front OV13B10, real scene | PASS: 4 frames, a recognisable picture of the room (`captures/2026-12-11_front_ov13b10_first_photo.png`), black level 64 |
| Depth OV2680 ("OV2180"), 1600x1200, sensor colour bars | PASS: 2 identical frames, 8 bars, values 0 and 1023 (`captures/2026-12-11_depth_ov2680_test_pattern.png`) |
| Depth OV2680, real scene | not shown: 4 frames arrive, mean value 10 of 1023 with the rear of the phone on the table. A lit scene is still to be captured |
| Kernel log during all captures | clean: no warning, no IOMMU fault |

What this settles (see the tables in sections 6 and 9):
- 4D1C PHY, lane order 0xc9, seninf MUX3 in 4-pixel mode, CAM mux identity, CAMSV@1a051000 in 4-pixel mode
  without a frame header: all work as written.
- PAK value for 10 bit in 4-pixel mode is right. Output layout: 4 pixels in 5 bytes, little-endian bit
  stream, bytesperline 5264 for 4208 pixels. Decoder: `tools/mtk_raw10_preview.py`.
- ov13b10 at 24 MHz with the computed PLL values gives correct frames; Bayer order GRBG as the driver says.
- 2D1C works too: CSI0A with one data lane, clock on L1, identity lane mux, seninf input 0 -> MUX2 ->
  CAMSV@1a050000 (the "by analogy" wiring of MUX2 is right). 1600 pixels at 10 bit = 2000 bytes per line.
- IOMMU ports, camsys gates and 26 MHz gates as listed in the overlay are sufficient (which of them are
  necessary is still not known).

Fixes made for this run:
- `mtk_seninf.c`: set `sd->fwnode`. On 7.4 `v4l2_create_fwnode_links_to_pad()` walks `src_sd->fwnode`;
  the seninf subdev is registered directly, so the field was empty and no seninf -> CAMSV link appeared.
- `mtk_seninf.c`: default routes per SoC. This kernel has the subdev streams API compiled off, so
  `media-ctl -R` returns "Operation not supported"; the MT6768 table sends the front input (pad 2) to
  pad 5 = CAMSV@1a051000 (`/dev/video3` in this boot) and the depth input (pad 0) to pad 4.
- `mtk_camsv_video.c`: the video node now offers the four 10-bit Bayer fourccs (it listed 8 bit only, so
  a 10-bit sensor could not be captured at all). The data is in the packed layout above, not what the
  fourcc promises.

Still open after this run:
- Unloading `mtk-seninf` while `mtk-camsv` stays loaded and loading it again gives "kobject: tried to init
  an initialized object" (the CAMSV re-registers its video device). Unload order is not handled; reboot
  between driver changes.
- Not tried: other sensor modes, more than 4 frames, frame rate, both cameras at once, CAMSV@1a052000/1a053000.
- Exposure for a dim room needed `vertical_blanking=12000`, `exposure=15000`, gains at maximum: no
  auto-exposure exists (that is libcamera's job).

## 12. Hardware run 3, 2026-12-11: two bugs found by repeating, then a soak

Logs: `mainline_boot/logs/18_camera_front_after_depth.dmesg.txt` (bug 1), `19_…`, `20_camera_soak.dmesg.txt`.
Register and clock snapshots of the working and the broken state: `dumps_mainline/good`, `dumps_mainline/bad`
(tool: `tools/camreg_mem`, run only while a camera streams).

Bug 1: the front camera stopped delivering frames after the first use of the depth camera, for good
(capture timed out, no CAMSV interrupt, nothing in the kernel log; depth kept working).
- Sensor was fine: chip ID readable, streaming bit set, all 129 configuration registers as written.
- PHY of CSI2 and the SENINF5 registers equal to the stock dump, but the CSI-2 receiver saw no packet.
- Difference found in the clock snapshot: after its stream the PHY driver switches off the CSR_CSI_EN gates
  of port 0 (ANA80 bit 1 of CSI0A/CSI0B), which the bootloader leaves on.
- Proof: with the phone in the broken state, `devmem 0x11c10080 w 0x2` (CSI0A gate on) and the next front
  capture worked.
- Fix: the overlay gives ports 1 and 2 the CSI0A gate as an extra clock. Verified for port 2 (front);
  assumed for port 1. This answers "stock enables every gate" in section 9.

Bug 2: `media-ctl -V` on the depth sensor returned -EINVAL right after a front capture (the format was
applied anyway). Cause: the seninf created its links to the sensors with `DL_FLAG_PM_RUNTIME`, so both
sensors were powered whenever the seninf was active, and the ov2680 driver writes controls to the chip
when it is powered. Fix: link without that flag; each sensor is powered only for its own stream.

Checks after both fixes (fresh RAM boot, script `scripts/phone/cam_test.sh`):

| Check | Result |
|---|---|
| front, depth alternating, 3 rounds, 2 frames each, format change included | PASS, 6 of 6 |
| front 300 frames | PASS, 29.86 fps, 300 interrupts |
| depth 300 frames | PASS, 30.71 fps |
| both cameras at once, 300 frames each | PASS, 29.99 and 30.13 fps |
| both cameras at once, 900 frames each (30 s) | PASS, 29.80 and 29.94 fps |
| temperature over the whole run | board sensor 38 -> 39 C, CPU 35..38 C |
| 10-bit unpacking, front `test_pattern=2` (bars fading down) | PASS: 780 distinct values in one column, 779 steps of exactly -1, none up; pattern 4 the same upwards. Every bit position is right |
| power-down 15 s after the last capture | PASS: `cam` domain off, use count 0 on vcamio/vcamd/vcama2/cam_avdd, no camera clock enabled, all devices runtime-suspended, both reset lines asserted |
| kernel log of the whole boot | nothing printed after second 40; before that only the three known WiFi `vunmap` warnings and the ten display IOMMU faults at 0.65 s that every boot has |

Lesson for further work: a camera test is not done after one capture. Run each camera at least twice,
with the other one in between.

## 13. Installed on the phone, 2026-12-11

- `boot` now holds `mainline_boot/out/srv/boot-camera.img` (md5 b98b185a00dd4a1b6d407d0c4feec033): the srv1
  kernel unchanged, device tree = `…-connsys-lpreset.dtb` + this overlay (`scripts/build_dtbo.sh` writes
  it, `mainline_boot/bootimg_build.sh srv camera` packs it). Written from Debian with `dd`, read back with
  the same md5, started through the one-shot trial (back in 54 s, WiFi, USB and Bluetooth up), then profile
  `auto` again. Way back: write `out/srv/boot.img` (md5 b6990ad9…) the same way.
- Modules in `/usr/local/lib/camera/7.4.0-rc5-next-20261203mt6768-srv1+/`, loaded by
  `/usr/local/sbin/camera-up` from `camera.timer` 75 s after boot (after the boot confirmation at 40 s),
  with a flag file that stops a second attempt after a hang. Files are in
  `mainline_boot/rootfs/overlay/` (`camera-up`, `camera-test`, `camera.service`, `camera.timer`);
  `rootfs_build.sh` copies the modules and enables the timer (edited, not re-run).
- Check after a plain `reboot`: both sensors bound by `camera-up`, `camera-test front 1 30`, `depth 1 30`
  and `front 0 30` each 30 frames in 1.1 s, system state `running`, boot counter 0.
- `patches/0002` regenerated against the unmodified v8 files (hunks of untouched files are identical to
  the previous version).

Next, in this order: an output standard tools can read (8-bit PAK from a 10-bit sensor, or unpacking in
the driver's place) and a correct fourcc; libcamera with the software ISP; then drivers for gc02m1, s5k4h7, s5kgm1 and the channel-1 fix for i2c2.

## 14. Third bug: a consumer slower than the sensor, 2026-12-11 (23:10 Kyiv time)

Found by the test the soak had skipped: front camera writing its frames to a file while the depth camera
starts and stops. Twice the front capture stopped after 24 frames and the kernel printed
`mtk-camsv-isp 1a051000.camsv: irq error 0x30000` (IMGO_ERR | IMGO_OVERR) about 300000 times per second
(53 million interrupts in 60 s) until `timeout` killed `v4l2-ctl`. The depth camera had nothing to do with
it: with `none` as output both overlap cases pass (depth starting during a front run, depth stopping
during a front run). The file held 25 frames minus less than 4096 bytes, so `v4l2-ctl` had written what
it had and was waiting for frame 26. My reading (inference, not shown directly): the reader fell behind
once while writing 16 MB frames to tmpfs, the buffer list ran empty, the old interrupt handler left the
hardware without an enqueued buffer, and it never recovered from that.

Fix in `mtk_camsv_hw.c` (`mtk_camsv50_irq`):
- the hardware is never left without a buffer: when the head of the list is the only buffer, it is
  enqueued again and the next frame overwrites it; it is handed to user space once a second buffer is
  there. User space sees gaps in the sequence numbers;
- error interrupts are counted; 64 in a row without a completed frame switch the error interrupts off
  until the next stream start (one kernel line), so a fault can no longer flood the CPU.

- `vbq->min_reqbufs_allocation = 2` in `mtk_camsv_video.c`: because one buffer always stays with the
  hardware, a client with a single buffer got no frame at all (rc 124, 0 frames in 15 s, measured). A
  request for 1 buffer is now raised to 2.

Checks on the module with the interrupt change (md5 e946dcfb9993…), log
`mainline_boot/logs/21_camera_slow_consumer.dmesg.txt`:

| Test | Result |
|---|---|
| front 40 frames to tmpfs, depth 10 frames started and stopped meanwhile | 40 frames, all 40 with the same md5 (static colour bars), 29.8 fps, no kernel line |
| front 20 frames to eMMC | 20 identical frames, no kernel line |
| `v4l2-ctl --stream-sleep=count=5,sleep=1000`, 40 frames, 3 buffers | rc 0, 258 interrupts, sequence 0…6, 34…38, 66…70, … (frames dropped while the consumer slept), no kernel line |
| front 300, depth 300, both at once 300 + 300 (`none`) | all rc 0 at about 30 fps |
| power afterwards | `cam` domain off, no camera regulator in use, all five devices runtime-suspended |

Not done: the deliberate slow-consumer test was not repeated on the old module (it is overwritten), so
"single buffer starvation" as the cause of the storm rests on the two failures before and the passes after.
The error mask path (64 errors in a row) has not fired in any test.

The hang guard of `camera-up` was tested too: with `/var/lib/camera/loading` present the phone booted,
printed "the previous load did not finish: not loading", loaded no camera module, reached `running` with
boot counter 0; after removing the file `systemctl restart camera.service` bound both sensors.

Final module (md5 9e5b2662c852…, with the buffer minimum) after a plain reboot, drivers loaded by
`camera.timer`, log `mainline_boot/logs/22_camera_timer_load.dmesg.txt`:

| Test | Result |
|---|---|
| front, depth, front, depth, 30 frames each | 4 of 4 rc 0, 30 interrupts each |
| front with 2 buffers, with 1 buffer requested; depth with 1 requested | each 30 frames, rc 0 |
| slow reader (sleeps 1 s every 5 frames), 20 frames | rc 0, sequence 0…6, 34…38, 66…70, 98…100 |
| kernel lines during these tests | 0 |
| after the tests | no flag file, boot counter 0, profile `auto`, state `running`, WiFi up |

## 15. Output that standard tools read, 2026-12-11 (23:30 Kyiv time)

- **8-bit Bayer works without a driver change.** With the sensor and the pads at 10 bit and the video node
  set to `GRBG` (front) or `BA81` (depth), the CAMSV writes one byte per pixel. Compared with the 10-bit
  packed frame of the same static pattern (front, pattern 2): all 13 128 960 pixels equal
  `min((p10 + 2) >> 2, 255)`. So these fourccs are true; only the comment in `mtk_camsv_video.c` changed
  (the installed module, md5 9e5b2662c852…, is the build before that comment).
- `BITS=8 camera-test …` selects it. `ffmpeg -f v4l2 -input_format bayer_grbg8 -video_size 4208x3120
  -i /dev/video3` read the front node directly: the colour bars came out white, yellow, cyan, green,
  magenta, red, blue, black, which also confirms the GRBG order. Depth node to H.264 (`bayer_bggr8`,
  scaled to 800x600, libx264 ultrafast): 32 frames in 3 s, so the encoder on this CPU is slower than the
  sensor and the driver dropped frames, as intended. ffmpeg warns that `VIDIOC_G_PARM` is missing (frame
  rate unknown); not implemented.
- The pipeline (pad formats) must be set once before ffmpeg opens the node; `camera-test` or
  `camera-photo` does that.
- **`camera-photo front|depth OUT.jpg`** (`mainline_boot/rootfs/overlay/usr/local/bin/camera-photo`,
  python3 + numpy + Pillow): sets the pipeline, takes test frames and changes exposure, gain and vertical
  blanking until the green mean is near 50 of 255 (longest frame 0.5 s by default), then makes a
  half-resolution picture (2x2 Bayer cell = one pixel), grey-world white balance, sRGB curve. Front camera
  in the evening-lit room: 3 tries in 2.9 s, exposure 12379 lines at gain 15.5x, picture
  `captures/2026-12-11_front_camera-photo_auto.jpg` (ceiling, window frame, lamp arm; neutral colours).
  Depth camera, lying on the table: green mean 0.3 of 255 even at 0.5 s and gain 15.5x, so still no lit
  frame from it and no proof that its exposure control does anything.
- Installed on the phone from Debian: `python3-numpy`, `python3-pil`, `ffmpeg` (also added to
  `rootfs_build.sh`, not re-run).

Still open for the cameras: the 10-bit packed format has no proper fourcc; no `VIDIOC_G_PARM`; libcamera
not tried; black level of the depth sensor assumed; first run of my frame-time arithmetic in
`camera-photo` was wrong (never lengthened the frame), fixed and rerun; three rear sensors without driver.

Last pass of the evening (23:45 Kyiv time), after a plain reboot that followed the package installs:
state `running`, no failed unit, boot counter 0, no flag file, both sensors bound by the timer, WiFi, USB,
Bluetooth and Docker up. Both cameras at once in 8-bit mode, pattern 0, 900 frames each: front rc 0,
29.80 fps, 900 interrupts; depth rc 0, 29.93 fps, 900 interrupts; no kernel line
(`mainline_boot/logs/23_camera_8bit_soak.dmesg.txt`); `cam` domain off and no camera regulator in use
afterwards. Depth camera 8-bit against 10-bit, colour bars: 0 of 1 920 000 pixels differ (the pattern has
only two values, so this is a weak check). `camera-photo front --exposure 3000 --gain 512 --rotate 90`:
1560x2104 picture written; it leaves exposure 3000 and gain 512 set on the sensor.

## 16. All five cameras installed (2026-12-12)

Work of the agents in `../hw_port/` (`cam_s5kgm1`, `cam_uw_macro`, `cam_integ`, `i2c`), test record
in `../hw_port/TEST_LOG.md`.

- Sensors: main S5KGM1 (i2c2 0x10, seninf input 1, CAMSV@1a052000), macro GC02M1 (i2c4 0x37,
  input 3, CAMSV@1a053000), ultrawide S5K4H7 (i2c2 0x2d) shares input 2 with the front OV13B10
  through a `video-mux` on GPIO4; the mux node owns the clock pin GPIO108.
- `mtk_seninf.c` here now has the parameter `di_filter` (from `hw_port/cam_integ`): bit n programs
  the virtual channel / data type selector of input n as stock does; with bit 1 set the main sensor
  streams with its phase detection stream on. Default 0 = as before. `patches/0002` regenerated.
- i2c2, i2c3, i2c4 run on our `i2c-mt6768.ko` (reports NACK; a failed transfer no longer kills the
  bus). `camera-up` loads it first.
- Installed in `boot` as `out/srv/boot-hw-perm.img`, modules from `out/modules-srv/` here plus
  `s5kgm1.ko`, `gc02m1.ko`, `s5k4h7.ko`, `i2c-mt6768.ko` in `/usr/local/lib/camera/<release>/`.
- Not yet: real scenes on the rear cameras, focus sweep, torch as flash.
