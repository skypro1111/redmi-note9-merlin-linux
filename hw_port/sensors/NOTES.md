# Sensors of the Redmi Note 9 (merlin) on mainline: notes of the `sensors` agent, 2026-12-12

Offline work: I have no access to the phone. The modules build without warnings against
`/src/out/linux-srv`, the overlays apply to the `-hw` device tree and were checked by decompiling,
the tools pass their self-tests on synthetic data. What that proves and what it does not is in
section 9.

Two rounds. Sections 2 to 6 were written before anything ran on the phone. The coordinator then
ran the first checks (results in section 10); sections 11 to 13 answer them, and the delivery
table, the test list (7) and the verified/assumed list (9) are up to date with both rounds.
Where an early section is overtaken, it says so.

Path shorthand:

- `V/` = vendor kernel, `/k/kernel/` in volume `merlin_kernel_src`
- `M/` = mainline source of the running kernel, `/src/linux/` (commit `00a2742ca`)
- `DWS` = `V/drivers/misc/mediatek/dws/mt6768/merlin.dws` (the board's pin table, XML)
- `PF` = `M/include/dt-bindings/pinctrl/mediatek,mt6768-pinfunc.h`
- `DTS` = `M/arch/arm64/boot/dts/mediatek/mt6768-xiaomi-merlin.dts`
- `FW` = the stock sensor hub firmware: part `tinysys-scp-CM4_A` of
  `device_backups/redmi/mainline_prep_20261211/partitions/scp1.img` (md5 `4d790126…`, `scp2.img` is
  identical). "FW 0x…" is an offset inside that part (image offset 0x16b0, length 0x9f4bd).
  `ref/scpfw_tools/scp_cust.py` prints every table quoted here (`ref/scp_cust_tables.txt`);
  `ref/icm_fw_excerpts.txt` holds the disassembly quoted here.
- `LIVE` = `hw_port/live/REPORT.md` (tonight's live check)

## 1. What is delivered

| File | What |
|---|---|
| `tools/imu_spidev.py`, `test/imu_spidev_test.sh` | user space over spidev, no module, no reboot: `id` (reads only), `gravity` (three sensor register writes), `replay` (round 2: sets up the mainline driver's register state and the variant's, measures the gyroscope in each) |
| `driver/inv_icm42600/` | the mainline ICM-426xx driver (SPI part) and its timestamp helper with an ICM-40607 entry added (round 2; three files changed, the rest identical to mainline, `out/build.log` lists them), `Kbuild` for an out-of-tree build |
| `out/inv_sensors_timestamp.ko`, `out/inv-icm42600.ko`, `out/inv-icm42600-spi.ko` | built from that for `7.4.0-rc5-next-20261203mt6768-srv1+`, no warnings with `W=1`. **Replaces the modules of round 1.** `icm40607_quirks=0` makes them behave as unmodified mainline |
| `patches/0003-…inv_icm42600-add-icm40607.patch` | the same driver change as a patch against `/src/linux` |
| `dts/merlin-imu-icm426xx.dtso`, `out/merlin-imu-icm40607.dtbo` (and `icm426{02,05,86,88}`) | overlay: `imu@0` becomes an ICM (compatible, interrupt trigger, mount matrix). For this phone: `icm40607`, compatible `"invensense,icm40607", "invensense,icm42605"` |
| `dts/merlin-mag-ak09918.dtso`, `out/merlin-mag-ak09918.dtbo` | overlay: magnetometer mount matrix as the stock firmware has it |
| `out/hw-sensors-icm40607.dtb` | the `-hw` tree with those two overlays applied: the tree to RAM boot |
| `out/check-merlin-mag-ak09918.dtb` | the `-hw` tree with only the magnetometer overlay |
| `dts/merlin-sar-sx9325.dtso`, `out/merlin-sar-sx9325.dtbo` | optional, untested: node for the SAR sensor (section 12); not in `hw-sensors-icm40607.dtb` |
| `tools/imu_iio.py`, `test/imu_iio_test.sh` | the test through the kernel driver: `check` (start-up and steady state judged apart), `explain` (finds the setting that makes the gyroscope wrong) |
| `tools/mag_cal.py` | magnetometer test: offset fit over a rotation, magnitude and spread check, Z-sign check |
| `tools/i2c_id_probe.py` | ID registers of the SAR sensor and the barometer on i2c1, with controls |
| `test/sensors_selfcheck.sh` | read-only: light sensor line, magnetometer reading, the ID probe, PMIC registers behind `batt_v` before and after a read |
| `patches/0001-…ak8975…patch` | kernel fix for the magnetometer scale (for the next kernel build) |
| `patches/0002-…mt6359-auxadc…patch` | kernel fix proposed for the `batt_v` timeout (not tested; section 4) |
| `scripts/build.sh`, `scripts/mkpatches.py`, `out/build.log` | how all of the above is built, and the log |
| `ref/` | firmware table dump, disassembly excerpts, the two scripts that made them |
| `phosh/` | round 3: screen rotation and ambient light through iio-sensor-proxy (udev rule with the mount matrix, test script, offline bench); its own `phosh/NOTES.md` |

## 2. Accelerometer / gyroscope

### 2.1 Answer

Outcome (a): the chip is on pins the application processor drives, and our device tree already
has the right bus, chip select and interrupt pin. **The node names the wrong chip.** Tonight's
"dead" reading is the reset state of an InvenSense ICM-4x6xx seen through the BMI160 register map.
The sensor hub is not needed.

### 2.2 Wiring, with sources

| Item | Value | Source |
|---|---|---|
| Stock owner of the bus | the sensor hub (SCP), not Linux | `V/arch/arm64/configs/merlin_defconfig:145` `CONFIG_CUSTOM_KERNEL_SENSORHUB=y`, `:166` `CONFIG_MTK_TINYSYS_SCP_SUPPORT=y`, `:380` `CONFIG_NANOHUB=y`; `info/stock-spi.txt` has no device on spi1; stock DTB node `spi1@11010000` has no child |
| Pins | GPIO85 MISO, GPIO86 CS, GPIO87 MOSI, GPIO88 CLK | `DWS:1021-1060`: gpio85..88 `def_mode` 2. `PF:453,459,466,472`: mode 2 = `SCP_SPI1_MI/CS/MO/CK`; `PF:452,458,465,471`: mode 1 of the same four pads = `SPI1_A_MI/CSB/MO/CLK`. `DTS:918-931` muxes mode 1 |
| Bus | SCP SPI bus 1 = AP `spi1` (0x11010000), chip select 0 | `FW 0x316f0, 0x31704, 0x31718`: table entries `bmi160`, `icm4x6xx`, `bmi2xy`, all bus 1; the driver prints the field as "acc spi_num" (`FW 0x92fc6`, excerpt 4) |
| Other SCP SPI option, not used | GPIO13..16 = `SCP_SPI0` in mode 3 | `PF:95,101,107,114`; `DWS` gpio13..16 are `def_mode` 2, which is not the SCP function |
| Interrupt | GPIO2, sensor pin INT1, active high, push-pull, pulsed | `DWS:146-153` gpio2 `GPIO_GYRO_EINT_PIN`, input, pull-down; FW table `eint` 2; FW init writes `INT_CONFIG` (0x14) = 0x0b and sets bits 1, 2 of `INT_SOURCE0` (0x65), excerpt 2 |
| SPI mode and speed | mode 0 works (tonight's read returned a valid register); stock uses 5 MHz | `LIVE` 2a; `FW 0x930d2`: speed word 0x4c4b40. Our 4 MHz stays |
| Regulators | not known from any vendor file: the firmware switches no rail for sensors | the chip answered tonight with `vio28` and `vio18` on (`DTS:1011-1012`), so those stay. `vio18` is always-on in our tree, `vio28` is not: it is held by this node and by the light sensor |
| Mount | stock "direction" 3 for the ICM, 2 for both Bosch chips | FW table; direction table `FW 0x31314` (run address 0x31b14) is the same as `V/drivers/misc/mediatek/sensors-1.0/hwmon/hwmsen/hwmsen_helper.c:589-600`; the ICM driver applies it as `out[map[i]] = sign[i] * raw[i]` (excerpt 3) |

Mount matrix for the ICM (direction 3 = sign {1,-1,1}, map {1,0,2}): device X = -chip Y,
device Y = +chip X, device Z = +chip Z, so `"0","-1","0", "1","0","0", "0","0","1"`. The base tree
has `-1,0,0, 0,1,0, 0,0,-1` (direction 4), which no stock table entry uses.

### 2.3 Which chip

The stock firmware carries three accel/gyro drivers for this board and picks one by ID at boot
(strings "bmi160 auto detect success", "bmi260 auto detect success", "ICM42605 detected", …;
`ref/scp_cust_tables.txt`). So "BMI160" in our tree was a guess among three.

Tonight's reading through the `bmi160` driver (`LIVE` 2a): chip ID register 0x00 = 0x00,
accel raw = 1280, 0, 0, gyro raw = 0, 0, 0, `in_accel_scale` = EINVAL. The driver reads accel X
as two bytes at 0x12 (`M/drivers/iio/imu/bmi160/bmi160_core.c`), so 1280 = 0x0500 means register
0x12 = 0x00 and **register 0x13 = 0x05**. MISO has a pull-down (`DTS:927-931`), so an absent chip
would give 0x00 there.

| Candidate | Register 0x00 | Register 0x13 | Fits |
|---|---|---|---|
| BMI160 | chip ID 0xd1 | accel X high byte, noisy | no |
| BMI260/270 (dummy byte first on SPI) | dummy | data, noisy | no: 0x05 is constant |
| LSM6DSM (in the firmware, no table entry) | 0x00 | `CTRL4_C` = 0x00; 0x12 = `CTRL3_C` = 0x04 | no: would read 4, not 1280 |
| ICM-4x6xx | undefined, reads 0x00 | `DRIVE_CONFIG`, reset value 0x05 | yes: also 0x14 `INT_CONFIG` = 0, 0x16 `FIFO_CONFIG` = 0, 0x0c..0x11 = 0 |

`DRIVE_CONFIG` at 0x13 with reset value 0x05: ICM-40609-D data sheet (search result snippet
"register DRIVE_CONFIG, address 0x13, bank 0 … Reset value: 0x05"), and the ICM-42605 / ICM-42688
reset table in https://rigless-176d22.gitlab.io/src/rigless/chip/icm426xx.rs.html (`rw(0,
DRIVE_CONFIG, 0x05)`). `in_accel_scale` = EINVAL fits too: the BMI160 range register 0x41 holds
something else.

WHO_AM_I values the stock driver accepts (`FW 0x93138`, excerpt 1; register 0x75): 0x38 ICM-40607,
0x41 ICM-42602, 0x42 ICM-42605, 0x44 ICM-42686, 0x47 ICM-42688, any other 0x4x "UN_IDENDITY".
Round 2: the phone reads 0x38, so it is an **ICM-40607** (section 10).

### 2.4 Driver

- Mainline `inv_icm42600` (`M/drivers/iio/imu/inv_icm42600/`): 0x41, 0x42, 0x44, 0x47 are in its
  table (`inv_icm42600.h:382-388`). A WHO_AM_I that differs from the compatible only prints a line
  (`inv_icm42600_core.c:532-536`); 0x00 and 0xff fail the probe (`:527-530`). It uses only INT1
  (`:741`), sets the pin push-pull unless `drive-open-drain` is given, active high and pulsed for a
  rising-edge interrupt (`:652-672`): the same as stock.
- ICM-40607 (0x38) is not in the mainline table. Round 2: through the `icm42605` compatible the
  unmodified driver binds, the accelerometer is right and the gyroscope is not; section 11 has
  the analysis and the driver entry made for it.
- The kernel has `CONFIG_BMI160_SPI=y` and no `CONFIG_INV_ICM42600_SPI` (`/src/out/linux-srv/.config`),
  so the driver is built out of tree.
- The bound `bmi160` driver writes to registers 0x7e, 0x53, 0x54, 0x56 of the chip at probe. On an
  ICM those are an unused address, `ACCEL_CONFIG1`, `TMST_CONFIG` and `APEX_CONFIG0`. Harmless
  while the sensor is off; both my tests start with the chip's soft reset.

### 2.5 The sensor hub, for the record

Not needed for any sensor on this phone: the light sensor and the magnetometer already answer on
the same shared pads (GPIO81/84: `DWS:977-984, 1010-1017` `GPIO_SENSOR0_I2C_SDA/SCL`, mode 2 =
`SCP_SDA0/SCL0`, `PF:435,448`; mode 1 = `SDA1/SCL1`, `DTS:719-722`). Running it would also take
those pads away from Linux again. What it would add is only the software sensors of section 6.
If someone wants it later: firmware is `scp1` (loader + firmware + a DRAM part, each with two
certificates, `ref/scp_cust_tables.txt`), stock LK loads it into the 6 MiB block at 0x9f900000
(stock DTB `mblock-15-SCP-reserved`), the vendor kernel releases the reset
(`V/drivers/misc/mediatek/scp/v02/scp_helper.c:578, 1970`), the sensor protocol is nanohub/CHRE
over `IPI_SENSOR` and `IPI_CHRE` (`V/drivers/misc/mediatek/scp/mt6768/scp_ipi.h:42,58`; kernel side
`V/drivers/misc/mediatek/sensors-1.0/sensorHub/SCP_nanoHub/SCP_nanoHub.c`, 2588 lines). Mainline
`M/drivers/remoteproc/mtk_scp.c` knows MT8183 to MT8195 only (`:1591-1597`), `CONFIG_MTK_SCP` is
off, and TF-A gives the SCP its own bus and memory domain (`/src/boot/tfa/plat/mediatek/mt6768/drivers/devapc/devapc.c:147,160`).
I did not scope it further.

## 3. Magnetometer AK09918

### 3.1 Scale

- Chip: sensitivity 0.15 µT/LSB, fixed; no adjustment registers (AK09918C data sheet,
  https://cdn.sparkfun.com/assets/d/a/e/4/5/AK09918C_Datasheet.pdf; AKM product page, same value).
- Driver: `M/drivers/iio/magnetometer/ak8975.c:376-398`, the `AK09918` entry, reuses
  `ak09912_raw_to_gauss` (`:193-196`: `(ASA + 128) * 1500 / 256` micro-gauss) with ASA read from
  0x60..0x62 in "fuse ROM" mode (`:608-642`). The AK09918 has neither. The read returns 0xff, so
  the scale is 383 * 1500 / 256 = 2244 = **0.002244 G/LSB instead of 0.0015**, a factor 1.496.
  This is what `LIVE` 2c saw.
- The compatible is right (`"asahi-kasei,ak09918"` is in the driver, `:1148`; WIA2 0x0c is checked,
  `:529`). No device tree property changes the scale. `CONFIG_AK8975=y` is built in.
- Fix now, user space: field in µT = raw * 0.15 (or driver scale * 100 * 0.6684).
- Fix in the kernel: `patches/0001-iio-magnetometer-ak8975-no-fuse-rom-in-ak09916-ak09918.patch`
  (ASA = 128 for AK09916 and AK09918, no fuse access). Applies to `M/`, compiles. Then
  `in_magn_*_scale` reads 0.001500.

### 3.2 The magnitude test cannot pass without a rotation

Tonight's vector at the right scale: raw (-222.9, 168.4, -1474.0) * 0.15 = (-33, 25, -221) µT,
225 µT. The Earth's field is about 50 µT. The rest is the constant field of the phone's own
magnets at the chip (hard-iron offset). So "25 to 65 µT" holds only after that offset is removed,
and the offset can only be found by turning the phone. `tools/mag_cal.py rotate` fits a sphere to
the readings (centre = offset, radius = field), then requires radius 25..65 µT and 95 % of the
points within ±15 % of it, and refuses to judge when an axis did not see both signs of the field.
This differs from the task as written (a single reading in range): a single reading cannot be in
range on this phone.

### 3.3 Orientation

- Stock: FW table `akm09918`: I2C bus 0, address 0x0c, direction 2 (`FW 0x3172c`). Direction 2 =
  sign {-1,-1,1}, map {0,1,2}: device X = -chip X, Y = -chip Y, Z = +chip Z. The stock DTB has no
  magnetometer node at all (the vendor's `cust_mag` nodes are not used with the sensor hub).
- Our tree: `-1,0,0, 0,1,0, 0,0,-1` (`DTS:349-351`), which is direction 4.
- The two differ in the signs of Y and Z. I trust the stock table (it is this board's: its light
  sensor entry has interrupt GPIO 10, which is merlin's pin, `DWS:232-239`; the sister board
  lancelot uses GPIO 23). Not proven on the phone, and I did not find the code that applies the
  direction inside the firmware's AK09918 driver (it is in the DRAM part), so a sign flip inside
  that driver cannot be excluded. `mag_cal.py flat` settles Z: with the phone on its back the
  device Z must be negative north of the magnetic equator.
- `out/merlin-mag-ak09918.dtbo` sets the stock matrix. The kernel only exports it.

## 4. `batt_v` (PMIC ADC channel 13) times out

- What the channel is: not a normal ADC request. It is the "impedance" conversion: battery
  voltage sampled in step with the fuel gauge's current sample (`M/drivers/iio/adc/mt6359-auxadc.c:269`;
  path `mt6358_read_imp`, `:485-510`). The driver sets the clock bits in `AUXADC_DCM_CON`
  (0x1260), sets `IMP_AUTORPT_EN` (0x120a bit 15) and waits 32 ms for `AUXADC_IMP0` (0x1208) bit 8
  (`:463-483`, `:31`).
- What the vendor does besides: once at boot it writes `IMPEDANCE_CNT` = 1 (0x1208 bits 5:0),
  `IMPEDANCE_MODE` = 1 (0x1208 bit 15), `IMP_AUTORPT_PRD` = 6 (0x120a bits 9:0):
  `V/drivers/misc/mediatek/pmic/mt6358/v1/pmic_throttling_dlpt.c:1821-1824`; field positions
  `V/drivers/misc/mediatek/include/mt-plat/mt6768/include/mach/upmu_hw.h:8668-8691`. The measuring
  routine itself says "selection setting, move to LK pmic_dlpt_init" (`pmic_throttling_dlpt.c:624`):
  stock LK writes them too. Then it does what mainline does (`:627-655`) and waits 36 ms (`:601`).
- Round 1 reading, **refuted on the phone**: "under U-Boot nobody writes those fields, the sample
  count is 0, so the ready flag never rises". The phone shows 0x1208 = 0x0003, 0x120a = 0x0003,
  0x1260 = 0x02ab, 0x0d08 = 0x2329: sample count 3, mode 0, period 3, fuel gauge on. The count is
  not 0.
- What still differs from the state in which the vendor converts (`pmic_throttling_dlpt.c:617-666`,
  `:1821-1824`):

  | Field | Phone under U-Boot + mainline | Vendor | |
  |---|---|---|---|
  | `IMPEDANCE_MODE` (0x1208 bit 15) | 0 | 1 | meaning not documented in any file I have |
  | `IMPEDANCE_CNT` (0x1208 bits 5:0) | 3 | 1 | samples per result |
  | `IMP_AUTORPT_PRD` (0x120a bits 9:0) | 3 | 6 | unit not documented |
  | wait for the ready flag | 32 ms (`mt6359-auxadc.c:31`) | 36 polls of 1 ms plus bus time (`:601, 634-640`) | |
  | clock bits in 0x1260 | sets bits 1:0, clears both afterwards (`mt6359-auxadc.c:41, 460, 471`) | sets and clears only bit 0, `IMP_CK_SW_MODE` (`:627, 655`) | |

  Our chain is stock preloader, TF-A, U-Boot in the `lk` partition (`mainline_boot/README.md:12`),
  so stock LK, which programs the first three (`:624`), never runs; the values 3 / 0 / 3 are most
  likely the chip's own defaults. So the cause is still "the conversion is not set up the way the
  vendor sets it up", but which of the rows above stops it is **not known**: it cannot be told
  from source, and I have no register description of the MT6358.
- One thing I cannot explain and only report: 0x1260 reads 0x02ab, bits 1:0 = 11, at rest, while
  the mainline driver clears both after every attempt. Either no attempt had been made in that
  boot before the dump, or the bits do not clear.
- Next read-only step: `test/sensors_selfcheck.sh` block 4 now dumps 0x1208, 0x120a, 0x120c
  (`AUXADC_IMP2`: samples taken, count stopped), 0x1260 and 0x10c0 before and after one failed
  read. Samples taken after the read = the conversion runs and only the flag or the time limit is
  wrong; none = it never starts (mode, clock).
- Proof would need a write to the PMIC: `patches/0002` (count 1, mode 1, period 6 before each
  conversion, as the vendor) in a test kernel. It is still the candidate fix and still untested.
  I added nothing that writes PMIC registers from a module.
- Does it matter: no. Channel 0 `bat_adc` reads the same pin through the same divider (4364.8 mV
  against 4.367 V, `LIVE` 2d), and the fuel gauge driver uses channel 0 (`hw_port/gauge/NOTES.md:43,
  80`). The impedance value is only worth more than channel 0 when it is paired with the gauge's
  current sample, and mainline returns no current for MT6358 (`:506-507`).
- Fix, if wanted: `patches/0002-iio-adc-mt6359-auxadc-mt6358-impedance-setup.patch` programs the
  three fields before each conversion. Applies and compiles; untested; the driver is built in, so
  it needs the next kernel build. Which of the three fields matters is the open point above.

## 5. Light / proximity STK3337

- Driver `M/drivers/iio/light/stk3310.c`, compatible `sensortek,stk3337` (`:906`), ID 0x5f known
  (`:65`), read tonight. Stock: FW table `stk3x3x`, I2C bus 0, address 0x47, interrupt GPIO 10.
- Units: `in_illuminance_raw * in_illuminance_scale` is lux by the chip's nominal figures: the
  scale is the gain setting only, 6.4 / 1.6 / 0.4 / 0.1 for gain 1 / 4 / 16 / 64 (`:130-132, 489-501`).
  It is not corrected for the integration time and not calibrated for the cover glass. Tonight's
  four gains gave 19, 34, 36, 37 "lux" for the same light: consistent above a few counts.
- Stock calibration for comparison: the firmware maps raw counts to lux in steps, 328 → 200,
  3125 → 1004, 12621 → 5005, 28430 → 10010, 57694 → 20000 (`FW 0x3164c`), about 0.35 lux per
  count at stock's gain and integration time, which I did not extract. That is what the driver's
  scale gives at gain 16 (0.4). So the numbers are of the right order; anything better needs a
  lux meter.
- `in_proximity_raw` is a bare count (stock thresholds: near above 90, far below 40, at stock's
  settings). `in_intensity_clear_raw` reads 0 on this chip: ignore it (not investigated).
- One-line self-check (also block 1 of `test/sensors_selfcheck.sh`):

  ```
  d=$(dirname "$(grep -l '^stk3337$' /sys/bus/iio/devices/iio:device*/name)"); echo "stk3337 id=$(grep -h '^3e:' /sys/kernel/debug/regmap/1-0047*/registers | cut -d' ' -f2) lux=$(awk -v r="$(cat $d/in_illuminance_raw)" -v s="$(cat $d/in_illuminance_scale)" 'BEGIN{print r*s}') prox=$(cat $d/in_proximity_raw) it=$(cat $d/in_illuminance_integration_time)"
  ```

  Pass: `id=5f`, a lux figure that follows the light, `prox` that rises under a hand.

## 6. Other sensors of the stock build

| Sensor | Stock evidence | Bus, address | Mainline driver | State |
|---|---|---|---|---|
| Accel + gyro | section 2 | spi1 cs0, INT GPIO2 | `inv_icm42600` (or `bmi160`, `bmi270`) | this delivery |
| Magnetometer AK09918 | section 3 | i2c1 0x0c, no interrupt | `ak8975`, built in | works, scale patch |
| Light / proximity STK3337 | section 5 | i2c1 0x47, INT GPIO10 | `stk3310`, built in | works |
| SAR (body proximity for RF power) | section 12: Semtech SX9325, read on the phone | i2c1 0x28, interrupt pin not known | `sx9324` (`CONFIG_SX9324=y`) binds without an ID check; same register addresses | **present**; optional untested overlay. Only useful together with the modem |
| Barometer | `merlin_defconfig:122` `CONFIG_MTK_BAROHUB=y`; FW has the string `bmp280` but no table entry points at it | would be i2c1 0x76 or 0x77 | `bmp280` (`CONFIG_BMP280` not set) | **not fitted**: both addresses read 00 on the phone, with the controls answering |
| Hall (cover) sensor | none: no node in the stock DTB, no pin in `DWS`, no config option | - | - | the phone has none |
| Step counter, step detector, significant motion, gravity, linear acceleration, rotation vectors, uncalibrated variants, tilt, pick-up, wake and glance gestures, in-pocket, stationary, device orientation, activity | `merlin_defconfig:135-136` and the fusion options; `V/drivers/misc/mediatek/sensors-1.0/situation/`, `step_counter/`, `sensorfusion/` | none: computed inside the sensor hub from the three chips above | none; user space (e.g. iio-sensor-proxy for screen rotation) | not ported, nothing to port |

The LSM6DSM driver is inside the firmware as code, without a table entry for this board.

## 7. Tests for the orchestrator (round 2; L1 to L4 of round 1 are done, results in section 10)

All as root on the phone, phone lying still, `tools/` and `test/` copied side by side, the three
new `.ko` from `out/` in one directory (`$KO` below). The tree already booted for L4 (with
`merlin-imu-icm42605.dtbo`) is good enough: the driver takes WHO_AM_I 0x38 as an ICM-40607 under
any compatible. For a fresh boot use `out/hw-sensors-icm40607.dtb`.

What each one touches:

| Check | Touches |
|---|---|
| R1 | loads modules; `explain` writes five sensor registers one at a time through the driver's debugfs file and restores each |
| R2 | reloads the modules; reads sysfs |
| R3 | unbinds the driver from `spi1.0`, binds spidev, writes sensor registers, soft reset at the end, binds the driver back |
| R4 | nothing: sysfs, debugfs and I2C register reads (one ADC read of `batt_v`, which the driver starts and stops as before) |

**R1. Reproduce the fault and name its cause.**
`QUIRKS=0 sh test/imu_iio_test.sh $KO explain`

With `icm40607_quirks=0` the modules write exactly what unmodified mainline wrote in L4. Expected:

```
... ICM-40607, quirks 0
  gyro first 0.3 s deg/s:  ...   ...  2x.xxx   noise sd ...
  gyro after 1.0 s deg/s:  ...   ...  2x.xxx   noise sd ...
  gyro: PERSISTENT: wrong all the time, so not a start-up effect: a register setting (run 'explain')
RESULT: FAIL (accel clean, gyro persistent)
== explain: one change at a time, gyroscope running, phone at rest
  temp   temperature sensor on (in_temp_raw)     clean | still wrong   mean ... sd ...
  ...
EXPLAINED: the gyroscope reads right after: <the cause>
```

Other outcomes it can report: `gyro: START-UP ...` (then the fault is the 45 ms wait, and the
"first 0.3 s" line shows it), `NOT EXPLAINED` (then R3).

**R2. The delivered driver, right after R1.** `sh test/imu_iio_test.sh $KO check`

A clean R2 counts only next to a failing R1 in the same session, phone untouched in between:
otherwise "clean" may just mean the fault did not show that time.

Pass: dmesg `ICM-40607, quirks 0x1f`; devices `icm40607-accel`, `icm40607-gyro`; both gyro lines
under 3 deg/s with noise under 0.3 deg/s; `RESULT: PASS (accel clean, gyro clean)`.
Fail: `RESULT: FAIL (accel ..., gyro persistent)`: then the cause is none of the five points the
entry changes; send me the R1 and R3 output.
To see which single point is enough: `QUIRKS=0x01` (then `0x02`, `0x04`, `0x08`, `0x10`) in place
of the default.

**R3. The same question without the kernel driver.** `sh test/imu_spidev_test.sh replay`

Pass, expected:

```
  1. control: reset state, both on, after 0.3 s              clean  gyro ...
  2. mainline state, first 1.3 s after its 45 ms wait        WRONG  gyro ...  2x.xx ...
     mainline state, 2.3 s later                             WRONG  ...
  fault reproduced and persistent. 3. One setting at a time to the stock value:
     PWR_MGMT0 0x2f -> 0x0f (temperature sensor on)          clean | WRONG ...
     ...
  4. ICM-40607 driver variant state, first 1.3 s             clean  gyro ...
EXPLAINED: cured by: ...
PASS: the fault was reproduced in step 2, and the register state of the driver variant gives clean gyroscope data
```

If step 2 is clean the tool says `INCONCLUSIVE` and the result is not a pass: then the fault is
not a register value but something the driver does in between (I need the R1 output). Every line also prints |a|, which shows
whether the 2 % accelerometer difference follows the same setting.

**R4. Read-only sweep again.** `sh test/sensors_selfcheck.sh`

New in it: `0x28 reg 0xfa: 22 PRESENT`, `0x28 reg 0x14: 28 PRESENT` (the second proof of the
SX9325), the revision registers, and the PMIC registers before and after one `batt_v` read
(what to look for is printed under the dump).

**User steps (need hands; unchanged from round 1, none done yet):**

- U1. `python3 tools/mag_cal.py rotate` and turn the phone slowly through all orientations for
  40 s. Pass: `field magnitude after offset : 4x.x uT`, `RESULT: PASS`. Best on battery and away
  from the laptop; a USB cable carrying charge current sits next to the chip and moves the offset.
- U2. `python3 tools/mag_cal.py flat`, phone on its back on a wooden table. Pass: `RESULT: PASS: Z
  is right with the stock firmware matrix`. A FAIL here means the base tree's Z sign was right.
- U3. Accelerometer axes, with the `accel device frame` line of R2: screen up Z = +9.8; standing
  upright with the USB port down Y = +9.8; standing on its left long edge X = +9.8. Any other
  sign: the mount matrix is wrong, tell me which. (L2 and L4 gave chip Z = +9.9 / +9.7: that fits
  the stock matrix **if the phone lay screen up**; I do not know how it lay.)
- U4. Light and proximity: repeat the one-liner covered, uncovered, under a lamp.

## 8. Kernel and device tree, for the orchestrator (I changed nothing outside my directory)

- No config option is required for R1..R4. For the combined kernel, instead of the three modules:
  `patches/0003` and `CONFIG_INV_ICM42600_SPI=m` (it selects `IIO_INV_SENSORS_TIMESTAMP`);
  `CONFIG_BMI160*` can go. `CONFIG_BMP280` is not needed (no barometer). `CONFIG_SX9324` is
  already on.
- Patches for that build: `patches/0001` (magnetometer scale, safe), `patches/0002` (batt_v,
  untested, optional), `patches/0003` (ICM-40607, after R2 passes).
- Base tree (`mainline_boot`), once R2 passes: in `imu@0` the three properties of
  `dts/merlin-imu-icm426xx.dtso` with compatible `"invensense,icm40607", "invensense,icm42605"`;
  in `magnetometer@c` the matrix of `dts/merlin-mag-ak09918.dtso` once U2 passes. The binding
  file `Documentation/devicetree/bindings/iio/imu/invensense,icm42600.yaml` would need the new
  compatible for a clean `dtbs_check`; I did not touch it.

## 9. Verified and assumed

Verified on the phone by the coordinator (section 10):

- The motion sensor is an ICM-40607 on spi1 chip select 0; it measures gravity and a quiet
  gyroscope from user space with the chip's reset settings.
- The magnetometer and the light sensor answer with their IDs; the SAR chip answers with the ID
  the stock firmware requires; no barometer.
- The mainline driver binds through the `icm42605` fallback, the accelerometer is right, the
  gyroscope is wrong.

Verified from files (sources in the sections):

- Bus, chip select and interrupt pin of the motion sensor; the stock mount "direction".
- The full list of registers the stock firmware writes to the ICM, and that it treats the
  ICM-40607 like the other chips of the family (section 11).
- The magnetometer scale error and its cause in the driver; the patch gives 0.0015.
- The modules build for this kernel; the overlays apply and change only the intended properties
  (`out/build.log`).

Not verified:

- **Which of the five settings is the cause of the gyroscope fault** (section 11). That the
  ICM-40607 entry as a whole cures it is verified on the phone since round 3 (section 14).
- Buffered (FIFO, interrupt) operation of the motion sensor: only single reads were ever tested.
- The regulators of the IMU (inferred from "it answered").
- Mount matrices: taken from the stock table; not checked against the phone's real axes (U2, U3).
  For the magnetometer the firmware code applying the table was not read.
- Which difference stops the `batt_v` conversion (section 4).
- That the mainline `sx9324` driver works on the SX9325 (section 12).
- Lux accuracy of the light sensor.

Changed by the phone results of round 3 (section 14): the ICM-40607 entry does cure the
gyroscope; the second SAR register did not read as expected.

## 10. Results from the phone, 2026-12-12 (run by the coordinator, quoted from its message)

- L3: `stk3337 id=5f lux=38.4 prox=25`; magnetometer raw [-250, 222, -1480], |B| = 227.6 µT at
  0.15 µT/LSB; i2c1: 0x0c `48 0c`, 0x47 `5f`, 0x28 reg 0xfa = `22`, 0x76 and 0x77 `00`, negative
  controls absent. PMIC: 0d08 = 2329, 1208 = 0003, 120a = 0003, 1260 = 02ab; `batt_v` still
  "Connection timed out".
- L1: reg 0x75 = 38 38 38, reg 0x13 = 05, bank 0: ICM-40607.
- L2 (spidev, after soft reset): INT_STATUS 10, ACCEL_CONFIG0 06, GYRO_CONFIG0 06, 100 samples,
  27.6 °C; accel chip frame -0.235 0.014 9.922 m/s² (sd 0.011), |a| = 9.925; gyro -0.396 -0.455
  0.968 deg/s (sd about 0.06). PASS.
- L4 (hw tree + `merlin-imu-icm42605.dtbo` + `merlin-mag-ak09918.dtbo`, the unmodified modules):
  bound with "device id 0x38 is not the 0x42 …"; accel scale 0.0047884, chip frame -0.232 0.015
  9.735 (sd 0.011), |a| = 9.738; gyro scale 0.00106526 rad/s per LSB, 0.0277 0.0834 0.3586 rad/s
  (1.6, 4.8, 20.5 deg/s) with sd 0.0015 0.0059 0.0475 rad/s (0.09, 0.34, 2.7 deg/s). FAIL.

## 11. The gyroscope under the mainline driver

### 11.1 What the numbers say

- Start-up is unlikely. The driver keeps the sensor on for 2 s after the last read
  (`M/drivers/iio/imu/inv_icm42600/inv_icm42600.h:445`, `inv_icm42600_gyro.c:176-196`), so the 50 rows of the test came from a
  running gyroscope 45 ms to about 1.3 s after switch-on. A transient that is gone by 0.3 s (the
  user-space run waited that long and was clean) cannot give a mean of 20 deg/s with a spread of
  only 2.7. This rests on one mean and one sd; R1 separates the first 0.3 s from the rest.
- All three axes are off, more from X to Z (1.6, 4.8, 20.5 deg/s), and the noise grows with the
  offset. In the user-space run with the chip's reset settings all three were under 1 deg/s. So
  the same chip is right or wrong depending on how it is set up.
- The accelerometer's 2 % (9.925 against 9.738): I cannot say which is nearer the truth. Local
  gravity is about 9.81, so one is +1.2 % and the other -0.7 %, each inside what an uncalibrated
  part may show. The two runs differ in the same settings as the gyroscope runs, so it may be
  the same cause; R3 prints |a| at every step, and R1 and R2 print it for the first 0.3 s and for
the rest of the run.

### 11.2 What mainline writes and stock does not

Stock side: `ref/icm_fw_register_writes.txt` lists all 89 register writes of the stock driver
(made by `ref/scpfw_tools/icm_writes.py`). The chip type it detects (1 for 0x38) is stored and
never read again (`ref/icm_fw_excerpts.txt` 1), so the ICM-40607 gets the same sequence as the
ICM-426xx: that sequence is the reference. Mainline side: `driver/inv_icm42600/` as in `/src/linux`
(`inv_icm42600_core.c` setup, `set_conf`, `set_pwr_mgmt0`, irq and timestamp setup;
`inv_icm42600_spi.c` bus setup; `inv_icm42600_buffer.c` init).

| Setting | Mainline, icm42605 entry | Stock firmware | In the ICM-40607 entry |
|---|---|---|---|
| `PWR_MGMT0` (0x4e) bit 5, temperature sensor off | set whenever no temperature is being read: 0x20, 0x23, 0x2f | never set: only bits 3:0 are ever changed | never set (quirk bit 0) |
| `INTF_CONFIG1` (0x4d) | bit 3 set | never written | not written (bit 1) |
| `GYRO_ACCEL_CONFIG0` (0x52), gyro filter | code 0 | code 1 (0x01 at init) | code 1 (bit 2) |
| `GYRO_CONFIG1` (0x51) | not written | 0x1a | 0x1a (bit 2) |
| wait after gyro on / accel on | 45 ms / 20 ms | 80 ms / 30 ms | 80 / 30 ms (bit 3) |
| `TMST_CONFIG` (0x54) | bits 4:0 = 0x11 | never written | not written (bit 4) |
| output rate | code 9 (50 Hz) | codes 0x0b..0x07 for 12.5..200 Hz, so 9 is in use | as mainline |
| `DRIVE_CONFIG` (0x13) | bits 5:0 = 0x05 | never written | as mainline: 0x05 is what the chip has after reset (L1) |
| bank 1 0x7c, 0x7a | bits 4:0 of 0x7c = 0x13, bit 6 of 0x7a cleared | 0x7c = 0x53, 0x7a = 0x03 | as mainline (same intent: I3C off, 4-wire SPI) |
| `INTF_CONFIG0` (0x4c) | I2C off, big endian | 0x83: I2C off, little endian | as mainline (the driver reads big endian; L2 read big endian correctly) |
| interrupt, FIFO registers 0x14, 0x64, 0x65, 0x5f..0x61, 0x16 | written | written, other values | as mainline |

The first six rows are where mainline does something to this chip that its vendor never does.
Any of them can be the cause; nothing I have says which. My guess is the first (the chip
corrects its gyroscope with its temperature reading, and stock never switches that sensor off),
because offset and noise scale together across the axes. It is a guess.

I found no register map of the ICM-40607: several searches, no data sheet in text form, no open
driver (section 13). So "writes only what the chip has" is replaced by "writes, wherever it differs, what the
chip's vendor driver writes".

### 11.3 The driver entry

`patches/0003` (= the three changed files in `driver/inv_icm42600/`):

- `INV_CHIP_ICM40607`, WHO_AM_I 0x38, name `icm40607`, compatible `invensense,icm40607` (SPI);
  ranges and scales as ICM-42605 (L2 confirms 2048 LSB/g and 16.4 LSB per deg/s at reset).
- A chip that answers 0x38 is handled as ICM-40607 also when the device tree names another chip
  of the family, so the `icm42605` fallback gets the same treatment.
- The six differences above follow stock, each behind a bit of the module parameter
  `icm40607_quirks` (default 0x1f = all; 0 = exactly mainline). Both places that compose
  `PWR_MGMT0` are covered.
- Built without warnings (`W=1`); the patch applies to `/src/linux`. Not run.

### 11.4 How one run names the cause

`imu_iio.py explain` (R1) with `QUIRKS=0`: with the gyroscope running and wrong, it changes one
setting, measures, restores: temperature sensor on by reading `in_temp_raw` (the driver then
clears bit 5 itself, `inv_icm42600_temp.c:26`), the rate through sysfs, and registers 0x4e,
0x4d, 0x52, 0x51, 0x54 through the driver's `direct_reg_access`. `imu_spidev.py replay` (R3) does
the same from user space, starting by reproducing the fault with mainline's full register state.

## 12. SAR sensor at 0x28: Semtech SX9325

- ID: the stock firmware reads register 0xfa and accepts only 0x22 ("sx932x auto detect
  success", else "sx932x id fail"): `ref/sar_fw_excerpt.txt`, compare at firmware offset 0x9e7dc.
  The phone read 0x22. The MediaTek vendor driver for the family names the value:
  `#define SX932x_WHOAMI_VALUE 0x22`, comment "just for sx9325"
  (https://github.com/deadman96385/android_kernel_zte_mt6761/blob/master/drivers/misc/mediatek/sensors-1.0/sar_sensor/sx932x.h).
  Mainline's 0x23 is the SX9324 (`M/drivers/iio/proximity/sx9324.c:164`). My round 1 expectation
  was wrong.
- Bus and address, now from code and not by exclusion: the driver takes the bus number from the
  table entry at +4 (0) and the address at +0x10 (0x28), bus speed 400 kHz. Hub bus 0 = AP i2c1.
- How sure is the read: the bus driver reports no NACK, an absent chip reads 00 (the barometer
  addresses and both negative controls did, in the same run). A non-zero value that equals what
  the firmware demands at exactly this address is not an artefact. Second register, added to the
  probe: 0x14 holds the chip's own I2C address (`SX932x_I2CADDR_REG` in the vendor header,
  `SX9324_REG_I2C_ADDR` in mainline), so it must read 0x28. Register 0x00 is left alone: reading
  it clears the interrupt flags.
- Mainline driver: `sx9324` does not look at the ID at all (`sx9324.c:1044-1052`), so it binds to
  an SX9325. The register addresses of the vendor SX9325 header and of mainline's SX9324 are the
  same throughout (0x01..0x08, 0x10, 0x11, 0x14, 0x15, 0x20..0x2d, 0x30..0x37, 0x40..0x54,
  0x60..0x6a, 0x9f, 0xfa; compared mechanically); the only difference is the revision register
  (0xfb in the vendor header, 0xfe in mainline, not used for anything). Whether every bit means
  the same on both chips I could not check: no SX9325 data sheet in text form. The driver works
  without an interrupt (`sx_common.c:112, 197`).
- `out/merlin-sar-sx9325.dtbo`: optional node `proximity@28`, compatible `semtech,sx9324`, no
  interrupt (pin unknown: `DWS` names none), no phase properties (the antenna wiring of the sense
  pins is unknown), so its readings would be uncalibrated. Not tested; the probe soft-resets the
  chip and writes its configuration. There is no use for it before the modem works.

## 13. Web sources

gsearch, zone `sensors`; pages read in the browser pane. No captcha.

- ICM `DRIVE_CONFIG` reset value (section 2.3), AK09918 sensitivity (3.1): search results.
- SX9325 ID: the vendor header linked in section 12 (`sx932x.h`, `sx932x.c` read).
- ICM-40607: nothing usable. Searches for its register map and for an open driver found a
  product page, distributor listings, and release notes of a Nintendo Switch Linux kernel that
  say its IMU driver picks between ST chips and the ICM40607, without a source link I could
  follow. The ICM-40608 data sheet exists as a PDF
  (https://static6.arrow.com/aropdfconversion/c4a55e5ba65360490f9914c80186aa28bc5c3857/icm-40608.pdf);
  the browser pane cannot show PDFs, so I did not read it. Worth a look by hand for the
  `PWR_MGMT0` and `INTF_CONFIG1` descriptions if R1 is inconclusive.

## 14. Round 3: results from the phone and what they change (coordinator's message, 2026-12-12)

- **Gyroscope: fixed.** R1 (unmodified behaviour) failed again, R2 and R3 (the ICM-40607 entry)
  passed. The modules of `out/` are installed and loaded by `hw-up imu` at every boot. Which of
  the five quirk bits is the one that matters was not reported to me, so section 11.2 still
  lists candidates; the entry as a whole is what is proven.
- Accelerometer at rest, screen up, through IIO: about -0.06, -0.27, +9.96 m/s². So chip Z
  points out of the screen and reads +g when it points up. This is the first axis of the mount
  matrix measured on the phone; X and Y are still from the stock table (`phosh/NOTES.md` 1.3).
- **SAR register 0x14 read 0x00, not 0x28.** My "second register" of section 12 was a wrong
  expectation: the name `I2CADDR` in both headers made me assume it holds the address in use; on
  this chip it evidently does not (or only after it has been programmed). It does not weaken the
  ID: 0xfa = 0x22 is a non-zero value, equal to what the stock firmware demands, at an address
  where absent chips read 00. It gives no second proof either; the probe's other registers
  (0xfb, 0xfe, 0x10) would, if any of them read non-zero, and I do not have those values.
- The mount matrix of `dts/merlin-imu-icm426xx.dtso` is in the kernel binding's sense. The Phosh
  sensor daemon uses another sense (half a turn about Z): `phosh/NOTES.md` 1.2. Nothing in this
  directory's overlays changes for that; the override is a udev rule.
