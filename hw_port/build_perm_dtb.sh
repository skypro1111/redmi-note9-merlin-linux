#!/bin/bash
# Builds the device tree meant for the `boot` partition (boot-hw.img):
#   …-hw.dtb (build_hw_dtb.sh: cameras front/depth/main/macro, ultrawide node, NFC)
#   + cam_integ/merlin-cam-csi2-mux   front / ultrawide switch on CSI port 2
#   + i2c/i2c-vnd-mch                 i2c2, i2c3, i2c4 driven by our i2c-mt6768.ko (loaded by camera-up)
#   + nfc_ir_fp/merlin-ir-pwm         IR transmitter pin
#   + sensors/merlin-imu-icm40607     motion sensor is an ICM-40607 (driver loaded by hw-up imu)
# Not in it on purpose: lens-focus link, magnetometer matrix (unproven), GPS/FM pins, modem reservations (TEST_LOG.md).
# Output: mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-perm.dtb
# The -hw.dtb itself is not rewritten here: other trees in hw_port/ are built on it.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; P="$(cd "$HERE/.." && pwd)"
N=mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src:ro -v "$HERE":/h:ro -v "$P/mainline_boot/out":/o \
	mt6768-radio-build bash -c '
set -euo pipefail
F=/src/out/linux/scripts/dtc/fdtoverlay; [ -x $F ] || F=fdtoverlay
$F -i /o/'$N'-hw.dtb -o /tmp/perm.dtb \
	/h/cam_integ/out/dtb/merlin-cam-csi2-mux.dtbo \
	/h/i2c/out/i2c-vnd-mch.dtbo \
	/h/nfc_ir_fp/out/dtbo/merlin-ir-pwm.dtbo \
	/h/sensors/out/merlin-imu-icm40607.dtbo
dtc -I dtb -O dts -o /tmp/perm.dts /tmp/perm.dtb 2>/dev/null
echo "our i2c driver nodes: $(grep -c "merlin,mt6768-i2c" /tmp/perm.dts)   video-mux: $(grep -c "\"video-mux\"" /tmp/perm.dts)   nfc: $(grep -c "nfc@28 {" /tmp/perm.dts)   lens-focus: $(grep -c lens-focus /tmp/perm.dts)   pwm-ir-tx: $(grep -c "pwm-ir-tx" /tmp/perm.dts)   icm40607: $(grep -c "invensense,icm40607" /tmp/perm.dts)   bmi160: $(grep -c "bosch,bmi160" /tmp/perm.dts)"
cp /tmp/perm.dtb /o/'$N'-hw-perm.dtb; md5sum /o/'$N'-hw-perm.dtb'
