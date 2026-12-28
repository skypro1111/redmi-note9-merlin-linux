# Rear ultrawide (S5K4H7) and macro (GC02M1) sensor drivers

Agent `cam_uw_macro`, offline (no access to the phone). Everything below was
done on the Mac against the kernel source and build in the Docker volumes.

**Nothing here has run on hardware.** The two modules compile and link, the
register tables are byte-for-byte the vendor's, the overlays apply to the
booted device tree. Whether a sensor answers, streams, or gives the stated
Bayer order is not known until the tests of section 7 are run.

Abbreviations for sources:

- `V/` = `/k/kernel/drivers/misc/mediatek/imgsensor/src/mt6768/camera_project/k69v1_64/`
  (vendor kernel tree, volume `merlin_kernel_src`). The files used are copied
  to `vendor_ref/` here; all line numbers are from those copies.
- `K/` = `/k/kernel/drivers/misc/mediatek/imgsensor/` (same volume).
- `SDT` = `camera_port/dts/stock_running.decompiled.dts` (device tree of the
  running stock system).
- `BDT` = `vendor_ref/booted-camera.dts`, a decompile of
  `mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-camera.dtb`.

## 1. What is delivered

| File | What |
|---|---|
| `drivers/s5k4h7.c`, `drivers/gc02m1.c`, `drivers/Kbuild` | the two drivers |
| `out/s5k4h7.ko`, `out/gc02m1.ko`, `out/build.log` | built modules, vermagic `7.4.0-rc5-next-20261203mt6768-srv1+` |
| `dts/merlin-cam-uw-macro.dtso` | sensor nodes, i2c2, pins, vcama1 voltage. Sensors not linked to the seninf (chip ID test) |
| `dts/merlin-cam-macro-link.dtso` | macro <-> seninf port 3 |
| `dts/merlin-cam-uw-swap.dtso` | ultrawide instead of the front camera on seninf port 2 |
| `out/dtb/*.dtbo`, `out/dtb/merlin-camera-{uwmacro-id,macro,uw,uw-macro}.dtb` (+ `.dts`), `out/dtb/build.log` | overlays compiled and applied to a copy of the booted camera DTB |
| `scripts/build_modules.sh`, `scripts/build_dtbo.sh` | how the above were built (run on the Mac) |
| `scripts/phone/cam_uw_macro_test.sh` | tests for the phone |
| `tools/vendor_tables.py` | `print`: vendor tables as C; `check`: compares the tables in the drivers with the vendor files |
| `vendor_ref/` | copies of the vendor files cited here |

Build directory in the volume: `/src/agents/cam_uw_macro/build`. Nothing else
in the volumes and nothing outside `hw_port/cam_uw_macro/` was written.

## 2. Is there a mainline driver already

No. `/src/linux/drivers/media/i2c` (next-20261203) has no file for GC02M1 or
S5K4H7 (GalaxyCore: gc0308, gc0310, gc05a2, gc08a3, gc2145; Samsung: s5k3m5,
s5k5baf, s5k6a3, s5kjn1, s5kjn5). gsearch found one out-of-tree GC02M1 driver
(a pull request in armbian/linux-rockchip, "media: i2c: add GalaxyCore GC02M0
and GC02M1 support"); it was not read and not used. Nothing for S5K4H7.

Both vendor drivers are in the kernel volume, so no outside source was needed.
The drivers are new files with the structure of mainline `s5kjn1.c` and the
register values of the vendor drivers of this phone.

The phone has two module makers per camera ("plain" = ofilm, and "sunny").
The vendor tree has a driver for each; they differ only in the EEPROM vendor
byte they demand and in a software ID offset. Checked with diff:

- S5K4H7: all register writes of `s5k4h7yx_mipi_raw` and
  `s5k4h7yx_sunny_mipi_raw` are identical.
- GC02M1: the init tables of `gc02m1_macro_mipi_raw` and
  `gc02m1_macro_sunny_mipi_raw` are identical (200 writes each).

So one driver per chip covers both makers. The chip ID is the same too (the
sunny drivers add 1 or 3 to what the chip returns before comparing).

## 3. S5K4H7 (ultrawide, 8 MP)

Vendor driver: `V/s5k4h7yx_mipi_raw/s5k4h7yxmipi_Sensor.c` ("S" below).

### Identity and bus

| Item | Value | Source |
|---|---|---|
| Chip ID | registers 0x0000 (high), 0x0001 (low) = **0x487b** | S 303-309 `return_sensor_id()`; `S5K4H7YX_SENSOR_ID 0x487B` in `K/inc/kd_imgsensor.h` line 236 |
| I2C address | 0x2d (7 bit) | S 187 `i2c_addr_table = {0x5A, 0x20, 0xff}` (8-bit write addresses; the first is tried first) |
| I2C bus | i2c2, 400 kHz | `V/camera_hw/imgsensor_cfg_table.c` 66-68: `IMGSENSOR_SENSOR_IDX_MAIN2`, `IMGSENSOR_I2C_DEV_2` = "mediatek,camera_main_two" (`imgsensor_cfg_table.h` 104); SDT 3590 `camera_main_two@5a` inside `i2c2@11009000` (3539); stock sysfs list `device_backups/redmi/mainline_prep_20261211/info/stock-i2c.txt`: `2-005a camera_main_two`. S 188 `i2c_speed = 400` |
| MCLK | 24 MHz | S 185 `mclk = 24`; register 0x0136 = 0x18 in the init table |
| Lanes | 4 data lanes | S 186 `mipi_lane_num = SENSOR_MIPI_4_LANE` |

The vendor driver also reads a module maker byte from the EEPROM next to the
sensor (i2c2, address 0x51, register 0x0001: 0x07 ofilm, 0x01 sunny; S
1084-1146). The mainline driver does not: it is not needed to run the chip.

### Power

Vendor sequence, `V/camera_hw/imgsensor_cfg_table.c` 369-381
(`SENSOR_DRVNAME_S5K4H7YX_MIPI_RAW`; the sunny entry 382-394 is the same),
delay in ms after each step:

    MCLK on (2), RST low (1), AVDD 2.8 V (1), DVDD 1.2 V (1), DOVDD 1.8 V (1), RST high (0)

Power off is the same list backwards with the same delays
(`K/src/common/v1_1/imgsensor_hw.c` 121-195). The driver does exactly this.
**Derived by me:** 5 ms wait after reset is released before the first I2C
transfer (the vendor has none in the table; its first transfer comes later
because of its own call overhead).

| Signal | Board | Source |
|---|---|---|
| AVDD | MT6358 vcama1, 2.8 V | SDT 4960 `cam2_vcama-supply = <0x93>`, 0x93 = vcama1 (SDT 2187-2191) |
| DVDD | MT6358 vcamd, 1.2 V | SDT 4964 `cam2_vcamd-supply = <0x87>` = vcamd (2075-2079) |
| DOVDD | MT6358 vcamio, 1.8 V | SDT 4968 `cam2_vcamio-supply = <0x86>` = vcamio (2065-2069) |
| Reset | GPIO7, low = reset | SDT pinctrl states `cam2_rst0`/`cam2_rst1` = pinctrl-5/-6 = 0x107/0x108: `pinmux = <0x700>` output-low / output-high (SDT 1624-1638) |
| MCLK pin | GPIO108, function 1 (CMMCLK2) | SDT `cam2_mclk_2mA..8mA` = 0x122..0x125: `pinmux = <0x6c01>` (SDT 1453-1486). **The same pin is the front camera's clock** (`cam1_mclk_*`, SDT 1408-1450) |
| MCLK clock | `CLK_TOP_CAMTG2_SEL` | the pin function CMMCLK2; `K/src/mt6768/imgsensor_clk.c` 21-31 |
| MIPI switch | GPIO3 = enable (low = on), GPIO4 = select (high = ultrawide, low = front) | `V/camera_hw/imgsensor_cfg_table.c` 136-155 (platform sequence for MAIN2: EN level 0, SEL high); SDT 1731-1764 |

DT property names of the driver: `vdda-supply`, `vddd-supply`, `vddio-supply`,
`reset-gpios` (active low), `clocks`.

### Mode and registers

One mode: 3264x2448, 10 bit, 30 fps.

| Setting | Value | Mark |
|---|---|---|
| `s5k4h7_init_regs[]`, 27 writes | S 676-704 `sensor_init()` | **copied from vendor table** `sensor_init()` |
| `s5k4h7_3264x2448_regs[]`, 45 writes | S 788-860 `capture_setting()`, 30 fps branch. `normal_video_setting()` (S 883-933) has the same values | **copied from vendor table** `capture_setting()`, minus the five writes below |
| left out of the mode table: 0x0100 (stream), 0x0340/0x0341 (frame length), 0x0202/0x0203 (exposure) | they are written by the stream code and the controls, with the vendor's values as defaults | **derived by me** (same values, moved) |
| Stream on / off | 0x0100 = 0x01 / 0x00 | S 788 and 860 (first and last write of `capture_setting()`); **copied** |
| Wait for stream off before programming | poll 0x0005 until 0xff, at most 100 x 1 ms | S 790-799, the loop after the first write of `capture_setting()`; **copied** (logic) |
| Frame length (VTS) | 0x0340/0x0341, default and minimum 2530 (0x09e2) | S 291-301 `set_dummy()`, value S 81 `.cap.framelength = 2530` and the 30 fps branch of `capture_setting()` |
| Line length (HTS) | 3688, fixed by the mode table (0x0342/0x0343 = 0x0e68) | S 80 `.cap.linelength = 3688` |
| Exposure | 0x0202/0x0203, in lines, 4 .. VTS-4 | S 346-496 `write_shutter()` (the writes: 418-419); S 163 `min_shutter = 4`, 162 `margin = 4` |
| VTS maximum | 0xfffa | S 164 `max_frame_length = 0xffff - 5` |
| Analogue gain | 0x0204/0x0205, 32 = 1x, 32..512 (16x) | S 551-581 `set_gain()` (the writes: 577-578): register = vendor gain / 2 with BASEGAIN 64, max 16x |
| Test pattern | 0x0601: 0 = off, 2 = colour bars | S 1796-1829: 0x0601 = 0x02 on, 0x00 off; **copied**. The other writes the vendor function makes there (they overwrite exposure and gain) are not taken. Menu entries 1, 3, 4 (solid colour, fade to grey, PN9) are the standard meanings of this register on Samsung sensors, **derived by me**, not in the vendor source |
| Pixel rate | 280 MHz | S 79 `.cap.pclk = 280000000` |
| Link frequency | 350 MHz | **derived by me** from the mode table: 24 MHz / 6 (0x030d) x 175 (0x030e/0x030f) = 700 Mbit/s per lane; register 0x0820/0x0821 = 0x02bc = 700 says the same. Check: 700 Mbit/s x 4 lanes / 10 bit = 280 MHz = pclk |
| Bayer order | GRBG (`MEDIA_BUS_FMT_SGRBG10_1X10`) | S 184 `SENSOR_OUTPUT_FORMAT_RAW_Gr`. See the caveat in section 9 |
| Crop rectangle (8,8) in a 3280x2464 array | | **assumed** (usual for this sensor size); only reported through get_selection, nothing depends on it |
| Exposure, gain, VTS as two single byte writes, high byte first | | **copied**: the vendor driver only ever sends one data byte per transfer (`write_cmos_sensor_8()`, S 260-266), so the driver does not use multi-byte writes either |

Not taken: the vendor's binned 1632x1224 preview mode (S 714-777). Full
resolution is enough for the task, and one mode is easier to prove.

`tools/vendor_tables.py check` (run on 2026-12-12): all three tables in the
drivers IDENTICAL to the vendor files, in order (27 + 45 + 200 writes).

## 4. GC02M1 (macro, 2 MP)

Vendor driver: `V/gc02m1_macro_mipi_raw/gc02m1_macro_mipiraw_Sensor.c` ("G"),
header `gc02m1_macro_mipiraw_Sensor.h` ("Gh").

### Identity and bus

| Item | Value | Source |
|---|---|---|
| Chip ID | registers 0xf0 (high), 0xf1 (low) = **0x02e0** | G 254-262 `return_sensor_id()`; G 790 compares `return_sensor_id() + 2` with `GC02M1_MACRO_SENSOR_ID 0x02E2` (`kd_imgsensor.h` 345), so the chip returns 0x02e0 (= `GC02M1_SENSOR_ID`, line 343) |
| I2C address | 0x37 (7 bit) | G 158 `i2c_addr_table = {0x6e, 0x20, 0xff}` |
| I2C bus | i2c4, 400 kHz (already running: front and depth sensors are on it) | `V/camera_hw/imgsensor_cfg_table.c` 96-98: `IMGSENSOR_SENSOR_IDX_MAIN3`, `IMGSENSOR_I2C_DEV_1` = "mediatek,camera_sub" (`imgsensor_cfg_table.h` 103); SDT 3681 `camera_sub@6c` inside `i2c4@11011000` (3650); stock sysfs `4-006c camera_sub` |
| MCLK | 24 MHz | G 156 `mclk = 24` |
| Lanes | 1 data lane | G 157 `mipi_lane_num = SENSOR_MIPI_1_LANE` |

Registers are 8 bit with a page register 0xfe. The vendor writes one register
per transfer; the driver does the same (no multi-byte writes).

### Power

Vendor sequence, `V/camera_hw/imgsensor_cfg_table.c` 187-199
(`SENSOR_DRVNAME_GC02M1_MACRO_MIPI_RAW`; the sunny entry 200-212 is the same):

    RST low (0), DOVDD 1.8 V (1), AVDD 2.8 V (0), AFVDD 2.8 V (0), RST high (1), MCLK on (1)

The driver does this, without the AFVDD step. **Derived by me:** 4 more ms
after the clock starts before the first I2C transfer.

| Signal | Board | Source |
|---|---|---|
| DOVDD | MT6358 vcamio, 1.8 V | SDT 4970 `cam4_vcamio-supply = <0x86>` |
| AVDD | MT6358 vcama2, 2.8 V | SDT 4962 `cam4_vcama-supply = <0x99>`, 0x99 = vcama2 (SDT 2248-2252) |
| DVDD | not in the vendor power sequence for this sensor (187-199), although `cam4_vcamd-supply` exists (SDT 4965) | **assumed**: the chip makes its core voltage itself. Not checked against a datasheet |
| Reset | GPIO112, low = reset | SDT `cam4_rst0`/`cam4_rst1` = 0x10b/0x10c: `pinmux = <0x7000>` (SDT 1641-1656) |
| MCLK pin | GPIO111, function 1 (CMMCLK3) | SDT `cam4_mclk_2mA..8mA` = 0x12c..0x12f: `pinmux = <0x6f01>` (SDT 1543-1576) |
| MCLK clock | `CLK_TOP_CAMTG3_SEL` | pin function CMMCLK3 |

**AFVDD: open.** The vendor power table has an AFVDD 2.8 V step for this
camera, `camera_port/NOTES.md` (sensor table, row "4 gc02m1") lists AFVDD =
vldo28, and the device tree has `cam4_vcamaf-supply` = vldo28 (SDT 4959; the
same line is in the vendor tree, `/k/kernel/arch/arm64/boot/dts/mediatek/cust_mt6768_camera.dtsi`
373). What the vendor *source* does with that step is nothing:
`V/camera_hw/regulator/regulator.c` 250-254 rejects every pin above DOVDD, and
its regulator list has only vcama, vcamd, vcamio (lines 38-42), so
`cam4_vcamaf` is never requested. That is true of this source; I cannot show
that the kernel binary Xiaomi shipped was built from exactly it.

There is also a lens actuator slot for this camera: `camera_main_three_af@18`
on i2c4 (SDT 3702; stock sysfs `4-0018`), with `vcamaf_main3-supply` = vldo28
(SDT 4908) and actuator drivers enabled in `merlin_defconfig`
(`CONFIG_MTK_LENS_CN3927AF_SUPPORT`, `CONFIG_MTK_LENS_DW9714VAF_SUPPORT`).
These slots are MediaTek boilerplate and exist whether or not a part is
fitted, so **whether the macro module has a focus actuator is not known.**

Consequences: the sensor chip itself has no AFVDD pin, so the chip ID and the
stream should not depend on vldo28, and the driver has no such supply. If the
module does have an actuator, it is unpowered and undriven under mainline and
the picture may be out of focus. If the chip ID test fails for the macro only,
the cheap experiment is `regulator-always-on` on `&mt6358_vldo28_reg` in a
test device tree (no driver change).

DT property names of the driver: `dovdd-supply`, `avdd-supply`, `reset-gpios`
(active low), `clocks`.

### Mode and registers

One mode: 1600x1200, 10 bit, 30 fps.

| Setting | Value | Mark |
|---|---|---|
| `gc02m1_init_regs[]`, 200 writes | G 445-658 `addr_data_pair_init_gc02m1_macro[]`; register 0x17 = `GC02M1_MACRO_MIRROR` = 0x80 (Gh 19-33: no mirror, no flip) | **copied from vendor table** `addr_data_pair_init_gc02m1_macro[]`. It is the full-resolution setting: the vendor's preview/capture/video tables only switch the stream on |
| Stream on | page 0, 0x3e = 0x90 | **copied from vendor table** `addr_data_pair_preview_gc02m1_macro[]`, G 661-664 |
| Stream off | page 0, 0x3e = 0x00, then 2 ms | value: last entry of the init table (G 657-658). The 2 ms wait: **copied** from the driver of the other module maker, `V/gc02m1_macro_sunny_mipi_raw/gc02m1_macro_sunny_mipiraw_Sensor.c` 1633-1647 `streaming_control()`; the plain driver has no stream-off function |
| Frame length (VTS) | page 0, 0x41 = bits 13..8, 0x42 = low byte; default and minimum 1276 | G 247-252 `set_dummy()`; G 67 `.cap.framelength = 1276` |
| VTS maximum | 0x3fff | G 137 `max_frame_length = 0x3fff` |
| Line length (HTS) | 2192, fixed by the init table | G 66 `.cap.linelength = 2192` |
| Exposure | page 0, 0x03 = bits 13..8, 0x04 = low byte; 4 .. VTS-16 | G 303-348 `set_shutter()` (the writes: 343-345); G 136 `min_shutter = 4`, 135 `margin = 16` |
| Analogue gain | control 64 = 1x .. 768 = 12x. Page 0: 0xb6 = step index, 0xb1/0xb2 = fine gain | G 362-405 `set_gain()` with its table `GC02M1_MACRO_AGC_Param[]`, limits from Gh 35-39; **copied** (table and arithmetic) |
| Test pattern | page 1, 0x8c = 0x11 on / 0x10 off, back to page 0 | G 736-753 `set_test_pattern_mode()`; **copied**. What the pattern looks like is not in the vendor source; the menu calls it "Color Bars", which is a guess |
| Pixel rate | 84 MHz | G 65 `.cap.pclk = 84000000` |
| Link frequency | 336 MHz | **derived by me** from G 75 `.cap.mipi_pixel_rate = 67200000`: x 10 bit / 1 lane = 672 Mbit/s, half of that. Note the sensor's line clock (84 MHz x 2192) and its MIPI rate are different clocks; neither is computed from the other |
| Bayer order | RGGB (`MEDIA_BUS_FMT_SRGGB10_1X10`) | G 155 `SENSOR_OUTPUT_FORMAT_RAW_R`. See the caveat in section 9 |
| Selection rectangles = 1600x1200 | | the full array size is not in the vendor source |

## 5. Wiring: CSI ports and seninf inputs

| | Ultrawide S5K4H7 | Macro GC02M1 |
|---|---|---|
| Sensor index in the vendor HAL | 2 (MAIN2) | 4 (MAIN3) |
| CSI port | CSI2, 4D1C, **through the MIPI switch shared with the front camera** | CSI0B half of CSI0, 2D1C, one data lane used |
| SENINF | SENINF5 | SENINF2 |
| seninf driver input port | 2 (`csi2`) | 3 (`csi0b`) |
| Default route in the seninf driver | pad 2 -> pad 5 -> CAMSV@1a051000 (the front camera's, tested) | pad 3 -> pad 7 -> CAMSV@1a053000 (**never tested**) |
| Seninf endpoint | `clock-lanes = <2>; data-lanes = <1 3 0 4>;` (the existing front endpoint, unchanged) | `clock-lanes = <1>; data-lanes = <0>;` (as depth) |
| Sensor endpoint | `data-lanes = <1 2 3 4>; link-frequencies = 350000000` | `data-lanes = <1>; link-frequencies = 336000000` |

Sources for the port assignment: `camera_port/NOTES.md` (custom config dump and
HAL disassembly), which I did not re-derive; the MIPI switch entries of
`imgsensor_cfg_table.c` (lines 51-82: only SUB and MAIN2 carry the switch
pins) agree with ultrawide and front sharing one port.

## 6. What the orchestrator's code needs (I did not edit any of it)

### 6.1 PHY driver: can CSI0B run as its own port? Yes, as written

Read: `camera_port/drivers/mtk-csi-phy/phy-mtk-mipi-csi-mt6768.c`.

- `#phy-cells = <1>`: 0 = whole port (4D1C), 1 = A half, 2 = B half. The driver
  refuses only "whole port together with a half"; A and B can be powered at
  the same time.
- Clocks are a bulk set with reference counting; csi_rx0 already has the
  gates of both halves (0A and 0B) and both 26 MHz gates.
- The only write a half makes outside its own registers is ANA40 = 0x90 on
  the A half, and it is the same value every time, so the order in which
  depth and macro start does not matter.
- The B-half sequence the driver would run (half setup, HS termination,
  bandgap, offset calibration, equaliser registers ANA18/ANA1C/ANA20) gives
  the values that the stock system leaves in CSI0B after using the macro
  camera (the register residue recorded in `camera_port/NOTES.md`:
  ANA00 = 0x00800102, ANA18/1C/20 = 0x88508851/0x88518850/0x88518850,
  ANA48 = 0x2029).

So no PHY change is needed. This is from reading the code: the B half has
never been powered under mainline.

### 6.2 seninf driver and overlay: macro

Read: `camera_port/drivers/mtk-isp/mtk_seninf.c`.

- The driver already has input 3 = CSI0B -> SENINF2 with phy name "csi0b",
  and the overlay already gives it `<&csi_rx0 MT6768_CSI_RX_2D1C_B>` and an
  empty `port@3`. **Only the endpoint is missing**; `merlin-cam-macro-link.dtso`
  adds it. No code change.
- With that endpoint the driver writes clock select CK_SEL_2 = 1 for CSI0
  (today it stays at the parked value 2, because nothing uses the B half).
  The vendor HAL writes DPHY_MODE = 1, CK_SEL_1 = 1, CK_SEL_2 = 1 for every
  2D1C use of CSI0 (`camera_port/refs/hal-disasm/setSeninfCSI2.S`,
  0x294b8-0x294ec), so the new value is the HAL's. But the depth camera has
  only ever been tested with CK_SEL_2 = 2: **retest depth after adding the
  macro endpoint.**
- Output: default route pad 3 -> pad 7 -> CAMSV@1a053000 (`camsv4`, MUX5). The
  node is in the booted tree (BDT 1492-1508) with no `status` property, so
  enabled, and linked to seninf port@7. This CAMSV instance and this mux have
  never carried a frame.
- The seninf completes its media graph only when every linked sensor has
  probed. A sensor that is linked but fails its chip ID check takes the
  working cameras down with it. Hence the staging in section 7.

### 6.3 seninf driver and overlay: ultrawide

Three things stand between the ultrawide sensor and port 2:

1. **One sensor per seninf port.** The driver parses endpoint 0 of each port
   only (`fwnode_graph_get_endpoint_by_id(..., id, 0, 0)`). Front and
   ultrawide cannot both be linked to port@2.
2. **The MIPI switch.** The camera overlay hogs GPIO3 low (switch on) and
   GPIO4 low (front). The ultrawide needs GPIO4 high.
3. **The clock pin.** GPIO108 (CMMCLK2) serves both sensors. A pin can be
   muxed by one device only (`pin_request()` in `drivers/pinctrl/pinmux.c`:
   "pin ... already requested by ...; cannot claim for ..."), and the front
   node owns it today through `cam_front_pins`.

What I deliver is the static form, `merlin-cam-uw-swap.dtso`: for one boot the
ultrawide takes the front camera's place (front node disabled, port@2 endpoint
re-pointed, GPIO4 high, ultrawide node muxes GPIO108). It needs no code
change. Since an overlay cannot delete a property, it flips the GPIO4 hog by
marking the line active low while `output-low` stays; in the camera overlay
itself this should be written `gpios = <4 GPIO_ACTIVE_HIGH>; output-high;`.
With this tree `camera-up` reports the front sensor as not bound (its check
of `4-0036` must be dropped or made conditional), and `ov13b10_merlin.ko` has
nothing to bind to.

For both cameras in one boot, pick one (both are your code):

- **video-mux** (kernel has `CONFIG_VIDEO_MUX=y`, `CONFIG_MUX_GPIO=y`): a
  `video-mux` node with `mux-controls` on a `gpio-mux` of GPIO4, two sink
  ports (front, ultrawide) and its source on seninf port@2; remove the GPIO4
  hog. The seninf then gets its link frequency from the mux pad, not from a
  sensor: check that `v4l2_get_link_freq()` on the mux returns the active
  sensor's value (video-mux has no LINK_FREQ control; the seninf may need to
  walk one link further). The two sensors use different rates (560 MHz and
  350 MHz).
- or let the seninf driver take two endpoints on port 2 and set GPIO4 itself.

In both cases move the GPIO108 mux out of the sensor nodes to one owner
(for example a `pinctrl-0` entry on the `pio` node itself or on the seninf),
so that either sensor can be probed without the other.

### 6.4 i2c2

Not enabled in the booted tree (`i2c@11009000`, `status = "disabled"`, BDT
3110-3121). `merlin-cam-uw-macro.dtso` enables it the way the camera overlay
enabled i2c4:

- `reg = <0 0x11009100 0 0x100>, <0 0x11000180 0 0x180>`: channel 1 of the
  multi-channel controller, SDT 3539-3560 `ch_offset_default = <0x100>`;
- pins GPIO103 = SCL2, GPIO104 = SDA2 (SDT `scl-gpio-id = <0x67>`,
  `sda-gpio-id = <0x68>`), function names `PINMUX_GPIO103__FUNC_SCL2`,
  `PINMUX_GPIO104__FUNC_SDA2`, with `bias-pull-up; input-enable;`: exactly
  what the camera overlay's `i2c4_pins` has, and i2c4 works with it. Whether
  i2c2 has the same pull arrangement on the board is assumed (the stock tree
  sets pulls through its own `pu_cfg`/`rsel_cfg` words, which I did not
  decode). **This bus is the likeliest place for the ultrawide ID test to
  fail**: nothing on i2c2 has run under mainline;
- 400 kHz.

**Overlap:** other agents work in `hw_port/i2c` and in `hw_port/cam_s5kgm1`
(the main camera, which is on i2c2 as well; I did not read their work). If
either also brings up i2c2, keep one `&i2c2` block and one `i2c2_pins` node
and take only the `camera@2d` child from my overlay. The main
camera's sensor, EEPROM and lens driver are on the same bus.

### 6.5 Regulators

- vcama1 is 1.8-3.0 V in the booted tree (BDT 2696-2702) with no consumer.
  The overlay fixes it at 2.8 V (min = max), which the MT6358 driver supports
  (`vcama_ranges`). vcama2 (2.8 V), vcamd (1.2 V) and vcamio (1.8 V) are
  already fixed by the camera overlay and are the values both sensors need.
- vcamd and vcamio are shared with the front sensor; same voltages.

### 6.6 Kernel config

Nothing new. The modules need only what the two working sensor drivers need:

- `CONFIG_VIDEO_V4L2_SUBDEV_API=y`, `CONFIG_MEDIA_CONTROLLER=y`, `CONFIG_I2C`,
  `CONFIG_REGMAP_I2C` (present, the existing `v4l2-cci.ko` uses it).
- `CONFIG_V4L2_CCI` / `CONFIG_V4L2_CCI_I2C` are **not set**; as for the other
  sensors, the helpers come from camera_port's out-of-tree `v4l2-cci.ko`.
  Both modules list `depends: v4l2-cci` and must be loaded after it. If the
  options are ever enabled in the kernel, remove the `ccflags-y` line from
  `drivers/Kbuild`.
- For the video-mux route of 6.3: `CONFIG_VIDEO_MUX=y`, `CONFIG_MUX_GPIO=y`,
  `CONFIG_MULTIPLEXER=y` are already set.
- `CONFIG_OF_OVERLAY` is not set: the overlays are applied at build time
  (fdtoverlay), as the project already does.

## 7. Test plan for the phone

Script: `scripts/phone/cam_uw_macro_test.sh` (copy it with the two `.ko` files
into one directory on the phone). Device trees: `out/dtb/`. They are the
booted camera DTB plus my overlays; rebuild them with `scripts/build_dtbo.sh`
if the camera DTB has changed since (base md5 in `out/dtb/build.log`).

### Step 1: chip IDs. Tree `merlin-camera-uwmacro-id.dtb`

The sensors are not linked to the seninf, so the front and depth cameras work
as before whatever happens. Load the camera drivers as usual (`camera-up`),
then:

    ./cam_uw_macro_test.sh id

Pass:

    PASS uw: s5k4h7 bound to 2-002d (chip ID 0x487b read and compared)
    PASS macro: gc02m1 bound to 4-0037 (chip ID 0x02e0 read and compared)
    ... s5k4h7 2-002d: chip ID 0x487b
    ... gc02m1 4-0037: chip ID 0x02e0

Fail looks like `FAIL uw: s5k4h7 did not bind` plus one of these kernel lines:

| Kernel line | Meaning |
|---|---|
| `s5k4h7 2-002d: error -ENODEV: chip ID 0x...., expected 0x487b` | transfers go through but the chip does not answer (this controller gives made-up bytes instead of a NACK): power, reset, clock, or the switch of the wrong bus channel |
| `failed to read the chip ID` with -ETIMEDOUT / -EIO | i2c2 itself does not work: register base or pins (6.4) |
| `MCLK is ... Hz, only 24 MHz is supported` | clock parent not applied |
| nothing at all for s5k4h7 | i2c2 controller did not probe: `dmesg | grep 11009` |

The ultrawide needs its clock pin muxed by the front sensor's node in this
tree: `ov13b10_merlin` must be loaded (the script warns if it is not).

After a pass, check that front and depth still stream
(`camera_port/scripts/phone/cam_test.sh front 2 2`, `... depth 2 2`).

### Step 2: macro stream. Tree `merlin-camera-macro.dtb`

    ./cam_uw_macro_test.sh id            # binds both, completes the media graph
    ./cam_uw_macro_test.sh macro 1 3     # test pattern
    ./cam_uw_macro_test.sh macro 0 3     # real scene

Pass, test pattern: `v4l2-ctl rc=0`, about 30 fps, CAMSV interrupts > 0, and

    7200000 bytes in /tmp/macro.raw = 3 frames of 2400000 bytes, remainder 0
      3 frame(s) with md5 ............

(1600x1200, 10 bit packed: 2000 bytes per line, 2400000 per frame; pixel
format `RG10`, Bayer RGGB. Bytes per line by the rule of
`camera_port/drivers/mtk-isp/mtk_camsv_video.c` 271-275: width x 10 / 8
rounded up to a multiple of 8; 2000 and, for the ultrawide, 4080 are already
multiples of 8. The script prints and uses the value the driver reports.) All frames of a test pattern must have the same
checksum. Fail: `rc=124` (timeout, no frames), zero interrupts, or a size
that is not a whole number of frames.

Then the regression that matters: `cam_test.sh depth 2 2` (CK_SEL_2 changed,
6.2), `cam_test.sh front 2 2`, and macro again after each, at least two
rounds. Depth and macro share the CSI0 port: also try them at the same time.

### Step 3: ultrawide stream. Tree `merlin-camera-uw.dtb`

This tree is the ID tree plus the swap only: the macro is not linked, so
nothing of step 2 (macro probe, CSI0B, CAMSV@1a053000) can get in the way.
`merlin-camera-uw-macro.dtb` has both and is for after steps 2 and 3 have
each passed.

The front camera is absent in this tree. `camera-up` will complain about
`4-0036`; load the modules by hand if needed (`v4l2-cci`, `ov2680`,
`phy-mtk-mipi-csi-mt6768`, `mtk-seninf`, `mtk-camsv`, then the two here).

    ./cam_uw_macro_test.sh id
    ./cam_uw_macro_test.sh uw 2 3        # colour bars
    ./cam_uw_macro_test.sh uw 0 3        # real scene

Pass, colour bars: `rc=0`, about 30 fps, and

    29963520 bytes in /tmp/uw.raw = 3 frames of 9987840 bytes, remainder 0
      3 frame(s) with md5 ............

(3264x2448, 10 bit packed: 4080 bytes per line, 9987840 per frame; pixel
format `BA10`, Bayer GRBG.) `BITS=8` in front of the command selects 8-bit
output if 30 MB in /tmp is a problem.

Run every camera at least twice with another camera in between (first-start
and restart behave differently on this PHY, see `camera_port/NOTES.md`).

### Controls to try once streaming works

    v4l2-ctl -d $SD -l                                  # exposure, analogue_gain, vertical_blanking, test_pattern, link_frequency, pixel_rate
    v4l2-ctl -d $SD -c exposure=100                      # darker
    v4l2-ctl -d $SD -c analogue_gain=256                 # brighter (s5k4h7: 8x; gc02m1: 4x)
    v4l2-ctl -d $SD -c vertical_blanking=2612            # s5k4h7: 15 fps (2448+2612 = 2 x 2530)
    v4l2-ctl -d $SD -c vertical_blanking=1352            # gc02m1: 15 fps (1200+1352 = 2 x 1276)

(`$SD` = the subdevice node the test script prints.) The frame rate reported
by `v4l2-ctl --stream-mmap` must follow the blanking; the picture must follow
exposure and gain.

## 8. Checked and how

| Claim | How it was checked |
|---|---|
| No mainline driver for either chip | listing of `/src/linux/drivers/media/i2c` |
| Both modules build against `/src/out/linux-srv` with `W=1`, no warnings, no unresolved symbols | `out/build.log` (built 2026-12-12 00:23 Kyiv time); only `cci_*` symbols come from `v4l2-cci.ko`; vermagic matches the server kernel |
| Register tables equal the vendor's | `tools/vendor_tables.py check`: 27 + 45 + 200 writes IDENTICAL |
| Tables of the two module makers are equal | diff of the vendor files |
| Overlays compile and apply to the booted camera DTB; merged trees have the intended nodes (read in `out/dtb/merlin-camera-uw*.dts`: i2c2 okay at 0x11009100 with `camera@2d`, `camera@37` on i2c4, port@2 and port@3 endpoints linked both ways, front node disabled, GPIO4 hog active low, vcama1 2.8 V) | `out/dtb/build.log`. dtc warnings, all understood: on the overlay files alone, `reg_format` and its follow-ups for the `reg` override of i2c2 (dtc cannot know the parent's cell sizes in an overlay) and `gpios_property` for the hog flag override in the swap overlay; on the merged trees, the unit address of i2c2 (same kind the base tree already has for i2c4) and, in the uw trees, the one-way link left on the disabled front node |
| 2.8 V is a valid vcama1 setting | `vcama_ranges` in mainline `mt6358-regulator.c` |
| CAMSV and seninf accept SGRBG10 and SRGGB10 | format tables in `mtk_seninf.c`, `mtk_camsv_video.c` |
| Test script syntax | `sh -n`, `dash -n`. Not run: it needs the phone |
| PHY can run CSI0B separately | code reading only (6.1) |

**Not proven, any of it on hardware:** that the sensors answer at these
addresses with these supplies; that i2c2 works at +0x100; that the power
timing is sufficient; that the streams lock; frame sizes; Bayer orders; test
pattern looks; the control ranges at their limits.

## 9. Open risks

1. **Bayer order.** The stated orders are the vendor's `SENSOR_OUTPUT_FORMAT`
   for its own register tables, which the drivers use unchanged, so they
   should hold. But the same vendor field was wrong as a guide for the front
   sensor under a different table (`camera_port/NOTES.md`). Confirm with the
   colour bars (ultrawide) and with a real coloured scene (both). A wrong
   order is a one-line fix (`*_MBUS_CODE`).
2. **CAMSV@1a053000 / MUX5** has never carried a frame; the macro is the
   first user. If only this path fails, try routing pad 3 to another free
   output with `media-ctl -R` before suspecting the sensor.
3. **Depth after the macro endpoint** (CK_SEL_2 = 1 instead of 2).
4. **GC02M1 AFVDD / vldo28 and a possible lens actuator** (section 4).
5. **MIPI switch and MCLK sharing** make the ultrawide a boot-time choice
   until 6.3 is done. In the ID-only tree the ultrawide depends on the front
   driver being bound for its clock pin.
6. **Ultrawide link rate**: 700 Mbit/s per lane on the port where the front
   camera runs 1120 Mbit/s, so the PHY side should be the easier case, but
   the settle value the PHY driver uses was tuned with the front sensor only.
7. **Shared rails and clock**: vcamio and vcamd are shared with the
   front sensor, the MCLK pin too. Powering one sensor clocks the other
   (unpowered or in reset). The stock system does the same.

## 10. Live checks needed (read-only, on the phone)

Before step 1, with the ID tree booted:

    cat /sys/firmware/devicetree/base/soc/i2c@11009000/status          # okay
    dmesg | grep -iE "11009|i2c-2|i2c2"                                 # controller probed
    ls /sys/bus/i2c/devices/ | grep -E "^2-|^4-"                        # 2-002d and 4-0037 exist
    grep -E "vcama1|vcama2|vcamd|vcamio" /sys/kernel/debug/regulator/regulator_summary
    grep -E "GPIO(7|103|104|108|111|112)\b|pin (7|103|104|108|111|112) " /sys/kernel/debug/pinctrl/*/pinmux-pins
    cat /sys/kernel/debug/gpio | grep -iE "mipi-switch|reset"
    cat /sys/kernel/debug/clk/clk_summary | grep -E "camtg2_sel|camtg3_sel"   # 24000000 while a sensor is powered

After a failed ID read, the same regulator and clock lines taken *while* the
probe runs (add `sleep` in a second shell) tell power from clock problems.

## 11. Things only the user can check

- Point the ultrawide and the macro at a lit, coloured scene and look at the
  converted picture: right colours (Bayer order), right way up, sharp. For
  the macro, try distances from about 2 to 10 cm; if nothing is ever sharp,
  see "AFVDD: open" in section 4.
- Which camera is which: cover one lens with a finger and see which stream
  goes dark.

## 2026-12-13: S5K4H7 second mode 1632x1224 (preview)

`s5k4h7_1632x1224_regs` = vendor `preview_setting()` lines 728-778 (differs from capture in 0x3906,
0x034c-0x034f, 0x0900/0x0901 = 0x01/0x22, 0x0387 = 0x03); line length 3688 and frame length 2530 as
in capture, same 350 MHz link: 30 fps. Mode chosen by `set_fmt` (nearest size); hblank, vblank and
exposure limits follow the mode, `-EBUSY` while streaming. Built (`out/s5k4h7.ko` md5 5e5b44d9…); not
yet run on the phone.
