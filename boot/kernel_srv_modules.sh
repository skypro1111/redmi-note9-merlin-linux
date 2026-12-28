#!/bin/bash
# Packs the server kernel's modules (in-tree ones from kernel_srv_build.sh plus the WiFi modules
# from radio_port/modules_build.sh srv) into out/srv/modules.tar.gz and unpacks them on the phone
# under /lib/modules/<release>/. The running kernel's own modules are not touched.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$HERE":/proj mt6768-radio-build bash -c '
set -e
KREL=$(cat /src/out/linux-srv/include/config/kernel.release); T=/tmp/m; rm -rf $T; mkdir -p $T/lib/modules
cp -a /src/out/intree_modules_srv/lib/modules/$KREL $T/lib/modules/
rm -f $T/lib/modules/$KREL/build $T/lib/modules/$KREL/source
mkdir -p $T/lib/modules/$KREL/extra
find /src/out/radio_modules-srv -name "*.ko.gz" -exec cp {} $T/lib/modules/$KREL/extra/ \;
find $T/lib/modules/$KREL -name "*.ko.gz" -exec gunzip -f {} \;
depmod -b $T $KREL
tar -C $T -czf /proj/out/srv/modules.tar.gz lib/modules/$KREL
echo $KREL > /proj/out/srv/kernel.release
echo "$KREL: $(find $T -name "*.ko" | wc -l) modules, $(du -sh $T | cut -f1)"'
KREL=$(cat "$HERE/out/srv/kernel.release")
cat "$HERE/out/srv/modules.tar.gz" | "$HERE/pssh" "tar -C / -xzf - --no-same-owner && depmod $KREL && ls /lib/modules/ && ls /lib/modules/$KREL/extra/ | tr '\n' ' '"
