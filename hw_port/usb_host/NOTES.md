# USB host (OTG) mode of the USB-C port: notes of the `usb_host` agent, 2026-12-12

Offline work: nothing here has run on the phone. **Host mode itself is unproven** until
`usb-host-test` passes there. What is proven is on paper (sources, device trees, config) and in a
mock: the kernel already contains the whole chain, so no kernel rebuild, no device tree change and
no new driver is needed; two scripts and one small helper drive and check it.

Sources, with the short names used below:

| Short | File |
|---|---|
| `wc:N` | vendor `/k/kernel/drivers/misc/mediatek/typec/tcpc/tcpc_wusb3801.c` |
| `wh:N` | vendor `/k/kernel/drivers/misc/mediatek/typec/tcpc/inc/wusb3801.h` |
| `smb:N` | vendor `/k/kernel/drivers/power/supply/mediatek/charger/smb1351-charger.c` |
| `uh:N` | vendor `/k/kernel/drivers/misc/mediatek/usb20/mt6768/usb20_host.c` |
| `up:N` | vendor `/k/kernel/drivers/misc/mediatek/usb20/mt6768/usb20_phy.c` |
| `vdts:N` | vendor `/k/kernel/arch/arm64/boot/dts/mediatek/merlin.dts` |
| `stock:N` | `ref/stock.dts` = decompiled `device_backups/redmi/mainline_prep_20261211/info/stock_running.dtb` |
| `run:N` | `ref/running.dts` = decompiled `mainline_boot/out/mt6768-…-connsys-lpreset-camera.dtb` (the booted tree) |
| `m-wusb:N` | mainline `/src/linux/drivers/usb/typec/wusb3801.c` |
| `m-smb:N` | mainline `/src/linux/drivers/power/supply/smb1351-charger.c` |
| `m-musb:N` | mainline `/src/linux/drivers/usb/musb/mediatek.c` |
| `m-phy:N` | mainline `/src/linux/drivers/phy/mediatek/phy-mtk-tphy.c` |

Mainline source is commit `00a2742ca` (branch `cleanup`), build tree `/src/out/linux-srv`, release
`7.4.0-rc5-next-20261203mt6768-srv1+`.

## 1. What is delivered

| File | What |
|---|---|
| `phone/usb-host` | `usb-host on\|off\|status\|…` for the phone (POSIX sh). Install as `/usr/local/sbin/usb-host` |
| `phone/usb-host-test` | the unattended test and the read-only precheck. Install as `/usr/local/sbin/usb-host-test` |
| `tools/usbhost-reg.c`, `out/bin/usbhost-reg` | static arm64 helper: single-register reads of the charger (0x55) and the Type-C chip (0x60), one writable bit. Install as `/usr/local/sbin/usbhost-reg` |
| `out/modules/pl2303.ko`, `modules/pl2303/Kbuild` | the one common USB serial driver the kernel lacks, built unchanged from `/src/linux/drivers/usb/serial/pl2303.[ch]` |
| `scripts/build.sh`, `build.log` | builds all of the above and runs the mock test |
| `test/mock_test.sh`, `out/mock_test.log` | the two scripts against a simulated `/sys`: 17 scenarios + the safety refusals, 145 checks, all pass |
| `ref/running.dts`, `ref/stock.dts` | the decompiled trees the line numbers refer to |

There is no `.dtso`: the booted tree already has every node and link (section 3).

Install (orchestrator, three files, nothing else changes on the phone):

```
scp phone/usb-host phone/usb-host-test out/bin/usbhost-reg  root@phone:/usr/local/sbin/
ssh root@phone chmod 755 /usr/local/sbin/usb-host /usr/local/sbin/usb-host-test /usr/local/sbin/usbhost-reg
```

## 2. How the stock system does it

| Question | Answer | Source |
|---|---|---|
| USB controller | MediaTek MUSB ("usb20"), `mediatek,mt6768-usb20` at 0x11200000, PHY registers at 0x11cc0000, SPI interrupt 97, `mode = 2` (OTG) | `stock:4170-4179`; vendor `mt6768.dts:2223-2233`; `CONFIG_USB_MTK_HDRC=y`, `CONFIG_USB_MTK_OTG=y` in `merlin_defconfig:183,187` |
| Type-C chip on i2c7 | **0x60 = Willsemi WUSB3801** (`mediatek,usb_type_c`, driver `tcpc_wusb3801.c`, `CONFIG_TCPC_WUSB3801=y`). The stock tree also has `fusb303@21` (ON Semi FUSB303) and its driver is always built: a second source for the same socket. Both use GPIO 41 as interrupt, so a phone carries one of them | `stock:3831-3836`, `stock:3799-3812`; `merlin/cust.dtsi:180-184`; `vdts:356-369`; tcpc `Makefile:5-6`; `merlin_defconfig:196` |
| 7-0055 | Qualcomm SMB1351 charger, "primary_chg", interrupt GPIO 20 | `stock:3814-3829`; `vdts:374-378` |
| 7-0060 | the WUSB3801 above. 7-bit address 0x60 = the header's 0xc0 | `wh:73` |
| WUSB3801 identity | register 0x01, bits 2:0 = 6 (vendor ID); the vendor probe refuses anything else | `wh:47`, `wh:93`, `wc:852-872` |
| CC role detection | the chip does it by itself. Init: CONTROL0 (0x02) = 0x24 = dual role, try-sink, default source current. Interrupt on GPIO 41 (falling edge); the handler reads INTERRUPT (0x03, clears it) then STATUS (0x04): bits 4:2 = 1 "sink attached" → the phone is host, = 2 "source attached" → the phone is the gadget | `wc:1026-1027`; `wh:96-105`; `wc:422-424`; `wc:257-275`; `wh:150-153`; `stock:5566-5567` (`intr_gpio = 41`) |
| Host on / off | sink attached → `TYPEC_ATTACHED_SRC` + "source VBUS 5 V"; the MUSB glue listens: `TCP_NOTIFY_SOURCE_VBUS` → VBUS on/off, `TCP_NOTIFY_TYPEC_STATE` unattached → attached-source → host on | `wc:320-331`, `wc:276-292`; `uh:395-419`; `uh:836-843` (`typec_control = 1`, VBUS not from the host code) |
| Who makes VBUS 5 V | **the SMB1351 in boost (OTG) mode**: `charger_dev_enable_otg(primary_chg)` = set bit 0 (`CMD_OTG_EN_BIT`) of `CMD_CHG_REG` (0x32). No GPIO, no separate boost chip. Read-back: `STATUS_4_REG` (0x3a) bit 7 | `uh:145-190`; `smb:2686-2704`; `smb:247-254`; `smb:286-287` |
| Boost current limit | register 0x0a bits 3:2: the vendor writes 0 at init, comment "1.8 A", and switches between 0 ("1.8 A") and 0x0c (1.0 A) every 10 s depending on the battery's own discharge current. The `set_boost_current_limit(1.5 A)` call of the host code is a no-op: the SMB1351 ops table has no such entry. A second source agrees that 0x0c means 1 A (the Android msm kernel's `smb1351-charger.c`: "Set OTG current limit to 1A" with all mask bits set); what 0 means is only Xiaomi's comment | `smb:2981-2987`; `smb:2706-2722`; `mtk_battery.c:4217-4245`; `uh:169-170` against `smb:2880-2903` |
| PHY switching | register 0x6c of the PHY (`U2PHYDTM1`). Host: clear IDDIG and SESSEND, set IDPULLUP, AVALID, BVALID, VBUSVALID, set all six force bits. Idle and device modes likewise | `up:486-511` |
| Host start sequence | host mode flag, FIFO table for host, wait 100 ms for VBUS, clear the session bit, PHY idle, 5 ms, set the session bit, PHY host, `musb_start` | `uh:637-679` |
| Charger interrupt in OTG | the vendor handler returns at once while OTG is on | `smb:1534-1537` |
| GPIO 91 | "reverse charging": when high it shorts D+ and D- (the phone poses as a charger). Must be low for data. No default pin state is selected by the vendor driver | `vdts:157-163`; vendor `mt6768.dts:3803-3817`; `mtk_chg_type_det.c:165-201` |
| VBUS measurement | PMIC ADC channel VCDT through a divider: VBUS = VCDT × (330 + 39) / 39 | `drivers/misc/mediatek/pmic/mtk_battery_adc_intf.c:96-112`; `mt-plat/mt6768/include/mach/mtk_battery_property.h:67-68` |

## 3. What our kernel and device tree already have

Device tree (booted tree; same in `/src/linux/arch/arm64/boot/dts/mediatek/mt6768-xiaomi-merlin.dts:371-412, 1051-1058`):

| Node | Content | Line |
|---|---|---|
| `usb@11200000` | `mediatek,mt6768-musb`, `mediatek,mtk-musb`; `dr_mode = "otg"`; `usb-role-switch`; port endpoint ↔ the connector | `run:3393-3412` |
| `t-phy@11cc0000` / `usb-phy@11cc0800` | `mediatek,mt6768-tphy` | `run:3561-3577` |
| `charger@55` on i2c7 | `qcom,smb1351-charger`, interrupt GPIO 20, enable GPIO 166 (active low), child regulator `usb-vbus` = `smb1351-usb-otg-vbus`, 5 V | `run:2976-2994` |
| `typec@60` on i2c7 | `willsemi,wusb3801`, interrupt GPIO 41 level low, `connector`: `vbus-supply` = that regulator, `power-role = "dual"`, `try-power-role = "sink"`, `data-role = "dual"`, `typec-power-opmode = "default"`, endpoint ↔ `usb@11200000` | `run:2996-3022` |

Drivers, all built in (`modules.builtin`, listed in `build.log`):

| Step | Mainline code | Same as vendor? |
|---|---|---|
| CC chip init | `wusb3801_hw_init`: CONTROL0 = try-sink \| default current \| dual = 0x24 | yes, `wc:1027`. `m-wusb:215-221` |
| Attach / detach | threaded interrupt reads 0x03 then 0x04; partner = sink → `regulator_enable(vbus)` then `usb_role_switch_set_role(HOST)`; else regulator off, role device or none | yes. `m-wusb:308-321`, `m-wusb:237-250`, `m-wusb:290` |
| VBUS supply lookup | `devm_regulator_get(dev, "vbus")` finds `vbus-supply` in the `connector` child node | `m-wusb:350`; `drivers/regulator/of_regulator.c:582-602, 628` |
| VBUS | regulator `smb1351-usb-otg-vbus`: enable = set bit 0 of register 0x32, `is_enabled` reads it back | yes, `smb:2694`. `m-smb:635-664`, `m-smb:672-680` |
| Role switch | `mtk_otg_switch_set(HOST)`: PHY mode host, session bit set, host mode flag; user space may write it (`allow_userspace_control`) | simpler than `uh:637-679`: no clear-idle-set cycle of the session bit. `m-musb:66-118`, `m-musb:138` |
| PHY | `mt6768_pdata.sw_force_role`: host = clear SESSEND and IDDIG, set IDPULLUP/AVALID/BVALID/VBUSVALID and all force bits in 0x6c | yes, bit for bit `up:495-499`. `m-phy:959-966`, `m-phy:127-132`, `m-phy:1567-1569`, `m-phy:1591` |
| User-space knobs | `/sys/class/typec/port0/port_type` (`dual`, `source`, `sink` → CONTROL0 role bits), `preferred_role` (try bits), `/sys/class/usb_role/11200000.usb-role-switch/role` | `port_type = source` is the vendor's "reverse charge source" value 0x02, `wc:562-563`. `m-wusb:184-208`; `drivers/usb/typec/class.c:1784-1815, 1931-1966` |

So with the tree as booted, plugging in an OTG adapter should already give host mode with nothing
typed. Nobody has tried it.

Differences from the vendor that could matter (none can be judged offline):

1. **No chip ID check** in the mainline wusb3801 probe, and this kernel's I2C driver reports no
   NACK: "the driver probed" does not prove a WUSB3801. If the phone carries the FUSB303 (0x21)
   instead, 0x60 reads zeros. The live report's `role = device` with a computer attached argues for
   a real WUSB3801 (zeros would give `none`), but the ID has not been read. `usbhost-reg id` reads
   it. If it fails: mainline has no FUSB303 driver; one would have to be written from
   `tcpc_fusb303.c` (2710 lines, not started).
2. **Session start**: mainline sets the session bit once; the vendor waits 100 ms for VBUS, clears,
   idles the PHY and sets it again. The test tries a role `none` → `host` cycle if nothing
   enumerates.
3. **Charger interrupt during OTG**: the mainline handler, if `STATUS_1` bit 0 (input present) is
   set, rewrites the input current limit and sets `CMD_CHG_EN` (`m-smb:697-703`); the vendor does
   nothing in OTG. Whether the boost output shows as "input present" is unknown. The test logs
   registers 0x32, 0x37, 0x3a in host mode.
4. **Boost current limit and switching frequency** (register 0x0a) are never written by mainline:
   the chip holds its own default or what the stock system left (the register survives reboots
   while the battery stays connected). `usbhost-reg dump` prints it.
5. **Orientation patch**: for chips whose sub-ID (register 0x07, bits 7 and 5) is not 0xa0 the
   vendor runs a test-register sequence to learn which CC line is used (`wc:206-239`, `wc:295-317`).
   Only the plug orientation depends on it; USB 2.0 needs no orientation. Not ported.
6. Vendor interrupt is edge-falling, ours level-low with a one-shot thread: equivalent as long as
   reading 0x03 releases the line, which the vendor code relies on too.

## 4. Kernel config

Already set, nothing to add for the goal: `USB_MUSB_HDRC`, `USB_MUSB_DUAL_ROLE`,
`USB_MUSB_MEDIATEK`, `USB_INVENTRA_DMA`, `PHY_MTK_TPHY`, `USB_ROLE_SWITCH`, `TYPEC`,
`TYPEC_WUSB3801`, `CHARGER_SMB1351`, `USB_STORAGE`, `USB_UAS`, `BLK_DEV_SD`, `USB_ACM`,
`USB_SERIAL` with `CH341`, `CP210X`, `FTDI_SIO`, `OPTION`, `USB_HID`, `HID_GENERIC`, USB network
adapters (`USBNET`, `CDCETHER`, `CDC_NCM`, `AX8817X`, `RTL8152`, …), `USB_VIDEO_CLASS`,
`I2C_CHARDEV`, `DEBUG_FS`.

**The task's premise "USB class drivers are the likely gap" does not hold**: usb-storage, cdc-acm,
usbserial, ch341, cp210x, ftdi_sio and usbhid are built in, so they must not be built again as
modules (they would collide with the built-in ones).

Not set; optional, for the combined kernel build:

| Option | For | Out-of-tree instead? |
|---|---|---|
| `CONFIG_USB_SERIAL_PL2303=m` | Prolific serial adapters | **yes, built: `out/modules/pl2303.ko`** (vermagic matches, every undefined symbol is exported by the kernel build) |
| `CONFIG_USB_SERIAL_GENERIC=y`, `CONFIG_USB_SERIAL_SIMPLE=m` | odd serial devices | GENERIC no (compiled into usbserial); SIMPLE yes, not built |
| `CONFIG_USB_NET_RNDIS_HOST=m`, `CONFIG_USB_NET_CDC_EEM=m` | network through an Android phone's USB tethering | yes, not built |
| `CONFIG_SND_USB_AUDIO=m` | USB sound cards | yes in principle, not checked |
| `CONFIG_USB_MON=m` | USB traces for debugging enumeration | no (hooks in usbcore) |
| `CONFIG_USB_PRINTER`, `CONFIG_USB_HIDDEV`, `CONFIG_USB_TMC`, `CONFIG_INPUT_JOYDEV` | printers, raw HID, instruments, joysticks | not needed for the goal |

`pl2303.ko` is unsigned (`CONFIG_MODULE_SIG=y`, not forced): it loads and taints, like the other
agents' modules. Load with `insmod pl2303.ko` after the kernel's own usbserial (built in).

## 5. `usb-host`

```
usb-host status            everything, read-only (also the register dump and the device list)
usb-host devices           lsusb from sysfs: ID, speed, strings, bound drivers, tty and disk names
usb-host on [--wait S]     host only (port_type source): 5 V to whatever is plugged in
usb-host on --ext-power    powered adapter: role host by hand, boost stays off
usb-host on --force        no CC partner: role host + boost bit by hand, behind guards
usb-host auto              boot default (dual role)
usb-host off               boost off, gadget role; port stays sink-only
usb-host verify | restart-session | rebind | state | vbus
```

How each state is produced:

| Command | Writes | Register effect |
|---|---|---|
| `on` | `preferred_role = none`, `port_type = source`; then only checks what the kernel did. The port stays source-only, also after "no device" (exit 4): **no link to a computer until `usb-host off` or a reboot** | CONTROL0 = 0x02 (`wc:563`) |
| `on --ext-power` | `role = host` | none in the chips; PHY and MUSB as in section 3 |
| `on --force` | `role = host`; `usbhost-reg otg 1` | SMB1351 0x32 bit 0 set, behind the regulator framework's back |
| `auto` | `preferred_role = sink`, `port_type = dual` | CONTROL0 = 0x24 (`wc:1027`) |
| `off` | `preferred_role = none`, `port_type = sink`; role `device` if a source is attached, else `none` | CONTROL0 = 0x00 (`wc:565`) |

`off` in detail: (1) sink-only, wait 1.5 s for the kernel to see the detach and drop the regulator;
(2) if the regulator still reads enabled, clear the bit with `usbhost-reg otg 0`; (3) if still
enabled, unbind the wusb3801 driver (its `remove()` disables the regulator, `m-wusb:430-434`) and
set the role to `device` by hand; (4) set the role the cable asks for. It returns 1 if the boost or
the host role is still there.

Why `off` leaves the port sink-only instead of going back to dual role: in sink-only mode the chip
cannot see an OTG adapter, so the script cannot know whether one is still plugged in, and dual role
would switch host mode and the boost straight on again. (The first version did go back to dual; the
mock test caught it.) A computer works in sink-only mode. `usb-host auto` or a reboot restores the
boot default.

`off` does nothing at all when a source is attached, the boost is off and the role is `device`:
changing the chip's mode under the attached computer could bounce the rescue link.

"Boost on" is read twice. The regulator's sysfs `state` goes through the driver's `is_enabled`,
which reads register 0x32 from the chip each time (`m-smb:652-664`; the regmap is declared with
`REGCACHE_NONE`, `m-smb:710-715`), so it shows the bit whoever set it. When `usbhost-reg` is
installed, `off`, `verify` and the `--ext-power` guard also read bit 0 of 0x32 themselves and go
by that; the mock test has a case where the two disagree.

VBUS is measured, not assumed: PMIC channel `cdt_v` (`in_voltage1_raw × in_voltage1_scale` of the
IIO device named `MT6358`, channel index 1 = `MT6358_AUXADC_VCDT`,
`include/dt-bindings/iio/adc/mediatek,mt6358-auxadc.h`) × 369 / 39. One data point supports the
formula on this phone: the live report's `cdt_v 541.0` mV gives 5.12 V with the computer attached,
and the stock kernel log shows `vbus:5099` and `vbus:5109` (`info/dmesg.txt`). Thresholds: below
1000 mV = nobody drives VBUS; 4400 to 5600 mV = good.

## 6. The test

`usb-host-test precheck` is read-only and is the list of live checks (section 9).

`usb-host-test start [HOLD]` starts two transient systemd units and returns:
`usb-host-test.service` (the test) and `usb-host-failsafe.timer` (runs `usb-host off` after the
longest possible test time, 8 min with the defaults, unless the test has written both `RESULT:`
and `RESTORE: ok` by then). The test also ends with `usb-host off` on every path: normal end, every
failure, SIGINT/SIGTERM/SIGHUP, and an unexpected exit of the script. SIGKILL and a hang are the
timer's job. Output: `/var/log/usb-host-test/<date-time>/` (`latest` links to
it): `result.txt`, `kmsg.log` (kernel log from the start of the run, streamed, so the flooding ring
buffer does not matter), `kmsg-usb.txt`. Times in the log are Kyiv time.

Sequence and the three failure signatures the orchestrator needs to tell apart:

| Step | What it waits for | Fails as |
|---|---|---|
| precheck | chip IDs, sysfs nodes, consumer link, VBUS measurement plausible | `FAIL-PRECHECK`, nothing switched |
| unplug | no CC partner and VBUS below 1 V, twice in a row (180 s). Then, if an earlier `usb-host off` left the port sink-only, `usb-host auto` | `FAIL-UNPLUG`, nothing switched |
| CC | the kernel reports a device. Ladder: as booted, dual role (60 s); if the chip's status register shows a sink and the kernel does not, a driver rebind; then source-only (30 s) | `FAIL-CC` (nothing seen), `FAIL-SRC` (a source was plugged in), `FAIL-REFUSED` |
| VBUS | role `host`, regulator enabled, VBUS 4.4 to 5.6 V | `FAIL-VBUS` |
| ENUM | a device under the MUSB root hub (15 s); else one session restart and 15 s more | `FAIL-ENUM` |
| HOLD | every 2 s: VBUS in the window, partner still there, device still there; a flash drive is read (8 MiB, read-only, `O_DIRECT`) | `FAIL-DROP`, `FAIL-IO` |

Expected output of a pass (last lines of `result.txt`; the IDs depend on the device):

```
01:41:37 CC: device detected, method: passive
    usb-host: host mode: role host, boost enabled, VBUS 5005 mV
01:41:37 VBUS: ok
01:41:37 ENUM: method direct
    DEVICE 1-1 1a86:7523 speed=12 class=ff "" "USB Serial" drivers=ch341 tty=ttyUSB0 disk=
…
    usb-host: off: boost disabled, role none, port_type sink, attached: none, VBUS 28 mV
RESTORE: ok
RESULT: PASS 1 device(s), CC method passive, enumeration direct, VBUS 5005-5005 mV: 1-1=1a86:7523(ch341)
GADGET: back (attached: source, role device, gadget state configured, port_type sink)
```

Take the verdict with `grep '^RESULT:'`: there is exactly one such line. The `GADGET:` line after
it is written up to 180 s later (`T_BACK`) and does not change the verdict: `back` = the computer
is attached again and has configured the gadget; `attached, not configured` = a source is there
but the gadget is not configured (a charger, or the link did not come up); `not seen` = nothing
was plugged back in in time. Whether the gadget link really survives a host session is not known
(section 10); if it does not come back: `usb-host rebind` over WiFi, then replug; else a reboot.

`CC method` and `enumeration` say which rung worked: `passive` + `direct` means the kernel needs
nothing; `source` means dual-role detection does not see the adapter; `rebind` means the Type-C
interrupt is not delivered; `session-restart` means the MUSB glue needs the vendor's session cycle
(then a small kernel patch in `mtk_otg_switch_set` is the permanent fix).

Expected output of a fail: the same log up to the failing step, then for example

```
    usb-host: host mode check failed: vbus-3093mV
RESTORE: ok
RESULT: FAIL-VBUS usb-host: host mode check failed: vbus-3093mV
```

The exit status of `run` is 0 only for PASS. `RESTORE: FAILED` means `usb-host off` could not
confirm the boost off; the failsafe timer then stays armed and tries again.

`out/mock_test.log` shows four complete result files (pass, VBUS failure, SIGTERM, SIGKILL +
failsafe).

What the mock test proves and what not: the scripts' control flow, every verdict, and that host
mode is switched off after each kind of end: SIGTERM in the middle (the script's own handler) and
SIGKILL in the middle (the stored failsafe command, run argument by argument as the timer would).
`start` runs against a stand-in `systemd-run` that gives the unit only the `--setenv` environment.
**The simulator is my reading of the drivers, not the phone, and the real systemd was never
involved** (the build container has none): that the timer fires on time is systemd's part and
untested.

## 7. Safety

| Hazard | When | Guard |
|---|---|---|
| The boost drives VBUS against another source | An OTG adapter (it pulls CC down, so the phone becomes the source) whose far side has its own 5 V: an A-to-A cable into a computer or charger, an "OTG + charging" splitter with the charger plugged in, a powered hub that feeds its upstream port. **The kernel switches the boost on for any such adapter and no script runs before it.** | User rule: first test with a plain, unpowered adapter and a bus-powered device. `usb-host on` refuses when VBUS is above 1 V without a CC partner or when a source is attached. During the test VBUS outside 4.4 to 5.6 V twice in a row ends it. Once both sides drive about 5 V the measurement cannot tell them apart |
| Boost on while a charger or computer is attached | only `on --force` could do it: the kernel path enables the boost for a sink partner only (`m-wusb:237-250`) | `--force` needs: no CC partner, VBUS measured below 1 V, charger `online = 0`, chip identity ok; after switching on, VBUS must reach the window within 0.4 s or it is switched off |
| Overload or short on VBUS | device draws more than the boost limit | the charger's own limit (register 0x0a, section 2) and its fault handling; the test's VBUS window |
| More than 5 V reaches the USB device | `--ext-power` with a charger that raises its voltage | refused unless VBUS is 4.4 to 5.6 V; mainline never touches the HVDCP enable (its only write to register 0x12 is the battery-missing source bit, `m-smb:364-366`), so the chip's own default applies and is unknown |
| i2c7 dies | on this kernel one transfer to an address without a chip can kill a bus until reboot (`hw_port/TEST_LOG.md`: i2c2). i2c7 carries the charger: a dead bus means the boost can no longer be switched off | **never scan bus 7** (`i2cdetect`, probing 0x21). `usbhost-reg` talks only to 0x55 and 0x60 and only if a kernel driver is bound there |
| Losing chip interrupts | registers that clear on read: WUSB3801 0x03, SMB1351 0x40 to 0x47. The regmap debugfs `registers` files of both chips read them | `usbhost-reg` refuses them; do not `cat /sys/kernel/debug/regmap/7-0055/registers` or `…/7-0060/registers` |
| Kernel and charger out of step | after `usbhost-reg otg 0` under an attached device, or after `--force`, the regulator's use count no longer matches the bit | `usb-host off` says so; `usb-host rebind` after unplugging |
| Battery drained | host mode on a plain adapter never charges the phone, the boost takes the device's power from the battery (a 0.5 A device costs about 0.75 A at the battery) | not for unattended permanent use; for that the powered variant `--ext-power` |
| Boost left on over a reboot | the bit lives in the charger, not in the SoC | the regulator core switches off unused enabled regulators 30 s after boot (`drivers/regulator/core.c:7056`) unless the Type-C driver has claimed it for an attached device |
| D+ and D- shorted | GPIO 91 high (reverse charging) | nothing drives it under mainline; the precheck prints its state; no damage, only no enumeration |
| SoC hang | `devmem` on a clock-gated block | the scripts use sysfs only; the PHY and MUSB registers are not read |

## 8. For the user

- Adapter for the first test: a **plain USB-C OTG adapter** (USB-C plug to USB-A socket, no
  second port, no power input) and a device powered from the bus: a USB serial adapter, an Arduino
  or a flash drive. Not a hub, not a powered hub, not a splitter with a charging port, not a cable
  into a computer.
- The phone powers the device from its battery through the charger chip's boost: yes. How much is
  not known for our kernel: the stock system set the limit to "1.8 A" (Xiaomi's comment) and to
  1 A under heavy battery load; under mainline nobody writes the limit (precheck reads it). The
  port advertises default USB current, so stay at or below 500 mA until the test has passed. While
  in host mode on a plain adapter the phone does not charge.
- Host mode and charging at the same time: a powered hub or splitter that feeds the phone (the
  phone then sees a power source) and `usb-host on --ext-power`. Not tested, assumed from the code.
- By hand during the test: unplug the computer, plug in the adapter with the device, wait, unplug,
  plug the computer back in (section 6). The phone's screen shows the three messages if the console
  is readable.

## 9. Live checks the orchestrator should run first (all read-only)

```
usb-host-test precheck        # expect PRECHECK: PASS; every line is ok / FAIL / info
usb-host status
```

What to look at in the output:

| Line | Expect | If not |
|---|---|---|
| `WUSB3801 at 0x60: ID 0x..` | vendor 6 | the phone has the FUSB303: stop, section 3 item 1 |
| `SMB1351 at 0x55: float register …` | equals the sysfs float voltage (4.10 V = 0x1e) | the chip at 0x55 does not hold what the driver wrote |
| `wusb3801 is a consumer of that regulator` | present | the Type-C driver got a dummy supply: VBUS would never come on |
| `role switch 'device' fits what is attached (source)` | with the computer on the cable | the wusb3801 driver does not see the chip state |
| `VBUS reads … mV with a source attached` | 4400 to 5600 | the divider or the ADC channel is wrong: the guards cannot be trusted |
| `wusb3801 CTRL0 0x02 = 0x24` | dual role, try sink | |
| `smb1351 OTG_TLIM 0x0a` | info: current limit code (0 = vendor's "1.8 A", 3 = 1 A) | |
| `irq:` lines | the wusb3801 interrupt counter; it should grow by 2 when the cable is pulled and replugged (check once over WiFi) | a dead interrupt: the test's rebind rung covers it, the permanent fix is in the device tree or pinctrl |
| `gpio-91` | low or unclaimed | |

`usbhost-reg id` and `dump` read: WUSB3801 0x01, 0x02, 0x04, 0x07; SMB1351 0x03, 0x09, 0x0a, 0x14,
0x2e, 0x31, 0x32, 0x37, 0x3a, 0x3b, 0x3f. None of them clears on read.

Then the test: `usb-host-test start 60` over the USB link, or `usb-host-test run 60` over WiFi.

## 10. Proven and assumed

Proven (offline):
- every driver and option of the chain is in the running kernel's build (`modules.builtin`,
  `.config`), and the booted device tree links connector → VBUS regulator → role switch;
- the mainline register writes for CC init, source-only mode, boost enable and PHY host mode are
  the vendor's, value for value (section 3);
- `pl2303.ko` and `usbhost-reg` build for this kernel (neither has run on the phone); the scripts
  pass the mock test.

Assumed until the phone says otherwise:
- the chip at 0x60 is a WUSB3801 and its interrupt arrives (inferred from the live report only);
- the SMB1351 starts its boost from bit 0 of 0x32 with the registers as mainline leaves them;
- MUSB enumerates a device after the plain role switch (or after one session restart);
- the WUSB3801 releases an attached device when its mode is changed to sink-only (if not, `off`
  falls back to the direct bit clear, then to unbinding the driver);
- the gadget link to the computer comes back after a host session (the test logs it as
  `GADGET:`); the port is sink-only then, which is the vendor's value 0x00 but has not run here;
- `--ext-power` and `--force` work as written; neither is part of the automatic test;
- the boost current limit (register 0x0a) and what the charger reports as "input present" in OTG.

Web search: one query (SMB1351 OTG current limit register), one usable result, cited in section 2.
