# Phone tests of the agents' deliverables (orchestrator's log)

All tests by RAM boot (`mainline_boot/boot_emmc.sh` with `KERNEL=out/srv/Image.gz DTB=…`), kernel
`7.4.0-rc5-next-20261203mt6768-srv1+`, `boot` partition unchanged. Kernel logs: `mainline_boot/logs/24…31`.
All tests below ran between 00:36 and 01:00 Kyiv time on 2026-12-12 (the section headings give the order, not clock times).

## I2C driver `hw_port/i2c` (first build), bus i2c4

- Tree `…-camera-i2c-i2c4.dtb`, `insmod i2c-mt6768.ko`, then the camera drivers: both sensors bound
  (chip IDs read through the new driver), front and depth streamed 30 frames each.
- `i2c_vnd_test.sh -b 4`, three runs on two boots (`hw_port/i2c/test_runs/`): steps 1-4 PASS every time
  (EEPROM 0x51 content through FIFO, DMA, long read; absent address fails with ENXIO in about 10 ms;
  20 loops of NACK then reference).
- **Root cause of the missing NACK proven** by the knob sweep: with `irq_sel=0` (CONTROL bit 7 clear,
  as mainline) the NACK is lost; every other knob alone keeps it. With the mainline code path
  (`legacy=1`) the absent read returns `00 00 00 00`.
- FAIL, same in all runs: one timeout at address 0x22 during the `i2cdetect` scan (irqs=0,
  start=0003, dbg=022e); and 0x52 answers besides 0x50/0x51 (probably a real chip, not judged).
  After `legacy=1` or `ack_irq=1` the bus stayed dead until reboot. Sent back to the agent.

## Fuel gauge `hw_port/gauge`

`insmod mt6358_fg_lite.ko` on the running system: `SWCID 0x5820 FGADC0_DSN_ID 0x5500 FGADC_CON0 0x2329
FGADC_CON1 0x0000 BM_TOP_CKPDN_CON0 0x21e4 FGADC_RST_CON0 0x0000`; time counter 2 per second;
`fg_test.sh load` PASS, `check` PASS (voltage 4.364 V, current -15 mA with the charger `Full`,
temp 30.8 C, capacity 95 % = OCV table), `count 45` PASS (counter -191 uAh against integral -189 uAh;
little charge moved, so weak). Not done: `unplug` (needs the user), a run while charging, the rested
anchor. Not installed permanently yet.

Side finding: the battery sits at 4.36 V with the charger float at 4.1 V and status `Full`: it was
charged above the float before the float was lowered and now drains at about 15 mA.

## Ultrawide S5K4H7 and macro GC02M1 `hw_port/cam_uw_macro`

- ID tree: `s5k4h7 2-002d: chip ID 0x487b`, `gc02m1 4-0037: chip ID 0x02e0`. So i2c2 works on
  channel 1 (base + 0x100) with the mainline driver. Front and depth still streamed.
- Macro tree: 1600x1200, 2000 bytes per line through CSI0B -> seninf pad 3 -> CAMSV@1a053000
  (`/dev/video1`). Test pattern: every frame md5 4c3fbdf70692, picture
  `camera_port/captures/2026-12-12_macro_gc02m1_test_pattern.png` (correct colours, RGGB right).
  Two rounds depth / macro / front / macro: all rc 0. Depth + macro at once 150 frames each: rc 0.
  Front + depth + macro at once, 150 each: rc 0, no kernel error line. Real scene: frames arrive
  (camera faces the table, not looked at).
- Ultrawide tree (front camera replaced): 3264x2448, 4080 bytes per line, `/dev/video3`. Pattern 2
  = colour bars, picture `…_ultrawide_s5k4h7_test_pattern.png` (GRBG right). Frames of the pattern
  differ by at most 2 LSB on 8.6 % of the pixels over the whole frame (sensor dither, my reading; not
  link errors). Two rounds depth / ultrawide: rc 0. Pattern 1 is "Solid color" in this driver.

## Main S5KGM1 `hw_port/cam_s5kgm1`

- Probe-only tree: `s5kgm1 2-0010: chip ID 0x08d1`, second read `0x08 0xd1`, idle frame counter 0xff,
  runtime-suspended, regulators released.
- Full tree, defaults: sensor streams (frame counter moves) but CAMSV@1a052000 raises
  `irq error 0x10000` (IMGO_ERR) and delivers nothing; the error mask of `mtk_camsv50_irq` fired for
  the first time ("64 error interrupts in a row: masked").
- With `pdaf_off=1` (the phase-detection stream on virtual channel 1 switched off in the sensor):
  frames arrive, 4000x3000, 5000 bytes per line, `/dev/video2`, no error. Picture
  `…_main_s5kgm1_test_pattern.png` (8 clean bars, GRBG right). Three rounds main / front / depth: all
  rc 0, 30 interrupts each. Main + front + depth at once, 150 frames each: 30.04 fps, rc 0, no
  kernel error line.
- `init_mode=1` and `init_mode=2`: **not judged.** Those runs took 2.1 s with 0 interrupts, the
  signature of a dead bus (every sensor write -110 until reboot); mode 2 never ran on a live bus and
  mode 1 may only be where the bus died. init_mode 0 is the one that is proven.
- `v4l2-ctl` returns 0 when STREAMON fails, so the test scripts must judge by the interrupt count.

## Still to test

NFC / IR / fingerprint ID (`hw_port/nfc_ir_fp`), display and touch (`hw_port/display`), the I2C
rebuild, GPS/FM (agent still working), one tree with all cameras, then the permanent install.

## NFC, IR, fingerprint `hw_port/nfc_ir_fp` (tree `…-camera-nfc-ir-fp.dtb`)

- NFC chip: `nfc_test.sh chip` PASS. CORE_RESET answered, IRQ line follows every step; notification
  `60 00 0a 02 00 20 04 05 00 a4 01 10 36`: NCI 2.0, NXP chip type 0xa4 (SN100T), ROM 0x01, firmware
  10.36; CORE_INIT status OK (33 bytes). So i2c3 works on channel 1 too.
- NFC kernel stack (`nxp-nci_i2c`, built in): `nfc0` registered, powered up, polled 30 s with mask
  0xde: no tag (nobody held one). No "PLL didn't lock" line. XO_NFC: `DCXO_CW00 = 0x4ee5: mode=3
  en_m=0`.
- IR: `rc1` = `pwm-ir-tx` = `/dev/lirc1`. Measured at the pin (GPIO12): carrier 38011 Hz, duty 51 %,
  NEC frame pulses 578 us, spaces 546 / 1673 us, 34 pulses, 68.1 ms. Clock source field
  `infracfg_ao+0x410 = 0xffffffff`. Whether the LED emits: needs the user (another phone's camera).
- Fingerprint: both ID reads return all ff (Goodix register 0, FPC register 252): no answer. Not
  followed up.

## Screen: it works (measured with the front camera)

`10_readonly.sh` (output in `hw_port/display/test_runs/`): connector On, CRTC active, KTD3137 ID 0x18,
registers as expected, fault flags 0. Then, with the front camera at fixed exposure (12379 lines,
gain 15.5x, 8-bit frames, mean of all 13 million pixels) looking at the lit room's ceiling:

| Screen state | Camera mean (4 or 3 repeats) |
|---|---|
| white picture, backlight 2047 | 193.97, 193.98, 193.98, 193.97 |
| white picture, backlight 0 | 192.87, 192.85, 192.86, 192.88 |
| backlight 2047, white picture | 193.91, 193.94, 193.95 |
| backlight 2047, black picture | 192.84, 192.85, 192.87 |

Single colours against black (camera Bayer planes, GRBG): red picture raises the red plane by 0.68
and the others by under 0.1; green raises green by 0.76; blue raises blue by 0.89. So the panel shows
the framebuffer content with the right colours and the backlight is on. This is an indirect proof
(light reflected by the room); the user's eyes have not confirmed it. The display agent's six
candidate patches are not needed for a picture.

## Touchscreen `hw_port/display` (in-tree driver built as module)

Firmware: stock `novatek_ts_fw.bin` copied to `/lib/firmware/nt36672a_tl065fvxm03_01.bin`.
`50_touch.sh load intree`: all partitions uploaded, `Detected 1080x2340 touchscreen with 10 max
touches`, driver bound to `spi0.0`, input device `input4` / `event4`, interrupt `mt-eint 1`
registered (count 0: nobody touched). Touch events need the user's finger (`50_touch.sh events`).

## Combined tree `…-connsys-lpreset-hw.dtb` (`hw_port/build_hw_dtb.sh`), 01:00 to 01:06 Kyiv

Front, depth, main (port 1), macro (port 3) linked; ultrawide present but not linked; NFC node.

- First try, sensors loaded with `s5k4h7` before `ov13b10_merlin`: the ultrawide probe read chip ID
  0x0000 (it needs the clock pin that the front sensor's node muxes) and failed; **after that one
  failed read every write to the main sensor on i2c2 timed out (-110) until reboot**. So with the
  mainline I2C driver a single transfer to a chip that does not answer kills i2c2. The new I2C driver
  has to take i2c2 before the cameras can be called robust.
- Second boot, order `v4l2-cci, ov13b10_merlin, ov2680, s5kgm1 pdaf_off=1, s5k4h7, gc02m1, phy,
  seninf, camsv`: all five sensors bound, `nxp-nci_i2c` bound. Two rounds front / main / depth / macro,
  30 frames each: 8 of 8 rc 0 with 30 interrupts. Four cameras at once, 300 frames each: 30.04 fps,
  all rc 0, 300 interrupts each, no kernel error line. Afterwards `cam` domain off, no camera regulator
  in use, 35-38 C. NFC chip check PASS in the same boot.

## I2C module, scan timeout narrowed (01:07, tree `…-camera-i2c-i2c4.dtb`, first build of the module)

With the front camera streaming (rails on): `i2cdetect 0x20..0x2f` 1 timeout at 0x22; `0x22` alone
three times: plain NACK, no timeout; `0x08..0x21`: none; `0x23..0x2f`: 1 timeout at 0x23; full scan
twice: 1 timeout each at 0x22. After the stream ended (rails off) the same commands gave no timeout at
all. So it is not a fixed address and happens only while the camera rails are on. Sent to the I2C
agent. Trace file `hw_port/i2c/test_runs/run4_scan_split.trace.txt` holds only the rails-off repeat
(markers, no transfers with a timeout).

## Step 1 installed on the phone, no `boot` write (01:08 to 01:13)

New on the Debian rootfs: `/usr/local/sbin/hw-up` + `hw-up.service` / `hw-up.timer` (95 s after
boot; groups `gauge` and `touch`, each with its own guard flag in `/var/lib/hw-up/`), modules in
`/usr/local/lib/hw/<release>/{gauge,touch}/`, touch firmware
`/lib/firmware/nt36672a_tl065fvxm03_01.bin`, `backlight-dim.service` (brightness 200 of 2047),
`/usr/local/bin/sound-setup`, `camera-test` exit code 3 when fewer frames arrive than asked,
`hwstat` gauge line, `hwlog` columns `gauge_pct`, `gauge_mA`.

Plain reboot: back in 49 s; at 106 s `running`, 0 failed units, boot_try 0; cameras bound by the
timer; `gauge: 95 %`; `touch: bound to spi0.0` (input device present); backlight 200; front / depth /
front 30 frames each PASS. Guard flag test for `gauge`: with the flag present the loader prints "not
loading" and returns 0 PASS. Battery maker ID channel 521 mV = NVT window (492-544), the profile in
the tree. Not tested: a hang during a `hw-up` load (the guard logic is the same as the camera one,
which was tested with a flag left in place, not with a real hang).

## GPS and FM `hw_port/gps_fm` (01:22 to 01:25, permanent boot)

Installed `gps_drv.ko`, `fmradio_drv.ko` (plain, the `.ko.gz` files are not seen by this Debian's
depmod) in `/lib/modules/<release>/extra`, tools `stpgps_bridge`, `fmtool` in `/usr/local/bin`.
`pre`: all PASS. `gps`: FAIL: `/dev/stpgps` exists, open fails: `WMT-CORE: ops for type(2) not
found`, `GPS_open: WMT turn on GPS fail!`. `fm`: FAIL: `/dev/fm` exists, `mt6631_pwron: WMT turn on
FM Fail!`. Cause: our `wmt_drv` build has no function ops for GPS and FM. WiFi and Bluetooth stayed
up. Sent back to the agent. Log `mainline_boot/logs/36_gps_fm.dmesg.txt`. The two modules are still
loaded (idle) until the next reboot; they have no auto-load alias.

## Modem pre-check `hw_port/modem/precheck` (01:39, permanent boot, read-only)

`precheck.sh` ran, output in `hw_port/modem/precheck/test_runs/`. LC1: TF-A served the read call,
32 of 32 regions; only R8 (SSPM), R26 and R29 (our WiFi port) are set; the planned modem block
(0xAE000000 + 128 MiB) and shared block (0x76000000 + 64 MiB) are uncovered plain RAM: UNDECIDED,
experiment X1 decides. LC2: remap lock 0, all remap registers 0 (unlocked, unprogrammed); **the MD1
power domain is on in hardware** (SPM PWR_STATUS bit 0 set, MD1_PWR_CON 0x0d: reset released, not
isolated) although Linux lists it as off: nobody under our boot chain switches it off. Sent to the
modem agent (explain, give the power-down sequence, X1 kit, stage A kit without firmware).

## GPS and FM, second try with the rebuilt `wmt_drv` (01:41 to 01:46)

One-boot trial (`wmt_try.sh arm`, reboot): the trial `wmt_drv` (GPS and FM function ops added, the
only change) loaded, `wlan0` up, hci0 up, `running`, boot_try 0; the modprobe override removed
itself. Guarded tests:

- `gps` PASS: `WMT turn on GPS OK!`, firmware tick read three times and advancing (2373250,
  2406755, 2440306), function off again; the LNA step logs "get consys pinctrl fail" (no overlay
  yet), so the amplifier is off.
- `fm` PASS: `WMT turn on FM OK!`, chip id 0x6631 read from FM register 0x62, power-up sequence ok.
- `fmscan` (no headset): 206 steps, RSSI varies (the tool prints -246 to -294 "dBm": the unit is
  not right, the single read printed -110 dBm), no station marked: shows only that the tuner steps.
- `gpsraw`: 0 bytes in 20 s: the chip sends nothing until a host engine talks to it.
- WiFi and Bluetooth up after every test.

Not done: the rebuilt `wmt_drv` is not installed (the next boot uses the old one again); the overlay
with the GPS LNA pin and the FM antenna switch is not tested; no position, no FM sound.

## Fingerprint diagnosis `fp_diag.sh` (01:50, RAM boot of `…-hw-fpdiag.dtb`)

Log `hw_port/nfc_ir_fp/test_runs/fp_diag.run1.log`. Steps 0 to 4 PASS: pins GPIO25-28 in SPI2
function, rail `vldo28` at 2.8 V switches off and on at the PMIC, the controller's CS / clock / MOSI
reach the pads, reset follows. Step 5 FAIL: **nobody drives MISO** (reads 00 with pull-down, ff with
pull-up) for both the Goodix and the FPC ID read. Everything the vendor kernel does is done and the
reader stays silent: not connected, broken, or powered by something the vendor kernel does not show.
Open question for the user: did the reader work under the stock system? Not pursued further.

## Phone stopped in fastboot after the fingerprint session: my mistake, not a boot failure (01:52 to 02:08)

After `fp_diag` I rebooted the RAM-booted system about 30 s after its start. `boot_emmc.sh` gets
into fastboot by setting U-Boot's `boot_try` to 3 (`reboot-fastboot`), and only `boot-confirm.timer`
(40 s after boot) sets it back to 0. Rebooting before that leaves 3, so U-Boot stops in fastboot
again: no kernel was started and none failed. Checked afterwards: plain reboot from the permanent
system back in 49 s; RAM boot of the hw tree + plain reboot: back in 49 s; fpdiag tree without the
script + plain reboot: 49 s; fpdiag tree with the script + plain reboot (after 40 s): 56 s.
Rule: after a RAM boot wait until `fw_printenv -n boot_try` prints 0 before any reboot. Also seen:
`ramoops` has no backend although the tree reserves a `pstore` region, so a kernel that hangs
leaves no log (to fix with the next boot image). Second `fp_diag` run: same verdict (reader silent).

## Sensors `hw_port/sensors` (about 02:05 to 02:12)

- Self-check (permanent boot, read-only): stk3337 ID 0x5f, 38 lux; magnetometer ID `48 0c`, raw
  [-250, 222, -1480]; SAR at i2c1 0x28 answers ID 0x22 (0x23 expected); no barometer; PMIC
  AUXADC_IMP0/1 = 0003 / 0003, `batt_v` still times out.
- Motion sensor over spidev: WHO_AM_I 0x38 = **ICM-40607** (not a BMI160; that is why the bmi160
  driver read ID 0). After a soft reset: |a| = 9.925 m/s2 at rest (noise 0.011), gyro under 1 deg/s
  on all axes: PASS.
- Mainline `inv_icm42600` as modules, RAM boot of hw tree + `merlin-imu-icm42605.dtbo` +
  `merlin-mag-ak09918.dtbo` (`hw_port/sensors/test_runs/hw-imu-mag.dtb`): binds as fallback, IIO
  devices `icm42605-accel` / `-gyro`; accelerometer |a| = 9.738 m/s2 PASS (2 % lower than spidev);
  **gyro FAIL** (Z about 20 deg/s at rest, noisy). Sent back to the agent.

## USB host `hw_port/usb_host`, read-only pre-check (02:13, permanent boot)

`usb-host`, `usb-host-test`, `usbhost-reg` installed in `/usr/local/sbin` (also in the rootfs
overlay). `usb-host-test precheck`: PASS. Type-C chip WUSB3801 at i2c7 0x60 (ID 0x16), charger
SMB1351 at 0x55; port type dual, attached: source (the Mac); OTG regulator `smb1351-usb-otg-vbus`
present and disabled, wusb3801 is its consumer; VBUS reads 5135 mV; host side registered (`usb1`);
class drivers present (storage, UAS, CDC-ACM, HID, hub, CH341, CP210x, FTDI); OTG current limit
code 3 (vendor: 1 A). Both chip interrupts have count 0 so far. The host test itself
(`usb-host-test start 60`, then unplug the Mac and plug a plain OTG adapter with a device) needs
the user.

## Audio `hw_port/audio` (about 02:13 to 02:16, permanent boot)

- `dl_checks.sh earpiece`: KLOG, DAPM (earpiece), SoC pins, SoC AFE, PMIC digital, PMIC analog
  registers PASS; LINK "UNCLEAR" (data moves in the PMIC receiver).
- `earpiece_loop_test.sh`: FAIL: the built-in microphones hear no 2317 Hz tone at -40, -30, -20 dBFS.
- `dl_dc_test.sh earpiece`: measurement path ALIVE; **DL_DC: RESPONDS**: HSP/HSN move by +86 / -87 mV
  at 0 dB and +338 / -333 mV at 12 dB for a +-0.2 DC stream, reference pin still. So the DAC and
  the earpiece amplifier follow the stream; what is left is acoustic (too quiet for the mics, or
  the earpiece is not on HSP/HSN). Needs the user's ear.
- `mt6358_accdet.ko`: loaded, input device "MT6358 Headset Jack", `HEADPHONE=0 MICROPHONE=0`,
  cable No_device, both interrupts at 0 over 5 s; `ACCDET_CONTROL_RG` 0x700e at load, still 0x700e
  after the unit reset, 0 after the driver's own write. `acc_det` pin 1724 mV before the load,
  about 535 mV and falling right after. Plug and key tests need the user. Not installed (loaded
  until the next reboot).

## Camera integration `hw_port/cam_integ` (about 02:16 to 02:19, RAM boot of `…-hw-mux.dtb`)

New `camera-up` (prints `csi2-mux: front camera selected`): all five sensors bound.
- `mux`: three rounds ultrawide / front on the shared port without reboot, GPIO4 hi / lo, frame
  sizes 9987840 and 16423680 bytes, depth still streams: PASS.
- `photo front`: exposure search converged, green mean 43.7: PASS. `photo uw`, `main`, `macro`:
  test pattern frames PASS, real picture green mean 0.4 to 0.6 (the rear cameras face the table):
  not judged, needs light.
- `flash`: torch off 0.1, torch on 0.1: no difference; lenses against the table, so undecided
  whether GPIO152 lights the LED. Needs the user.
- `pdaf` (new `mtk-seninf.ko` with `di_filter`): `pdaf_off=1 di_filter=2` 4 frames; **`pdaf_off=0
  di_filter=2` 4 frames** (the filter keeps the phase detection stream out); `pdaf_off=0
  di_filter=0` fails as before (the 10 kernel error lines of this run); back to defaults 4 frames:
  PASS.
The new `mtk-seninf.ko` and `s5k4h7.ko` are now in `/usr/local/lib/camera/<release>/` (old seninf
kept as `/root/cam_integ/mtk-seninf.orig.ko`).

## Focus coil (about 02:19 to 02:23)

- RAM boot `…-hw-mux-af-id.dtb`: `dw9719 2-000c: read back: control 0x02, mode 0x40 (written
  0x40), prescale 0x60 (written 0x60), position 512`, bound; main sensor streams before and after
  (i2c2 alive): `af-id` PASS.
- RAM boot `…-hw-mux-af.dtb` (lens linked to the main sensor, `dw9719.ko` in the camera module
  directory): `camera-up` binds five sensors and the coil; `focus_absolute` 0..1023 settable and
  read back (0, 300, 600, 1023); main, front, ultrawide, depth, macro, main 30 frames each, no
  kernel error line. Focus sweep FAIL "sharpness does not change": nothing to focus on (lenses face
  the table): not judged, needs a scene.

## I2C module, second build, three buses (about 02:23 to 02:30, RAM boot of `…-hw-i2c-mch.dtb`)

`i2c-mt6768.ko` md5 63aa190b… drives i2c2, i2c3, i2c4; the four linked sensors and `nxp-nci_i2c`
bound on it. Outputs in `hw_port/i2c/test_runs/run5_bus{4,2,3}.txt`.

- Bus 2 (main camera streaming): steps 1 to 6 PASS, RESULT PASS. 20 reads from the unpowered
  ultrawide at 0x2d: 20 x NACK, the main sensor ID read works right after each: **the "dead until
  reboot" case does not happen with this driver.** `i2cdetect`: 10 50 51, 20 ms, no timeout.
- Bus 3 (NFC): steps 1 to 6 PASS, RESULT PASS; reference = the NFC chip's CORE_RESET answer.
- Bus 4 (front camera streaming): steps 1 to 5 PASS; step 6 FAIL: scans of absent addresses still
  hit timeouts (10 recoveries in the `-X` part), each recovered: the reference read works after
  every one. During a hang INTR_STAT is 0x80 and the pin sampler shows SCL low, SDA high.
  Without the camera rails this does not happen (run 4). Not fixed; it costs 2 s per hit and only
  when something probes an absent address on that bus while a camera is powered.
- Knob sweep on buses 2 and 3: the same as on bus 4: `irq_sel=0` loses the NACK, every other knob
  alone keeps it.
- Afterwards: main, front, depth, macro, main 30 frames each; `i2cdetect` on buses 2 and 3; main
  again 30 frames; NFC stack poll runs (no tag); no i2c kernel line.

## New `boot`: `boot-hw-perm.img` (about 02:30 to 02:42)

Tree `…-hw-perm.dtb` (`hw_port/build_perm_dtb.sh`: `-hw` + front/ultrawide switch + i2c2-4 on
`i2c-mt6768.ko` + IR pin; no lens link, IMU, GPS/FM pins, modem reservations). Installed first on
the rootfs: `camera-up`, `camera-test`, `camera-photo` of `hw_port/cam_integ/tools` (the loader
loads `i2c-mt6768.ko` itself when the tree asks for it), `i2c-mt6768.ko` in the camera module dir.

- RAM boot with the timers running: `running`, 0 failed; camera.timer bound five sensors and
  selected front on the switch; gauge and touch loaded; NFC bound; lirc1 present. Switch rounds
  PASS; each camera twice 30 frames PASS; three front photos (green mean 43.2) PASS; NFC stack polls;
  IR NEC frame 34 pulses 68.7 ms; four cameras at once 900 frames 8-bit (30.04 / 29.80 / 29.93 /
  30.03 fps) PASS; slow reader on main and macro PASS; no recover / -110 / irq error line. Once the
  `cam` domain read "on" 8 s after the soak with every device suspended; afterwards it went off
  after every kind of run (single, two, four at once, slow reader): not reproduced.
- `dd` to `boot`, read back md5 4ba0417a0c588c63a312fe734b8d1816 = image. One-shot trial: back in
  49 s, profile set back to `auto`; everything up by itself, five cameras 30 frames each. Plain
  reboot: back in 49 s, boot_try 0, `running`, 0 failed, the same eight loader lines, five cameras
  PASS, no I2C or camera error line.
- WiFi was down during the first RAM boot (only the 5 GHz network is configured, -98 dBm then; the
  last good hwlog sample was at 02:14); it was up again after the trial and the plain reboot.

## Motion sensor fixed and installed (about 02:43 to 02:58; times in this file from 02:05 on were
## corrected afterwards from the log file times, my first guesses were too late)

RAM boot `hw_port/sensors/out/hw-sensors-icm40607.dtb`, the agent's driver variant:
- R1 (`icm40607_quirks=0` = mainline behaviour): accelerometer clean, gyro 0.98 / 4.88 / 19.8 deg/s
  at rest: FAIL reproduced; switching any one of the stock settings back makes it clean.
- R2 (quirks 0x1f, the default): accel |a| = 9.946, gyro -1.02 / -0.33 / 0.59 deg/s, sd 0.04: PASS.
- R3 (spidev replay): mainline register state WRONG, stock values one at a time clean; the first
  one, temperature sensor on (PWR_MGMT0 0x2f -> 0x0f), already cures it: PASS.
- R4: SAR at 0x28: 0xfa = 0x22, but 0x14 = 0x00 (expected 0x28): second proof not given.

Installed: `merlin-imu-icm40607.dtbo` added to `build_perm_dtb.sh`; `hw-up imu` loads the three
modules from `/usr/local/lib/hw/<release>/imu/`. RAM boot of the new tree with the timers running:
all loader lines, `imu: icm40607-gyro icm40607-accel`, IIO check PASS, five cameras PASS. New
`boot-hw-perm.img` md5 ef5aeafedfe7cbba913c05e660060686 written and read back; one-shot trial back
in 49 s, profile `auto`; plain reboot back in 49 s, `running`, 0 failed, all loader lines, five
cameras PASS, accelerometer 9.96 m/s2. Previous image kept as `out/srv/boot-hw-perm-v1.img`
(4ba0417a…). WiFi was down after the plain reboot (5 GHz only, signal too weak); USB and
Bluetooth up.

## GPS vendor files (03:00 to 03:05, permanent boot, read-only on `super`)

`vendor_extract.py --list`: LP metadata ok (two identical slots); `system`, `vendor`, `product`,
`system_ext`, all ext4. Full run: 93 files copied (mnld, libmnl.so, MNL_Config.xml, GNSS HAL libs),
vendor fingerprint V12.5.4.0.RJOMIXM. Copied to `hw_port/gps_fm/vendor_files/`. Nothing mounted,
`super` opened read-only.

## Modem X1 and stage A (03:00 to 03:08; no modem firmware loaded, nothing transmitted)

- X1 (RAM boot of the hw-perm tree with `wifiport_shim.emimpu=0`): regions 26 and 29 left unset and
  read back unset; WiFi started, `wlan0` up, link connected; EMI_MPUS = 0 (no violation):
  **X1 VERDICT: OPEN**. Uncovered DRAM is reachable by other bus masters. That cuts both ways: a
  modem would reach its memory without a new `tee1`, but nothing would confine it either (all of
  RAM, the kernel's included). Stage B choice for the user: run it unconfined, or a new `tee1` that
  serves the modem regions. Files `hw_port/modem/x1/test_runs/`.
- Stage A (RAM boot of `…-hw-mdresv.dtb`: 0x76000000-0x79ffffff and 0xae000000-0xb5ffffff show as
  reserved, 3541 MiB left): `check` OK (domain on, remap zero, lock clear); `all` OK, 19 writes:
  MD1 domain off (MD1_PWR_CON 0x0d -> 0x112: reset held, isolated, clock off), remap BANK0/BANK4 =
  stock values, lock bit still clear. WiFi radio still scans, hci0 up. Precheck afterwards: LC2 GO.
- Plain reboot: back in 49 s; precheck shows the original state again (remap 0, MD1 on, 0x0d), so
  every stage A write is undone by a reboot. Files `hw_port/modem/stage_a/test_runs/`.
- Next is stage B (start modem firmware, NV from a copy): needs the user's yes, and a SIM card.

## WiFi cause (03:10)

The user reports the phone was open with the antennas not connected; they are reassembling it.
The Mac sees the same 5 GHz network at -72 dBm. The weak / dropping WiFi is explained by that, not by
our software. USB unplugged by the user at about 03:10; the phone was idle on the permanent boot.

## After reassembly with antennas (03:11 to 03:22)

- Two boots (03:11, 03:17) ended after 15 and 29 s with `logind: Power key pressed short. Powering
  off`: the user's press to switch the phone on reached Debian. Fix: `/etc/systemd/logind.conf.d/
  power-key.conf` (overlay too): short press ignored, long press powers off. logind reloaded,
  HandlePowerKey reads "ignore". Not yet tested by a real press.
- With antennas: 5 GHz link -82 dBm (before -90..-98), 2.4 GHz networks -68..-80 (before -81..-83);
  ping to the router 0 % loss, ssh over WiFi works.
- All loaders, five cameras, gauge 94 %, touch, IMU, NFC, Bluetooth: PASS.

## Phosh, then secondary CPUs stop starting (03:25 to 04:45)

- Screen sleep (`screen-idle`, backlight only, wake by touch / keys / power key): PASS by the
  user's test (backlight log 03:25-03:27). Now disabled because Phosh manages the screen; its
  `After=backlight-dim` made an ordering cycle with multi-user.target (boot hung in "starting",
  Phosh never started, systemd-resolved could not restart): removed.
- Phosh 0.46 (`phosh-core`, `gnome-console`, `kbd`, 341 packages) installed; before that
  NetworkManager set to unmanage all devices (`/etc/NetworkManager/conf.d/00-unmanaged.conf`, dns=none)
  and system suspend masked (`sleep.target` etc. + `sleep.conf.d/no-sleep.conf`). User `mobile`
  (uid 1000), PIN 1234 (ssh is key-only), dconf: no suspend, no lock, scale 2.5. Started by hand:
  renders on panfrost (screenshot of the lock screen).
- Then warm reboots fail: the kernel stops at secondary CPU bring-up ("CPU1: failed in unknown state
  : 0x0", log read from RAM through U-Boot `md.b` at __log_buf = 0xfa839ca8 with the image at
  0xf7c00000), the watchdog resets, boot_try reaches 3 -> fastboot. The same with the rescue
  ramdisk and with the base tree, so it is not Debian or Phosh userspace at that moment.
  `maxcpus=1` boots fine; onlining CPU1 by hand hung once; CPU6 by hand: "failed to come online",
  but SPM shows it powered (PWR_CON 0x80000005, status bit 22) with boot address 0x4ce0115c, and the
  BL31 code there looks intact. A full power cut (USB and battery out) cures it; a battery reconnect
  with USB still in did not.
- It came back after Phosh had run (twice: 03:36 and 04:31), and once a reboot needed three starts
  (93 s, boot_try 3 at login). Before Phosh: dozens of clean warm reboots. Not proven that Phosh is
  the trigger (reassembly and the packages installed with it are not excluded).
- CPU rail theory refuted: vproc12 reads 1006 mV in the failing state; a shutdown hook that raised
  the CPU OPP did not prevent a failure after powersave (hook removed again).
- Snapshot of the failing state (one core): `mainline_boot/logs/cpu1/`. Missing: the same registers
  in a healthy state after a power cut, to compare (CPC_FLOW_CTRL 0x0c53a814 reads 0x000B0000).
- Left for the night: RAM boot with `maxcpus=1` (hw-perm tree), all loaders, WiFi, cameras OK.
  Phosh disabled, default target multi-user. `boot` unchanged (boot-hw-perm.img).

## Cause of the CPU start failure found and fixed (12:09 to 12:45)

- Healthy snapshot after the user's power cut: SPM/MCUCFG registers equal to the failing state
  except for the CPUs that are on (`logs/cpu1/good_spm.txt`). Control: three plain reboots with
  Phosh never started: the FIRST one failed. So Phosh is not the trigger.
- MT6358 `TOP_RST_MISC` (0x14c) = 0x0205: RG_WDTRSTB_EN=1, RG_WDTRSTB_MODE (bit 1) = 0. SoC
  `WDT_MODE` = 0x15 (EXRST_EN on), so every reboot / watchdog reset goes to the PMIC as WDTRSTB, and
  with mode 0 the PMIC does not power-cycle the CPU rails. The bit is lost on battery removal (the
  user removed the battery at reassembly ~03:10; every warm reboot before that was fine).
- Test: in the failing state (one core), `pmic_rst.ko mode=1` (0x0205 -> 0x0207) and a plain
  reboot: back in 49 s with CPUs 0-7, no power cut. After that reset the register reads 0x0205
  again, so it must be set on every boot.
- Fix: `hw_port/pmic_rst/` (module, sets only bit 1 through the pwrap regmap, then refuses to stay
  loaded) + `pmic-cold-reset.service` (sysinit, every boot). Phosh enabled again, default target
  graphical. Three reboots each after Phosh had run: 52 / 57 / 52 s, boot_try 1, CPUs 0-7: PASS.

## Phosh integration (12:50 to 13:35)

- Touch missing after boot: the in-cell touch firmware only boots with the panel on, and Phosh had
  blanked it (idle 60 s) before hw-up (95 s) loaded the driver. Now `hw-up-touch.timer` at 45 s,
  waits for DPMS On; Phosh idle 120 s. Touch survives Phosh blank/unblank (event log). Stale
  `/var/lib/hw-up/imu.loading` from a failed night boot had blocked the IMU: removed.
- WiFi moved to NetworkManager (Phosh shows "no WiFi adapter" otherwise): keyfile with the hashed
  PSK (0600, not in the overlay), NM manages wlan0 only, networkd keeps usb0; scripted with
  rollback. Same address; survives reboot.
- Feedbackd: udev rule tags regulator-haptic as vibra (`90-merlin-feedbackd.rules`); one
  button-pressed event sent, not confirmed by the user. Torch: Phosh matches `*:torch`.
- iio-sensor-proxy installed; orientation and light pending the sensors agent.
- Audio UCM2 profile (hw_port/audio/ucm2): `ucm_test.sh check` 4x PASS (one -50 dBFS 1 s tone);
  installed; PipeWire: "Built-in Audio Speaker" default sink, "Internal Microphones" source,
  Loopback card disabled. Not heard by the user yet.
- USB cable unplugged by the user at 13:19; work continues over WiFi (`mainline_boot/wssh`).
- Sensors for Phosh (13:50): light sensor integration time was 0.74 ms (iio-sensor-proxy would
  busy-poll): udev rule sets 23.7 ms. Agent rule: ACCEL_MOUNT_MATRIX 0,1,0;-1,0,0;0,0,1 and polling
  mode. `rotation_test.sh check`: PASS (accelerometer face-up, light 422 lux), proxy 4 % CPU.
  Rotation itself waits for the user.

## tee1: TF-A with modem EMI MPU regions flashed (15:40 to 15:50)

- User's explicit yes (question dialog, 2026-12-12 ~15:40). Backup of the previous tee1 partition:
  device_backups/redmi/tee1_20261212/tee1_before_mdmpu.img (full 5 MiB, md5 93997cdf…; first
  2246368 bytes = atfsign.img ca496c43…).
- Written by dd from Debian, read back 784848ef… = hw_port/modem/tfa/out/tee1-mdmpu.img.
- reboot-fastboot: U-Boot fastboot in 39 s; fastboot continue: Debian running, CPUs 0-7, boot_try 0,
  no failed units, wlan0 connected, hci up, phosh active.
- precheck --with-emi-vio: r=28/30/31 exactly as FLASH_PLAN section 6 (apc0 0x00a00028, D1/D7
  forbidden, lock=0); r=8, 26, 29 unchanged; EMI_MPUS 0. Proves the new BL31 ran (not tee2).
- Way back: dd out/atfsign.img to tee1 (FLASH_PLAN 5a-5c).

## Modem stage B, run 1 (15:47 to 15:55), user consent of ~13:40 (new TF-A first, SIM inserted)

- RAM boot: perm tree + stage_a/mdresv.dtbo + stage_b/mdccci.dtbo
  (out/…-hw-perm-modem.dtb, bd75eb2e…; same 99-line change as the agent's -hw based tree).
  Both reservations present in /proc/iomem; all hardware up.
- `stageb.sh check`: ok, writes 0. RF/SIM rails (vpa vrf12 vrf18 vfe28 vsim1 vsim2) off as predicted.
- ccci_extract: ccci_fsd, ccci_mdinit, libccci_util.so found (/root/modem/vendor_files).
- nvcopy: nvdata 413 files, protect1 13, protect2 11, nvcfg fs=none; contents not opened.
- `start` (trace mode): load + CRC ok, 7 modules in, then Oops NULL deref in
  md_cd_clear_all_queue [ccci_cldma] in the ccci_fsm thread right after md_state 0->1, before
  any power-on. Modem firmware never ran (MD1 stayed off). Script stopped, consent file removed,
  rebooted to the permanent boot: healthy. Logs: hw_port/modem/stage_b/test_runs/run1_20261212/.
  Sent to the CCCI agent for a fix.
- Run 2 (15:58): the start command, rejected in the UI, still ran on the phone. Load ok, modules
  in, MD start ioctl and FSM command 1 processed, then no ccci output for 28 s; RCU stall with
  CPU 7 not answering the NMI (hard hang, likely a bus access in the power-on path); hardware
  watchdog reset at 15:59:20, back on the permanent boot. Logs: stage_b/test_runs/run2_20261212/.
  Sent to the CCCI agent (step markers in the power-on path).
- Google Chrome 159 arm64 (official .deb from dl.google.com) installed at the user's request.
- Fix after run 2 (agent): CCCI modules issued SMC 0x505 which our TF-A does not handle; its
  default case prints on the clock-gated UART and spins. All CCCI SMCs now stubbed; step markers.
- Run 3 (16:38): **modem firmware started and answered HS1.** Steps 01-49 all passed, md_state
  0->2->3, CCIF rxq1 12 messages, HS2 timeout at 70 s (trace mode, expected), stop ok, MD1 off.
  EMI_MPUS 0 afterwards (no violation: confinement held). Logs: stage_b/test_runs/run3_20261212/.
  Vendor ccci files (64) copied to hw_port/modem/vendor_files_ccci/. Next: stage C (NV service,
  HS2/READY), stage D (SIM and RF rails).
- 16:30-16:45 Phosh fixes: audio white noise in Chrome = PipeWire chose S32LE; WirePlumber rule
  52-mt6768-format.conf forces S16LE/48k (user: sound OK). Too quiet: amp 'Analog PCM Volume'
  0 -> 10 (+10 dB) in HiFi.conf (not yet confirmed by the user). Vibration: motor works by direct
  FF rumble (user felt it, /usr/local/bin/buzz.py); feedbackd finds the device and plays periodic
  effects, user confirmation of feedbackd itself pending. Auto-rotate: iio-sensor-proxy reports
  normal/left-up/right-up correctly, Phosh does not follow -> new hw-up-imu.service loads the IMU
  before phosh (enabled, takes effect at next boot, untested). Torch works (user).
- Runs 4-7 (18:13-18:40): NV served from the copy (mdfsd serve), mdrpcd, boot data, CCB headers,
  forced assert, RF pins in stock mode. Every run: HS1, 12 SIM hot-plug RPC queries answered,
  then silence; boot status 0x54430007 unchanged; no FS request; modem ignores the forced assert
  (no EE record). No EMI violation. RF rails never under modem control (hw1=0): no transmission
  possible. Logs: stage_b/test_runs/run4..run7_20261212/. Back on the permanent boot.
- Run 8 (19:00): SPM firmware running (r15=a8e) but every modem request mask 0; opened MDSRC/masks/CCIF events during the run: no change, HS1 only, VMODEM 0.6375 V throughout. Logs run8_20261212/.
- Run 9 (19:20): device-access violation AES_TOP_0 (0x10016000) by the modem appears right after start (aes22 0->1, vio word0 bit22); our TF-A forbids the modem that block, stock allows it. Fix: tfa/out/mdaes/tee1-mdmpu-mdaes.img (one devapc row as stock), awaiting user's yes.
- tee1 re-flashed 19:30 with tfa/out/mdaes/tee1-mdmpu-mdaes.img (0dc46cb1…; user's yes): EMI regions
  + modem access to AES_TOP_0 as stock. Boot healthy, EMI_MPUS 0. Way back: dd out/tee1-mdmpu.img.
- Run 10 (19:33): no AES violation; modem past the stall: 170 NV file ops served from the copy
  (NVRAM/NVD_DATA, NA77_005 on protect1/2), then a modem exception at 64 s (md_state 5, "wrong
  sequence number"), our EE dump path oopsed (memcpy on CLDMA registers). Logs run10_20261212/.
- Run 11 (19:50): EE dump fixed; modem's own assert record: mcu/common/driver/cl_hif/hif_secpccifdev/src/secpccif_dev.c line 170 (secure CCIF device): needs the secure CCCI/CCIF service of stock ATF. Agent designing a TF-A SIP handler. Logs run11_20261212/.
- Run 11b (20:17, mdaes image): secure PCCIF request INIT pending the whole run (pc rch bit0, pcd 00300101).
- tee1 re-flashed ~20:35 with tfa/out/mdpccif/tee1-mdmpu-mdaes-pccif.img (7a839cd8…; user's yes):
  EL3 PCCIF responder (off until armed), 0x505 subs 14/15, silent default SIP case, no runtime UART.
  Boot healthy, sip count 0x500a. Way back: dd tfa/out/mdaes/tee1-mdmpu-mdaes.img.
- Run 12 (20:39): responder armed but received no interrupt (irq0/irq1 0); same assert
  secpccif_dev.c:170. Sent to the agent (FIQ routing or a polled path). Logs run12_20261212/.
- tee1 flashed 21:00 with tfa/out/mdpccif2/tee1-mdmpu-mdaes-pccif2.img (580dd79f…; GICD EnableGrp0 fix + polled responder). Way back: tfa/out/mdpccif/…pccif.img.
- Run 13 (21:01): PCCIF answered by FIQ (5 AMMS requests cmd 1,2,3,3,4), **HS2 done, modem READY** (state 4), then modem assert mcu/common/modem/mml1/mml1_rf/mml1_rf_error_check.c:156 para0=0xc (RF not powered). Logs run13_20261212/.
- Run 14 (21:00): RAILS=all (RF rails vfe28/vrf18/vrf12 hw1=1 under modem control, RF pins mode 1)
  + PCCIF: **modem READY and stable** (>100 s). AT on /dev/ttyC0: ATI MTK2, AT+CGMR
  MOLY.LR12A.R3.MP.V98.P114 (2022/03/09); AT+CFUN=1 accepted, no crash; but +CPIN "SIM not
  inserted", +ESIMS: 0, CSQ 99,99, COPS/CREG 0. vsim1/vsim2 never enabled (sw only). Radio set
  CFUN=4, modem stopped. Logs run14_20261212/. AT helper: hw_port/modem/stage_b/at.py.
- Run 15 (21:15-21:35): RAILS=all + PCCIF=arm, READY. mdsimwatch: modem powers VSIM2 and clocks
  SIM2 (card in slot 2); slot 1 empty. ttyC0 is protocol 1 (SIM1) by default: AT+ESUO=5 selects
  SIM2 -> +CPIN: READY, +ESIMS: 1. AT+CFUN=1 -> **registered on LTE**, +COPS: 0,0,"25501",7,
  +CREG/+CEREG 0,1, CSQ 9. Data: AT+EDALLOW=1 then AT+CGACT=1,1 with APN "internet" -> context
  active, IPv4 10.217.x.x from AT+CGPADDR; CGCONTRDP error 5842, CGDATA="M-CCMNI" error 5389;
  IP on ccmni0/ccmni1: TX counted, no RX (binding cid->ccmni unknown). Radio CFUN=4, modem
  stopped. Logs run15_20261212/ (digit runs masked in dmesg copy).
- Run 16 (21:55-22:10): RIL strings extracted (runs/ril-strings.txt: EAPNACT, EIF ifst/ipadd, EPDN
  addr/ifst). SIM needs CFUN=4 first (SIM off at CFUN=0). mobile-data.sh up: EAPNSET/EAPNACT ok,
  +CGEV: ME PDN ACT 0, +EAPNINFO IPv4v6; EPDN=0,"addr" gives IPv4, CGCONTRDP=0 gives DNS;
  AT+EPDN=0,"ifst",20 times out, no +EIF/+EPDN new URC; ccci_raw_netd silent, write -> -321.
  IP on ccmni0/1: TX, 0 RX; CLDMA_AP irq count 9; net traffic counters 0. Logs run16_20261212/.
- Run 17 (22:00-22:25): mobile_mux.py. Probe: CMUX up, DLCI 8/7/9/45/44 open, nwcmd AT OK; after
  close-down plain AT on ttyC0 dead (modem restart needed) -> stop, fresh RAM boot. `up` over mux:
  SIM2 READY, LTE registered, EAPNACT ok, EPDN addr IPv4, CGCONTRDP DNS; EPDN ifst 20 no reply,
  no +EIF on any DLCI (also after AT+EIFCONFIG=1). Script bound ccmni0 anyway: ping 1.1.1.1 ->
  traffic(net) tx [22]4 4 (reached CLDMA), rx 0; CLDMA_AP irq 8; L2RISAR0 0. Teardown: EAPNACT=0,0
  ERROR. Logs run17_20261212/.
- Run 18 (22:50-23:05): mobile_mux.py with stock NetAgent init on DLCI 45 (AT+EIFCONFIG=3 OK;
  ENAPTRCONFIG/EIPSPI CME 100). **+EIF: 100, ifup** arrived on nwurc, answered "ifst","up" OK;
  +EIF mtu 1428; +EPDN: 0,"new",1,100,...; ifst 20 OK, ifst 4 -> update; rpc "remap ccmni0 Tx to
  HW queue0". ccmni0 bound and up; ping 1.1.1.1: tx 6 (CLDMA), rx 0; CLDMA RX q0 armed
  (SO_STATUS 1, cur==start 0x405ea000), RX irq status 0. Downlink still nothing.
  (Correction for run 17: EAPNACT=0,0 was OK; the ERRORs were late answers of held ifst 20.)
- Run 19 (23:00-23:20): **mobile data path works end to end.** EMI MPUS=0. +EIF ifup bound ccmni0.
  netprobe: DNS to operator DNS -> replies (22-119 ms), TCP SYN-ACK from VPS:22; ccmni0 rx 37 pkts
  / 23 KB, CLDMA RX ring 512 GPDs armed. +CSCON 0->1->0 follows traffic. Operator side is a walled
  garden: every HTTP -> 302 http://filter.ncnd.vodafone.ua/nf, HTTPS and SSH banner time out
  (handshake answered by the operator), ICMP no reply. So the SIM's data service is restricted
  (balance/plan/filter), not our stack. Modem-side CLDMA regs read as 0 (md=1). Logs run19_20261212/.
- 23:30-23:50 Modem made permanent. boot partition backed up (device_backups/redmi/boot_20261212/
  boot-before-modem.img, first 30941184 B = boot-hw-perm.img ef5aeafe), flashed
  boot-hw-perm-modem.img 13f75e34 (only dtb changed; +192 MiB no-map at 0x76000000/0xae000000;
  MemTotal 3896144 -> 3699908 kB). modem-pkg installed to /usr/local/lib/modem/<release>/.
  modem.service READY; mobile-data.service up (ccmni0, metric 700, WiFi stays default,
  DNS_ROUTE=0 set because the SIM is walled-garden); restart reused the CMUX session OK; stop
  deactivated the PDN. Enabled modem.timer + mobile-data.service; after reboot both came up by
  themselves (LTE 25501, -95 dBm). Rollback: dd out/srv/boot-hw-perm.img to boot, disable units.
