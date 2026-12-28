# Screen rotation and ambient light under Phosh (iio-sensor-proxy), Redmi Note 9

Round 3 of the sensors agent, 2026-12-12. Offline work: nothing here was run on the phone.
Everything below was checked against the package the phone gets, **iio-sensor-proxy 3.7-3 of
Debian 13**, either by reading its source or by running its binary on mocked devices
(`offline/run.sh`, log `out/offline_test.log`).

Sources:
- `ISP` = iio-sensor-proxy 3.7, Debian source package 3.7-3 (`apt-get source iio-sensor-proxy` in
  a `debian:trixie` container; four Debian patches on top, named where they matter)
- `M` = mainline `/src/linux` of the phone's kernel (commit `00a2742cad39`)
- `SD` = systemd/udev 257.13-1~deb13u1 (`/usr/lib/udev/rules.d/60-sensor.rules`)
- `../NOTES.md` = the notes of rounds 1 and 2 (chip, wiring, stock firmware tables)

## 0. Short answers

1. **Matrix: `ACCEL_MOUNT_MATRIX=0, 1, 0; -1, 0, 0; 0, 0, 1`**, set as a udev property by
   `udev/81-merlin-sensors.rules`. The daemon reads the udev property first and the device tree
   matrix (sysfs `mount_matrix`, which the driver does export) second. The matrix that is in the
   device tree now (`0, -1, 0; 1, 0, 0; 0, 0, 1`, my overlay of round 2) describes the same
   mounting in the kernel binding's sense and would make the daemon report the phone **upside
   down**: it has to be overridden, or replaced (`out/merlin-imu-mount-proxy.dtbo`).
   The hwdb is the wrong tool here: for a sensor on SPI its key holds the SPI controller, not the
   chip (section 1.4).
2. **Light sensor: picked up as it is**, no rule and no scale needed. One thing to read on the
   phone first: the integration time, because the daemon polls at that period (section 3).
3. `test/rotation_test.sh check` (nobody at the phone) and `run [seconds per step]` (somebody
   holds it). `run` ends with the matrix fitted from its own raw readings, so one run settles the
   part I could only assume (how the chip sits in the plane of the screen).
4. The same rule file also makes the daemon **poll** the accelerometer instead of trying the
   driver's buffer first (section 2).

## 1. Accelerometer mount matrix

### 1.1 What the daemon reads, in order

`ISP src/accel-mount-matrix.c:43-96`: udev property `ACCEL_MOUNT_MATRIX`, then sysfs
`mount_matrix`, then `in_accel_mount_matrix`, then `in_mount_matrix`, then identity. The format
is the kernel's, rows separated by `;`; row 1 gives the corrected X (`:173-186`; the README
writes the product the other way round, the code is what counts).

The driver exports the device tree `mount-matrix`: `iio_read_mount_matrix()`
(`M drivers/iio/imu/inv_icm42600/inv_icm42600_core.c:809`), shown through
`IIO_MOUNT_MATRIX(IIO_SHARED_BY_ALL, …)` (`inv_icm42600_accel.c:170`, `inv_icm42600_gyro.c:60`).
`IIO_SHARED_BY_ALL` makes the file name plain **`mount_matrix`** (`M include/linux/iio/iio.h:148-150`),
one file in each of the two IIO devices (`icm40607-accel`, `icm40607-gyro`), same content. There
is no `in_accel_mount_matrix` with this driver.

### 1.2 The daemon's axes are not the kernel binding's axes

- Kernel binding (`M Documentation/devicetree/bindings/iio/mount-matrix.txt:53-78`): X to the right,
  Y to the top edge, Z out of the screen; screen up reads Z = +g; "If you point its top towards
  surface, you get a negative y axis", so upright is Y = **+g**; left side down is X = +g.
  Android uses the same frame, and so does the stock firmware table my round 2 matrix came from.
- Daemon (`ISP src/orientation.c:142-163`): `normal` when Y is strongly **negative**, `bottom-up`
  when positive, `left-up` when X is positive, `right-up` when negative; `face-up` when Z is
  positive (`:110-120`). Its own test says the same: Y = -256 gives `normal`, X = -256 gives
  `right-up` (`ISP tests/integration-test.py:351,394,397-399`).

So the daemon's frame is the binding's frame turned by 180 degrees about Z (X to the left edge,
Y to the bottom edge, Z out of the screen). Its README says the two agree; the code and the test
say otherwise, and the run on the real binary confirms the code (section 1.5).

### 1.3 The matrix

How the chip is mounted (`../NOTES.md` 2.2 and the overlay `../dts/merlin-imu-icm426xx.dtso`):
- Z: chip Z points out of the screen. **Measured on the phone**: at rest, screen up, the IIO
  values are about -0.06, -0.27, +9.96 m/s² (coordinator, round 3).
- X, Y: stock sensor hub firmware, table entry `icm4x6xx`, direction 3 = sign {1,-1,1},
  map {1,0,2}, applied as `out[map[i]] = sign[i] * raw[i]`: X = -chipY, Y = +chipX in the
  Android frame. **Not measured on the phone.** No Android-side orientation file exists to
  cross-check: the vendor files in `hw_port/gps_fm/vendor_files/` contain no sensor HAL
  configuration (only libraries and Android permission files were copied; the list
  `vendor_filelist.txt` names `sensors.mt6768.so` and `libsensor_custom.so`, binaries), and the
  stock device tree (`device_backups/redmi/mainline_prep_20261211/info/stock_running.dtb`,
  decompiled) has no `direction` or `mount-matrix` property at all. The orientation lives in the
  hub firmware, which is where the direction comes from.

| pose | Android frame | chip frame | daemon needs |
|---|---|---|---|
| screen up on a table | Z = +g | chipZ = +g | Z' = +g |
| upright, top edge up | Y = +g | chipX = +g | Y' = -g |
| left edge up | X = -g | chipY = +g | X' = +g |
| right edge up | X = +g | chipY = -g | X' = -g |
| top edge down | Y = -g | chipX = -g | Y' = +g |

X' = +chipY, Y' = -chipX, Z' = +chipZ:

```
ACCEL_MOUNT_MATRIX=0, 1, 0; -1, 0, 0; 0, 0, 1
```

It is a proper rotation (determinant +1): the round 2 matrix times a half turn about Z.

### 1.4 Three ways to hand it over; use the first

| Form | File | Needs | Note |
|---|---|---|---|
| **udev property (recommended)** | `udev/81-merlin-sensors.rules` | copy to `/etc/udev/rules.d/`, reload, trigger, restart the daemon | no new device tree, nothing written to `boot`; wins over the device tree; the device tree matrix stays in the binding's sense (the gyroscope shares that file) |
| device tree | `dts/merlin-imu-mount-proxy.dtso`, `out/merlin-imu-mount-proxy.dtbo` | one more overlay in `build_perm_dtb.sh`, after `merlin-imu-icm40607.dtbo`; a new boot image | only if the rule is not wanted; changes the gyroscope's `mount_matrix` too; `tools/imu_iio.py` then prints its "device frame" in the daemon's sense |
| hwdb `sensor:modalias:…` | not delivered | | does not fit: see below |

Why not the hwdb: `SD 60-sensor.rules:24` runs the lookup only for
`SUBSYSTEMS=="usb|i2c|platform"` and builds the key from `$attr{modalias}`. The IIO device has no
modalias and its parent `spi1.0` is on the `spi` bus, so udev takes the next parent that
matches, the SPI controller. On the mocked device chain the key came out as
`sensor:modalias:of:NspiT_null_Cmediatek,mt6765-spi:` (`out/offline_test.log`, test 0): the
controller, not the ICM. An entry would have to match "any IIO device on this controller type".
A rule that matches the IIO device's `name` says what is meant.

### 1.5 What the real daemon does with it (offline, `out/offline_test.log` test 1)

The Debian binary, mocked `icm40607-accel` with the chip-frame vectors of the table above:

| matrix source | upright | left edge up | right edge up | top down |
|---|---|---|---|---|
| none (identity) | left-up | bottom-up | normal | right-up |
| device tree as it is now (`0,-1,0; 1,0,0; 0,0,1`) | **bottom-up** | right-up | left-up | normal |
| the same plus the udev property of the rule | normal | left-up | right-up | bottom-up |
| device tree of `merlin-imu-mount-proxy.dtbo` alone | normal | left-up | right-up | bottom-up |

Tilt was `face-up` for screen up and `face-down` for screen down in all four. Lying flat does
not change the orientation: it stays what it was (`undefined` after a start).

This proves the daemon's side. It does not prove the chip's X and Y: if the stock table meant
something else than I read, the phone will show one of the wrong rows, and `rotation_test.sh run`
prints the matrix to use instead (section 4).

## 2. Buffer or polling

Without the rule the device carries `IIO_SENSOR_PROXY_TYPE=iio-poll-accel iio-buffer-accel`
(`ISP data/80-iio-sensor-proxy.rules:8-9`; the driver has `scan_elements`), and the daemon tries
its buffer driver first (`ISP src/iio-sensor-proxy.c:70-73`). Debian's patch
`iio-buffer-attempt-to-read-from-buffer-during-sensor-disc.patch` makes that try real: it
enables the buffer and waits 0.5 s for data; data arrives, buffer mode; no data, polling.

Buffer mode means the chip's FIFO, the watermark interrupt on GPIO2 and the driver's FIFO
parser. **None of that has run on this phone**; every test so far read `in_accel_*_raw`. With
the ICM-40607 entry the timestamp and interface registers are deliberately left alone
(`../NOTES.md` 11.3), which the FIFO path was not checked against. If the try succeeds and the
data later stops or is wrong, the daemon keeps the buffer, and a claim returns only after the
first reading (`ISP src/iio-sensor-proxy.c:519-523`), so a client can wait for ever.

Polling reads the three raw files every 0.7 s (`ISP src/drv-iio-poll-accel.c:37-39,90`). That is
the tested path, and it is less work for the phone than a 50 Hz interrupt stream of which the
daemon uses one sample per 0.7 s (`ISP src/drv-iio-buffer-accel.c:46-49,155`). The chip stays
powered between polls (runtime autosuspend is 2 s, `M …/inv_icm42600.h:445`).

So the rule sets `IIO_SENSOR_PROXY_TYPE=iio-poll-accel` for the accelerometer. Checked with
Debian's own rules on a mocked device (`out/offline_test.log` test 0): the property becomes
`iio-poll-accel`, `SYSTEMD_WANTS=iio-sensor-proxy.service` stays, the gyroscope device gets
nothing. To try the buffer some day: comment that line out; `rotation_test.sh` prints which mode
the daemon is in (`buffer/enable` of the device while it is claimed).

## 3. Light sensor

- Picked up without help. `in_illuminance_raw` tags the device `iio-poll-als`
  (`ISP data/80-iio-sensor-proxy.rules:14`); the daemon reads `in_illuminance_input` or else
  `in_illuminance_raw` and multiplies by `in_illuminance_scale`, unit "lux"
  (`ISP src/drv-iio-poll-light.c:71-90,146-169`). No buffer or trigger is involved. Offline with
  the real daemon: raw 6, scale 6.4 gives 38.4 lux, a change is seen within 0.5 s (test 2).
- Scale: the value is what the driver calls lux, uncalibrated (`../NOTES.md` 5). Phosh only
  needs it to rise and fall with the light. Whether the chip reacts to light at all is still
  open on the phone (`hw_port/live/REPORT.md:90-91`: "did not move"); `run` tests it.
- **Polling period = integration time.** The daemon polls every
  `in_illuminance_integration_time` seconds, cut to whole milliseconds
  (`ISP src/drv-iio-poll-light.c:92-109,128`). The driver's table starts at 0.000185 s
  (`M drivers/iio/light/stk3310.c:135-140`) and the driver never writes the register, so the
  value is whatever the chip has after power-up, which I do not know for the STK3337. Measured
  with the real daemon (test 2): 0.094720 s gives 20 reads in 2 s; 0.002960 s gives a few hundred
  reads per second; **0.000185 s gives a 0 ms timer, a busy loop** (about 160 000 reads per second on
  the Mac; on the phone one core and the I2C bus flat out for as long as a client holds the light
  sensor). `rotation_test.sh check` prints the period before it starts anything and warns under
  20 ms. If it warns: the rule file has a commented line that writes a longer time, but that
  also changes the chip's real exposure (and the table is the STK3310's; I could not read the
  STK3337 data sheet, a PDF), so tell me the value first.
- Proximity: the same chip is tagged `iio-poll-proximity`, but the daemon drops it without a
  near level ("Found proximity sensor but no PROXIMITY_NEAR_LEVEL", `HasProximity` false in
  test 2; `ISP src/drv-iio-poll-proximity.c:104-118`). Harmless. Phosh uses proximity only to
  blank the screen in a call. To enable it later: `proximity-near-level` in the device tree node
  (`M drivers/iio/light/stk3310.c:772`) or `ENV{PROXIMITY_NEAR_LEVEL}` in the rule, with a
  threshold measured on the phone (stock used near above 90, far below 40 at its own settings).

## 4. The test script

`test/rotation_test.sh`, POSIX sh, needs only `monitor-sensor` (in the iio-sensor-proxy
package), `udevadm`, `awk`, `sed`. It writes nothing but a temporary log. Run as root.

`check`: lists the two IIO devices with their udev properties, the matrix the daemon will use
and where it comes from, the light polling period; then runs `monitor-sensor --accel --light`
for a few seconds. Pass (exit 0):

```
PASS: iio-sensor-proxy has an accelerometer (orientation undefined, tilt face-up)
      daemon reads it by: polling (in_accel_*_raw every 0.7 s)
      chip frame now: -0.06 -0.27 9.96 m/s2; with the matrix above that is orientation undefined, tilt face-up
PASS: iio-sensor-proxy has a light sensor (38.4 lux)
RESULT: PASS
```

(orientation `undefined` is right for a phone that has been lying flat since the daemon
started; any of the four names is fine too). Fail: `FAIL: iio-sensor-proxy has no accelerometer`
/ `… no light sensor` / `the daemon does not answer on D-Bus` / `a claim did not return within
20 s`, each with the next thing to look at.

`run [N]`: N seconds per step, default 10, seven steps (70 s). The coordinator reads each
`>>> STEP` line to the person with the phone:

| step | pose | expected |
|---|---|---|
| FLAT | on a table, screen up | tilt `face-up` |
| PORTRAIT | upright, top edge to the ceiling | `normal` |
| LEFT | left edge to the ceiling (top edge points to the person's right) | `left-up` |
| RIGHT | right edge to the ceiling | `right-up` |
| UPSIDE-DOWN | top edge to the floor | `bottom-up` |
| LIGHT-OPEN | upright, nothing over the top of the screen | level noted |
| LIGHT-COVERED | hand over the top edge of the screen | at most half of the open level |

Per step it prints the orientation and tilt changes the daemon sent, PASS or FAIL, the light
level and the mean raw vector in the chip frame. At the end: the summary and

```
matrix fit from the raw readings of this run:
    ACCEL_MOUNT_MATRIX=0, 1, 0; -1, 0, 0; 0, 0, 1
    = the matrix in use. Nothing to change.
RESULT: PASS
```

If the chip sits differently than the stock table says, the steps fail and the fit line shows
another matrix with `differs from the matrix in use`: put that one into the rule, reload,
restart the daemon, run again. The fit uses only the raw readings (which chip axis carries g in
which pose), not the daemon, so it is right even when every step failed. Light under 5 lux in
the open step is reported as `NOT JUDGED` (repeat under a lamp).

The fit looks only at chip X and Y in the upright poses, so leaning the phone back does not
disturb it. If the fitted matrix is the one already configured while the steps failed, the
script says that the daemon was started before the rule and has to be restarted. If the light
polling period is under 20 ms (section 3), neither mode claims the light sensor; both report
that as a failure of the light part.

Offline (test 3 of `out/offline_test.log`, real daemon and real `monitor-sensor`, poses moved by
a script, phone leaned back 20 to 40 degrees): `check` passes; `run` passes with the rule; with
only today's device tree matrix it fails all four poses and prints the matrix of the rule; with
a chip model turned by 90 degrees it fails and prints that model's matrix; with the rule added
behind a running daemon it asks for the restart; with a 0.185 ms light sensor `check` leaves the
light sensor alone (0 reads in the daemon log); `check` fails cleanly without an accelerometer
and without a daemon.

## 5. Installing (for the coordinator; I did none of it)

```
# 1. BEFORE the package: the light sensor's integration time (live check 1 of section 6).
#    Under 0.02: stop here and send me the value (section 3).
cat /sys/bus/iio/devices/iio:device*/in_illuminance_integration_time
# 2. the rule first, so that the daemon never sees the accelerometer without it
install -m 644 udev/81-merlin-sensors.rules /etc/udev/rules.d/
udevadm control --reload
udevadm trigger --subsystem-match=iio --action=change
# 3. the package; the restart only matters if the daemon was already running
apt install iio-sensor-proxy
systemctl restart iio-sensor-proxy
sh test/rotation_test.sh check
```

Why step 1 comes first: the package's udev rule starts the daemon as soon as it is installed,
and any session component may claim the light sensor from then on; with a sub-millisecond
integration time that is a busy loop until the claim ends.

Boot order on the phone: the daemon is started by udev when the light sensor appears; the
accelerometer exists only after `hw-up imu` has loaded the modules (95 s after boot). The daemon
takes a sensor that appears later and serves claims that were made before it existed
(`ISP src/iio-sensor-proxy.c:1056-1094`). Run offline in exactly that order (test 4): light
sensor only, a client claims the accelerometer, the device is added, `HasAccelerometer` turns
true and the orientation arrives and follows. So no restart is needed in `hw-up`. What Phosh
does with an accelerometer that appears after its own start I could not check: if the screen
does not rotate while `rotation_test.sh run` passes, restart Phosh (or log out and in) and say
so.

## 6. Live checks I ask for (read-only)

1. Before installing the rule, the two facts the offline work could not have:
   ```
   for d in /sys/bus/iio/devices/iio:device*; do echo "$d $(cat $d/name) mm=[$(cat $d/mount_matrix 2>/dev/null)] it=[$(cat $d/in_illuminance_integration_time 2>/dev/null)]"; done
   ```
   Expected: `icm40607-accel` and `icm40607-gyro` with `mm=[0, -1, 0; 1, 0, 0; 0, 0, 1]`;
   `stk3337` with `it=[…]` of at least 0.02. A smaller `it`: do not let anything claim the light
   sensor yet (no `monitor-sensor --light`, no automatic brightness) and send me the value.
2. `udevadm info -q property -p /sys/bus/iio/devices/iio:deviceN` for the accelerometer after
   the rule: `IIO_SENSOR_PROXY_TYPE=iio-poll-accel`, `ACCEL_MOUNT_MATRIX=0, 1, 0; -1, 0, 0; 0, 0, 1`.
3. `sh test/rotation_test.sh check`: output as in section 4.
4. `journalctl -u iio-sensor-proxy -b --no-pager | tail`: no line `Failed to parse
   ACCEL_MOUNT_MATRIX`, no `did not have data within 0.5s` (that one would mean the buffer was
   tried, i.e. the rule did not apply).

## 7. Only the user can do

`sh test/rotation_test.sh run` with the phone in hand (70 s; the coordinator starts it and reads
the steps out), plus: does the Phosh screen follow
(rotation not locked in the quick settings), in the right direction.

## 8. Proven and assumed

Proven offline, on the Debian binary or its rules (`out/offline_test.log`, 45 checks, all ok):
- the order of matrix sources and that the udev property wins over `mount_matrix`;
- the daemon's sign rules, and that today's device tree matrix alone gives the upside-down row;
- that the rule file is accepted by `udevadm verify`, sets both properties on the accelerometer
  only, and leaves the service start in place;
- the hwdb key for a device on SPI;
- light: taken from `in_illuminance_raw` × scale, the period rule, the busy loop below 1 ms;
- the script against the real `monitor-sensor` output, pass and fail cases;
- that the daemon picks up an accelerometer that appears after it started, under a claim made
  before.

Read in the source, not run: the Debian buffer probe (0.5 s) and everything else about buffer
mode; the driver's sysfs name `mount_matrix`.

Assumed, the phone decides:
- chip X and Y relative to the screen (stock firmware direction 3). Z is measured.
- the IIO names `icm40607-accel` / `stk3337` (the rule matches `icm4*-accel`).
- the light sensor's integration time and that it reacts to light.
- everything about Phosh itself (version 0.46 on the phone): that it rotates on
  `AccelerometerOrientation`, when it claims the light sensor.
- polling through a suspend/resume of the phone.

## 9. Files

| File | What |
|---|---|
| `udev/81-merlin-sensors.rules` | mount matrix and polling for the accelerometer; a commented line for the light sensor |
| `dts/merlin-imu-mount-proxy.dtso`, `out/merlin-imu-mount-proxy.dtbo` | the alternative: the same matrix as a device tree overlay (applies on `../out/hw-sensors-icm40607.dtb`, only `mount-matrix` differs) |
| `test/rotation_test.sh` | phone script, `check` and `run [N]` |
| `offline/Dockerfile`, `offline/run.sh`, `offline/mock_isp.py` | the offline bench: Docker image `sensors-isp-test` (Debian 13, iio-sensor-proxy 3.7-3, umockdev, python-dbusmock) |
| `out/offline_test.log` | its log |
