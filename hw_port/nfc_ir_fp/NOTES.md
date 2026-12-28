# NFC, infrared transmitter, fingerprint reader: Redmi Note 9 (merlinnfc), mainline Linux

Agent `nfc_ir_fp`, offline (no access to the phone). Written 2026-12-12 (Kyiv time).

**Parts A to C were written before any phone test.** Since then the orchestrator ran the tests
(`hw_port/TEST_LOG.md`): the NFC chip check passed (NCI 2.0, chip type 0xa4 = SN100T, firmware
10.36) and the kernel stack came up (no tag was held to it); the IR carrier measured 38011 Hz
at the pin; the fingerprint ID reads returned all `ff`. Part D follows up on the fingerprint
reader and has not run on the phone. Parts A to C are left as written; where they say
"unproven", check the test log.

Short names used for sources:

| Name | Path |
|---|---|
| stock DT | `camera_port/dts/stock_running.decompiled.dts` (device tree read from the running stock-based Android) |
| dumps | `device_backups/redmi/mainline_prep_20261211/info/` (`stock-i2c.txt`, `stock-spi.txt`, `getprop.txt`, `dmesg.txt`) |
| vendor | Docker volume `merlin_kernel_src`, `/k/kernel/...` (Xiaomi kernel for merlin) |
| mainline | Docker volume `mt6768_radio_src`, `/src/linux/...`; config `/src/out/linux-srv/.config` |
| running DT | `mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-camera.dtb` (md5 a4923aee…, the one `build.sh` applies the overlays on) |
| boot logs | `mainline_boot/logs/22_camera_timer_load.dmesg.txt`, `23_…` |

## What is in this directory

| Path | What |
|---|---|
| `dts/merlin-nfc.dtso` | i2c3 on, NFC chip node for the built-in `nxp-nci_i2c` driver |
| `dts/merlin-ir-pwm.dtso` | optional: only `input-enable` on the IR pin, so that the carrier can be measured on the phone; the IR node itself is already in the running DT |
| `dts/merlin-ir-pwm-26m.dtso` | opt-in experiment: PWM clock parent pinned to 26 MHz. Not in the default trees (see B.3) |
| `dts/merlin-ir-gpio.dtso` | alternative: IR LED through `gpio-ir-tx` (cross-check, not both at once with the PWM one) |
| `dts/merlin-fp-spidev.dtso` | spi2 + spidev + sensor rail, only to read the fingerprint sensor's ID (first test: no answer) |
| `dts/merlin-fp-diag.dtso` | diagnostic tree for the silent fingerprint reader, on the hw tree (part D) |
| `drivers/gpio-ir-tx/` | unchanged copy of mainline `drivers/media/rc/gpio-ir-tx.c`, built as a module (`CONFIG_IR_GPIO_TX` is off in the running kernel) |
| `drivers/merlin-probe/mt6768_pwm_clksrc.c` | module: prints (optionally sets) the PWM clock source field in infracfg_ao+0x410 |
| `drivers/merlin-probe/mt6358_xo_nfc.c` | module: prints (optionally forces on) the PMIC clock buffer that feeds the NFC chip |
| `tools/nfc_chipcheck.c` | chip-level NFC check over i2c-dev + GPIO, without the kernel NFC stack |
| `tools/nfc_poll.c` | tag polling through the kernel NFC stack (generic netlink), no library |
| `tools/irtx_measure.c`, `tools/mtk_pins.c` | carrier/timing measurement at the IR pin; pin mode printer (read-only `/dev/mem` on the GPIO block) |
| `tools/fp_id.c` | reads the Goodix and the FPC ID over spidev |
| `tools/fp_diag.c` | step-by-step electrical diagnosis of the reader (part D) |
| `tools/mt6768_pinconf.h`, `tools/mt6768_pinconf_tab.h`, `scripts/gen_pinconf.py` | input-buffer and pull decode of any pin, generated from the kernel's pin table |
| `scripts/build.sh`, `build.log` | builds everything in Docker; log of the last run |
| `test/nfc_test.sh`, `test/ir_test.sh`, `test/fp_id.sh` | the tests, to run on the phone as root |
| `test/fp_diag.sh` | the fingerprint diagnosis, one run, a verdict per step (part D) |
| `out/dtbo/`, `out/dtb/`, `out/modules/`, `out/bin/` | build results: overlays; the running DT with overlays applied (`…-camera-ir.dtb`, `…-camera-nfc-ir.dtb`, `…-camera-nfc-ir-fp.dtb`; "ir" there means `merlin-ir-pwm` only); three `.ko` (vermagic `7.4.0-rc5-next-20261203mt6768-srv1+`); five static arm64 tools |

Scratch in the volume: `/src/agents/nfc_ir_fp/build/`. Nothing outside this directory and
that scratch directory was changed.

---

## A. NFC

### A.1 What the chip is and how it is wired

| Item | Value | Source |
|---|---|---|
| Chip | NXP NCI controller. Family SN100 (SN100T/SN100U, NFC + embedded secure element) is **suspected, not read from the chip** | vendor `arch/arm64/configs/merlin_defconfig:440` `CONFIG_NFC_PN553_19A_DEVICES=y`; vendor `drivers/nfc/pn553-19a.c:120` log tag `"NFCC_SN100T"`, `:50` device name `"nq-nci"`, `:1476` match `"nq-nci"`; `pn553-19a.h:47-55` lists SN100T = 0xA4 among chip types; dumps `getprop.txt`: `ro.hardware.nfc_nci=nqx.default`; a public file list of the stock firmware contains `libsn100u_fw.so` and `sn100u_*.pnscr` (web, GitGud `boxdumps/redmi_merlin_dump`) |
| Bus | i2c3 (`i2c3@1100f000`), 400 kHz, SCL GPIO50, SDA GPIO51 | stock DT 3605-3628 (`scl-gpio-id = 0x32` :3613, `sda-gpio-id = 0x33` :3614, `clock-frequency = 0x61a80` :3627); dumps `stock-i2c.txt`: `3-0028 nq-nci` |
| Address | 0x28 | stock DT 3630-3632 (`nxp@28`); vendor `merlin.dts:231-246` |
| Interrupt | GPIO9, level high, pull-down | stock DT 3633 `nq-irq = <pio 9>`, 3634-3635 `interrupts = <9 4 …>`; vendor `pn553-19a.c:1302-1303` `IRQF_TRIGGER_HIGH`; vendor `drivers/misc/mediatek/dws/mt6768/merlin.dws:221` gpio9 `GPIO_NFC_EINT_PIN` input pull-down, `:65` eint9 `IRQ_NFC` level high |
| Enable (VEN) | GPIO159, active high | stock DT 3636 `nq-ven = <pio 0x9f>`; vendor `pn553-19a.c:1042`; `merlin.dws:1813` gpio159 `GPIO_NFC_RST_PIN` output low |
| Firmware download | GPIO17, active high | stock DT 3637 `nq-firm = <pio 0x11>`; vendor `pn553-19a.c:1051`; `merlin.dws:304` |
| Clock request | GPIO11 in pin function 1 (SRCLKENAI0), input, pull-down. Not a GPIO for a driver | stock DT 3638 `nq-clkreq = <pio 0x0b>`; vendor `pn553-19a.c:1064` (the parse of `nq-clkreq` is commented out); `merlin.dws:243` gpio11 `GPIO_NFC_SRCLKENAI_PIN` mode 1 |
| Clock | 26 MHz from the PMIC (MT6358) clock buffer XO_NFC (= XO_EXTBUF3). The vendor NFC driver does nothing about it: `clk-src` is absent in the stock DT, so the driver's clock code is skipped | vendor `pn553-19a.c:1059`; vendor `drivers/misc/mediatek/base/power/clkbuf_v1/mt6768/mtk_clkbuf_hw.c:386-421`; stock DT 5328 `mediatek,clkbuf-config = <2 1 1 2 0 0 0>` (third value: XO_NFC = 1 = software-controlled in the vendor's terms, `mtk_clkbuf_hw.c:121`) |
| Supplies | none in the stock DT node, none in the vendor driver | stock DT 3630-3640; `pn553-19a.c` has no regulator call. **Assumed always on.** `regulator_summary.txt` in the dumps is empty, so this cannot be checked offline |
| Secure element | `p61` on spi5 (dumps `stock-spi.txt`). Not touched | |

Power sequence in the vendor driver (the ioctl path that Android really used,
`pn553-19a.c:541-594`): off = firmware pin low, 10 ms, VEN low, 10 ms; on = firmware pin low,
10 ms, VEN high, 10 ms. The vendor's own chip check (`nfcc_hw_check`, `pn553-19a.c:741-917`:
CORE_RESET `20 00 01 00`, 30 ms, CORE_INIT `20 01 00`, chip type in the last four bytes of the
answer) is under `#if 0`, so it is a description of intent, not of code that ran.

### A.2 Does a mainline driver fit

Yes, as far as sources can tell: **`nxp-nci_i2c`**, already built into the running kernel.

- `.config`: `CONFIG_NFC=y`, `CONFIG_NFC_NCI=y`, `CONFIG_NFC_NXP_NCI=y`, `CONFIG_NFC_NXP_NCI_I2C=y`.
  **No config change and no module is needed for NFC.** (`NFC_ST_NCI_I2C`, `NFC_S3FWRN5_I2C`
  are off and not needed: the chip is NXP.)
- Driver: mainline `drivers/nfc/nxp-nci/i2c.c`: compatible `nxp,nxp-nci-i2c` (:359),
  `enable` GPIO (:298), optional `firmware` GPIO (:304), interrupt trigger taken from the
  device tree (:318-331). It reads a 3-byte NCI header, then the payload (:151-171), the same
  framing the chip uses.
- The binding (`Documentation/devicetree/bindings/net/nfc/nxp,nci.yaml`) lists `nxp,nq310`,
  `nxp,pn547`, `nxp,pn553`, `nxp,pn557`. SN100 is not listed. The NCI core handles the
  NCI 2.0 reset form that an SN100 uses (`net/nfc/nci/rsp.c:30-45`, `ntf.c:30-52`). (That the
  listed PN553/PN557 are NCI 2.0 parts too is from memory, not checked.) I found no public report of SN100 running with mainline `nxp-nci`:
  **unproven**. The overlay uses the generic `nxp,nxp-nci-i2c`.
- The firmware in the chip is the one stock Android left there; no download is planned and
  the firmware pin is held low. NXP's firmware-download mode is not used by any test here.

### A.3 Device tree fragment

`dts/merlin-nfc.dtso` (built: `out/dtbo/merlin-nfc.dtbo`). It enables i2c3 with the
application-processor channel base (`0x1100f100`, stock base + 0x100, see the rules: proven
on i2c4, **assumed** for i2c3; stock DT 3621 `ch_offset_default = 0x100` supports it), pins
GPIO50/51 function 1 with pull-ups, and adds:

```
nfc@28 {
	compatible = "nxp,nxp-nci-i2c";
	reg = <0x28>;
	interrupts-extended = <&pio 9 IRQ_TYPE_LEVEL_HIGH>;
	enable-gpios = <&pio 159 GPIO_ACTIVE_HIGH>;
	firmware-gpios = <&pio 17 GPIO_ACTIVE_HIGH>;
	pinctrl-0 = <&nfc_pins>;   /* GPIO9 in, pull-down; GPIO159, GPIO17 out; GPIO11 = SRCLKENAI0 */
};
```

The running DT has aliases `i2c3 = /soc/i2c@1100f000` and `spi2 = /soc/spi@11012000`
(checked in the merged tree), so Linux numbers the bus 3 and the device is `3-0028`. The test
script still looks the device up by its node name.

dtc prints ten warnings for this overlay (`reg_format`, `avoid_default_addr_size` and their
followers, in `build.log`). They come from the overlay fragment not knowing the cell sizes of
its parent (`/soc`, two address and two size cells). The merged tree has the right value:
`reg = <0x00 0x1100f100 0x00 0x100 0x00 0x11000300 0x00 0x100>`.

To use it, the overlay has to be merged into the device tree that `mainline_boot/bootimg_build.sh`
packs (the same way `camera_port/scripts/build_dtbo.sh` merges the camera overlay). I did not
touch `mainline_boot/`. For a first try without writing anything, `mainline_boot/boot_emmc.sh`
takes the tree from the variable `DTB` (read in the script, lines 6 and 10):
`KERNEL=out/srv/Image.gz DTB=<path>/out/dtb/…-camera-nfc-ir.dtb ./boot_emmc.sh`. I did not run it.

### A.4 The clock, the part most likely to need work

The chip needs 26 MHz from the PMIC buffer XO_NFC to run its RF part. How the buffer was
switched on stock is **inferred, and the sources do not agree**:

- For a hardware request path: GPIO11 is named `GPIO_NFC_SRCLKENAI_PIN` and is in pin
  function SRCLKENAI0, which goes to the PMIC wrapper; the wrapper has registers for exactly
  this (`DCXO_NFC_ADR0/WDATA0/ADR1/WDATA1`, pwrap+0x1A4..0x1B0, enable bit 0 of pwrap+0x190:
  vendor `mtk_clkbuf_hw.c:33-41, :66`). The vendor kernel never writes those address/data
  registers, it only prints them (:1123-1127), so if they are set, the stock preloader set
  them (it is still on the phone).
- For software control: the stock DT and the vendor code call XO_NFC "software controlled"
  (`clkbuf-config` third value 1; `mtk_clkbuf_hw.c:121` `CLK_BUF3_STATUS = CLOCK_BUFFER_SW_CONTROL`),
  yet the NFC driver never asks for the clock (`clk-src` absent), and the one place that
  would force it off for boards without NFC is under `#if 0` (:1521-1526). That reads as:
  the buffer is simply left in the state the preloader set, possibly always on.

Both readings end in "the preloader's setting decides". **What that setting is, and whether
it survives into mainline (TF-A, U-Boot and the mainline pwrap driver in between), is not
known.** The read in step 2 of the test answers the first half: mode 2 = hardware request,
mode 0 with enable 1 = always on, mode 0 with enable 0 = off.

Two ways it can show:

- `nxp-nci` prints `PLL didn't lock. Missing or unstable clock?` (mainline
  `drivers/nfc/nxp-nci/core.c:31, :101`) when the chip reports it. Then the chip is alive and only the
  clock is missing.
- The chip answers CORE_RESET and CORE_INIT (they do not need the RF clock) but never finds a tag.

`mt6358_xo_nfc.ko` reads the buffer state from the PMIC through the kernel's regmap (no
`devmem`): register DCXO_CW00 0x788, XO_EXTBUF3 mode bits 7:6 and enable bit 8 (vendor
`include/linux/mfd/mt6358/registers.h:342-344, :4420-4425`; modes 0 software, 1 baseband
enable, 2 hardware request, 3 co-buffer: `mtk_clkbuf_hw.c:83-86`). With `force_on=1` it does
what the vendor's `CLK_BUF_FORCE_ON` does (`mtk_clkbuf_hw.c:387-399`: clear the mode bits,
set the enable bit) and restores the old value at `rmmod`. That is the fallback if the
hardware request path is dead: buffer always on while NFC is in use. It does not touch the
pwrap register that the vendor code also clears (pwrap+0x190 bit 0); if the wrapper keeps
overwriting the PMIC register, the module's readback after a few seconds shows it.

### A.5 Known risks in the mainline driver on this phone

1. **No NACK on this bus.** `nxp-nci` retries a write after 110 ms when the first write fails,
   because the chip may be in standby (`i2c.c:70-75`). Here a write to a sleeping chip reports
   success, so the retry never happens and the command is lost; the kernel then waits its
   5 s timeout. `nfc_poll` prints that as "power up … Connection timed out". The chipcheck
   tool resends CORE_RESET once when no interrupt comes, to tell this case apart.
2. **Reset announcement.** NCI 2.0 chips may send a CORE_RESET notification by themselves
   after VEN goes high. The driver waits only 10-15 ms after VEN high (`i2c.c:53`) before the
   core sends CORE_RESET; a stray notification at the wrong moment can end the kernel's reset
   step early. Whether this chip does that is printed by chipcheck step 1.
3. **i2c3 channel base** assumed (above).
4. **Clock** (A.4).
5. **Level interrupt.** The overlay uses a level-high interrupt, as stock did. If the line is
   ever stuck high (chip holding an unread frame, or a wrong pull), the driver's handler runs
   again and again: each pass is a slow I2C read, so it is a busy thread, not a lockup. The
   chip check exits 3 ("PASS WITH A DOUBT") when the line does not follow, and the test script
   then leaves the driver unbound. The fallback is `IRQ_TYPE_EDGE_RISING` in the overlay (the
   driver's own default without a device tree, `i2c.c:318-331`).
6. The chip's own configuration (RF settings stock Android wrote from `libnfc-nxp.conf` at each
   start) is not sent by the mainline driver. The kernel's CORE_RESET asks for a configuration
   reset (`net/nfc/nci/core.c:162-168`). Reading simple tags (ISO 14443 A) normally works with
   chip defaults; range and exotic tag types may suffer. Not verified.

### A.6 Test

User-space tool: **Debian 13 has no packaged tool for the kernel NFC stack.** `neard`
(with `nfctool`) is not in trixie (checked with `apt-cache policy` in a `debian:trixie` arm64
container: no candidate). `libnfc-bin` 1.8.0 is there but drives its own USB/UART readers, not
kernel NFC devices. So the tag poll is `tools/nfc_poll.c` here: plain generic netlink
(family `nfc`), static binary, no dependency. Its netlink code was run in the build container
(family lookup and the "no nfc family" failure path, see `build.log`); the NFC commands
themselves were not run anywhere.

Copy `out/bin/*` and `out/modules/*` to `/root/nfc_ir_fp/{bin,modules}` on the phone, then
`test/nfc_test.sh`. Steps and what to expect:

1. `pins`: `mtk_pins 9 11 17 159 50 51`.
   Pass: GPIO9 mode 0 in; GPIO11 mode 1; GPIO17 and GPIO159 mode 0 out; GPIO50/51 mode 1.
2. `clock`: `insmod mt6358_xo_nfc.ko; rmmod …`, read-only.
   Prints `mt6358_xo_nfc: … DCXO_CW00 = 0x…: XO_NFC mode=M en_m=E`. Nothing to pass or fail;
   it is the reference for A.4. Mode 2 would mean the hardware request path is selected.
3. `chip`: looks up the NFC device (`3-0028`), unbinds it from `nxp-nci_i2c`, runs
   `nfc_chipcheck -b 3 -a 0x28 -e 159 -f 17 -i 9`, and binds the driver again only after a
   clean pass (exit 0; exit 1 fail, 2 could not run, 3 pass with a doubt). **This is the check that does not rely on NACK.** It proves the
   chip by two things a dead bus cannot produce: the interrupt line (GPIO9) goes high after
   the command and low after the answer is read, and the bytes are a valid NCI answer.
   - Pass: `IRQ (GPIO9) with the chip off: 0`, then `IRQ rose N ms after the write`, a line
     `CORE_RESET response, NCI 2.x form (status only)` plus `CORE_RESET notification: … NCI version 2.0,
     manufacturer 04` (04 = NXP), `NXP info bytes: chip type 0x.. (…)`, and at the end
     `PASS: the chip answered CORE_RESET (NCI version 2.0) and the IRQ line followed every step`.
     The chip type line is what settles "SN100 or not". (An NCI 1.0 chip would print the
     `NCI 1.x form` line instead; also a pass.)
   - Fail, nothing there: `FAIL: no interrupt after CORE_RESET: no chip at this address, chip not
     powered, wrong pins, or the bus is dead`.
   - Fail, bus data wrong: `FAIL: the interrupt line moved but the bytes read are not an NCI
     CORE_RESET response (40 00 .. 00): I2C data path broken?`
   - `PASS WITH A DOUBT`: valid answer but the interrupt line did not follow; look at pin 9
     (A.5 item 5). Step 4 is not run and the driver stays unbound.
4. `stack`: `nfc_poll -t 30`, hold a card or tag to the back of the phone (the antenna is
   expected around the camera block; assumed, try the whole upper half).
   - Pass: `device 0: nfc0, powered 0, protocols 0x…`, `device 0 is up (the chip answered CORE_RESET
     and CORE_INIT)`, `polling …`, then `TAG 0: protocols 0x..: mifare` (or `iso14443a` …),
     `SENS_RES (ATQA): 0x….`, `SEL_RES (SAK): 0x..`, `NFCID1 (UID): .. .. .. ..`, `PASS: 1 tag(s) found`.
   - Fail: `FAIL: no NFC device registered` (driver did not bind: see dmesg), `FAIL: power up of
     device 0: Connection timed out` (risk 1 or 2 above), `NO TAG within 30 s` together with
     `PLL didn't lock` in dmesg (clock: run `insmod mt6358_xo_nfc.ko force_on=1` and repeat).
   The UID of a bank card or a phone is random per touch; a plain tag or transport card gives
   a fixed UID, which is the better proof.

---

## B. Infrared transmitter

### B.1 How stock drives the LED

| Item | Value | Source |
|---|---|---|
| Driver type | PWM (not SPI, not GPIO bit-banging) | vendor `merlin_defconfig:429-430` `CONFIG_MTK_IRTX_SUPPORT=y`, `CONFIG_MTK_IRTX_PWM_SUPPORT=y`; stock DT 5314-5322 `irtx_pwm { compatible = "mediatek,irtx-pwm"; … }` |
| Pin | GPIO12, function 1 = PWM0; idle state GPIO mode, output low, no pull | stock DT 1312-1331 (`irtx_gpio_led_def` pinmux 0xc00, `irtx_gpio_led_set` pinmux 0xc01); vendor `merlin.dts:613-640`; `merlin.dws:254` |
| PWM channel | 0 of the SoC PWM block `pwm@11006000`, not inverted (LED on while the pin is high) | stock DT 5316 `pwm_ch = 0`, 5317 `pwm_data_invert = 0`, 3430-3436 |
| Carrier | made in software: the vendor driver builds a bit stream at 3 x carrier and shifts it out with the PWM block's memory mode at 26 MHz; default carrier 38009 Hz, duty 1/3 | vendor `drivers/misc/mediatek/irtx/mtk_irtx_pwm.c:48` (26 MHz), `:56-70` (memory mode, `CLK_DIV1`), `:78-82` (defaults), `:226-231` (`h_l_period = 26e6 * duty / (carrier * cycle)`), `:233-259` (pin to PWM, send, pin back to GPIO low), `:299-322` (carrier/duty ioctls) |
| Clock source | for memory mode the vendor selects the 26 MHz source in infracfg_ao+0x410 (2 bits per channel, the same value into bits 13:12): 0 = 32 kHz, 1 = 26 MHz, 2 = 78 MHz, 3 = "66M, topckgen default" | vendor `drivers/misc/mediatek/pwm/mtk_pwm.c:1131-1136`; `pwm/mt6768/mtk_pwm_hal.c:564-598`; `pwm/mt6768/include/mach/mtk_pwm_prv.h:81-82` |
| LED supply | `irtx_ldo` (a regulator of the MT6370 sub-PMIC, 2.8 V) is optional in the driver and **cannot exist on merlin**: all MT6370 options are off in the vendor config. So the LED supply is not switched by software: **assumed always on** | vendor `mtk_irtx_pwm.c:403-414, :115-131`; `merlin_defconfig:71-76`; stock DT 5493 |

### B.2 Which mainline driver

**`pwm-ir-tx` on top of `pwm-mediatek`. Both are already in the running kernel and already
in the running device tree**; nothing has to be written:

- `.config`: `CONFIG_RC_CORE=y`, `CONFIG_LIRC=y`, `CONFIG_IR_PWM_TX=y`, `CONFIG_PWM_MEDIATEK=y`.
- Running DT: `/irled { compatible = "pwm-ir-tx"; pwms = <&pwm1 0 1000000>; pinctrl-0 = <&ir_pins>; … }`,
  `ir-pins` = GPIO12 function 1, `pwm@11006000` (`mediatek,mt6768-pwm`, `mediatek,mt7622-pwm`)
  enabled. Source: mainline `arch/arm64/boot/dts/mediatek/mt6768-xiaomi-merlin.dts:81-87, :737-743, :989`.
  These values agree with the stock ones in B.1 (pin, function, channel, polarity).
- Boot logs 22 and 23 (lines 250-268) show it probing:
  `rc rc1: PWM IR Transmitter as /devices/platform/irled/rc/rc1` and `lirc1 … driver pwm-ir-tx
  registered at minor = 1, no receiver, raw IR transmitter`.

**This contradicts "the running system shows only rc-core loopback device"** in my task. The
likely reason: the loopback device is `rc0`/`lirc0`, and `ir-ctl` without `-d` opens
`/dev/lirc0`. The transmitter is `/dev/lirc1` in those logs. It is also possible that the
kernel now running differs from the one that wrote those logs. Live check 1 below settles it.
**Every `ir-ctl` call must name the device**; `test/ir_test.sh` finds it by driver name.

The mainline driver works differently from the vendor one: it programs the PWM for the
carrier (period = 1/carrier, duty 50 % by default) and switches it on and off for pulses and
spaces. The log line `TX will not be accurate as PWM device might sleep` means the on/off
switching is done from a sleeping context (`pwm-ir-tx.c:62-92, :202-204`), so pulse edges have
tens of microseconds of jitter. NEC, RC-5 and similar protocols tolerate that; whether a given
appliance does is for the user test.

### B.3 What can be wrong: the carrier frequency (hypothesis, not a finding)

`pwm-mediatek` computes the period from the rate of the clock `pwm1` in the clock tree
(`infra_pwm1` ← `pwm_sel`: mainline `clk-mt6768-infracfg.c:110-115`, `clk-mt6768-topckgen.c:274-278`,
parents `clk26m`, `univpll3_d4`, `syspll1_d8`). The mainline clock driver knows nothing about
the extra source selector in infracfg_ao+0x410 (B.1), and `pwm-mediatek` never writes it. Its
reset value is not in any source I have. If that field does not say "topckgen" (3), the PWM
block counts with a different clock than the driver assumes, and the carrier is off by the
ratio of the two clocks (for example 32 kHz selected: no usable carrier at all; 26 MHz
selected while the tree says ~62 or ~68 MHz: carrier about 2.5 times too low).
A phone camera cannot see this: a 15 kHz and a 38 kHz carrier look the same in a camera.

How to find out, in order:

1. `insmod mt6768_pwm_clksrc.ko` (read-only): prints
   `mt6768_pwm_clksrc: … infracfg_ao+0x410 = 0x…: pwm0=<32K|26M|78M|topckgen> …`. It goes through
   the infracfg_ao syscon regmap, which the kernel already uses all the time. **Never read the
   PWM block itself with `devmem`.**
2. `grep -E " (pwm_sel|infra_pwm1) " /sys/kernel/debug/clk/clk_summary`: the rate the driver
   computes with.
3. `irtx_measure` while sending (B.5): the carrier that really leaves the pin.
4. If they disagree: `insmod mt6768_pwm_clksrc.ko channel=0 src=3` (or `src=1` together with
   the opt-in `merlin-ir-pwm-26m.dtso`, which pins `pwm_sel` to `clk26m` so that both sides
   say 26 MHz), measure again. Whichever combination gives 38 kHz goes into the device tree or
   a small fix-up; that decision needs the measurement first.

`dts/merlin-ir-pwm.dtso` is optional and changes one thing: `input-enable` on GPIO12, so
that the pin can be measured through the GPIO input register. The PWM and its clocks stay as
the phone runs them today; the trees in `out/dtb/` contain only this one. The clock change
is separate (`dts/merlin-ir-pwm-26m.dtso`, built to `out/dtbo/` but in no merged tree),
because it changes what step 3 measures.

### B.4 Cross-check without the PWM block: `gpio-ir-tx`

`drivers/gpio-ir-tx/` + `dts/merlin-ir-gpio.dtso`: GPIO12 as a plain GPIO, carrier made by
the CPU with interrupts off. It does not depend on any PWM clock, so it separates "the LED
and its supply work" from "the PWM clock is wrong". Costs: it blocks one CPU for the length
of each transmission. Use it as a diagnostic, or as the fallback if the PWM route cannot be
made accurate. It disables the `pwm-ir-tx` node (both cannot own GPIO12); needs
`insmod gpio-ir-tx.ko` because `CONFIG_IR_GPIO_TX` is not set.

### B.5 Test with `ir-ctl`

`ir-ctl` is in Debian 13 package `v4l-utils` (1.30.1-1, checked in a trixie arm64 container:
`/usr/bin/ir-ctl`, options `-d`, `-S protocol:scancode`, `-s file`, `-c carrier`, `-D duty`).

`test/ir_test.sh` (as root on the phone):

1. finds the transmitter: prints every `/sys/class/rc/rc*` with its driver, picks the one
   whose `DRV_NAME` is `pwm-ir-tx` or `gpio-ir-tx`, runs `ir-ctl -d /dev/lircN --features`.
   Pass: the feature list contains ` - Device can send raw IR`, ` - Set carrier`, ` - Set duty cycle`.
   Fail: `FAIL: no rc device of pwm-ir-tx or gpio-ir-tx`.
2. `clock`: B.3 steps 1 and 2.
3. `measure`: `irtx_measure -t 3000` in the background, then `ir-ctl -d /dev/lircN -S nec:0x0408`.
   Pass: `CARRIER: 38000 Hz (…), duty 50%` within a few percent, and the pulse list starts
   with about `+9000 -4500`, followed by 32 pairs of about `+560 -560` or `+560 -1690` and a
   final `+560` (NEC frame; expect up to ±100 µs because of the sleeping PWM).
   Fail: `NO CARRIER …` or a carrier far from 38000 (clock source, B.3), or
   `NO SIGNAL: the pin did not toggle …` (nothing sent, or the input register does not follow
   the pad in PWM mode: then this tool cannot be used on this pin and only an external
   receiver can measure).
4. `./ir_test.sh blink`: ten bursts of 0.1 s on / 0.1 s off for the camera test.
5. `./ir_test.sh send nec:0x0408` (or any `protocol:scancode` `ir-ctl` knows): for a real
   appliance or receiver.

**What the user must do, and what it proves:** look at the top edge of the phone through
another phone's camera (front cameras usually have a weaker IR filter) during `blink`: a
violet-white flicker means the LED emits. It proves the LED, its supply and the pin, **not**
the carrier or the timing. For those: the `measure` step, or an IR receiver (a TSOP module on
any board, a USB IR receiver with `ir-ctl -r`), or simply an appliance that reacts to its
known code.

---

## C. Fingerprint reader: feasibility

### C.1 The sensor

The phone was built with **one of two sensors** and the software decided at boot:

| Item | Value | Source |
|---|---|---|
| Candidates | Goodix (GF3xxx family, chip-ID bytes `04/03 .. .. 25`) or FPC1022 (Fingerprint Cards, hardware ID 0x10xx) | stock DT 2954-2965 `compatible = "mediatek,fpc1022_irq", "mediatek,goodix-fp"`; vendor `merlin_defconfig:247-248` (both drivers built); vendor `drivers/input/fingerprint/goodix/gf_spi_tee.c:2113-2116` (ID test; on a miss it hands the SPI device to the FPC driver); `fpc/fpc1022_tee.c:90-92, :842-870` |
| Bus | spi2 (`spi2@11012000`), chip select 0, mode 0; CS GPIO25, MOSI GPIO26, CLK GPIO27, MISO GPIO28 (pin function 2) | stock DT 4073-4092 (`fpc_tee@0`, `compatible = "goodix,goodix-fp"`, `spi-max-frequency = 10000000`); dumps `stock-spi.txt`: `spi2.0 goodix-fp`; vendor `merlin.dts:261-322`; `merlin.dws:390` and the three entries after it |
| Reset | GPIO31, active low | stock DT 1197-1215 (pinmux 0x1f00, output high / low); `gf_spi_tee.c:370-373` |
| Interrupt | GPIO8 | stock DT 2958 `fpc,gpio_irq = <pio 8>`; `merlin.dws:58` eint8 `GOODIX_FP`, `:210` |
| Supply | PMIC LDO `vldo28`, 2.8 V, switched on by the driver | `gf_spi_tee.c:2060-2069` |
| Which one is fitted | **not known.** The dumps were taken on an Android 14 custom ROM where the fingerprint service was crash-looping (`getprop.txt`: `sys.init.updatable_crashing_process_name=vendor.fps_hal`; `dmesg.txt`: only its SIGSEGV lines), so no vendor property or probe line exists. The device name `goodix-fp` in `stock-spi.txt` comes from the device tree, not from detection | |

The stock firmware ships both stacks (public file list of the stock ROM: `libgf_hal.so`,
`gf_fingerprint.default.so`, and for FPC `com.fingerprints.extension`, `fingerprint.default.so`).
In both, the kernel driver only resets the chip, reads its ID and passes interrupts on; image
capture, calibration, the algorithm and the templates were in the TEE application, which is gone.

### C.2 Open implementations

- **libfprint** (Debian 13: `libfprint-2-2` 1.94.9, `fprintd` 1.94.5): drivers are for USB
  readers and a few laptop SPI ones. I listed the strings of the Debian library: it has an SPI
  transport (used by `elanspi`), `fpcmoc` and `goodixmoc` (USB match-on-chip devices, a
  different protocol and product class), and the NBIS matcher (`mindtct`/`bozorth3`). No
  FPC102x and no Goodix phone-sensor driver.
- **FPC**: Fingerprint Cards published a GPL kernel driver for the FPC1020 family that
  captures images in the kernel (`fpc1020_main.c`, `fpc1020_capture.c`, `fpc1020_common.c`;
  copies in old Android MSM kernel trees). Its chip table covers FPC1020A (0x020a), 1021A/B
  (0x021a/0x021b), 1150 (0x150a), 1140 (0x140b). **FPC1022 is not in it**: the command set
  (register read/write, capture, image read, finger-present query) is the family's, but the
  per-chip setup values (ADC gain/shift, pixel timing, image size) for the 1022 are not
  published anywhere I found.
- **Goodix**: public work exists only for laptop sensors: `libfprint-goodix-spi` (GDIX51C0),
  `OpenGoodixSPI` (GXFP5187/3287/51A0, no image yet), and the goodix-fp-dump project for
  USB models (that one from memory, not re-read). They show that the laptop protocol needs a
  firmware/config upload and, for many models, an encrypted channel. For the phone GF3xxx parts the kernel driver exposes
  only the ID read; the protocol lived in the TEE application. I found no open capture
  implementation for them.
- Search limits: three later queries (libfprint FPC SPI merge request, Goodix phone chip ID,
  the `sigfm` matcher) returned Google's captcha page, so by the rules I stopped searching.
  The statements above come from the pages read before that and from the Debian package
  contents; the absence claims are "not found", not "proven absent".

### C.3 Verdict

**It depends on which sensor this unit has. That takes one live read (C.5).**

- **FPC1022 fitted: feasible, as a convenience feature only, at real cost.**
  With: spidev or a small kernel driver, the FPC1020-family command set from the GPL driver
  as the base, the setup values for the 1022 found by experiment (start from the FPC1021
  ones), then a libfprint image driver over its SPI transport or a standalone enrol/verify tool.
  Cost estimate: 1 to 2 weeks until stable fingerprint images come out (the unknown setup
  values are the risk; it can also fail), then 2 to 4 weeks for enrolment and matching that
  is pleasant to use. The matching is the weak part: the sensor is small (well under 200 x 200
  pixels; exact size not verified here), and libfprint's NBIS minutiae matcher is known to do
  poorly on small images, so either many enrolment touches or a different matcher is needed.
  Security: matching in normal Linux, templates in a file, no TEE. Good for unlocking `sudo`
  or a screen through PAM/fprintd; not a security boundary.
- **Goodix fitted: not feasible at a reasonable cost.** No open capture protocol for this
  family, no register documentation, and the only reference is the stock TEE application
  (a signed binary for a TEE that no longer runs here). It would be a reverse-engineering
  project of months with an uncertain end, for the same convenience-grade result.
- Either way: the stock matching quality and its security (TEE-held templates, Android
  keystore binding) do not come back.

### C.4 What is delivered for it

Only the identification: `dts/merlin-fp-spidev.dtso` (spi2 on, pins, `vldo28` held at 2.8 V,
a spidev node; it borrows the compatible `rohm,dh2228fv` because spidev refuses generic names:
this is a test overlay, not something to keep), `tools/fp_id.c`, `test/fp_id.sh`. No driver work.

### C.5 The ID read

`test/fp_id.sh` on a system booted with `out/dtb/…-camera-nfc-ir-fp.dtb`. It does exactly the
two reads the vendor kernel did: Goodix (reset low 15 ms, high; `F0 00 00`, then `F1` + 4 bytes)
and FPC (reset low 5 ms, high; `FC` + 2 bytes), 1 MHz, mode 0.

- `RESULT: Goodix sensor (the vendor driver's ID test passes)`: bytes like `04 .. .. 25`.
- `RESULT: FPC1022 (hardware ID 0x10..)`.
- `RESULT: neither ID matches …`: all `00` or all `ff` means no answer (rail, reset, pins or
  SPI not working; mainline spi2 on this phone has never been used, so that is possible),
  anything else is an unknown sensor.

This is a chip-ID proof: an SPI bus with nothing on it returns all zeros or all ones, never
these patterns.

---

## D. Fingerprint reader gives no answer: power-up facts and the diagnosis (added after the first phone test)

Phone result of `test/fp_id.sh` on the tree `…-camera-nfc-ir-fp.dtb` (`hw_port/TEST_LOG.md`):
both ID reads returned all `ff`. NFC and IR passed on the same boot.

**I did not find the cause offline.** The first overlay (`merlin-fp-spidev.dtso`) matches the
vendor kernel in rail, pins, SPI mode and clock, and the mainline clock gate for SPI2 is the
vendor's. What is delivered is a diagnosis that separates the possible causes on the phone, and a
diagnostic overlay for it. Nothing in this part has run on the phone.

### D.1 Full power-up of the reader on stock

| Item | Value | Source |
|---|---|---|
| Rail | PMIC (MT6358) LDO `vldo28`, 2.8 V. **Switched by software, not always on**: the stock tree says `regulator-default-on = <1>`, and 1 means "turn it off at boot"; the Goodix driver's probe then switches it on and nothing ever switches it off again | stock DT 2265-2274; vendor `arch/arm64/boot/dts/mediatek/merlin/cust.dtsi:534-538` (`/* 0:skip, 1: off, 2:on */`); vendor `drivers/misc/mediatek/pmic/common/upmu_regulator.c:183-205`; `goodix/gf_spi_tee.c:2060-2069` (`regulator_get(NULL, "vldo28")`, 2.8 V, enable); no `regulator_disable` in either fingerprint driver |
| Rail, PMIC bits | enable = bit 0 of `LDO_VLDO28_CON0_0` (0x1d32); "really on" = bit 15 of `LDO_VLDO28_CON1` (0x1d42). Mainline uses the same two bits, so `regulator-always-on` in the first overlay did what the vendor does | vendor `pmic/mt6358/v1/pmic_api.c:64800-64809`, `include/linux/mfd/mt6358/registers.h:15056-15058, :15107-15109`; mainline `drivers/regulator/mt6358-regulator.c:560-562`, `:86-87, :133-134`, `include/linux/mfd/mt6358/registers.h:272-274` |
| Other users of the rail | camera autofocus drivers of the vendor kernel (`drivers/misc/mediatek/lens/main/main_lens.c:290-296`, `main3/main3_lens.c:142`). None in the mainline hw tree | grep of the vendor tree; `…-hw.dtb` decompiled: no consumer of `vldo28` |
| No other supply or enable GPIO | the stock node has only the interrupt GPIO and the pin states; the drivers take no other regulator or GPIO. A 1.8 V I/O supply, if the reader has one, is not software-switched | stock DT 2954-2965; `fpc1022_tee.c:102` declares `regu_buck` and never uses it |
| Reset | GPIO31, GPIO mode, active low. Goodix: low 15 ms, then high, ID read 1 ms later. FPC: high 100 µs, low 5 ms, high 100 µs, ID read right after | stock DT 1197-1215; `gf_spi_tee.c:360-378` (`:370-373`), `:2112-2113`; `fpc1022_tee.c:83-85, :212-223, :716` |
| Order on stock | rail on; 10 ms; reset low 15 ms, high; CS pin state; SPI clock on; 1 ms; Goodix ID read. On a miss the SPI device is handed to the FPC driver, which later (late_initcall) does its reset and its ID read | `gf_spi_tee.c:2060-2069, :2087, :2088, :2090, :2093, :2112-2116, :2117-2135`; `fpc1022_tee.c:872-925, :561-625, :716, :842-870` |
| SPI | spi2 (`0x11012000`), chip select 0, pad select 0, mode 0, 8 bits. ID reads at 1 MHz; the Goodix driver goes to 6 MHz for data; the tree allows 10 MHz | stock DT 4073-4092; `gf_spi_tee.c:2041-2043, :101, :686`; `fpc1022_tee.c:196` |
| Pins | GPIO25 CS, GPIO26 MOSI, GPIO27 clock, GPIO28 MISO, all function 2, no pull, input buffer on, **from boot**: the stock pin table sets them, and the kernel driver only re-selects the CS pin (`spi_cs_high`) and the reset pin. So under our boot chain (no stock LK) the device tree has to set all four, which both overlays do | vendor `drivers/misc/mediatek/dws/mt6768/merlin.dws:390, :400, :410, :420` (mode 2; gpio28 input, `inpull_en` false, `ies` true), `:452` (gpio31 mode 0, output low), `:210` (gpio8 mode 0, input, pull-up); stock DT 1187-1235; `gf_spi_tee.c:310-336, :2090` |
| Who does the SPI transfers | **the kernel does both ID reads itself** (`spi_sync` from the normal world; `CONFIG_SPI_MT65XX=y`). The TEE (Microtrust) took the bus only afterwards, for images; the kernel then just kept the controller clock on for it (`mt_spi_enable_master_clk` = `clk_prepare_enable`). So the ID read needs nothing from a TEE | vendor `merlin_defconfig:271, :438`; `gf_spi_tee.c:1837-1900`; `fpc1022_tee.c:793-840`; `drivers/spi/spi-mt65xx-dev.c:338-347` |
| Goodix or FPC | **no ID pin or resistor.** Told apart by the two SPI ID reads, Goodix first | `gf_spi_tee.c:2116`; `fpc1022_tee.c:876, :888` |
| Interrupt | GPIO8; not needed for the ID read | stock DT 2958 |

Checked on the mainline side: the clock gate of SPI2 is bit 9 of the same infracfg register in
both kernels (mainline `clk-mt6768-infracfg.c:152`, vendor `clk-mt6768.c:1504`); the controller
uses the `mt6765` settings like stock (`spi-mt65xx.c:192-197`); the same driver works on this
phone for the touchscreen (spi0) and the speaker amplifier (spi3) (`hw_port/TEST_LOG.md`,
`hw_port/live/REPORT.md`). No other node of the hw tree uses GPIO8, 25-28 or 31.

### D.2 What can still be wrong, and which step shows it

| Cause | Shown by |
|---|---|
| the device tree did not take effect on the pins (mode, input buffer) | step 1 |
| `vldo28` not really on (PMIC refuses, for example over-current) | step 2, step 4 |
| function 2 of GPIO25-27 is not SPI2 on this chip, or the controller does not drive them | step 3 |
| the reader needs the vendor's power-on order (rail off at boot, then on, then reset) and the always-on rail of the first test left it in a bad state | step 4 followed by step 5 |
| MISO floats and reads high: the reader does not answer at all | step 5, pull-down against pull-up |
| MISO is held high by something | step 5 |
| the reader is not connected or broken, or hangs on a supply the vendor kernel does not show | all steps pass, reader silent |

The stock Android dumps cannot tell whether the reader ever answered on this phone: they hold
no boot messages, and the fingerprint service was crash-looping (C.1).

### D.3 Diagnostic overlay

`dts/merlin-fp-diag.dtso`, built on the hw tree: `out/dtb/…-connsys-lpreset-hw-fpdiag.dtb`
(the hw tree at build time had md5 96c93a2a…; if `hw_port/build_hw_dtb.sh` is run again, run
`scripts/build.sh` again, or apply `out/dtbo/merlin-fp-diag.dtbo` with fdtoverlay). Merged
result to read: `out/dtbo/hw-fpdiag.check.dts`.

It is a diagnostic tree, not a correction. Differences to the first overlay: `vldo28` is handed
to user space through a `regulator-output` node (`/sys/devices/platform/fp-rail/state`;
`CONFIG_REGULATOR_USERSPACE_CONSUMER=y` in the running kernel) instead of always on; MISO and
the interrupt pin start with a pull-down; input buffers on for CS, MOSI, clock and reset;
reset starts low. Do not install it: with it the rail is off until someone writes `enabled`.

### D.4 The script

On the phone, booted from RAM with the tree above
(`KERNEL=out/srv/Image.gz DTB=<this dir>/out/dtb/…-hw-fpdiag.dtb ./boot_emmc.sh`), with
`out/bin/` copied to `/root/nfc_ir_fp/bin`:

```
B=/root/nfc_ir_fp ./fp_diag.sh 2>&1 | tee fp_diag.log
```

It takes a few seconds. It changes: the reset pin, the rail (off 0.3 s, then on), SPI
transfers on spi2 (the two vendor ID reads, the FPC ones only if no Goodix answered, as on
stock; plus 32 bytes of `0x55` while the reader is held in reset), and
for the run the pulls of GPIO28 and GPIO8, put back at the end (also on Ctrl-C). The pull
changes and the pull readout go through `/dev/mem` on the pin controller's IOCFG block at
0x10002000. The GPIO block was read this way on the phone before; the IOCFG block was not.
The kernel accesses both without a clock, so it is taken to be safe (assumed).

| Step | What it does | Pass | Fail |
|---|---|---|---|
| 0 | finds the spidev node, the rail switch, the regulator | `STEP 0: PASS` | `STEP 0: FAIL (no spidev device …)`: wrong tree booted |
| 1 | `mtk_pins -k 25 26 27 28 31 8`: mode, direction, levels, input buffer, pull, each compared with the kernel's own line; owners from `pinmux-pins` | lines like `GPIO28  mode 2  dir in   dout 0  din 0  ies 1  pull down  \| kernel 2000…10 agrees`; GPIO25-27 `mode 2 … pull none`; GPIO31 `mode 0  dir out`; GPIO8 `mode 0  dir in … pull down`; `STEP 1: PASS` | `STEP 1: FAIL (GPIO.. is not in mode 2 (SPI2); …)`. If a line says `DIFFERS in input enable or pull`, my reading of those registers is wrong: the script then says so and runs the rest without pull changes. The kernel digits are the raw register fields (`pinctrl-paris.c:603-622, :624-697`): mode, direction (1 = output), output, input, drive (2), schmitt, input enable, pull enabled, pull is up |
| 2 | regulator `vldo28`: `state` (what Linux asked), `status` (the PMIC's "really on" bit), voltage; enables the rail | `after enabling: state enabled, status on, 2800000 uV, users 1`; `STEP 2: PASS (the PMIC reports vldo28 on; set to 2800000 uV, expected 2800000)` | `STEP 2: FAIL (Linux enabled vldo28 but the PMIC reports it off …)` |
| 3 `pads` | drives reset low and high and reads it back; sends 32 bytes of `0x55` at 20 kHz with the reader in reset and counts edges on CS, clock and MOSI in the GPIO input register | `reset GPIO31: reads 0 when driven low, 1 when driven high: PASS`; `CS … 2 edges, low for about 12.8 ms`; `CLK … 512 edges, about 20000 Hz`; `MOSI … about 256 edges`; `STEP pads: PASS …` | `STEP pads: FAIL (CS, clock or MOSI do not reach the pads …)` or `SPI ERROR: the transfer failed …` (controller clock or interrupt) |
| 4 `power` | rail off 300 ms, on, 10 ms, reset low 15 ms, reset high; watches the interrupt line for 100 ms | `rail off for 300 ms: PMIC status "off" …`, `rail on, 10 ms: PMIC status "on" …`, `STEP power: PASS …`. The interrupt line is reported as `INFO` only: a rise after reset is a sign of life (FPC readers do that; recalled from the FPC1020 family, not verified for the FPC1022) | `STEP power: FAIL (vldo28 stays on while Linux has it disabled …)`: the reader got no power cycle; a second enable bit (EN_1, PMIC 0x1d40 bit 0; vendor `registers.h:15095-15097, :1560`) may be set by a boot stage. Or `STEP power: FAIL (… the rail does not come on …)` |
| 5 `id` | Goodix and FPC ID reads, modes 0 and 3, 100 kHz and 1 MHz, with MISO pulled down, then pulled up. Beside each read: how often CS went low (2 for the Goodix pair, 1 for an FPC read) and what the MISO pad showed meanwhile. The FPC read is done the vendor way (two transfers in one message) and again as one 3-byte transfer (`FPC 1x`); a vendor-style read in which CS rose in between is marked `INVALID` and not counted | `Goodix  mode 0  100000 Hz: 04 .. .. 25 … <- Goodix ID` and `STEP id: PASS, Goodix reader …`, or `FPC … 10 .. <- FPC1022 hardware ID` and `STEP id: PASS, FPC1022 (hardware ID 0x10..)` | see below |

Step 5 failures, each a different cause:

- `STEP id: FAIL, NOBODY DRIVES MISO …`: `00` with the pull-down, `ff` with the pull-up. The
  reader is silent. With steps 1 to 4 passed, the SoC and PMIC side is doing what the vendor
  kernel made it do, and what is left is the reader itself: not connected, broken, or on a
  supply the vendor kernel does not show.
- `ff` both times has two different causes, told apart by what the MISO pad itself showed
  while CS was low (sampled during every read and printed beside the bytes as
  `[MISO pad high in N% of M samples while CS low; idle after: 0|1]`):
  `STEP id: FAIL, MISO IS HELD HIGH against the pull-down while CS is low …` (the pad really
  was high: something drives or pulls it up; with an idle level of 0 it is something that CS
  selects), or `STEP id: FAIL, THE CONTROLLER DOES NOT LISTEN TO THE MISO PAD …` (the pad was
  low while the controller returned `ff`: pad selection or pinmux of MISO, not the reader).
  This is the case of the first test (`ff`), so it is the one to look at first.
- `STEP id: FAIL, MISO IS HELD LOW against the pull-up …`: `00` both times.
- `STEP id: FAIL, no known ID, but the line is not simply following the pull …`: something
  answers with other bytes: look at them (another reader type, or a marginal connection).
- `SPI ERROR: …` lines are transfer failures of the controller and are counted apart from `ff`.

The last block, `=== conclusion`, puts the steps together in one sentence. It says "the reader
stays silent … not connected or broken" only if steps 1 and 2 passed, `STEP pads` passed
including the reset pin, `STEP power` passed with a real rail switch, and step 5 ended in
`NOBODY DRIVES MISO`. In every other case it names the first step that did not pass cleanly.

What is proven about the tools offline: they compile; the pull and input-buffer decode and the
pull write were run against a fake register page with the kernel's bit positions for GPIO28,
GPIO8 and GPIO31, and every field of the generated table was checked to stay inside the mapped
page; the parser of the kernel's `pins` line and the script's pass/fail parsing were run on
sample lines that I wrote from the kernel's format string, not on a real line from the phone.
The SPI, GPIO and rail parts have run nowhere.

### D.5 Usefulness, unchanged

Whichever reader answers, there is still no open way to use it that I could find: no open
driver that captures images from an FPC1022 or from a Goodix phone reader turned up (the
search was cut short by the captcha, so this is "not found", not "proven absent"), and
libfprint in Debian 13 has no driver for either (checked in the package; C.2, C.3). An ID that reads back would only move the question from "is it alive" to
the weeks of work in C.3 for an FPC1022, or to "not feasible" for a Goodix. If the diagnosis
ends in "reader silent", the fingerprint reader is closed as a hardware matter.

Only the user can say: did the fingerprint reader work on this phone under the stock system?

---

## Verified versus assumed

| Statement | Status |
|---|---|
| Pins, address, bus, polarity, timings in the tables | read from the stock DT, the vendor source and the dumps at the cited lines; consistent between the three where more than one exists |
| NFC chip is NXP at i2c3/0x28 | stock DT + `stock-i2c.txt` + vendor driver. Chip type: **confirmed on the phone** (reset notification says type 0xa4 = SN100T, firmware 10.36; `hw_port/TEST_LOG.md`) |
| Running kernel has NFC + `nxp-nci_i2c`, RC + `pwm-ir-tx`, `pwm-mediatek`, spidev | read from `/src/out/linux-srv/.config` |
| The overlays are syntactically right and fit the running DT | built with cpp + dtc, applied with fdtoverlay on the running DT, merged result inspected (`out/dtbo/merged-nfc-ir-fp.check.dts`) |
| The modules load into the running kernel | the two probe modules loaded on the phone (their XO_NFC and 0x410 readouts are in `hw_port/TEST_LOG.md`); `gpio-ir-tx.ko` was not needed and not tried |
| The tools work | `nfc_chipcheck`, `nfc_poll`, `irtx_measure`, `fp_id` ran on the phone (test log). `fp_diag` and the new `mtk_pins` (pull decode, `-k`) compile cleanly and have not run on the phone; of `fp_diag`, the pad sampling and the verdict lines of the ID step have run nowhere, also not offline |
| IR transmitter exists as `/dev/lirc1` | **confirmed on the phone** (rc1 = pwm-ir-tx; carrier 38011 Hz measured at GPIO12) |
| i2c3 works at base+0x100 under mainline | **confirmed on the phone** (the NFC chip answered) |
| NFC supplies and IR LED supply are always on | assumed (nothing in stock switches them) |
| XO_NFC clock reaches the chip under mainline | still open: `DCXO_CW00 = 0x4ee5`, mode 3, `en_m` 0 read on the phone; no tag was read yet |
| PWM clock source field at infracfg_ao+0x410 matters / has a wrong value | hypothesis |
| GPIO input register follows the pad in PWM mode (basis of `irtx_measure`) | held on the phone for GPIO12; assumed again for the SPI2 pins in `fp_diag` |
| Reading the GPIO block through `/dev/mem` is safe | held on the phone (`irtx_measure` on GPIO12). Reasoning: the pin controller has no clock in the DT and the kernel reads it without enabling one; `STRICT_DEVMEM=y` still allows device memory (`IO_STRICT_DEVMEM` is off) |
| mainline `nxp-nci` drives an SN100 | unproven, no public report found |
| Which fingerprint sensor is fitted | unknown: first phone test read all `ff` |
| Fingerprint power-up facts of D.1 | read from the vendor source, the stock DT and the vendor pin table at the cited lines |
| Why the reader is silent | **not found offline**; `fp_diag.sh` is written to find it and has not run |
| Reading and writing the IOCFG block (pulls) through `/dev/mem` is safe | assumed, same reasoning as for the GPIO block; first use on the phone will be `fp_diag.sh`. Writes are limited in the code to the pull bits of GPIO28 and GPIO8 |
| A rise of the fingerprint interrupt line after reset means an FPC reader is alive | recalled from the FPC1020 family, not verified; reported as INFO only |
| FPC1022 can be driven with the FPC1020-family protocol; sensor size | from the driver family and memory, not verified |

## Kernel config options

None is required.

| Option | State in the running kernel | Needed for |
|---|---|---|
| `NFC`, `NFC_NCI`, `NFC_NXP_NCI`, `NFC_NXP_NCI_I2C` | `=y` | A |
| `RC_CORE`, `LIRC`, `IR_PWM_TX`, `PWM_MEDIATEK` | `=y` | B |
| `IR_GPIO_TX` | not set | B.4 only; provided as the out-of-tree module `gpio-ir-tx.ko`. Worth `=m` at the next kernel build, no urgency |
| `SPI_MT65XX`, `SPI_SPIDEV`, `I2C_CHARDEV`, `GPIO_CDEV`, `DEVMEM` | `=y` | the test tools |
| `DYNAMIC_DEBUG` | not set | would help (`nxp-nci`/`nci` debug prints); optional |

## Live checks needed (read-only, for the live agent)

State after the first phone test (`hw_port/TEST_LOG.md`): 1, 2, 3 and 5 are answered (rc1 =
pwm-ir-tx with `/dev/lirc1`; 0x410 = 0xffffffff; `DCXO_CW00 = 0x4ee5`). 4, 6 and 7 are not in
the log; `fp_diag.sh` prints what 6 and 7 ask for the fingerprint pins and rail. One more: the
raw output of the first `fp_id.sh` run, if it was kept (its `vldo28` line and pin lines).

1. `for d in /sys/class/rc/rc*; do echo $d; cat $d/uevent; ls $d | grep lirc; done`: which rc
   device is `pwm-ir-tx`, which lirc node it has.
2. `uname -r; dmesg | grep -i -E "pwm-ir-tx|irled|11006000.pwm"`: IR and PWM probe lines of the kernel now running.
3. `insmod mt6768_pwm_clksrc.ko; rmmod mt6768_pwm_clksrc; dmesg | tail -1`: PWM clock source field.
4. `grep -E " (pwm_sel|infra_pwm1|infra_pwm|infra_pwm_hclk) " /sys/kernel/debug/clk/clk_summary`.
5. `insmod mt6358_xo_nfc.ko; rmmod mt6358_xo_nfc; dmesg | tail -2`: XO_NFC buffer mode and enable.
6. `mtk_pins 9 11 12 17 159 50 51 25 26 27 28 31 8`: pin modes as the bootloaders left them.
7. `ls /sys/bus/i2c/devices/ /sys/bus/spi/devices/; cat /sys/kernel/debug/regulator/regulator_summary | grep -E "vldo28|vemc"`.

Tests that are not read-only (they toggle the NFC enable pin, send on I2C address 0x28 of
i2c3, emit IR, toggle the fingerprint reset): `test/nfc_test.sh`, `test/ir_test.sh`,
`test/fp_id.sh`, `test/fp_diag.sh` (this one also switches the rail `vldo28` and, for the run,
the pulls of GPIO28 and GPIO8). They need a boot with the overlays (from RAM is enough). None writes any
partition; none uses the NFC firmware-download mode.

## Only the user can check

- IR: the LED flicker through another phone's camera (`ir_test.sh blink`); an appliance or
  receiver reacting to a known code.
- NFC: holding a tag or card to the back during `nfc_poll`.
- Fingerprint: did the reader work on this phone under the stock system (before the
  migration)? If it never did, or nobody knows, a silent reader is no surprise.

## Changes needed outside this directory (described, not made)

- To keep NFC: merge `dts/merlin-nfc.dtso` into the boot device tree in
  `mainline_boot/bootimg_build.sh`'s input (or into `mt6768-xiaomi-merlin.dts` in the kernel tree).
- `mainline_boot/README.md` says "NFC … not started" and does not list the IR transmitter;
  update after the live tests.
- Nothing for the fingerprint reader until its ID is known. `merlin-fp-diag.dtso` is for the
  diagnosis boot only and must not go into the installed tree (it leaves the rail off).

## Open risks

- NFC (after the phone test: chip, bus, interrupt and driver binding are fine): no tag has
  been read yet, so the clock path (A.4) and the missing vendor RF configuration are still
  open.
- IR (after the phone test: carrier 38011 Hz and NEC timing measured at the pin): whether
  the LED really emits is for the user to see (camera, appliance).
- Fingerprint: `fp_diag` is untested on the device and makes the first `/dev/mem` access to
  the IOCFG block; its first run should be watched, not scripted into boot.
