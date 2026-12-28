#!/bin/bash
# Builds the radio modules in /src/port (Docker volume mt6768_radio_src) against
# /src/out/linux. Run kernel_build.sh first.
#
# Each run starts from the git baseline in /src/port (phone's 4.14 drivers +
# lancelot patches + lancelot shim), then layers this folder on top:
#   Kbuild, compat/ (headers), shim/ (our shim sources, if present), fixups/port74.py
# Full log: /src/out/modules.log in the volume; this prints an error summary.
# On success the signed modules and a static wmt_loader land in out/ here.
#
# For the server kernel (mainline_boot/kernel_srv_build.sh):   ./modules_build.sh srv
# builds against /src/out/linux-srv and puts the modules in out/modules-srv/.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
SFX=""; [ "$1" = srv ] && SFX="-srv"
docker run --rm --platform linux/arm64 --name radio_mbuild -e KO=/src/out/linux$SFX -e RM=/src/out/radio_modules$SFX -e MODOUT=/proj/out/modules$SFX -e L=/src/out/modules$SFX.log \
  -v mt6768_radio_src:/src -v "$HERE":/proj mt6768-radio-build bash -c '
set -e
cd /src/port
git config --global --add safe.directory /src/port
git checkout -q -- . && git clean -fdq
cp /proj/Kbuild Kbuild
cp /proj/bt/Kbuild connectivity/bt/mt66xx/legacy/Kbuild
cp /proj/compat/port_compat74.h shim/include/
cp /proj/compat/linux/*.h shim/include/linux/
[ -d /proj/shim ] && cp -r /proj/shim/. shim/
python3 /proj/fixups/port74.py /src/port
make -k -C /src/linux O=$KO ARCH=arm64 M=/src/port -j"$(nproc)" modules > $L 2>&1 || true
echo "=== errors per file"
grep -E "error:|Error " $L | grep -E "error:" | sed -E "s#^(\./|/src/port/)##" | cut -d: -f1 | sort | uniq -c | sort -rn | head -30
echo "=== errors (deduplicated, first 60)"
grep -E "error:" $L | sed -E "s#^(\./|/src/port/)##" | sort -u | cut -c1-260 | head -60
echo "=== modpost / undefined symbols"
grep -E "ERROR: modpost|undefined!" $L | sort -u | head -60
echo "=== totals: errors=$(grep -c "error:" $L) undefined=$(grep -c "undefined!" $L) warnings=$(grep -c "warning:" $L)"
echo "=== built modules"; find /src/port -name "*.ko" -exec ls -la {} \;
if [ "$(find /src/port -name "*.ko" | wc -l)" = 6 ]; then
  # signed + compressed copies that survive the next clean: /src/out/radio_modules
  rm -rf $RM
  make -C /src/linux O=$KO ARCH=arm64 M=/src/port INSTALL_MOD_PATH=$RM INSTALL_MOD_DIR=radio modules_install >> $L 2>&1
  echo "=== staged"; find $RM -type f -name "*.ko*" -exec ls -la {} \;
  mkdir -p $MODOUT && find $RM -name "*.ko.gz" -exec cp {} $MODOUT/ \;
  gcc -O2 -Wall -static -o /proj/out/wmt_loader /proj/userspace/wmt_loader.c && ls -la /proj/out/wmt_loader
  gcc -O2 -Wall -static -o /proj/out/stpbt_bridge /proj/userspace/stpbt_bridge.c && ls -la /proj/out/stpbt_bridge
fi
tail -3 $L
'
