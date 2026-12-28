#!/bin/bash
# Build everything in hw_port/gauge inside the mt6768-radio-build image:
#  - out/mt6358_fg_lite.ko against the running kernel's build tree (/src/out/linux-srv, read-only
#    use: only an M= external module build),
#  - dts/merlin-battery-{nvt,cosmx}.dtso from the stock device tree, compiled to out/*.dtbo,
#  - out/check-*.dtb: the booted device tree with each overlay applied (a check that the overlay
#    applies; nothing is written to mainline_boot/),
#  - test/fg_math_test.c: compiled and run here, checks the arithmetic in driver/fg_math.h.
# Work files live in /src/agents/gauge in the Docker volume. Log: out/build.log.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
P="$(cd "$HERE/../.." && pwd)"
KO="${KO:-/src/out/linux-srv}"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src \
	-v "$HERE":/w -v "$P/device_backups/redmi/mainline_prep_20261211/info":/info:ro \
	-v "$P/mainline_boot/out":/bootout:ro -e KO="$KO" -e PYTHONDONTWRITEBYTECODE=1 mt6768-radio-build bash -c '
set -euo pipefail
B=/src/agents/gauge
mkdir -p $B/build $B/dts
echo "=== module (kernel $(cat $KO/include/config/kernel.release))"
rm -rf $B/build && mkdir -p $B/build && cp /w/driver/Makefile /w/driver/*.c /w/driver/*.h $B/build/
make -s -C /src/linux O=$KO ARCH=arm64 M=$B/build KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\[" || true
ls -la $B/build/*.ko
modinfo $B/build/mt6358_fg_lite.ko | grep -v "^sig\|^\s"
cp $B/build/mt6358_fg_lite.ko /w/out/
echo "=== battery profile overlays"
dtc -q -I dtb -O dts /info/stock_running.dtb -o $B/stock.dts 2>/dev/null
python3 /w/tools/gen_battery_dtso.py $B/stock.dts 0 nvt > /w/dts/merlin-battery-nvt.dtso
python3 /w/tools/gen_battery_dtso.py $B/stock.dts 1 cosmx > /w/dts/merlin-battery-cosmx.dtso
RUN=/bootout/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-camera.dtb
for m in nvt cosmx; do
	dtc -@ -I dts -O dtb -o /w/out/merlin-battery-$m.dtbo /w/dts/merlin-battery-$m.dtso
	fdtoverlay -i $RUN -o /w/out/check-$m.dtb /w/out/merlin-battery-$m.dtbo
	dtc -q -I dtb -O dts /w/out/check-$m.dtb | grep -c "ocv-capacity-table-" | sed "s/^/check-$m.dtb: ocv tables: /"
done
md5sum /w/out/*.ko /w/out/*.dtbo
echo "=== arithmetic self-test (driver/fg_math.h, on this computer)"
gcc -O1 -Wall -Wextra -o $B/fg_math_test /w/test/fg_math_test.c && $B/fg_math_test /w/dts/merlin-battery-nvt.dtso
' 2>&1 | tee "$HERE/out/build.log"
