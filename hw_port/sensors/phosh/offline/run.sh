#!/bin/bash
# Offline build and test of hw_port/sensors/phosh, on the Mac, in Docker. Nothing here touches
# the phone. Log: ../out/offline_test.log.
#  - builds the image sensors-isp-test (Debian 13 with the iio-sensor-proxy package of the phone,
#    umockdev, python-dbusmock) if it is missing;
#  - builds out/merlin-imu-mount-proxy.dtbo and checks that it applies on top of
#    ../out/hw-sensors-icm40607.dtb;
#  - mock_isp.py: Debian's udev rules plus udev/81-merlin-sensors.rules on mocked devices, the real
#    daemon on the chip-frame model with each matrix source, the light sensor, and
#    test/rotation_test.sh end to end.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$HERE/out"
docker image inspect sensors-isp-test >/dev/null 2>&1 || docker build -q -t sensors-isp-test "$HERE/offline"
docker run --rm -v "$HERE":/w -v "$HERE/../out":/sout:ro -e PYTHONDONTWRITEBYTECODE=1 sensors-isp-test bash -c '
set -euo pipefail
echo "=== packages: $(dpkg-query -W -f "\${Package} \${Version}, " iio-sensor-proxy udev umockdev dash mawk)"
echo "=== 0. overlay alternative"
dtc -q -@ -I dts -O dtb -o /w/out/merlin-imu-mount-proxy.dtbo /w/dts/merlin-imu-mount-proxy.dtso
fdtoverlay -i /sout/hw-sensors-icm40607.dtb -o /tmp/check.dtb /w/out/merlin-imu-mount-proxy.dtbo
echo "imu@0 of hw-sensors-icm40607.dtb:";                          dtc -q -I dtb -O dts /sout/hw-sensors-icm40607.dtb | grep -A12 "imu@0 {" | grep -E "compatible|mount-matrix"
echo "imu@0 with merlin-imu-mount-proxy.dtbo on top:";           dtc -q -I dtb -O dts /tmp/check.dtb | grep -A12 "imu@0 {" | grep -E "compatible|mount-matrix"
echo "other lines that differ: $(diff <(dtc -q -I dtb -O dts /sout/hw-sensors-icm40607.dtb) <(dtc -q -I dtb -O dts /tmp/check.dtb) | grep "^[<>]" | grep -vc mount-matrix || true)"
md5sum /w/out/merlin-imu-mount-proxy.dtbo
sh -n /w/test/rotation_test.sh && echo "rotation_test.sh: sh -n ok (dash)"
umockdev-wrapper python3 /w/offline/mock_isp.py 2>&1 | grep -v -e "^$" -e "GLib-GIO-CRITICAL"
' 2>&1 | tee "$HERE/out/offline_test.log"
