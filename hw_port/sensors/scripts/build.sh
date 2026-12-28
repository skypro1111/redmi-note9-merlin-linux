#!/bin/bash
# Build everything in hw_port/sensors inside the mt6768-radio-build image:
#  - out/inv_sensors_timestamp.ko, inv-icm42600.ko, inv-icm42600-spi.ko: the mainline ICM-426xx
#    driver with an ICM-40607 entry added (driver/inv_icm42600/, three files changed), built out
#    of tree against the running kernel's build tree (/src/out/linux-srv, read-only use: only an
#    M= external module build); patches/0003-*.patch is the same change as a patch;
#  - patches/0001-*.patch, 0002-*.patch against /src/linux, and a compile check of the two patched
#    files (they are built-in drivers, so the patches are for the next kernel build);
#  - out/merlin-imu-icm426*.dtbo, out/merlin-mag-ak09918.dtbo, and out/check-*.dtb: the "-hw" device
#    tree with each overlay applied (a check that the overlay applies; nothing is written to
#    mainline_boot/), with the changed nodes printed;
#  - the self-tests of the user-space tools (synthetic data, run on this computer).
# Work files live in /src/agents/sensors in the Docker volume. Log: out/build.log.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
P="$(cd "$HERE/../.." && pwd)"
KO="${KO:-/src/out/linux-srv}"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/w \
	-v "$P/mainline_boot/out":/bootout:ro -e KO="$KO" -e PYTHONDONTWRITEBYTECODE=1 mt6768-radio-build bash -c '
set -euo pipefail
B=/src/agents/sensors
echo "=== modules (kernel $(cat $KO/include/config/kernel.release), source $(git -C /src/linux rev-parse --short HEAD))"
D=drivers/iio/imu/inv_icm42600
for f in /w/driver/inv_icm42600/*.[ch]; do
	n=$(basename $f); m=/src/linux/$D/$n; [ $n = inv_sensors_timestamp.c ] && m=/src/linux/drivers/iio/common/inv_sensors/$n
	cmp -s $f $m && same="${same:-} $n" || changed="${changed:-} $n"
done
echo "driver sources identical to mainline:$same"
echo "driver sources changed (ICM-40607 entry):$changed"
rm -rf $B/build && mkdir -p $B/build && cp /w/driver/inv_icm42600/Kbuild /w/driver/inv_icm42600/*.c /w/driver/inv_icm42600/*.h $B/build/
make -s -C /src/linux O=$KO ARCH=arm64 M=$B/build KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\[" || true
ls -la $B/build/*.ko
for m in inv_sensors_timestamp inv-icm42600 inv-icm42600-spi; do
	modinfo $B/build/$m.ko | grep -E "^(vermagic|depends|import_ns|parm|alias: +of:.*(42605|40607)C)" | sed "s/^/$m: /"
	cp $B/build/$m.ko /w/out/
done

echo "=== kernel patches"
rm -rf $B/patchwork && mkdir -p $B/patchwork/{a,b}/drivers/iio/{magnetometer,adc}
cd $B/patchwork
for f in drivers/iio/magnetometer/ak8975.c drivers/iio/adc/mt6359-auxadc.c; do cp /src/linux/$f a/$f; cp /src/linux/$f b/$f; done
python3 /w/scripts/mkpatches.py $B/patchwork
hdr() { printf "From: sensors agent (hw_port/sensors)\nSubject: [PATCH] %s\n\n%s\n\nBase: %s\n---\n" "$1" "$2" "$(git -C /src/linux rev-parse HEAD)"; }
{ hdr "iio: magnetometer: ak8975: AK09916 and AK09918 have no fuse ROM" \
"The AK09916 and AK09918 entries reuse the AK09912 formula, which scales by the ASA values read
from 0x60..0x62 in fuse access mode. These two chips have neither the registers nor the mode
(sensitivity fixed at 0.15 uT/LSB). The read returns 0xff, so the scale comes out as 0.002244 G
instead of 0.0015 G per LSB. Use ASA = 128 for them and skip the fuse access."
  diff -u a/drivers/iio/magnetometer/ak8975.c b/drivers/iio/magnetometer/ak8975.c || true; } > /w/patches/0001-iio-magnetometer-ak8975-no-fuse-rom-in-ak09916-ak09918.patch
{ hdr "iio: adc: mt6359-auxadc: set up the MT6357/MT6358 impedance conversion" \
"The impedance channel (batt_v) waits for AUXADC_IMP0 bit 8 and times out on a Redmi Note 9 booted
through U-Boot. The vendor kernel programs sample count, mode and repeat period once at boot
(pmic_throttling_dlpt.c: IMPEDANCE_CNT = 1, IMPEDANCE_MODE = 1, IMP_AUTORPT_PRD = 6) and so does
the vendor boot loader. With another boot loader nobody does: the phone has 3, 0, 3 there.
Set the three fields as the vendor does before each conversion. Which of them matters is not
known, and the patch is NOT TESTED on hardware: see hw_port/sensors/NOTES.md 4."
  diff -u a/drivers/iio/adc/mt6359-auxadc.c b/drivers/iio/adc/mt6359-auxadc.c || true; } > /w/patches/0002-iio-adc-mt6359-auxadc-mt6358-impedance-setup.patch
rm -rf $B/icmwork && mkdir -p $B/icmwork/{a,b}/$D
cp /src/linux/$D/*.[ch] $B/icmwork/a/$D/; cp /src/linux/$D/*.[ch] $B/icmwork/b/$D/
for n in $changed; do cp /w/driver/inv_icm42600/$n $B/icmwork/b/$D/$n; done
( cd $B/icmwork
{ hdr "iio: imu: inv_icm42600: add ICM-40607" \
"The ICM-40607 (WHO_AM_I 0x38) answers to the ICM-426xx register set as far as its vendor driver
(MediaTek sensor hub firmware, icm4x6xx) uses it. No register map of the chip was found, so the
entry keeps to what that vendor driver writes wherever this driver differs: the temperature sensor
is never switched off, INTF_CONFIG1 and TMST_CONFIG are left alone, the gyro filter is set as the
vendor sets it, start-up waits are 80 ms (gyro) and 30 ms (accel) as in the vendor driver. Each point is a
bit of the module parameter icm40607_quirks so that the one that matters can be found.
A chip with WHO_AM_I 0x38 is handled as an ICM-40607 also when it was matched through another
compatible. See hw_port/sensors/NOTES.md 11."
  diff -u -r a b || true; } > /w/patches/0003-iio-imu-inv_icm42600-add-icm40607.patch )
for p in /w/patches/000*.patch; do echo "$(basename $p): $(grep -c "^[+-][^+-]" $p) changed lines"; ( cd /src/linux && git apply --check $p && echo "  applies to /src/linux (git apply --check)" ); done
rm -rf $B/patchbuild && mkdir -p $B/patchbuild
cp b/drivers/iio/magnetometer/ak8975.c b/drivers/iio/adc/mt6359-auxadc.c $B/patchbuild/
printf "obj-m += ak8975.o mt6359-auxadc.o\n" > $B/patchbuild/Kbuild
make -s -C /src/linux O=$KO ARCH=arm64 M=$B/patchbuild KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\[" || true
ls $B/patchbuild/ak8975.o $B/patchbuild/mt6359-auxadc.o | sed "s/^/compile check ok: /"

echo "=== device tree overlays"
BASE=/bootout/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb
F=/src/out/linux/scripts/dtc/fdtoverlay; [ -x $F ] || F=fdtoverlay
mkdir -p $B/dts
dtc -q -I dtb -O dts -o $B/dts/base.dts $BASE
node() { sed -n "/^\t\t\t$2 {/,/^\t\t\t};/p" $1; }
ovl() {	# name source [cpp defines]
	cpp -nostdinc -I /src/linux/include -undef -x assembler-with-cpp ${3:-} /w/dts/$2 | dtc -q -@ -I dts -O dtb -o /w/out/$1.dtbo -
	$F -i $BASE -o /w/out/check-$1.dtb /w/out/$1.dtbo
	dtc -q -I dtb -O dts -o $B/dts/check-$1.dts /w/out/check-$1.dtb
}
for c in icm42602 icm42605 icm42686 icm42688; do
	ovl merlin-imu-$c merlin-imu-icm426xx.dtso "-DIMU_COMPAT=\"invensense,$c\""
done
ovl merlin-imu-icm40607 merlin-imu-icm426xx.dtso "-DIMU_COMPAT=\"invensense,icm40607\",\"invensense,icm42605\""
ovl merlin-mag-ak09918 merlin-mag-ak09918.dtso
ovl merlin-sar-sx9325 merlin-sar-sx9325.dtso
echo "--- imu@0, base:";  node $B/dts/base.dts "imu@0"
echo "--- imu@0, with merlin-imu-icm42605.dtbo:"; node $B/dts/check-merlin-imu-icm42605.dts "imu@0"
for c in icm40607 icm42602 icm42686 icm42688; do echo "$c: $(node $B/dts/check-merlin-imu-$c.dts "imu@0" | grep compatible)"; done
echo "--- magnetometer@c, base:"; node $B/dts/base.dts "magnetometer@c"
echo "--- magnetometer@c, with merlin-mag-ak09918.dtbo:"; node $B/dts/check-merlin-mag-ak09918.dts "magnetometer@c"
echo "--- lines that differ outside those nodes (expect none besides phandle bookkeeping):"
diff <(grep -v "phandle" $B/dts/base.dts) <(grep -v "phandle" $B/dts/check-merlin-imu-icm42605.dts) | grep "^[<>]" | grep -v -E "compatible = \"(bosch,bmi160|invensense,icm42605)\"|interrupts = <0x02 0x0[14]>|mount-matrix" || echo "(none)"
echo "--- proximity@28, with merlin-sar-sx9325.dtbo (optional, not in hw-sensors-icm40607.dtb):"; node $B/dts/check-merlin-sar-sx9325.dts "proximity@28"
rm -f /w/out/check-merlin-imu-*.dtb /w/out/check-merlin-sar-sx9325.dtb
# the tree to boot for the ICM-40607: both overlays on the -hw tree
$F -i $BASE -o /w/out/hw-sensors-icm40607.dtb /w/out/merlin-imu-icm40607.dtbo /w/out/merlin-mag-ak09918.dtbo
echo "--- out/hw-sensors-icm40607.dtb = -hw tree + merlin-imu-icm40607.dtbo + merlin-mag-ak09918.dtbo:"
dtc -q -I dtb -O dts /w/out/hw-sensors-icm40607.dtb | grep -E "invensense|mount-matrix"
md5sum /w/out/*.ko /w/out/*.dtbo /w/out/check-*.dtb /w/out/hw-sensors-*.dtb

echo "=== tool self-tests (synthetic data, on this computer)"
for t in imu_spidev.py imu_iio.py mag_cal.py i2c_id_probe.py; do
	if [ -f /w/tools/$t ]; then python3 /w/tools/$t --selftest; else echo "missing tools/$t"; fi
done
' 2>&1 | tee "$HERE/out/build.log"
