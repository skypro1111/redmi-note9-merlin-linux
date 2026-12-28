#!/bin/bash
# Builds the server kernel: mt6768_defconfig + kernel/server.config, into /src/out/linux-srv of
# the Docker volume (the first working build stays in /src/out/linux). In-tree modules are staged
# to /src/out/intree_modules_srv. Copies Image.gz and the config to out/srv/.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"; mkdir -p "$HERE/out/srv"
docker run --rm --platform linux/arm64 --name srv_kbuild -v mt6768_radio_src:/src -v "$HERE":/proj mt6768-radio-build bash -c '
set -e
cd /src/linux; O=/src/out/linux-srv
make O=$O ARCH=arm64 mt6768_defconfig >/dev/null
ARCH=arm64 scripts/kconfig/merge_config.sh -m -O $O $O/.config /proj/kernel/server.config >/dev/null
make O=$O ARCH=arm64 olddefconfig >/dev/null
echo "requested but not set:"; grep -E "^CONFIG_[A-Z0-9_]+=y" /proj/kernel/server.config | cut -d= -f1 | while read o; do grep -q "^$o=y" $O/.config || echo "  $o"; done
make O=$O ARCH=arm64 -j"$(nproc)" Image.gz modules dtbs 2>&1 | grep -E "warning:|error:|Error|^make" | tail -40
rm -rf /src/out/intree_modules_srv
make O=$O ARCH=arm64 INSTALL_MOD_PATH=/src/out/intree_modules_srv modules_install >/dev/null
cp $O/arch/arm64/boot/Image.gz /proj/out/srv/Image.gz; cp $O/.config /proj/out/srv/config
cat $O/include/config/kernel.release; ls -la /proj/out/srv/'
