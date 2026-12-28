# Rear main camera: Samsung S5KGM1 sensor driver (agent cam_s5kgm1, offline)

Written 2026-12-12 (Kyiv time). Nothing here has run on the phone: the driver builds, the tables are
proven equal to the vendor source, the device tree fragment compiles. Probe, power-up, streaming and
every control are untested.

## 1. What is here

| path (under `hw_port/cam_s5kgm1/`) | what |
|---|---|
| `driver/s5kgm1.c` | the V4L2 sensor driver, compatible `samsung,s5kgm1`, module `s5kgm1` |
| `driver/s5kgm1_tables.h` | register tables, generated from the vendor source by `tools/gen_tables.py` |
| `driver/Kbuild`, `build.sh`, `build.log` | out-of-tree build against `/src/out/linux-srv` and its log |
| `out/s5kgm1.ko` | the module (md5 `5d2540501bbf5c074e98a2feccbc2bd1`) |
| `dts/s5kgm1-merlin.dtsi` | device tree fragment: i2c2, sensor node, DVDD regulator, pins, seninf endpoint; two stages (section 6) |
| `dts/check_dts.sh`, `dts/check_dts.log`, `dts/out/` | compile test of the fragment on a copy of the camera overlay |
| `scripts/phone/cam_main_id.sh` | phone: load, chip ID check, second read from user space |
| `scripts/phone/cam_test_main.sh` | phone: capture through seninf and CAMSV (style of `cam_test.sh`) |
| `ref/` | copies of the vendor files the line numbers below point into |

Sources. Vendor kernel tree in the volume `merlin_kernel_src` (`/k/kernel`, 4.14.336):
`drivers/misc/mediatek/imgsensor/src/mt6768/camera_project/k69v1_64/s5kgm1sp_mipi_raw/s5kgm1sp_mipiraw_sensor.c`
("vendor:N" below is a line of this file; copy in `ref/`), `…/k69v1_64/camera_hw/imgsensor_cfg_table.c`
("cfg:N"), and the others named where used. The second vendor directory `s5kgm1sp_sunny_mipi_raw`
(module from another assembler) was compared function by function: init table, all mode tables, stream
control, test pattern and mirror code are identical; only names, the checksum value and the EEPROM
vendor byte differ. No outside source was used: three gsearch queries for other S5KGM1 drivers returned
empty result lists (no captcha or consent error) and were not needed.

## 2. The sensor on this phone

| fact | value | source |
|---|---|---|
| sensor | Samsung S5KGM1SP, 48 MP quad Bayer, binned on chip to 12 MP | stock DT line 4971 `cam0_enable_sensor = "s5kgm1sp_mipi_raw s5kgm1sp_sunny_mipi_raw"` |
| chip ID | 16-bit register 0x0000 = 0x08D1 | vendor:3559-3562 (`return_sensor_id`: bytes 0x0000 and 0x0001), `inc/kd_imgsensor.h:226` `S5KGM1SP_SENSOR_ID 0x08d1` |
| I2C bus | i2c2 (`i2c@11009000`) | stock DT line 3539 `i2c2@11009000`, child `camera_main@20` line 3569; cfg:36-37 (`IMGSENSOR_SENSOR_IDX_MAIN`, `IMGSENSOR_I2C_DEV_0`) |
| I2C address | 0x10 (7 bit) | vendor:166 `i2c_addr_table = {0x20, 0x5A, 0xff}` are 8-bit write addresses: `imgsensor_i2c.c:158` uses `id >> 1`. The second entry 0x2d is where the ultrawide S5K4H7 sits on the same bus |
| I2C speed | 400 kHz | vendor:167 `i2c_speed = 400`; stock DT `clock-frequency = <0x61a80>` in i2c2 |
| I2C channel | application processor channel = base + 0x100 -> 0x11009100 | stock DT line 3555 `ch_offset_default = <0x100>` in i2c2 (same as i2c4, which camera_port runs at 0x11011100) |
| I2C pins | SCL GPIO103, SDA GPIO104 | stock DT lines 3547-3548 `scl-gpio-id = <0x67>`, `sda-gpio-id = <0x68>`; mainline names `PINMUX_GPIO103__FUNC_SCL2`, `PINMUX_GPIO104__FUNC_SDA2` |
| MCLK | GPIO100 function 1 (CMMCLK1), 24 MHz | stock pin state `cam0_mclk_4mA` = gpio100 func1 (`scripts/stock_cam_pins.py`); vendor:164 `.mclk = 24`; mode table 0x0136 = 0x1800 (vendor:2880) |
| MCLK drive | 4 mA | vendor:159 `ISP_DRIVING_4MA`; not set in the fragment (the overlay sets none for the other sensors) |
| reset | GPIO102, low = reset | stock pin states `cam0_rst0` / `cam0_rst1` = gpio102 output low / high; cfg:334-335 |
| DOVDD | PMIC mt6358 `vcamio`, 1.8 V | cfg:41 (regulator), cfg:330; stock DT line 4966 `cam0_vcamio-supply` -> `ldo_vcamio`; `camera_hw_regulator.c:41` |
| AVDD | switch on GPIO178, high = on | cfg:40 (GPIO), cfg:331; stock pin states `cam0_vcama_on/off` = gpio178. Same GPIO as the front camera's AVDD: `reg_cam_avdd` of the overlay |
| DVDD | switch on GPIO179, high = on | cfg:43 (GPIO), cfg:332; stock pin states `cam0_vcamd_on/off` = gpio179 |
| AFVDD | not switched by the sensor power code | the pin is not in the main sensor's table (cfg:39-46) and `camera_hw_regulator.c:38-41` knows only vcama, vcamd, vcamio. The rail (mt6358 `vldo28`) belongs to the lens driver, section 8 |
| CSI | port CSI1 (4D1C), 4 data lanes, not behind the MIPI switch | vendor:165 `SENSOR_MIPI_4_LANE`; stock dump, section 6 |
| output | RAW10, first pixel Gr (GRBG) | vendor:163 `SENSOR_OUTPUT_FORMAT_RAW_Gr`; vendor:188-207 data type 0x2B |

Rail voltages behind GPIO178 and GPIO179 are not known (the vendor table says "Vol_1800" for both, which
for a GPIO only means "high").

## 3. Power sequence

Vendor table for `SENSOR_DRVNAME_S5KGM1SP_MIPI_RAW`, cfg:325-337, delay in ms after each step:

    MCLK on (0), DOVDD (0), AVDD (0), DVDD (2), AFVDD (5), RST low (5), RST high (1)

then 5 ms more (`imgsensor_hw.c:176-178`, "wait for power stable"). Power-off walks the same table
backwards with the same delays (`imgsensor_hw.c:156-174`).

Driver (`s5kgm1_power_on`): clock on, `dovdd`, `avdd`, `dvdd` enabled in this order, 7 ms (the 2 ms of
DVDD plus the 5 ms of the AFVDD step, which switches nothing here), reset asserted 5 ms, reset released,
6 ms (1 + 5). Power-off: reset asserted, 12 ms, rails off in reverse order, clock off. One difference
from the vendor order is not avoidable through the regulator framework: `reg_cam_avdd` has a start-up
delay of 5 ms in the overlay, so DVDD comes up 5 ms after AVDD instead of at once. Order is kept.

Init and stream start (`s5kgm1_enable_streams`), all from the vendor source:

1. vendor:1503-1507: 0x6028 = 0x4000, 0x0000 = 0x0009, 0x0000 = 0x08D1, 0x6010 = 0x0001 (software
   reset), 3 ms.
2. init table (firmware patch), section 4.
3. mode table (vendor `capture_setting`, used by the vendor's preview, capture and video: vendor:4456,
   4515), then orientation 0x0101 = 0 (vendor:4457, `set_mirror_flip(IMAGE_NORMAL)`, vendor:801-824).
4. 10 ms (vendor:4517).
5. controls written (frame length 0x0340, gain 0x0204, exposure 0x0202, test pattern 0x0600).
6. vendor:422-423: 0x6028 = 0x4000, byte 0x0100 = 1.

Stop: vendor:434-435 (0x6028 = 0x4000, byte 0x0100 = 0), then vendor:400-413: 3 ms and wait until the
frame counter 0x0005 reads 0xFF (bounded by me at 100 ms; the vendor loop has no such bound).

## 4. Register tables: what is copied, what is derived

`tools/gen_tables.py` reads `ref/s5kgm1sp_mipiraw_sensor.c` and writes `driver/s5kgm1_tables.h`; every
row carries the vendor line it starts at. Checks done (all pass):

- the generator asserts the entry counts and that the init table equals the vendor's own 16-bit branch;
- an independent parser of the vendor file (written before the generator) gives the same two lists as a
  third parse of the generated header;
- both tables, as little-endian (address, value) pairs, are found byte for byte, once each, in
  `out/s5kgm1.ko`.

| table / setting | origin |
|---|---|
| `s5kgm1_init_regs[]`, 645 entries | **copied from vendor table `addr_data_pair_init_s5kgm1sp[]`**, vendor:851-1495. Entries 0..3 are the reset preamble (same four writes as vendor:1503-1506); then 0x6214 = 0x7971, 0x6218 = 0x7150, 0x0A02 = 0x0074 and friends, two RAM bytes, a 630-word firmware patch written through 0x6F12 at RAM 0x2000:3F5C |
| `s5kgm1_mode_4000x3000_regs[]`, 342 entries | **copied from vendor function `capture_setting()`**, vendor:2860-3201, all 16-bit writes, none left out, none added |
| width 4000, height 3000 | copied: 0x034C = 0x0FA0, 0x034E = 0x0BB8 (vendor:2867-2868); vendor:50-51 |
| line length 5024, frame length 3194 | copied: 0x0342 = 0x13A0, 0x0340 = 0x0C7A (vendor:2871-2872); vendor:48-49 |
| pixel clock 482 MHz (PIXEL_RATE control) | copied: vendor:47 `.pclk = 482000000`. The table's PLL (0x0304 = 6, 0x0306 = 241) gives 24 MHz / 6 x 241 = 964 MHz, twice that; I have no register for the last division by 2, so this is no independent proof |
| 30 frames per second | copied: vendor:56 `max_framerate = 300`; 482e6 / (5024 x 3194) = 30.04 |
| media bus code SGRBG10 | copied: vendor:163 |
| **link frequency 576 MHz** | **derived by me.** Vendor states `mipi_pixel_rate = 460800000` (vendor:55); x 10 bit / 4 lanes = 1152 Mbit/s per lane = 576 MHz. The table's MIPI PLL gives the same: 24 MHz / 3 (0x030E) x 144 (0x0310) / 1 (0x0312), and the same formula reproduces the vendor's rates of two other modes (hs_video 0x0310 = 0x95 -> 476.8 M; slim_video 0x0310 = 0x5B, 0x0312 = 2 -> 145.6 M) |
| HBLANK 1024 (read only), VBLANK minimum 194 | derived by me from the copied line and frame length |
| VBLANK maximum 0xFFFF - 3000 | copied limit: vendor:144 `max_frame_length = 0xFFFF` |
| exposure register 0x0202, minimum 5, maximum frame length - 5 | copied: vendor:475, 595, 714; vendor:142-143 (`margin = 5`, `min_shutter = 5`). The vendor's long-exposure path (vendor:525-657, shutter >= 95932) is not implemented |
| exposure default 3000 lines | **derived by me** (the table itself sets 0x0010 = 16 lines, vendor:3044) |
| gain register 0x0204, 0x20..0x200, 1/32 steps | copied: vendor:722-767 (`reg_gain = gain / 2`, range 1x..16x of BASEGAIN 0x40, `inc/kd_imgsensor_define.h:50`); the table sets 0x0020 (vendor:3046). Cross-check: stock log `set_gain 1024 ... reg_gain = 0x200` |
| frame length register 0x0340 | copied: vendor:369, 591 |
| test pattern register 0x0600, value 2 = colour bars | copied: vendor:5140-5160 (the vendor code writes only 0x0002 and 0x0000) |
| test pattern values 1, 3, 4 | **derived by me**: standard meaning of this register in the same family (mainline `s5kjn1.c`); not in the vendor source |
| orientation 0x0101 = 0 | copied: vendor:809; no flip controls in the driver |
| chip ID retry (3 reads) | derived by me (vendor reads twice, vendor:4290) |
| stream-off wait bound 100 ms | derived by me |
| write of 0x6028 = 0x4000 after the mode table | **derived by me**: the vendor does it before every write of 0x0100; I do it once more before 0x0101 because the mode table ends with the window on the RAM page |
| crop rectangles (selection API) | derived by me: 4000x3000 at 0,0; the vendor tables give no size of the full array |
| `pdaf_off=1`: 0x0D00 = 0x0100, 0x0114 = 0x0300 | **derived by me** (a guess at what the two registers do), off by default, section 7 |
| `init_mode` | see below |

Cross-check of the timing against the stock system: `stock_dumps/rear_s5kgm1/dmesg_camera.txt` shows
`shutter =7674, framelength =7679` with a frame interval of about 80040 us; 7679 x 5024 / 482e6 =
80.04 ms. That confirms the ratio pixel clock / line length (lines per second) on the stock system,
not each of the two numbers by itself.

### The vendor init table is sent wrongly by the vendor kernel (`init_mode`)

`s5kgm1sp_table_write_cmos_sensor()` (vendor:285-323, compiled with `MULTI_WRITE 1`, vendor:36) packs
three bytes per table entry: address high, address low and `data & 0xFF`, and sends them as 3-byte
messages (vendor:312). The table holds 16-bit values. Other Samsung drivers of the same tree
(`s5k2l7`, `s5k2t7sp`) send four bytes. If the stock kernel was built from this source (its log strings
match), then on the stock phone the firmware patch never reaches the sensor RAM, the direct registers
get only their low byte, and the camera works anyway.

I cannot tell from here which of the two the sensor needs for a good picture, so the driver can do
both, switchable without reloading (`/sys/module/s5kgm1/parameters/init_mode`, read at each stream
start):

- `0` (default): 16-bit writes, the table as its author meant it and as the vendor's `#else` branch
  sends it (vendor:1514-2154).
- `1`: byte for byte what the vendor kernel puts on the bus (8-bit writes of the low bytes, table from
  entry 0).
- `2`: no table, reset only.

Try 0 first; if the picture is wrong or there are no frames, try 1 (the proven-on-stock sequence), then 2.

## 5. The driver

Modelled on mainline `drivers/media/i2c/s5kjn1.c` of this kernel (same register family and the same
subdev API: `enable_streams`, runtime PM with 1 s autosuspend, v4l2-cci). One mode. Controls: link
frequency (read only, 576 MHz), pixel rate (482 MHz, the timing-generator rate that exposure and
blanking count in; seninf takes the bus speed from the link frequency control), hblank (read only),
vblank, exposure, analogue gain, test pattern, plus orientation/rotation from the device tree. Controls
are written at stream start and while streaming; the sensor is powered down when idle.

Probe: clock rate must be 24 MHz, the endpoint must have 4 data lanes and `link-frequencies` 576000000,
then power-up and the chip ID read (up to three attempts, each logged). On success the kernel log has
`s5kgm1 2-0010: chip ID 0x08d1`; on a wrong value `chip ID mismatch: read 0x...., expected 0x08d1`, on a
bus error `chip ID read N failed: -110`, and the probe fails.

Build: `./build.sh` (Docker, `make -C /src/linux O=/src/out/linux-srv M=/src/agents/cam_s5kgm1/build
W=1`, symbols of camera_port's `v4l2-cci.ko` through `KBUILD_EXTRA_SYMBOLS`). Result in `build.log`: no
compiler warning, vermagic `7.4.0-rc5-next-20261203mt6768-srv1+`, `depends: v4l2-cci`, checkpatch
`--strict` 0 errors, 0 warnings, 2 alignment checks.

Kernel config: nothing missing for the sensor. `CONFIG_V4L2_CCI` is not set in
`/src/out/linux-srv/.config`, but camera_port already ships `v4l2-cci.ko` for the same reason; load it
first. For the autofocus coil `CONFIG_VIDEO_DW9719` would be needed (not set); `CONFIG_EEPROM_AT24=y`
is there.

## 6. Device tree and wiring (what the orchestrator has to add)

`dts/s5kgm1-merlin.dtsi` holds everything; it is written to be included at the end of
`camera_port/dts/mt6768-xiaomi-merlin-camera.dtso` (it uses that file's `reg_cam_avdd`, `seninf` and
includes). `dts/check_dts.sh` did exactly that on a copy: dtc compiles it, fdtoverlay applies it to
`mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset.dtb`, the merged tree has the sensor node with
all phandles resolved and (full variant) both endpoints pointing at each other. The fragment adds three dtc warnings
of the kinds the overlay already has for `&i2c4` (`reg_format` and `avoid_default_addr_size` on an
overlay fragment that sets `reg`); on the merged tree only `simple_bus_reg` for the unit address, as
for i2c4. No other node of the merged tree uses GPIO100, 102, 103, 104 or 179.

**Read this before putting the fragment into the booted overlay.** The seninf registers the
`/dev/v4l-subdev*` nodes of all cameras only when every sensor named by an endpoint has probed
(`mtk_seninf_notifier_complete`, `mtk_seninf.c:1388-1402`, runs once all async connections are bound).
Today port@1 is empty, so two sensors are enough. Once port@1 has an endpoint, a missing `s5kgm1.ko` or
a failed chip ID read leaves the front and depth cameras without subdev nodes, and `cam_test.sh` then
stops with "media graph incomplete". So:

- stage 1: `#define S5KGM1_PROBE_ONLY` before the `#include`. The sensor node, i2c2, regulator and pins
  are there, the link to the seninf is not. `cam_main_id.sh` proves bus, power and chip ID; the other
  cameras behave as today whether or not `s5kgm1.ko` is loaded. (The driver needs the endpoint with
  lanes and link frequency, not the remote end.)
- stage 2: without the define. From then on `s5kgm1` must be in the module list of
  `mainline_boot/rootfs/overlay/usr/local/sbin/camera-up` (after `v4l2-cci`, before `mtk-seninf`) and
  `2-0010` in its "sensor bound" loop; `camera_port/scripts/phone/cam_load.sh` likewise. I did not edit
  those files.

Both variants are compiled by `dts/check_dts.sh` (`dts/out/test-full.dtbo`, `test-probe-only.dtbo`;
these are test builds of a copy, not for flashing).

What goes where:

1. **i2c2** (`&i2c2`, disabled in `mt6768.dtsi` and in the merlin dts): `reg = <0 0x11009100 0 0x100>,
   <0 0x11000180 0 0x180>` (channel 1 as for i2c4; DMA range as in `mt6768.dtsi`),
   `clock-frequency = <400000>`, pins GPIO103/104 with pull-up, `status = "okay"`. Whether channel 1 of
   i2c2 behaves like channel 1 of i2c4 is assumed from the identical stock property, not tested.
2. **Sensor node** `camera@10`: clock `CLK_TOP_CAMTG1_SEL` with parent `CLK_TOP_UNIVPLL_192M_D8`
   (24 MHz, as the overlay does for CAMTG2 and the depth camera), `reset-gpios = <&pio 102
   GPIO_ACTIVE_LOW>`, `dovdd-supply = <&mt6358_vcamio_reg>`, `avdd-supply = <&reg_cam_avdd>`,
   `dvdd-supply = <&reg_cam_main_dvdd>`, endpoint `data-lanes = <1 2 3 4>`,
   `link-frequencies = /bits/ 64 <576000000>`.
3. **New fixed regulator** `reg_cam_main_dvdd` on GPIO179 (active high, pin preset low).
4. **seninf `port@1`** (the overlay has it empty, "CSI1, SENINF3: rear main sensor (no driver yet)"):
   endpoint with `clock-lanes = <2>; data-lanes = <1 3 0 4>` (the same lane positions as the front
   sensor's port; they give the lane mux value 0xC9 that the stock dump shows for this sensor).

CSI port and seninf input, from the stock dump `camera_port/stock_dumps/rear_s5kgm1/` (main camera
streaming on stock; read with `scripts/dump_show.py`):

| register | value | meaning |
|---|---|---|
| seninf +0x08 | 0x00042212 | MUX0 and MUX3 take their input from SENINF3 |
| seninf +0x20 | 0x80000200 | PHY_SENINF_CTL_CSI1: port CSI1 as one 4-lane D-PHY |
| seninf +0x2824 | 0xC9000000 | lane mux of SENINF3 |
| seninf +0x2A00 | 0x0209617F | SENINF3 CSI-2 control: 4 lanes enabled |
| seninf +0x2A3C | 0x03C101AC | virtual channel / data type selectors (type 0x2B on channel 0, type 0x30 on channel 1): section 7a |
| seninf +0x2A44 | 0x00030003 | enables of two of the selectors; both registers read 0 in the front camera's dump |
| seninf +0x0D14 | 0x0FA00BB8 | MUX0 sees 4000 x 3000 |
| seninf +0x3D14 | 0x026C02E0 | MUX3 sees the 620 x 736 phase detection stream |
| CAM A +0x508 / +0x50C | 0x0FA00000 / 0x0BB80000 | sensor window 4000 x 3000 |
| CAM A +0x238 | 0x00001388 | image output stride 5000 bytes |

So: **CSI1 = seninf input pad 1 = SENINF3** (`port_to_seninf_id[CSI_PORT_1] = SENINF_3`,
`mtk_seninf.c:87`). With the driver's default route `{ 0, 2, 1, 3 }` (`mtk_seninf.c:1633`) input 1 goes
to source pad 6, i.e. `CAMSV@1a052000`. That CAMSV and its mux have not carried a stream in this
project yet (NOTES.md of camera_port: only 1a050000 and 1a051000 were used). Routes cannot be changed
from user space on this kernel (subdev streams API off, `media-ctl -R` gives "Operation not supported":
camera_port NOTES.md), so if that path does not work the only way to try a proven CAMSV is to change
`default_route` in `mtk_seninf.c` (orchestrator's file), e.g. `{ 0, 1, 2, 3 }` puts the main sensor on
CAMSV@1a051000 and moves the front one to 1a052000; then run my script with `SV=1a051000`.

PHY: `csi_rx1` exists in the overlay and port 1 needs the CSI0A gate like port 2 (camera_port notes say
"verified for port 2, assumed for port 1"). Nothing new from my side.

## 7. Two things in the receiver that this sensor may need

**a) Second CSI-2 stream.** In the 4000x3000 mode the sensor sends phase detection data as a second
stream: virtual channel 1, data type 0x30, 620 x 736 (vendor:188-207, `SENSOR_VC_INFO[2]`; the stock
dump shows it arriving at MUX3). The stock seninf selects by virtual channel and data type
(seninf +0x2A3C = 0x03C101AC, +0x2A44 = 0x00030003; both read 0 in the front camera's dump). The mainline
`mtk_seninf.c` of camera_port writes neither register. Whether the extra packets then reach the CAMSV
and break the frame (wrong size, extra lines, error interrupts) cannot be known without a test. Two
ways out, in this order:

- receiver side (orchestrator's code): for input 1 write CSI2_DI (+0x3C of the SENINF3 CSI-2 block)
  and CSI2_DI_CTRL (+0x44) as the stock dump has them. The names and the layout are my reading of the
  two values, not taken from a header (neither the vendor kernel tree nor `mtk_seninf_reg.h` defines
  them): one byte per selector = (data type << 2) | virtual channel, so 0xAC = type 0x2B on channel 0
  (selector 0) and 0xC1 = type 0x30 on channel 1 (selector 2); CSI2_DI_CTRL has two enable bits per
  selector in the same byte positions. Image only would then be CSI2_DI = 0x000000AC,
  CSI2_DI_CTRL = 0x00000003. How the selectors map to the muxes is not known to me either;
- sensor side: `pdaf_off=1` (module parameter, also `PDAF_OFF=1` for the test script). It rewrites two
  registers of the mode table: 0x0D00 = 0x0100 and 0x0114 = 0x0300, where the 4000x3000 table has
  0x0101 and 0x0301 (vendor:3009, 3011). The other values are those of the vendor's slim_video and
  custom2 tables (vendor:3364, 3366, 4075, 4077), the only vendor tables that differ in these two
  registers; the mainline s5kjn1 tables pair the same values the same way. **That this switches the
  second stream off is my guess.** The vendor code does not say so (it reports phase detection as
  available for every mode and lists the VC1 stream in every `SENSOR_VC_INFO` entry), the bits are not
  documented in anything I have, and it is untested. If it does nothing, only the receiver-side filter
  is left.

**b) Line length in memory.** 4000 pixels x 10 bit = 5000 bytes per line. 5000 is a multiple of 8 but
not of 16, so this is the first width in the project where the CAMSV's "round up to 8" rule
(`mtk_camsv_video.c:275`) and a "round up to 16" rule give different results: 5000 or 5008 bytes per
line, 15,000,000 or 15,024,000 bytes per frame. The stock P1 unit used 5000 for this sensor
(CAM A +0x238 = 0x1388 above), which supports 8, but that is the P1 unit, not a CAMSV. Signs of the
wrong rule: the picture shears to the right line by line.

## 8. Autofocus coil and EEPROM (note only, no driver)

**Coil driver (VCM).** On i2c2 at 7-bit address **0x0C** (stock DT line 3583 `camera_main_af@0c`,
compatible `mediatek,camera_main_af`; vendor drivers use 8-bit 0x18, e.g. `DW9800WAF.c:30`). Supply:
PMIC mt6358 **vldo28 at 2.8 V** (`main_lens.c:289-296` `regulator_get(lens_device, "vldo28")`,
`main_lens.c:342`; stock DT line 4958 `cam0_vcamaf-supply` -> `ldo_vldo28`). Mainline label:
`mt6358_vldo28_reg`.

Which chip: the kernel does not say. merlin_defconfig builds three lens drivers
(`CONFIG_MTK_LENS_DW9800WAF_SUPPORT`, `CN3927AF_SUPPORT`, `DW9714VAF_SUPPORT`, lines 171-173) and the
camera HAL picks one by name at run time; no stock log in the project names it. In this vendor tree all
three speak the same register protocol: 10-bit position in registers 0x03 (high) and 0x04 (low),
control register 0x02 (0x01 = power down, 0x00 = active), ring-control setup in 0x06/0x07
(`DW9800WAF.c:91-92`, `152-153`). That is the DW9800 family, which mainline `drivers/media/i2c/dw9719.c`
handles as `dongwoon,dw9800k` (needs `CONFIG_VIDEO_DW9719`, not set in the server config). The classic
DW9714 two-byte protocol (`dw9714.c`) is NOT what the vendor code sends. There is no ID register I can
name; proof of life is the lens moving (user check) or a read-back of 0x03/0x04.

Device tree, when wanted (under `&i2c2`, plus `lens-focus = <&main_vcm>;` in the sensor node):

    main_vcm: actuator@c {
        compatible = "dongwoon,dw9800k";
        reg = <0x0c>;
        vdd-supply = <&mt6358_vldo28_reg>;
    };

**EEPROM.** On i2c2 at 7-bit **0x50** (stock DT line 3576 `camera_main_eeprom@50`;
`cam_cal_list.c:87-88` `{S5KGM1SP_SENSOR_ID, 0xA0, Common_read_region}`; `eeprom_i2c_dev.c`: main camera
on the first camera bus). 16-bit addressed (the sensor driver reads it with a 2-byte address,
vendor:3564-3572). Chip type and size are not named (the defconfig lists generic
`BRCB032GWZ_3 GT24c32a cat24c16`, line 86); a 24C64-class part is the usual choice for such a module.
Known content: the byte at address 0x0001 is the module assembler code, 0x07 for the module that the
`s5kgm1sp_mipi_raw` driver accepts and 0x01 for the "sunny" one (vendor:3564-3572, 4292-4300). The stock
system's choice between the two is not in the dumps, so expect one of these two values. Mainline:
`atmel,24c64` with `read-only` under `&i2c2` (at24 is built in); the EEPROM is powered from the sensor's
I/O rail, so it only answers while the sensor is powered (`vcc-supply = <&mt6358_vcamio_reg>` at least).
The ultrawide module's EEPROM is at 0x51 on the same bus (stock DT line 3597).

## 9. Test on the phone (for the live agent)

Copy `out/s5kgm1.ko` and the two scripts of `scripts/phone/` next to camera_port's modules. The device
tree must contain the fragment (new dtbo: orchestrator). Step 1 works with the stage 1 device tree
(section 6) and needs only `v4l2-cci.ko` and `s5kgm1.ko`; from step 2 on the stage 2 tree and
`s5kgm1.ko` loaded before `mtk-seninf.ko`.

1. `./cam_main_id.sh`
   - PASS: `PASS: driver bound, chip ID 0x08d1 read at probe`, then `chip ID (0x0000): 0x08 0xd1`,
     `frame counter (0x0005): 0xff`, and after 2 s `runtime status: suspended`.
   - FAIL examples: `chip ID mismatch: read 0x487b` = the ultrawide sensor answered (wrong address or
     wrong power rails); another value, usually followed by `chip ID read 2 failed: -110` = no powered
     sensor at 0x10 (this I2C controller reports no NACK, and the transfer after one to an absent
     address times out once: camera_port NOTES.md); -110 already on read 1 = the bus does not work
     (i2c2 base/channel or pins).
2. `./cam_test_main.sh 2 2 /tmp/main.raw` (colour bars, 2 frames)
   - PASS: `main: … 4000x3000, 5000 bytes per line …`, `v4l2-ctl rc=0`, CAMSV interrupts >= 2, file size
     30,000,000 bytes. Copy the file off the phone and look at it:
     `camera_port/tools/mtk_raw10_preview.py main.raw 4000 3000 5000 main.png --bayer grbg`; expected
     vertical colour bars, straight edges. (Bayer order GRBG is from the vendor source; if red and
     blue look swapped the order is wrong, not the driver's tables.)
   - rc=124 (timeout, no frame): the script prints the sensor's frame counter read three times while
     the stream was on. Counter changing = sensor runs, look at PHY/seninf/CAMSV (section 6, 7);
     counter 0xff = sensor does not stream, try `INIT_MODE=1`, then `INIT_MODE=2`.
   - frames arrive but wrong size, sheared or with error interrupts: `PDAF_OFF=1 ./cam_test_main.sh …`
     (section 7a), and section 7b.
3. `./cam_test_main.sh 0 5 /tmp/main_live.raw` in a lit room: a real picture. Exposure and gain:
   `v4l2-ctl -d <subdev> -c exposure=3000,analogue_gain=64` (gain 32 = 1x, 512 = 16x).
4. `./cam_test_main.sh 0 90 none`: expected about 30 frames per second, counter lines changing.
5. `BITS=8 ./cam_test_main.sh 2 2 /tmp/main8.raw`: 24,000,000 bytes.
6. Run the front camera test (`cam_test.sh front …`), then step 2 again, then step 2 once more: the
   project's rule that a camera must work twice in a row and after another one.

## 10. What is proven and what is not

Proven (offline):

- the module builds against the server kernel tree with no warnings and the right vermagic;
- the two register tables in the module are the vendor's, entry for entry;
- the vendor ofilm and sunny variants do not differ in any register;
- the line rate (pixel clock / line length) agrees with the stock kernel log; the link rate follows from
  the vendor's stated MIPI rate, and my reading of the MIPI PLL registers reproduces that rate in three
  modes;
- CSI port, seninf input, lane mux, frame size and data type agree with the stock register dump;
- the device tree fragment compiles and applies on top of the current overlay and base tree.

Not proven (needs the phone):

- that i2c2 works at 0x11009100 with the mainline driver, and the sensor answers at 0x10 with 0x08D1;
- the power sequence through `reg_cam_avdd` + GPIO179 + vcamio (and that nothing else is needed, e.g.
  vldo28 for the lens does not matter for the sensor);
- that the sensor streams after my init sequence, with which `init_mode`;
- that seninf input 1 -> CAMSV@1a052000 passes frames, with or without the virtual-channel filter;
- bytes per line 5000;
- every control (exposure, gain, vblank, test pattern values 1, 3, 4), stream stop, second start;
- colour order GRBG in the saved file.

## 11. Live checks needed (read-only, exact commands)

Before loading the module, with the new device tree:

    ls /sys/bus/i2c/devices/ | grep '^2-'              # expect 2-0010
    cat /sys/kernel/debug/pinctrl/*/pinmux-pins | grep -E 'pin (100|102|103|104|178|179) '
    grep -E 'camtg1|univpll_192m_d8' /sys/kernel/debug/clk/clk_summary

After `cam_main_id.sh` (sensor held on by `echo on > /sys/bus/i2c/devices/2-0010/power/control`):

    i2ctransfer -f -y 2 w2@0x10 0x00 0x00 r2            # expect 0x08 0xd1
    i2ctransfer -f -y 2 w2@0x50 0x00 0x00 r16           # EEPROM: same data on two reads, byte 1 = 0x07 or 0x01
                                                        # (if no chip is there, the NEXT transfer times out once)
    i2ctransfer -f -y 2 w2@0x10 0x00 0x05 r1            # 0xff idle; changes while streaming
    grep -E 'cam_main_dvdd|cam_avdd|vcamio' /sys/kernel/debug/regulator/regulator_summary
    echo auto > /sys/bus/i2c/devices/2-0010/power/control

While streaming (second shell): `grep 1a052000 /proc/interrupts` twice, 1 s apart (about 30 more), and
`tools/camreg_dump` of the seninf block to compare +0x2A00..0x2A44 and +0x2824 with the stock values of
section 6.

## 12. User-only checks

- A picture of a lit scene from step 3 looks like the scene (focus will be wherever the lens rests:
  the coil is not driven).
- If the coil driver is added later: the lens visibly moves or clicks when the focus control changes.

## 13. Open risks

0. With the sensor linked to the seninf in the device tree, a failed probe of this sensor takes the
   subdev nodes of the working cameras away (section 6). Use stage 1 first.
1. `init_mode`: the vendor kernel sends the init table truncated; which form gives a correct picture is
   unknown (section 4).
2. The phase detection stream on virtual channel 1 without a filter in mainline seninf (section 7a).
3. Bytes per line 5000 against 5008 (section 7b).
4. CAMSV@1a052000 / its mux untested in this project; CSI0A gate for port 1 only assumed (camera_port).
5. i2c2 on channel 1 untested; the ultrawide sensor (0x2d) and two EEPROMs share the bus and the
   vcamio rail, which is fine electrically but means a wrong address still "answers".
6. GPIO178 is shared with the front camera's AVDD (`reg_cam_avdd`): both sensors get AVDD when either
   runs. Stock does the same.
7. Voltages of the GPIO-switched rails unknown; DVDD rises 5 ms after AVDD instead of together.
8. Only one mode. The vendor source has more (1920x1080 at 120, 1280x720, 2000x1500); the full 48 MP
   readout is not in the vendor driver at all.

## 2026-12-13: second mode 2000x1500 (preview)

`gen_tables.py` now also emits `s5kgm1_mode_2000x1500_regs` from vendor `custom1_setting()`
(lines 3578-3919; same 342 registers as `capture_setting()`, checked by the generator). Timing from
`imgsensor_info.custom1` (vendor:118-129): line length 2514, frame length 6388, pclk 482 MHz, 30 fps;
PLL 0x0310 = 0x95 -> 1192 Mbit/s per lane, link frequency 596 MHz (menu index 1, set by `set_fmt`;
the device tree still lists only 576 MHz, the bitmap is not used). Reset + init table are written
only at the first stream start after power-up (flag `initialised`, cleared in power on/off and on a
failed start), as the vendor does (sensor_init() in open() only). Built (`out/s5kgm1.ko` md5
4031f6dc…); not yet run on the phone.
