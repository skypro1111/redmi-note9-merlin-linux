# Battery fuel gauge for the Redmi Note 9 under mainline Linux (agent `gauge`, 2026-12-12)

Offline work: nothing here has run on the phone. Section 12 separates what is proven from what
is assumed.

Paths: `P` = the project folder, `/k` = vendor kernel volume, `/src` = mainline kernel volume.
"vendor gauge" = `/k/kernel/drivers/misc/mediatek/pmic/mt6358/v1/mt6358_gauge.c`,
"upmu_hw.h" = `/k/kernel/drivers/misc/mediatek/include/mt-plat/mt6768/include/mach/upmu_hw.h`,
"stock dts" = `dtc -I dtb -O dts` of
`P/device_backups/redmi/mainline_prep_20261211/info/stock_running.dtb` (line numbers of that
output), "stock log" = `…/info/dmesg.txt`.

## 1. Result in short

- **Most of the job was already in the kernel tree, switched off.** The tree has a driver
  `drivers/power/supply/mt6358-gauge.c` (`CONFIG_BATTERY_MT6358`, not set in the running kernel),
  the MFD core of the running kernel already creates its device, and the device tree we boot
  already has the `fuel-gauge` node (shunt, car tune, battery phandle, charger phandle) and a
  `simple-battery` node with a 25 C OCV table. Details in section 2.
- That in-tree driver breaks the PMIC safety rule of this task (it enables, tunes and resets the
  gauge, writes outside the gauge block and writes an RTC cell every 10 s) and its state of
  charge is anchored once and never corrected. So I did not ship it. Delivered instead:
  `driver/mt6358_fg_lite.c`, a module that binds to the same existing device and node, **writes
  one PMIC register only** (the read latch in `FGADC_CON1`, three writes the vendor driver does
  around every read) and re-anchors the charge percentage to the OCV table whenever the battery
  has rested. **No device tree change and no reboot is needed to try it**: `insmod`.
- `dts/merlin-battery-nvt.dtso` and `dts/merlin-battery-cosmx.dtso`: the full battery profile of
  the two cell makers from the stock device tree (five temperatures, internal resistance) in
  `simple-battery` properties. Optional: the module works with the 25 C table that is already in
  the booted tree.
- It builds without warnings against `/src/out/linux-srv`; the arithmetic is checked offline
  against the vendor's formulas and against the stock log of this phone (section 9).
- **Not known until it runs on the phone:** whether the gauge block is running at all under our
  boot chain (section 7). If `FG_ON` is clear, this module refuses to load and writes nothing.
- **To expect:** with the charger float held at 4.1 V the battery sits at about **72 %**, not
  100 % (section 6). That is the true charge relative to the 4.4 V design, not an error.

## 2. What mainline 7.4-rc already has

| What | Where | State |
|---|---|---|
| MT6358 MFD, regulators, RTC, keys | `drivers/mfd/mt6397-core.c`, `mt6358-irq.c` | built in, in use |
| PMIC ADC (battery voltage, battery thermistor) | `drivers/iio/adc/mt6359-auxadc.c`, `mediatek,mt6358-auxadc`; channel 0 = `BATADC` (what `hwstat` reads), channel 2 = `BAT_TEMP` | built in (`CONFIG_MEDIATEK_MT6359_AUXADC=y`), in use |
| Gauge device | `mt6397-core.c:80-87` (IRQ resources) and `:172-173` (`MFD_CELL_OF("mt6358-gauge", …, "mediatek,mt6358-gauge")`); the string is in `/src/out/linux-srv/drivers/mfd/mt6397-core.o` | present in the running kernel: the platform device exists, without a driver |
| Gauge node | `arch/arm64/boot/dts/mediatek/mt6358.dtsi:360-366`, enabled in `mt6768-xiaomi-merlin.dts:496-502` with `shunt-resistor-micro-ohms = <10000>`, `mediatek,car-tune-value = <990>`, `monitored-battery`, `power-supplies = <&smb1351>`; in the booted dtb (`P/mainline_boot/out/…-connsys-lpreset-camera.dtb`, node `/soc/pwrap@1000d000/pmic/fuel-gauge`) | present |
| Battery node | `mt6768-xiaomi-merlin.dts:21-…` `simple-battery`: 5020 mAh, one OCV table for 25 C | present. I checked the table: it is stock `battery0_profile_t1` resampled to whole percents of 5020 mAh (my generator reproduces all 101 points bit for bit) |
| Battery temperature | thermal zone `battery-thermal` from `thermistor-battery` (NTC on PMIC ADC channel 2) | present |
| Gauge driver | `drivers/power/supply/mt6358-gauge.c` (939 lines, `CONFIG_BATTERY_MT6358`), binding `Documentation/devicetree/bindings/power/supply/mediatek,mt6358-gauge.yaml` | **not built** (`# CONFIG_BATTERY_MT6358 is not set`) |
| Charger | `smb1351-charger.c`, power supply `smb1351-usb` | built in, in use; has no current readback |

Why the in-tree driver is not what this task asked for (from reading it, it was not run):

- PMIC writes in `mt6358_fg_hw_init()` at every probe: clock ungate `BM_TOP_CKPDN_CON0_CLR`
  (line 655, outside the gauge block), `FG_ON` and both sleep enables (661), `BATON_CON0`
  debounce (669, battery-detect block), `AUXADC_NAG_0` (679, ADC block), `FGADC_SOFF_CON0` (684),
  `FGADC_ANA_TEST_CON0`/`FGADC_ANA_CON0` (689, 694), and when `FG_RSTB_STATUS` is 0 a **reset of
  the coulomb counter** (709-721).
- `CARTH_CON4..7` thresholds (470-481) and three PMIC interrupts (860-876; enabling one writes
  the PMIC interrupt enable registers, `mt6358-irq.c:123`).
- An RTC spare cell (`state-of-charge` nvmem cell) is written from the 10 s monitor work (431).
- On a latch timeout it sets `FG_ON` (211).
- State of charge = OCV estimate once at probe (the PMIC's power-on ADC latch, 25 C table, no
  correction for current) + the whole counter value. The counter is not zeroed on a warm boot,
  so the two do not refer to the same moment, and nothing ever corrects the estimate later.

If the orchestrator prefers the in-tree driver anyway: `CONFIG_BATTERY_MT6358=y`, nothing else
is missing. The two drivers match the same compatible, so only one of them may be present.

## 3. Constants: where each one comes from

| Constant | Value used | Source | Status |
|---|---|---|---|
| Sense resistor (R_sense, "R_FG") | 10 mOhm (`shunt-resistor-micro-ohms = <10000>`, already in the booted tree) | `mtk_battery_property.h:22` `#define R_FG_VALUE 10 /* mOhm */`; stock dts line 3016 `R_FG_VALUE = <0x0a>`, read with `UNIT_TRANS_10` at `mtk_battery_core.c:965` (unit 0.1 mOhm, so 100 = no scaling: vendor gauge lines 1040-1047) | vendor value, not measured |
| Car tune | 990 / 1000 (`mediatek,car-tune-value = <990>`, already in the booted tree) | `mtk_battery_property.h:26` `#define CAR_TUNE_VALUE 99`, times `UNIT_TRANS_10` at `mtk_battery_core.c:484`; stock dts line 3020 has the same 99 | **default only.** `CALIBRATE_CAR_TUNE_VALUE_BY_META_TOOL` is defined (`mtk_battery_property.h:100`), so stock Android replaced it at boot with a per-phone factory value from nvram (`mtk_battery_core.c:3946-3957`, log line `[fr] cali_car_tune = …`). That value is not in any backup or log I have. Assumption: 990 is close; the error is a gain error of current and charge, typically a few percent |
| Current LSB | 381.47 uA at 10 mOhm | vendor gauge line 38 `UNIT_FGCURRENT (381470)`, used at 1026-1027 | vendor |
| Coulomb counter LSB | 190.735 uAs per count of the 32-bit counter = 0.052982 uAh | vendor gauge lines 47-52: `UNIT_FGCAR_ZCV (190735) /* CHARGE_LSB = 190.735 uAs, unit 2^0 LSB */`, `CAR_TO_REG_FACTOR 0x49BA /* 3600*1000*1000/CHARGE_LSB */`, and line 40 `UNIT_FGCAR (108507) /* CHARGE_LSB 190735 * 2^11 / 3600 */` for the 20-bit read | vendor. The vendor's coulomb read drops the low 11 bits (lines 1223-1224); I use all 32 as its threshold code does (lines 1618-1621, 1647-1672). Checked equal within 0.27 mAh over the whole range (section 9) |
| Counter is signed, positive = charging | | vendor gauge 1016-1024 (current), 1259-1267 (counter); stock log: counter rises from -131 to -100 while the charger is attached | vendor + log |
| Average current register LSB | 190.735 uA, 28 bits signed | vendor gauge line 49 and 420-460 | vendor; only shown in `fg_state`, not used by the algorithm |
| Gauge time counter | 0.5 s per count | vendor gauge lines 46 and 2412 (`time * UNIT_TIME / 100`, `UNIT_TIME 50`); stock log: 48 counts-seconds between two lines 48.03 s apart | vendor + log, seen only while charging at about 200 mA; used only as a hint that the gauge runs (a warning, not a refusal) |
| Battery voltage ADC | 5.4 V / 32768 per count | mainline `mt6359-auxadc.c` channel `BATADC` (ratio 3, 1.8 V reference, 15 bits); vendor gauge 65-66, 92-109 gives the same | mainline driver, same reading as `hwstat` |
| Full charge | 5020 mAh | already in the booted tree (`charge-full-design-microamp-hours`); vendor `mtk_battery.c:391` `int qmax = 5020 * 1000`; stock log `qmax:5020000` | vendor. Design value: the real capacity of this cell after its years is not known (the stock gauge had learned "aging 10000" = no loss, stock log line 283, for what that is worth) |
| OCV tables | five tables, 50/25/10/0/-10 C | stock dts lines 3024-3028 (`TEMPERATURE_T0..T4`), 3045-3057 (`battery0_profile_t0..t4`), 3060-3072 (`battery1_…`); row = discharged mAh x10, OCV in 0.1 mV, resistance in 0.1 mOhm (`mtk_battery_core.c:852-893`) | vendor data. The **unit of the third column (0.1 mOhm)** is my assumption from the size of the numbers (1130 = 113 mOhm); the struct comment says only "Ohm" |
| Which of the two profiles | battery0 ("NVT") by default | `mtk_battery_core.c:361-423`: battery ID pin on SoC ADC channel 2 (stock dts 3011), 492-544.5 mV = battery 0, 570-630 mV = battery 1, anything else falls back to battery 0 (`:926-928`); thresholds `mtk_battery_table.h:46-49` | **which cell this phone has is a live check** (section 11). The booted tree already carries battery0. The two 25 C curves differ by at most a few percent of charge |
| Internal resistance for the I x R correction | 116.7 mOhm at 25 C (overlay) or 113 mOhm (built-in default without the overlay) | mean of the third profile column between 20 % and 80 % discharged; default = first row of `battery0_profile_t1` | vendor data under the unit assumption above; `FG_METER_RESISTANCE` (stock dts 3019, 7.5 mOhm if in the same unit) is ignored |
| Rest criterion: +-30 mA for 15 min | module parameters `rest_current_ma`, `rest_time_s` | | **my choice**, not from the vendor (the vendor algorithm is in the closed `fuelgauged`) |
| Status dead band +-20 mA, poll 10 s | | | my choice |

## 4. PMIC safety: every register the module writes

The module writes **one register, `MT6358_FGADC_CON1` (0x0d0a)**, in the fuel gauge block, in
`fg_read_counters()` and `fg_release_latch()`. Nothing else in the module calls a regmap write.

| # | Write (regmap_update_bits) | Vendor line doing the same | Why |
|---|---|---|---|
| 1 | `FGADC_CON1`: value 0x0001 under mask 0x1F0F (set `FG_SW_READ_PRE`; write 0 to `FG_SW_RSTCLR`, `FG_SW_CR`, `FG_SW_CLEAR` and to the reset bits 8-12) | vendor gauge line 1599 (`pmic_config_interface(MT6358_FGADC_CON1, 0x0001, 0x1F0F, 0x0)`); the same request with mask 0x1F05 at 1203 (coulomb read) and 2393 (time read), with mask 0x000F at 969 (current read) and 401 (average current) | The counters cannot be read consistently while they run: this asks the gauge to copy them into the readable registers. Then the module polls `FG_LATCHDATA_ST` (bit 15) like vendor 972 / 218-231 |
| 2 | `FGADC_CON1`: value 0x0008 under mask 0x000F (`FG_SW_CLEAR`) | vendor gauge lines 993, 1238, 1630, 2424 | releases the latch; then poll bit 15 = 0 (vendor 999) |
| 3 | `FGADC_CON1`: value 0x0000 under mask 0x000F | vendor gauge lines 1009, 1250, 1642, 2437 ("Recover original settings") | leaves the register idle |

Notes on these three:

- Mask 0x1F0F in write 1 also writes 0 to the counter reset bits (8-12). In normal state they
  are 0 and nothing changes. If the boot loader left one set (counter held in reset), this
  releases it, exactly as every vendor coulomb read does; the module prints a warning with the
  register value first. It never writes a 1 to a reset bit: **the counter is never reset.**
- `regmap_update_bits` reads the register and writes it back with the masked bits changed, the
  same read-modify-write as the vendor's `pmic_config_interface`.
- Writes 2 and 3 alone are also done once at probe if `FGADC_CON1` shows a latch left pending.
- Frequency: one handshake per poll (10 s), plus one per sysfs read (cached for 100 ms).

Not written, although the vendor or the in-tree driver do: `FG_ON`, clock gates, sleep settings,
`RG_FG_OFFSET_SWAP`, battery-detect debounce, `AUXADC_NAG`, thresholds, interrupt enables, RTC
spare registers, any charger, regulator or power-key register.

Indirect: the battery voltage and the battery temperature are read through the mainline
`mt6359-auxadc` driver (voltage directly through IIO, temperature through the `battery-thermal`
zone and its NTC driver), and that driver does its own request writes in the AUXADC block: the
same thing `hwstat` and the thermal zones already cause. The module adds two such conversions
per poll (10 s), five voltage conversions at load, and one or two per sysfs read of
`voltage_now`, `temp`, `fg_state` or a uevent.

The handshake waits up to 200 ms for `FG_LATCHDATA_ST` (the vendor polls 1000 register reads
without delay, lines 972-980); a timeout is reported as an error and the latch is released.

Registers only read (addresses from upmu_hw.h, lines in the driver source): `SWCID` 0x000a,
`BM_TOP_CKPDN_CON0` 0x0c0c, `FGADC0_DSN_ID` 0x0d00, `FGADC_CON0` 0x0d08, `FGADC_RST_CON0` 0x0d12,
`FGADC_CAR_CON0/1` 0x0d14/16, `FGADC_IAVG_CON0/1` 0x0d30/32, `FGADC_NTER_CON0/1` 0x0d3c/3e,
`FGADC_CUR_CON0` 0x0d8a, `BATON_ANA_MON0` 0x0e0a. The mainline header
`include/linux/mfd/mt6358/registers.h` has the same addresses.

## 5. What the module reports

Power supply `mt6358-battery` (`/sys/class/power_supply/mt6358-battery/`):

| Property | Source |
|---|---|
| `voltage_now` (uV) | PMIC ADC channel `BATADC` through IIO: the same reading as `hwstat` |
| `current_now` (uA, + = into the battery) | `FG_CURRENT_OUT` x 381.47 uA x 10 mOhm / shunt x car tune / 1000 |
| `current_avg` (uA) | change of the coulomb counter over the last poll period / time. Not the PMIC's `FG_IAVG` register, whose averaging window I do not know (that one is in `fg_state` as `iavg_ua`) |
| `charge_counter` (uAh, signed) | the 32-bit coulomb counter since it was last reset by somebody else (boot loader, stock Android) |
| `charge_now` (uAh), `capacity` (%) | section 6 |
| `charge_full_design` | `charge-full-design-microamp-hours` of the battery node |
| `temp` (0.1 C) | thermal zone `battery-thermal`; missing zone = no `temp`, 25 C assumed for the table |
| `status` | `Discharging` if the gauge sees more than 20 mA leaving the battery; otherwise the charger's status (`power-supplies` phandle); without a charger `Charging` above +20 mA, else `Not charging` |
| `present` | `AD_BATON_UNDET` (read only) |
| `fg_state` (extra file) | anchor (kind, age, permille, OCV), rest timer, raw counters, the four gauge control registers, constants in use |

`upower`, desktop battery applets and `/sys/class/power_supply/*/capacity` readers pick it up
as a normal battery.

## 6. The charge percentage: algorithm and its errors

    charge_now = charge at the last anchor + (coulomb counter now - counter at the anchor)
    capacity   = charge_now / 5020 mAh, clamped to 0..100

- **Anchor at load:** five voltage and current samples over 1.2 s; OCV = V - I x R_internal(T);
  percent from the OCV table of the nearest temperature. Called `loaded` in `fg_state`.
- **Anchor at rest:** while the average current of every poll period (from the counter) stays
  within +-30 mA, a rest timer runs; a short burst of load inside a period does not reset it.
  After 15 min, at the first poll whose instantaneous current is also within +-30 mA, the
  anchor is taken again from the voltage and the current of that moment (`rested`), and again
  after every further 15 min of rest. Each one is logged: `rested 900 s at … uV …: OCV … = 72.3 % (coulomb count said 74 %)`, so the log shows
  how far the count had drifted.
- At the ends (above 100 %, below 0 %) the anchor is moved instead of counting further.
- Nothing is stored over a reboot; the first estimate after a boot is a `loaded` one.

Error sources, largest first:

1. **First estimate under load.** With 1 A of charge current the correction is about 115 mV and
   R_internal is known to perhaps +-50 % (unit assumption, age, state of charge): tens of mV,
   which is 5-15 % of charge in the flat part of the curve. Small when the phone sits on a
   charger that has finished (current near zero), which is this phone's normal state.
2. **Flat OCV curve.** 10 mV of voltage error is 1.0 % at 4.10 V but 3.2 % at 3.80 V and 2.4 %
   at 3.70 V (from the 25 C table). A rest anchor between about 20 % and 55 % is only good to
   +-5 %. The ADC's own error (tens of mV possible, uncalibrated here) goes in the same way.
3. **Rest too short.** After a charge the cell voltage keeps sinking for up to an hour; 15 min
   leaves it some 5-20 mV high. Repeated anchors every 15 min converge. On discharge the phone
   never rests (it always draws more than 30 mA), so on battery it is pure coulomb counting
   from the last anchor.
4. **Car tune and shunt** (section 3): a gain error of a few percent on every counted mAh.
5. **Counter offset.** The gauge's zero offset is not calibrated by this module (the vendor's
   offset handling lives in the PMIC and in the closed daemon). An offset of 1 mA is 24 mAh
   (0.5 %) per day; rest anchors remove it on a plugged-in phone, nothing removes it during a
   long discharge.
6. **Capacity.** 5020 mAh is the design value; an aged cell holds less, so the percentage falls
   faster than counted near the bottom. No learning of the real capacity.
7. **Temperature.** Nearest table, no interpolation between tables; without the overlay only
   the 25 C table exists.
8. **Cell maker.** Wrong profile (section 3): a few percent.

The 4.1 V float: the OCV table puts 4.10 V at 1393 of 5020 mAh discharged, **72 %**. With
`battery-care.service` the phone will charge to about 72 % and stay there, and `charge_now` will
read about 3.6 Ah. (At the charger's own 4.4 V it would be 98-99 %.) I did not rescale this to
show 100 %: the task says not to touch the float, and a percentage that silently means "of
4.1 V" would mislead when the phone runs on battery. If a display of "full" is wanted, that is
a one-line choice for user space (`capacity * 100 / 72`).

## 7. If the gauge block is not running

The coulomb counter only counts if `FG_ON` (`FGADC_CON0` bit 0) is set and its clocks are not
gated (`BM_TOP_CKPDN_CON0` bits 3 and 4). The vendor kernel never sets these: no line in
`/k/kernel` writes `PMIC_FG_ON` or the two clock gates for MT6358 (grep over
`drivers/misc/mediatek/pmic` and `drivers/power/supply/mediatek`). On stock the boot loader did
it. Our chain is stock preloader, mainline TF-A, U-Boot in the `lk` partition, so the stock LK
no longer runs; whether the preloader alone leaves the gauge running, or whether it simply
still runs from before (the block keeps its state while the battery is connected), cannot be
known offline.

What the module does: before any write it reads `FGADC_CON0`, `FGADC_CON1`,
`BM_TOP_CKPDN_CON0`, `FGADC_RST_CON0` and prints them. If `FG_ON` is clear it prints
`the fuel gauge is not running …` and fails with ENODEV **without having written anything**
(`force=1` skips this refusal for an experiment; it adds no writes).

Two more signs are only warnings, because nobody has seen their values on a running gauge of
this phone and a wrong guess would cost a round trip: the two clock gate bits being set, and the
gauge's time counter not advancing during the 1.2 s of the first reads (2 counts per second
were seen on stock at 200 mA of charge current; near 0 mA, where this phone usually sits, the
gauge may idle in its sleep modes and I do not know what the counter does then). If the gauge
really is stopped although `FG_ON` is set, it shows as a `charge_counter` that never moves while
`current_now` is clearly not zero: `fg_test.sh count` fails on exactly that.

If that happens there is no vendor kernel line that would justify an enable write, so I did not
implement one. The options then, for the orchestrator to decide:

- the in-tree driver (`CONFIG_BATTERY_MT6358`), which enables the block itself (its writes are
  listed in section 2), possibly run once and then replaced by this module;
- or the same enable done in U-Boot.

## 8. Test on the phone

Files to copy: `out/mt6358_fg_lite.ko`, `test/fg_test.sh`. As root:

    sh fg_test.sh load /root/mt6358_fg_lite.ko
    sh fg_test.sh check
    sh fg_test.sh count 180
    sh fg_test.sh unplug 120        # over WiFi ssh; needs the user at the cable

Each prints `PASS` / `FAIL` / `INFO` lines and `RESULT: PASS` or `RESULT: FAIL (n)`.
(`rmmod mt6358_fg_lite` unloads it; it leaves `FGADC_CON1` idle.)

**load.** Pass: `dmesg` shows three lines from `mt6358-fg-lite` and
`/sys/class/power_supply/mt6358-battery` exists:

    mt6358-fg-lite …: SWCID 0x58xx FGADC0_DSN_ID 0x…. FGADC_CON0 0x…1 FGADC_CON1 0x0000 BM_TOP_CKPDN_CON0 0x…. FGADC_RST_CON0 0x….
    mt6358-fg-lite …: time counter N -> N+2 (or +3) in 1200 ms, car_raw …, current … uA, iavg … uA (valid .), vbat … uV
    mt6358-fg-lite …: shunt 10000 uOhm, car tune 990, full 5020000 uAh, R_int 113000 uOhm at .. C; first estimate: OCV … uV = ..% 

The chip is identified by `SWCID` high byte 0x58 (the MFD core checked the same already); the
gauge block by known behaviour: `FG_ON` set, the latch answers, the time counter advances 2 per
second. Fail: `the fuel gauge is not running` (section 7), `did not latch its counters`, or no
line at all (no device, or a probe that waits for a supplier: the script then prints
`waiting_for_supplier`, the deferred probe list and the gauge platform devices). The warnings
`clock gate bits are set` and `time counter did not advance` do not fail the load; the script
repeats them as INFO. Please keep the first line in the report either way: `FGADC0_DSN_ID`, `FGADC_CON0`, `BM_TOP_CKPDN_CON0` and `FGADC_RST_CON0` are values nobody has
seen yet on this boot chain.

**check.** What is judged:

| Check | Pass | What it proves |
|---|---|---|
| `voltage_now` against `hwstat`'s ADC value | within 30 mV, and 3.30-4.45 V | only the plumbing: it is the same ADC channel, so it cannot disagree by much |
| `FGADC_CON0` bit 0 set, `FGADC_CON1` idle after reads | | gauge on, handshake leaves the register clean |
| gauge time counter | 2 counts per second +-3 over 5 s; judged only when more than 60 mA flows, otherwise INFO | the block is clocked and running |
| current against the charger | charger `Charging`: +20 mA … charge current setting + 10 %; charger `Full`/`Not charging`: within +-60 mA; no charger: -40 … -2500 mA | **sign and rough size.** A wrong sign or a factor of 2 fails here |
| `status` | not anything but `Discharging` while more than 20 mA leaves the battery | |
| `temp` | 5-55 C | |
| `capacity` against the OCV table at the present voltage | only judged when the battery current is within +-100 mA: within 3 % if the anchor is `rested`, 10 % if `loaded` | the anchor logic; under more current it prints INFO only |

**count.** Samples `current_now` every second and compares the integral with the movement of
`charge_counter`. Pass: within 15 % or 0.15 mAh, and the gauge time counter matches the system
clock within 2 %. This checks two different registers (current, coulomb counter) with two
different unit constants against each other and against time, and it is the test that catches a
gauge that is on but not counting. It proves little when the battery rests (the script says
so, and does not judge the time counter then): run it once while the battery charges, or
unplugged.

**unplug** (user at the cable): pass = at least 10 s with charger offline, `status`
`Discharging`, current below -40 mA; and at the end charger online and no drain. This is the
real proof of the current sign.

**Rest anchor** (no command, just time): leave the phone on the charger. After the charger has
finished and 15 min of rest, `dmesg` gets a `rested … OCV … = NN.N %` line, `fg_state` shows
`anchor_kind rested`, and `check` then requires capacity within 3 % of the table. At the 4.1 V
float expect 72 % +-3.

What these tests cannot prove: the absolute accuracy of the current (the charger has no current
readback; a USB power meter on the cable would be the independent reference: at a known charge
current, cable power ≈ (battery voltage x battery current + system power) / efficiency), and the
car tune value.

## 9. What was verified offline, and how

`scripts/build.sh` (log: `out/build.log`):

- module builds against `/src/out/linux-srv` (7.4.0-rc5-next-20261203mt6768-srv1+) with `W=1`,
  no warnings, modpost clean; all 43 undefined symbols are exported in that tree's
  `Module.symvers` (checked by hand, the build uses `KBUILD_MODPOST_WARN=1`);
- both overlays compile and apply with `fdtoverlay` to the booted dtb (`out/check-*.dtb`, five
  OCV tables each); the generated 25 C table of battery 0 equals the table already in mainline;
- `test/fg_math_test.c` compiles the driver's own arithmetic (`driver/fg_math.h`) on the build
  machine, all 16 checks pass:
  - `current_now` equals a literal transcription of the vendor's `fgauge_read_current()` for all
    65536 raw values within 0.58 mA (the vendor truncates and is one count off for negatives);
  - `charge_counter` equals the vendor's `fgauge_get_coulomb()` across the 32-bit range within
    0.27 mAh; the average-current register conversion within 0.1 mA;
  - the vendor's units agree with this phone's stock log: counter -131 -> -100 (0.1 mAh) in 48 s
    of gauge time = 232.5 mA, while the gauge's own average current read 223.1 and 233.5 mA;
  - counter wrap, clamping, table lookup (monotonic, ends, 4.10 V = 72.2 %), I x R correction.
- `test/fg_test.sh` was run under `dash` against a mock sysfs tree (syntax and the judging
  logic), not against the phone.

## 10. Files

    driver/mt6358_fg_lite.c   the module          driver/fg_math.h   its arithmetic
    driver/Makefile
    dts/merlin-battery-nvt.dtso, dts/merlin-battery-cosmx.dtso   battery profile overlays (generated)
    tools/profile_dump.py     prints the stock profiles; compares with a mainline table
    tools/gen_battery_dtso.py generates the overlays from the stock device tree
    scripts/build.sh          builds everything, runs the offline test
    test/fg_math_test.c       offline arithmetic test
    test/fg_test.sh           the test to run on the phone
    out/mt6358_fg_lite.ko     built module        out/*.dtbo, out/check-*.dtb, out/build.log

The device tree fragment, when the orchestrator builds the next dtb (optional, improves cold
and hot behaviour and the I x R correction):
`fdtoverlay -i <booted>.dtb -o <new>.dtb out/merlin-battery-nvt.dtbo` (or `-cosmx`, by the
battery ID check below). It replaces `ocv-capacity-celsius` (now `<50 25 10 0 (-10)>`), adds
`ocv-capacity-table-0..4`, `factory-internal-resistance-micro-ohms` and
`resistance-temp-table`. It changes nothing for the charger driver. The gauge node itself needs
no change.

To load the module at every boot: copy it to `/lib/modules/$(uname -r)/extra/`, `depmod -a`;
udev then loads it by its device tree alias (`of:N*T*Cmediatek,mt6358-gauge`).

## 11. Needs from the orchestrator and the user

Kernel config: **none** for the module (uses `POWER_SUPPLY`, `IIO`, `THERMAL`, `MFD_MT6397`,
`MEDIATEK_MT6359_AUXADC`, all `=y`). Do **not** also enable `CONFIG_BATTERY_MT6358`: it would
take the device first.

Live checks (read-only):

1. `sh fg_test.sh load …` and the first `dmesg` line (register values), section 8.
2. Cell maker: `for d in /sys/bus/iio/devices/iio:device*; do echo "$d $(cat $d/name)"; done`,
   then for the one named `11001000.adc`: `cat …/in_voltage2_input` (mV). 492-544 = NVT =
   `merlin-battery-nvt` (what the booted tree already has); 570-630 = COSMX =
   `merlin-battery-cosmx`. Anything else is **inconclusive**, not "NVT": stock fell back to
   the NVT profile for an unknown ID, but under mainline a reading outside both windows may
   only mean that the pull-up rail of the ID pin is not powered. Keep the NVT profile then.
3. `fg_test.sh check`, `count`, and a `check` again after the first `rested` line in `dmesg`.
4. A day of `hwlog`: add capacity and current to it (below) to see the drift between rest
   anchors.

Only the user can do: unplug and replug the charger for `fg_test.sh unplug`; optionally read a
USB power meter during charging.

Changes outside my directory that I suggest (not made):

- `mainline_boot/rootfs/overlay/usr/local/bin/hwstat`, after the charger line:

      G=/sys/class/power_supply/mt6358-battery
      [ -d $G ] && echo "gauge        $(cat $G/capacity) %, $(( $(cat $G/current_now)/1000 )) mA, $(( $(cat $G/charge_now)/1000 )) of $(( $(cat $G/charge_full_design)/1000 )) mAh, $(cat $G/status)"

- `hwlog`: two more columns, `capacity` and `current_now`.
- `mainline_boot/README.md`, row "Battery, charger": gauge module, 72 % plateau at the 4.1 V
  float.

## 12. Proven and not proven

Proven (offline): the module compiles and links against the running kernel's build tree; the
device and the node it binds to exist in the running kernel and the booted dtb; its unit
conversions equal the vendor's; the vendor's units fit a real log of this phone; the battery
tables are the stock ones; the list of PMIC writes in section 4 is complete (the only regmap
write calls in the source are in `fg_read_counters()` and `fg_release_latch()`).

Not proven (needs the phone): that the gauge block runs under this boot chain; that the latch
handshake works as on stock; every measured value; that the module binds (expected, since the
platform device with that compatible exists, but not seen); the rest logic over hours; the
power supply core's behaviour with five OCV tables (read from the 7.4-rc source, not run).

Assumed: car tune 990 (the per-phone factory value is unknown); cell maker NVT; third profile
column in 0.1 mOhm; rest criterion 30 mA / 15 min; that the latch answers within 200 ms; that
set clock gate bits or a standing time counter at idle do not by themselves mean a stopped
gauge (both only warn); that the PMIC's coulomb counter was running continuously (it does not
matter for the percentage, which uses only differences).

Open risks: gauge not running (section 7); battery ID says COSMX (use the other overlay); the
charger's `Charging` status while no current flows would show as `Charging` (status follows the
charger unless the battery is being drained); a counter offset larger than 30 mA would stop
rest detection (visible as `window_ua` in `fg_state` with the charger finished: raise
`rest_current_ma`).
