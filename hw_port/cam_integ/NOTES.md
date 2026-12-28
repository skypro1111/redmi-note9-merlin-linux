# Camera integration: photos from all five, front / ultrawide switch, phase detection, focus, flash

Agent `cam_integ`, offline (no access to the phone), 2026-12-12, Kyiv time.

**Nothing here has run on hardware.** What is proven is proven on the Mac or in the build
container: the picture pipeline of `camera-photo` on synthetic frames, the order of the commands the
tools issue, the device trees (compiled, applied, decompiled, checked), the two modules (compile and
link against the running kernel's build). Section 11 lists proven against assumed, item by item.

Abbreviations for sources:

- `V/` = `/k/kernel/drivers/misc/mediatek/` (vendor kernel, volume `merlin_kernel_src`). The files
  used are copied to `ref/vendor/`; line numbers are from those copies.
- `SDT` = `camera_port/dts/stock_running.decompiled.dts` (device tree of the running stock system).
- `HDT` = `ref/hw-combined.dts`, a decompile of
  `mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb`
  (md5 `96c93a2a5f9644e131760814f825fcd5`), the combined tree all overlays here apply to.
- `L/` = `/src/linux` (mainline source the running kernel was built from); copies of the two files
  that matter in `ref/mainline/`.
- `S/` = `camera_port/drivers/mtk-isp/mtk_seninf.c` (line numbers of that file, not of the copy here).

## 0. What is delivered

| File | What |
|---|---|
| `tools/camera-photo` (+ `.diff`) | replacement for `/usr/local/bin/camera-photo`: all five cameras, 10-bit path, mux, `--flash`, `--focus`, `--focus-sweep` |
| `tools/camera-test` (+ `.diff`) | replacement for `/usr/local/bin/camera-test`: switches the mux for `front` / `uw` when the tree has it |
| `tools/camera-up` (+ `.diff`) | replacement for `/usr/local/sbin/camera-up`: loads `s5k4h7` with the mux tree, `dw9719` when present, selects the front camera on the mux |
| `tools/test_camera_photo.py`, `test_camera_photo_flow.py`, `test_camera_test_mux.sh` (+ `.log`) | the offline tests, all three end in `ALL PASSED` |
| `dts/merlin-cam-csi2-mux.dtso` | front / ultrawide mux overlay (section 2) |
| `dts/merlin-cam-main-af.dtso` | focus coil overlay, two stages (section 4) |
| `scripts/build_dtb.sh`, `scripts/check_dtb.py` | compile, apply to the combined tree, decompile, check |
| `out/dtb/…-hw-mux.dtb`, `…-hw-af-id.dtb`, `…-hw-mux-af-id.dtb`, `…-hw-af.dtb`, `…-hw-mux-af.dtb`, `*.dtbo`, `build.log` | the trees to RAM boot, and the check log |
| `drivers/vcm/dw9719.c`, `Kbuild`, `dw9719.diff` | focus coil driver: mainline file plus a small patch |
| `drivers/mtk-isp/` (+ `seninf-di-filter.diff`) | copy of `camera_port/drivers/mtk-isp` with the parameter `di_filter` in the seninf |
| `scripts/build_modules.sh`, `out/dw9719.ko`, `out/mtk-seninf.ko`, `out/build.log` | built modules, vermagic `7.4.0-rc5-next-20261203mt6768-srv1+`, no compiler warning with `W=1` |
| `scripts/phone/cam_integ_test.sh` | the phone tests of section 7 |
| `ref/` | vendor and mainline files cited here, the decompiled combined tree |

The diffs of the three tools are against the installed versions in
`mainline_boot/rootfs/overlay/usr/local/`. Nothing outside `hw_port/cam_integ/` was changed.

## 1. `camera-photo` for all cameras

### What the drivers offer

All three new sensor drivers already have the controls the exposure search needs, with the same
behaviour as the front and depth drivers (`exposure`, `analogue_gain`, `vertical_blanking`; a change
of the vertical blanking moves the upper limit of the exposure). **No driver was changed.**

| | sensor entity | exposure (lines) | gain control | vertical blanking | source |
|---|---|---|---|---|---|
| main | `s5kgm1 2-0010` | 5 .. height + vblank - 5 | 32 .. 512, 32 = 1x | default 194, max 62535 | `hw_port/cam_s5kgm1/driver/s5kgm1.c` |
| macro | `gc02m1 4-0037` | 4 .. height + vblank - 16 | 64 .. 768, 64 = 1x | default 76, max 15183 | `hw_port/cam_uw_macro/drivers/gc02m1.c` |
| uw | `s5k4h7 2-002d` | 4 .. height + vblank - 4 | 32 .. 512, 32 = 1x | default 82, max 63090 | `hw_port/cam_uw_macro/drivers/s5k4h7.c` |

These numbers are in the table `CAMS` at the top of the tool, next to the format of each path
(size, Bayer order, CAMSV, seninf pad, fourcc for 8 and 10 bits). `test_camera_photo.py` checks the
table against the sizes and bytes per line of the task (5000 / 2000 / 4080 at 10 bit).

### What changed in the tool

Same structure (`run`, `entity`, `setup`, `split`, `capture`, `planes`, `measure`, `develop`,
`main`), same search (target green mean 50 of 255, step factor limited to 8, at most 8 frames).

- Per-camera exposure minimum and margin instead of the global margin of 8.
- **10-bit path**: `--bits 10` reads the CAMSV's packed layout (4 pixels in 5 bytes, little-endian
  bit stream, lines padded to 8 bytes; not MIPI RAW10) and works on 0..1023. It is the default for
  main, macro and uw, because the 8-bit output (`min((p10 + 2) >> 2, 255)`) is proven on front and
  depth only. Front and depth keep 8 bits by default, so nothing changes for them.
- Brightness is measured on every fourth pair of lines (12 MP frames at 10 bit would otherwise
  cost seconds per try on the phone); the picture uses the whole frame.
- Black level per camera, of 1023: front 64 (measured earlier), depth 16 (sensor default), uw 64
  (the "black" bar of its test pattern picture `camera_port/captures/…ultrawide…test_pattern.png`
  sits at 72 of 255 after gamma, about 64 of 1023), main 64 and macro 64 **assumed** (usual
  Samsung / GalaxyCore pedestal; the main sensor's test pattern is generated after the pedestal and
  shows 0). A wrong black level shows as a colour cast in dark areas, not as a failed photo.
- Mux: with the entity `csi2-mux` in the graph, `front` and `uw` first disable the other sensor's
  link, enable their own, and set the format on the mux input (section 2). Without the entity
  nothing changes.
- `--flash`, `--focus N`, `--focus-sweep A:B:STEP`: sections 5 and 4.
- `--raw` keeps 16-bit little-endian pixels with `--bits 10`.

### Offline tests (run on the Mac, Python 3.12, numpy 2.2, Pillow 12)

`python3 tools/test_camera_photo.py` (log next to it): for each of the five formats a synthetic
scene (8 colour bars and 3 grey patches, a sensor colour cast, mosaic in the camera's Bayer order,
black level, packed as the CAMSV packs) goes through `unpack`, `measure`, `develop`.

- 10-bit unpack returns random pixels exactly; 8-bit unpack correct.
- All 8 bars and 3 greys come back within 0.8 of 255 at 10 bit and 2.8 at 8 bit, with the white
  balance recovered (R x1.82, B x1.43).
- The test notices each wrong assumption: a wrong Bayer order gives an error of 231, MIPI RAW10 byte
  order 166-186, black level 0 instead of 64 gives 46-89.
- Exposure split stays inside every driver's limits and is monotonic.
- Sharpness measure: sharp pattern 1.23, blurred 0.0002, independent of brightness.

`python3 tools/test_camera_photo_flow.py`: runs the tool's `main()` against a simulated phone (model
sensor with exposure, gain, blanking, a lens, a torch file; `media-ctl` and `v4l2-ctl` replaced).
The search converges on normal, bright and dim scenes for all five cameras in 2 to 4 frames (green
mean 48.8 to 56.3), stops with a message on a black scene, restores the blanking; the mux commands
come in the right order and only for front / uw in a tree with the mux; `--flash` has the torch on
for every frame and off at the end; `--focus` holds the lens node open; `--focus-sweep` finds the
sharpest position of a model lens (PASS) and reports a lens that does not move (exit code 4).

`sh tools/test_camera_test_mux.sh`: `camera-test` issues exactly the expected `media-ctl` commands
with and without the mux.

What these tests cannot show: that the real sensors have the Bayer order and black level in the
table (the test patterns confirmed the order for main and uw; macro's pattern is not colour bars),
and that the real controls behave like the model.

## 2. Front and ultrawide on one CSI port, without a reboot

### What the vendor does

- The switch has two control pins, in the stock tree as pinctrl states of the camera node:
  `cam_mipi_switch_en_1/_0`, `cam_mipi_switch_sel_1/_0` (`SDT:4911`); the pin groups are GPIO3
  (`SDT:1731-1747`, `pinmux = <0x300>`) and GPIO4 (`SDT:1749-1765`, `pinmux = <0x400>`).
- Both the front sensor (SUB) and the ultrawide (MAIN2) list the two pins
  (`V/imgsensor/src/mt6768/camera_project/k69v1_64/camera_hw/imgsensor_cfg_table.c:59-62, 76-79`).
- Levels (`imgsensor_cfg_table.c:114-156`, `platform_power_sequence`): front on = EN low, SEL low;
  front off = EN high, SEL high. Ultrawide on = EN low, SEL **high**; off = EN high, SEL low.
- When: at every sensor power-on and power-off, before the sensor's own power sequence
  (`V/imgsensor/src/common/v1_1/imgsensor_hw.c:225-232`).
- The clock pin is the same pad for both, GPIO108 in function 1 (CMMCLK2): `SDT:1407-1447`
  (`camera1_mclk_*@gpio108`, `pinmux = <0x6c01>`) and `SDT:1461-1492` (`camera2_mclk_*@gpio108`). The
  vendor selects the state per sensor at power-on (`camera_hw/mclk/mclk.c:125-170`); as both states
  are the same pad and function, nothing has to change when the camera changes.

So: GPIO3 low = switch on, GPIO4 low = front, high = ultrawide, GPIO108 = clock for whichever is
powered. The switch is passive for us otherwise (no driver, no supply of its own in the vendor
tables).

### Mainline model: `video-mux` + `gpio-mux` (`dts/merlin-cam-csi2-mux.dtso`)

```
ov13b10_merlin 4-0036 :0 --> 0: csi2-mux :2 --> 2: 1a040000.csi (seninf) :5 --> CAMSV@1a051000
s5k4h7 2-002d         :0 --> 1:
```

- `/mux-controller-cam-csi2`: `gpio-mux`, `mux-gpios = <&pio 4 GPIO_ACTIVE_HIGH>`; state 0 = front,
  1 = ultrawide. The driver sets the GPIO low when it probes (`L/drivers/mux/gpio.c`,
  `GPIOD_OUT_LOW`) and leaves it as it is when idle (no `idle-state`).
- `/csi2-mux`: `video-mux` (`L/drivers/media/platform/video-mux.c`), ports 0 and 1 from the sensors,
  port 2 to the seninf. The entity name is the node name.
- `front_out`, `uw_out`, `seninf_in_front` get new `remote-endpoint`s; the seninf endpoint keeps its
  lane properties.
- The GPIO4 hog of the camera overlay is switched off with `status = "disabled"` (gpiolib walks
  available child nodes only), the GPIO3 hog (switch enabled) stays. The vendor disables the switch
  when neither camera is on; we keep it enabled, as the working front camera has it today.
- Both drivers are built into the running kernel (`CONFIG_VIDEO_MUX=y`, `CONFIG_MUX_GPIO=y`,
  `CONFIG_MULTIPLEXER=y`). `CONFIG_OF_OVERLAY` is off, so the overlay is applied at build time with
  `fdtoverlay`, like the others.

`scripts/build_dtb.sh` applies the overlay to the combined tree and `scripts/check_dtb.py` checks the
decompiled result: all 42 endpoints point at an endpoint that points back; mux port 0 <-> front,
port 1 <-> ultrawide, port 2 <-> seninf port 2 with the lanes unchanged; mux control on GPIO4 active
high; GPIO4 hog disabled, GPIO3 hog kept; exactly one device selects the clock pin. All PASS
(`out/dtb/build.log`). When the camera overlay itself is next rewritten, the cleaner form is to
delete the GPIO4 hog and `pins-mclk` of `cam_front_pins` there instead of overriding them.

### Does the seninf accept a mux as its source? Yes, without a code change (read, not run)

- The async match is by endpoint: `S/:1314` takes the seninf's own endpoint and matches whatever
  device owns the remote end.
- `mtk_seninf_notifier_bound` (`S/:1404-1470`) does not look at what the subdev is: it calls
  `v4l2_create_fwnode_links_to_pad(sd, pad 2, IMMUTABLE | ENABLED)` and stores the remote pad. The
  mux maps port 2 to pad 2 (`get_fwnode_pad_1_to_1`), a source pad.
- Stream start: `v4l2_subdev_enable_streams(source, pad, BIT(0))` (`S/:994`). The mux has no
  `enable_streams`, so the core falls back to `s_stream` (`L/drivers/media/v4l2-core/v4l2-subdev.c`
  around 2395-2435); the mux's `s_stream` calls the active sensor's `s_stream`
  (`video-mux.c:117-141`), which every sensor driver here has.
- Link frequency: the seninf asks its source for it only to compute a clock divider that the MT6768
  path does not write (`stock_6768_values`); from the mux it gets an error and the result 0, as it
  does not use it. The PHY and CAMSV drivers do not look at the source.
- Pad dependence: the seninf has `has_pad_interdep` by routing, so the mux and its sensors are part
  of a running pipeline only while seninf pad 2 streams.

### What changes for the async notifier and the links

- The mux registers its own sub-notifier for the two sensors. The seninf's notifier completes, and
  **the `/dev/v4l-subdev*` nodes of all cameras appear, only when front and ultrawide have both
  bound.** `camera-up` therefore has to load `s5k4h7` with this tree (the replacement does), and a
  failed ultrawide probe takes the nodes of every camera away, exactly as a failed main or macro
  probe already does in the combined tree.
- The links sensor -> mux are created **disabled**, and the mux pads start as 1x1 Y8. So after
  loading, nothing streams on pad 2 until one link is enabled and the mux input has the sensor's
  format. Without that the front camera would regress; `camera-up` selects the front camera at
  the end for this reason.
- Enabling a link is what moves GPIO4 (`video-mux.c:74-95`). A second link cannot be enabled while
  one is active (`-EBUSY`), so the order is: other link off, own link on.
- A link cannot be changed while seninf pad 2 streams (media core, non-dynamic link). Front and
  ultrawide can never stream together; either of them together with depth / main / macro can.

Commands (what `camera-test`, `camera-photo` and `camera-up` now do, for the ultrawide):

```
media-ctl -d /dev/media0 -l '"ov13b10_merlin 4-0036":0 -> "csi2-mux":0 [0]'
media-ctl -d /dev/media0 -l '"s5k4h7 2-002d":0 -> "csi2-mux":1 [1]'
media-ctl -d /dev/media0 -V '"s5k4h7 2-002d":0 [fmt:SGRBG10_1X10/3264x2448]'
media-ctl -d /dev/media0 -V '"csi2-mux":1 [fmt:SGRBG10_1X10/3264x2448]'      # output pad follows
media-ctl -d /dev/media0 -V '"1a040000.csi":2 [fmt:SGRBG10_1X10/3264x2448]'
media-ctl -d /dev/media0 -V '"1a051000.camsv":0 [fmt:SGRBG10_1X10/3264x2448]'
```

### One owner for the clock pin

Today the front sensor node muxes GPIO108, the ultrawide node cannot (one pin, one owner), and the
ultrawide therefore has a clock only after the front driver has bound: the cause of tonight's dead
i2c2. In the mux tree **the `csi2-mux` node owns the pin** (`pinctrl-0 = <&cam_csi2_mclk_pins>`,
GPIO108 CMMCLK2). `video-mux` is built in, the pin group is applied when the device probes at boot,
long before any sensor module is loaded, and it does not depend on which sensor drivers are loaded
or in which order. The front sensor node gets a new group with its reset pin only
(`cam_front_rst_pins`, GPIO109); the ultrawide node keeps its reset-only group. The old front
group had `pinmux` only (`HDT:1870-1880`), so splitting it loses no pin property. Each sensor driver
still switches the clock itself (`CAMTG2`), the pin only lets it out.

Not chosen: a hog-style `pinctrl-0` on the pin controller node. It works too, but the combined tree's
`pinctrl@10005000` has no `pinctrl-0` today, and the mux node is the device the pin logically belongs
to.

### If the mux is not wanted

The boot-time choice that exists already: `hw_port/cam_uw_macro/dts/merlin-cam-uw-swap.dtso` (ultrawide
linked instead of front, GPIO4 hog high, clock pin on the ultrawide node), built by
`cam_uw_macro/scripts/build_dtbo.sh` as `merlin-camera-uw*.dtb`. One tree per camera, a reboot to
change.

## 3. Phase detection stream of the main sensor

### What it takes

With `pdaf_off=0` the S5KGM1 sends a second stream in the same frame: virtual channel 1, data type
0x30, 620 x 736 (`V/imgsensor/src/mt6768/s5kgm1sp_mipi_raw/s5kgm1sp_mipiraw_sensor.c:202-206`, entry
[2] of `SENSOR_VC_INFO`, used at 5361-5366; structure in `V/imgsensor/inc/kd_imgsensor_define.h:818-850`).
Our receiver passes every long packet to the MUX, so the CAMSV sees extra lines and raises its
size error.

The vendor kernel holds no code for this: `V/imgsensor/src/common/v1_1/seninf.c` only maps the
registers and switches clocks; the camera HAL writes them from user space. What it writes is in the
stock register dump taken with this sensor streaming (`camera_port/stock_dumps/rear_s5kgm1`, read
with `camera_port/scripts/dump_show.py`):

| register (block SENINF3 at +0x2000) | stock value | meaning |
|---|---|---|
| `SENINF_CSI2_DI` +0xA3C | `0x03C101AC` | selector 0: VC 0, DT 0x2B (RAW10); selector 1: VC 1, DT 0; selector 2: VC 1, DT 0x30; selector 3: VC 3, DT 0 |
| `SENINF_CSI2_DI_CTRL` +0xA44 | `0x00030003` | selectors 0 and 2 enabled (VC and DT compare on) |
| MUX0 control +0x0D00 | `0xA6DF8180` | source 8: the image, selector 0 |
| MUX3 control +0x3D00, size +0x3D14 | `0xA6DFA080`, `0x026C02E0` | source 0xA: the phase detection stream, 620 x 736 |

With the front sensor streaming both DI registers are 0. The register names and bit layout are
from MediaTek's own later driver (`camera_port/refs/aiot-5.15/seninf/mtk_seninf_reg.h:778-814`): the
four selectors are {VC[1:0], DT[7:2]}, {VC[9:8], DT[15:10]}, {VC[17:16], DT[23:18]}, {VC[25:24],
DT[31:26]}; `DI_CTRL` has one VC-enable bit (0, 8, 16, 24) and a two-bit DT-enable field (1, 9, 17,
25) per selector. The values match the vendor sensor table field by field, which is what makes the
layout believable.

Our MUX already uses source 8 (`SENINF_MIPI_SENSOR`, `S/:66`), the one stock uses for the image.

### What is implemented (small, off by default)

`drivers/mtk-isp/mtk_seninf.c` + `mtk_seninf_reg.h`, diff `drivers/mtk-isp/seninf-di-filter.diff`,
module `out/mtk-seninf.ko`. The copy starts from the source the installed module was built from
(`camera_port/drivers/mtk-isp/mtk_seninf.c` and `mtk_seninf_reg.h` have the same md5 as
`/src/camera/build-srv/mtk-isp/`), so the diff is the only difference:

- New module parameter `di_filter` (bit mask of inputs, writable at run time, default 0).
- With the bit of an input set, each stream start writes `SENINF_CSI2_DI` = selector 0 {VC 0, the
  data type of the format: 0x2A / 0x2B / 0x2C / 0x2D for 8 / 10 / 12 / 14 bit}, selector 2 {VC 1,
  DT 0x30}, and `SENINF_CSI2_DI_CTRL` = `0x00030003`, just before the CSI-2 software reset that the
  driver already does. For 10 bit this is exactly the stock pair `0x03C101AC` / `0x00030003`
  (computed and compared offline).
- With the bit clear nothing is written, as today; if an earlier stream had set the filter, the two
  registers are written back to 0 once.

Use: `echo 2 > /sys/module/mtk_seninf/parameters/di_filter` (bit 1 = input 1 = main), then
`echo N > /sys/module/s5kgm1/parameters/pdaf_off`. Test `cam_integ_test.sh pdaf`.

Not known until tested: whether these two registers alone make source 8 deliver selector 0 only
(stock also has `SENINF_CSI2_HS_TRAIL` +0xA40 = 0x1b and the per-MUX settings; our MUX settings were
taken from the same stock dump for the front camera, where DI is 0). The risk of trying is small:
the default path is untouched, and the test ends by restoring `pdaf_off=1`, `di_filter=0`.

### What is not implemented

Capturing the phase detection stream itself. It needs a second seninf MUX with source 0xA routed
to a free CAMSV (stock uses MUX3), which in this driver means the streams API and a second route
from one sink pad; the driver has it switched off (`media-ctl -R` unavailable). It is also of no use
before there is software that turns phase data into a lens position. For photos the contrast sweep
of section 4 is enough.

## 4. Focus coil of the main camera

### Part, address, supply

- Driver IC: **Dongwoon DW9800W**. `/k/kernel/arch/arm64/configs/merlin_defconfig:170-173` enables
  `CONFIG_MTK_LENS_DW9800WAF_SUPPORT`, `CN3927AF_SUPPORT`, `DW9714VAF_SUPPORT`. Only the first is in
  the main camera's list (`V/lens/main/main_lens.c:102-105`); the other two are compiled into the
  `main3` list (`V/lens/main3/Makefile:41,45`, `main3_lens.c:96,100`), the macro slot. The main list
  also carries drivers that are always compiled (DW9718T, AK7371, BU64xx, DW9714 ...), and the HAL
  picks one by name at run time, which the kernel source does not show. So DW9800W is the part the
  board configuration adds for the main camera, not a certainty: the probe's read-back decides.
- Address: 7-bit **0x0C** on i2c2. `V/lens/main/common/dw9800waf/DW9800WAF.c:30`
  (`AF_I2C_SLAVE_ADDR 0x18`, 8-bit form), stock tree `camera_main_af@0c` under i2c2 (`SDT:3583-3588`).
- Supply: PMIC **vldo28 at 2.8 V**. `V/lens/main/main_lens.c:290-296` (`regulator_get(…, "vldo28")`),
  `:341-342` (2.8 V), `:349` (enable), `:356` (5 ms wait); stock tree `cam0_vcamaf-supply` (`SDT:4958`)
  = phandle 0x9a = `ldo_vldo28` (`SDT:2265-2267`). The fingerprint reader's diagnosis used the same
  rail; 2.8 V suits both.
- Registers (`DW9800WAF.c`): init `{0x02,0x01} {0x02,0x00} wait {0x02,0x02} {0x06,0x40} {0x07,0x60}`
  (`:151-153`); position = 10 bits, written as `{0x03, high, low}` (`:91-92`), read from 0x03 / 0x04
  (`:82`); release writes `0x02 = 0x01` (`:337`).

### Mainline driver

`L/drivers/media/i2c/dw9719.c`, compatible `dongwoon,dw9800k`: the same register map (0x02 control
= 0x02, 0x06 = SAC mode << 6, 0x07 = prescale, 0x03/0x04 position 0..1023). With
`dongwoon,sac-mode = <1>` and `dongwoon,vcm-prescale = <0x60>` it writes the vendor's three values.
`CONFIG_VIDEO_DW9719` is off in the running kernel, so it is built out of tree from a copy
(`drivers/vcm/`, `scripts/build_modules.sh`, `out/dw9719.ko`); it needs `v4l2-cci.ko` of
`camera_port` loaded first, like the sensor drivers.

Changes against mainline (`drivers/vcm/dw9719.diff`), all because of this phone's I2C situation (no
NACK reported, an absent chip returns made-up bytes (0x0000 for the ultrawide's ID tonight), and one transfer to a chip that does not answer has
left i2c2 dead until reboot):

1. **Read-back at probe.** The DW9800 has no ID register and mainline binds without reading
   anything. The copy reads 0x06 and 0x07 back after writing them and fails the probe (`-ENODEV`)
   unless they return 0x40 and 0x60; it logs `read back: control …, mode …, prescale …, position …`.
   `verify=0` turns the failure into a warning, for the case that the chip is there but one of the
   two registers does not read back.
2. **5 ms between enabling the supplies and the first transfer** (vendor `main_lens.c:356`); mainline
   sends at once.
3. **Optional second supply `vio`**, pointed at `vcamio` in the overlay: the 1.8 V I/O rail of the
   camera bus is then up while the coil driver is active, even when no sensor on i2c2 is powered.
   Assumed useful (bus pull-ups or the idle sensors' pads may hang on that rail), not known to be
   needed.

Kept from mainline: the first write after power-on is a write of 0x02 = 0x00 that mainline calls
"expected to fail" on other models. The vendor sends two writes to 0x02 at the same point
(`DW9800WAF.c:152`), which suggests the DW9800W answers there; the vendor code would not show a
missing acknowledge, so this is an assumption. It matters most if vldo28 ever gets a second
consumer that keeps it on: the chip then stays in its shutdown mode between uses, and every
power-up of the coil starts with exactly the transfer mainline expects to fail. In the combined
tree nobody else references vldo28 today (`HDT`: phandle 0xd8 has no user).

How the driver behaves, which the test tool has to respect: the coil is powered only while its
`/dev/v4l-subdev` node is open; a `focus_absolute` write while nobody holds the node is stored but
not sent; one second after the last close the driver ramps the lens to 0 and powers down. So
`v4l2-ctl -d <node> -c focus_absolute=N` on its own does nothing lasting. `camera-photo` opens the
node, keeps it open for the whole run and sets the position through it.

### Device tree (`dts/merlin-cam-main-af.dtso`)

```
&i2c2 {
	main_vcm: actuator@c {
		compatible = "dongwoon,dw9800k";
		reg = <0x0c>;
		vdd-supply = <&mt6358_vldo28_reg>;      /* fixed to 2.8 V in the same overlay */
		vio-supply = <&mt6358_vcamio_reg>;      /* read by the copy only */
		dongwoon,sac-mode = <1>;                /* register 0x06 = 0x40 */
		dongwoon,vcm-prescale = <0x60>;         /* register 0x07 = 0x60 */
	};
};
&{/soc/i2c@11009000/camera@10} { lens-focus = <&main_vcm>; };   /* second stage only */
```

Two stages, because `s5kgm1.c:923` registers with `v4l2_async_register_subdev_sensor`: once the
sensor node has `lens-focus`, the sensor waits for the lens driver, and with it the whole media graph.

- `…-hw-af-id.dtb`, `…-hw-mux-af-id.dtb` (built with `AF_PROBE_ONLY`): the actuator node only. Proves the chip by the
  read-back; no camera depends on it; a failure costs nothing but possibly i2c2 until reboot.
- `…-hw-af.dtb`, `…-hw-mux-af.dtb`: with `lens-focus`. The lens appears as entity `dw9719 2-000c`
  with its own subdev node. `dw9719.ko` must then be in the camera module directory; `camera-up`
  loads it after the sensors.

`check_dtb.py` confirms in the decompiled trees: actuator at 0x0c on i2c2, `vdd` = `ldo_vldo28` fixed
at 2.8 V, `vio` = `ldo_vcamio`, the two properties, `lens-focus` present or absent as intended.

### Test

`camera-photo main OUT.jpg --focus-sweep 0:1023:64`: finds the exposure once with the lens in the
middle, then takes one frame per position at that fixed exposure and prints the sharpness of each
(gradient energy of the green plane in the central half of the frame, divided by the squared mean,
so that brightness does not count), writes the sharpest frame, and says PASS when the sharpest
position is at least 1.2 times the least sharp one (exit code 4 otherwise). `--focus N` takes one
photo at a fixed position. Phone test: `cam_integ_test.sh af`.

The threshold 1.2 and the settle time (50 ms plus the stream start, far above the ramp of the
driver) are choices, not measurements. A scene without detail, or one entirely beyond the hyperfocal
distance, gives a flat curve whatever the lens does: the test needs a detailed object at a known
short distance (section 9).

## 5. Flash LED / torch

- Vendor driver: `flashlights-led191` (`merlin_defconfig:168-169`), which only toggles two pinctrl
  states, `hw_ch0_high/low` and `hw_ch1_high/low` (`V/flashlight/flashlights-led191.c:75-78`). Channel
  0 is used for every duty except 1, channel 1 for duty 1 (`:165-171`); on / off at `:199-217`,
  optional timeout by hrtimer `:285-299`. Never both pins high.
- Pins: stock tree `flashlights_led191` (`SDT:4983-4993`): channel 0 = GPIO152, channel 1 = GPIO153.
  So the LED driver IC is a two-pin part (enable / torch and flash inputs) switched by plain GPIOs;
  no I2C, no PMIC channel. Which IC it is, and which pin is the high-current input, is not in the
  kernel source.
- Mainline today (`HDT`): a `gpio-leds` LED `white:torch` on GPIO152, with GPIO152 and GPIO153 both
  muxed as outputs low. The live test saw the GPIO go high and low; whether light came out was not
  judged.

Decision: **the sysfs LED is the right interface for now**, and `camera-photo --flash` uses it
(`/sys/class/leds/white:torch/brightness` = max before the exposure search, 0 afterwards, also when
the tool fails). Without an ISP every photo takes several frames over a second or more, so the light
has to be continuous anyway; a V4L2 flash subdev's strobe timing would buy nothing. A V4L2 flash
subdev would need `CONFIG_V4L2_FLASH_LED_CLASS` (off) and a flash-class driver for a two-GPIO part
(`leds-sgm3140` is the mainline one of that shape, `CONFIG_LEDS_SGM3140` off; it wants an enable and
a flash GPIO and a supply) plus `flash-leds` on the sensor nodes; worth doing only for libcamera.
GPIO153 is left alone: driving the second input without knowing the IC could mean an unlimited
flash current pulse held on.

Proof without eyes: `cam_integ_test.sh flash` takes the main camera at a fixed short exposure with
the torch off and on and compares the green mean.

## 6. Kernel configuration

Nothing is needed for what is delivered. Used and already set: `CONFIG_VIDEO_MUX=y`,
`CONFIG_MUX_GPIO=y`, `CONFIG_MULTIPLEXER=y`, `CONFIG_LEDS_GPIO=y`, `CONFIG_PM=y`, `CONFIG_DEBUG_FS=y`.

Worth enabling at the next kernel build (then the out-of-tree copies and the `-D` flags in the
Kbuild files can go):

- `CONFIG_V4L2_CCI_I2C=y` (selects `CONFIG_V4L2_CCI`): today `v4l2-cci.ko` is built out of tree.
- `CONFIG_VIDEO_DW9719=m`: the focus coil driver. Our three changes would still have to be carried
  as a patch for as long as the mainline I2C driver serves i2c2.
- Only if a V4L2 flash subdev is wanted: `CONFIG_V4L2_FLASH_LED_CLASS`, `CONFIG_LEDS_SGM3140`.

## 7. Phone tests, in order

Copy `scripts/phone/cam_integ_test.sh`, `tools/camera-test`, `tools/camera-photo` into one directory
on the phone (plus `out/dw9719.ko` for step 6); run as root. Each step ends in
`RESULT <step>: PASS` (exit 0) or `FAIL` (exit 1).

1. **Current combined tree, nothing new installed.** `cam_integ_test.sh pre` (read only), then
   `cam_integ_test.sh photo main`, `photo macro`, and `photo front`, `photo depth` as the regression
   check of the new tool. Needs light on the cameras. Pass: `PASS main: 2 test pattern frames`,
   `PASS main: picture /tmp/main.jpg, green mean NN` with NN between 25 and 90; then look at the
   picture. Fail: `camera-photo rc …, green mean …` (in a dark room: "the scene is darker than the
   longest allowed exposure can show").
2. **Flash**, same boot: `cam_integ_test.sh flash`, with a sheet of paper about 30 cm in front of the
   rear cameras in a dim room. Pass: `PASS torch on makes the picture brighter (a -> b)` with b more
   than 1.3 a, and `PASS torch off again after the run`.
3. **Mux tree**: RAM boot `out/dtb/…-hw-mux.dtb` with the replacement `camera-up` and `s5k4h7.ko`
   (`hw_port/cam_uw_macro/out/`) in the camera module directory. `camera-up` must print `sensor 2-002d: s5k4h7` and
   `csi2-mux: front camera selected`. Then `cam_integ_test.sh pre` (shows the links and GPIO4), and
   `cam_integ_test.sh mux`. Pass: six lines `PASS round N uw|front: 2 frames, GPIO4 hi|lo`,
   `PASS uw frame 9987840 bytes`, `PASS front frame 16423680 bytes`, `PASS depth still streams`.
   Fail examples: `no 'csi2-mux' in the media graph` (ultrawide or front did not bind: see dmesg for
   `s5k4h7`), `round 1 uw: rc 3` (no frames: the switch did not move or the clock is missing).
   Then `cam_integ_test.sh photo uw` with light.
4. **Phase detection filter**: install `out/mtk-seninf.ko` in the camera module directory (default
   behaviour unchanged), reboot or reload, `cam_integ_test.sh pdaf`. Pass: five PASS lines, the
   third being `pdaf_off=0, di_filter=2: 4 frames`. A FAIL on that line only means the two registers
   are not enough; the first, second and last lines must pass in any case.
5. **Focus coil, chip check**: RAM boot `out/dtb/…-hw-af-id.dtb` (or `…-hw-mux-af-id.dtb` if the
   mux tree passed step 3), cameras up as usual, `dw9719.ko` NOT in the camera
   module directory. `cam_integ_test.sh af-id`. Pass: `PASS i2c2 alive`, the dmesg line
   `dw9719 2-000c: read back: control 0x.., mode 0x40 (written 0x40), prescale 0x60 (written 0x60),
   position N` (mode and prescale are what counts), `PASS dw9719 bound to 2-000c`, `PASS i2c2 alive` again. Fail: `dw9719 did not bind`
   with the read-back line showing what came back (all zeros = no chip answered at 0x0C); if the
   second `i2c2 alive` fails, the bus is dead until reboot and the coil driver must not be installed.
6. **Focus sweep**: only after step 5 passed. RAM boot `…-hw-af.dtb` or `…-hw-mux-af.dtb` with
   `dw9719.ko` in the camera module directory; `camera-up` must print `focus coil 2-000c: dw9719`.
   Phone fixed, a detailed object (printed text) 20 to 30 cm in front of the main camera, more
   detail far behind it. `cam_integ_test.sh af`. Pass: 16 lines `focus NNNN: sharpness …`, then
   `focus sweep: sharpest at N, X times the least sharp position: PASS`. A second run with the
   object at about 1 m should put the sharpest position at a lower N.

The focus steps come last because they are the only ones that can cost the bus.

## 8. Live checks needed (read only unless said)

- Black level of main, macro, uw: lens covered, `camera-photo main /tmp/x.jpg --exposure 1000
  --gain 32 --raw /tmp/x.raw`, then the mean of the 16-bit values of `/tmp/x.raw`. Expected about 64;
  if not, change `black` in `CAMS`.
- `cat /sys/class/leds/white:torch/max_brightness` (expected 1).
- After step 3: `grep "pin 108 " /sys/kernel/debug/pinctrl/*/pinmux-pins` should name the `csi2-mux`
  device as owner; `cam_integ_test.sh pre` prints it.
- `cat /sys/kernel/debug/regulator/regulator_summary | grep -A3 -E "vldo28|vcamio"` while a focus
  sweep runs: both rails enabled with the lens as a consumer.
- Whether 8-bit output works on the main / macro / uw paths: `BITS=8 camera-test main 2 2`; if it
  does, `camera-photo --bits 8` halves the data per frame.

## 9. Steps only the user can do

- Light on the rear cameras for every `photo` step and the flash step (the phone lying face down
  shows them nothing).
- Flash step: a sheet of paper about 30 cm in front of the rear cameras, room dim; say whether the
  LED was seen to light.
- Focus step: the phone fixed, a detailed object at a known distance (20 to 30 cm, then about 1 m).
- Looking at the pictures: colours plausible, which camera is which, sharpness.

## 10. Risks

- **i2c2 and the coil driver.** If nothing answers at 0x0C with vldo28 and vcamio on, the first
  transfer may leave i2c2 dead until reboot (main and ultrawide sensors unusable until then). Hence
  the staged test with every sensor already identified and the chip check before `lens-focus`.
- **A second consumer on vldo28** (for example a fingerprint node) would keep the coil driver IC
  powered and in shutdown mode between uses; the first transfer of each power-up is then one that
  mainline expects to fail on some models, which is the pattern that kills i2c2. Re-test step 5
  whenever a tree adds such a consumer.
- **The mux tree changes what probes at boot.** `gpio-mux` and `video-mux` are built in and probe
  before `camera-up` and its guard flag; they touch GPIO4 and the pin mux of GPIO108 only, but the
  first boots of that tree should be RAM boots.
- **`lens-focus` couples the graph to the lens.** With it, a lens driver that does not bind leaves all
  cameras without subdev nodes. Do not put `…-af.dtb` on the permanent boot before step 6 passed.
- **The mux couples front and ultrawide.** With the mux tree a failed ultrawide probe leaves all
  cameras without subdev nodes. The clock pin no longer depends on the load order, which removes
  the known cause, but i2c2 with the mainline driver stays fragile.
- **Anything that uses the front camera without the tools** (GStreamer, libcamera) finds the mux
  between sensor and seninf: it needs the link and the mux format. `camera-up` sets both for the
  front camera once; a later `camera-test uw` leaves the mux on the ultrawide.
- **Coil left powered.** If a program keeps the lens node open, the coil draws current continuously
  (up to about 100 mA at the far end of the range). `camera-photo` closes it in every exit path.
- **Torch left on.** `--flash` switches off in a `finally` block; a killed process (SIGKILL) leaves
  it on. GPIO152 is the torch input, so this is the low-current mode, but it is heat and battery.
- **`di_filter`** writes two receiver registers whose layout comes from a later MediaTek driver and
  one stock dump. Off by default; a wrong guess shows as no frames on the main camera until the
  parameter is cleared.
- **Sharpness test verdict** depends on the scene; a FAIL with a flat curve on a blank wall says
  nothing about the lens.

## 11. Proven against assumed

| Item | Status |
|---|---|
| Unpack, demosaic, colour for all five formats, 8 and 10 bit | proven offline on synthetic frames (`test_camera_photo.log`) |
| Exposure search works with each driver's control ranges | proven against a model sensor with the drivers' limits (`test_camera_photo_flow.log`); control names and ranges read from the driver sources |
| Bayer order main, uw | seen in the test pattern pictures of the earlier phone tests; macro order from its driver only |
| Black level main, macro | assumed 64; uw 64 from its test pattern picture |
| Mux overlay applies, every endpoint pair, hog, pin owner | proven on the decompiled merged tree (`out/dtb/build.log`) |
| seninf works with a mux as source, sub-notifier behaviour, link rules | read in the sources, not run |
| GPIO4 polarity, GPIO3 enable, clock pin | vendor source and stock tree; front half proven by the working front camera, ultrawide half by the earlier swap-tree test |
| Tools issue the right mux commands in the right order | proven offline (`test_camera_test_mux.log`, flow test) |
| `di_filter` values equal the stock register values | proven by computation (`0x03C101AC`, `0x00030003`); effect on the stream unknown |
| Coil driver IC and address | vendor configuration and stock tree; confirmed only by the read-back on the phone |
| The DW9800W acknowledges the first write after power-on (and in shutdown mode) | assumed from the vendor's init sequence |
| `dw9719.ko`, `mtk-seninf.ko` | compile and link, vermagic matches, `W=1` clean; never loaded |
| AF overlay: node, supplies, properties | proven on the decompiled merged trees |
| Sharpness measure separates sharp from blurred, independent of brightness | proven offline on synthetic patterns; threshold 1.2 is a choice |
| `scripts/phone/cam_integ_test.sh` | `photo` and `mux` branches run against stand-ins for `camera-test` / `camera-photo` (pass and fail paths); `pre`, `flash`, `pdaf`, `af-id`, `af` syntax-checked only (they read `/sys`) |
| Torch = GPIO152 through `white:torch` | tree and earlier GPIO test; that light comes out is not confirmed |
