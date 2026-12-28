#!/bin/bash
# Run 21 (call audio): out/boot-hw-perm-modem-sph.img = mainline_boot/out/srv/boot-hw-perm-modem.img
# with only the kernel replaced by out/Image-sph.gz (same release string, same .config; built by
# build_kernel_sph.sh from a copy of /src/linux plus ../ccci/patches/0001-0003). Ramdisk, device
# tree, cmdline, header and offsets are taken over unchanged and checked after repacking.
# Log: out/boot-sph.log. Exit 1 if a check fails.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
MB="$HERE/../../../mainline_boot/out"
T="$HERE/out/work-sph"; rm -rf "$T"; mkdir -p "$T"
L="$HERE/out/boot-sph.log"; : > "$L"
[ -f "$HERE/out/Image-sph.gz" ] || { echo "out/Image-sph.gz missing (build_kernel_sph.sh)"; exit 1; }
cp "$HERE/out/Image-sph.gz" "$T/Image-sph.gz"
docker run --rm --platform linux/arm64 -v "$MB":/mb:ro -v "$T":/t debian:trixie-slim bash -c '
set -e; apt-get -qq update >/dev/null; apt-get -qq install -y mkbootimg >/dev/null 2>&1
unpack_bootimg --boot_img /mb/srv/boot-hw-perm-modem.img --out /t/old --format mkbootimg > /t/old.args
echo "=== base boot-hw-perm-modem.img $(md5sum /mb/srv/boot-hw-perm-modem.img | cut -c1-32)"
echo "  args: $(sed -e "s#/t/old/#<old>/#g" /t/old.args)"
args=$(sed -e "s#--kernel [^ ]*#--kernel /t/Image-sph.gz#" /t/old.args)
eval mkbootimg $args --output /t/new.img
unpack_bootimg --boot_img /t/new.img --out /t/new --format mkbootimg > /t/new.args
bad=0
for f in ramdisk dtb; do
	a=$(md5sum /t/old/$f | cut -c1-32); b=$(md5sum /t/new/$f | cut -c1-32)
	[ "$a" = "$b" ] && echo "  $f unchanged $a ok" || { echo "  $f changed FAIL"; bad=1; }
done
[ "$(md5sum < /t/new/kernel)" = "$(md5sum < /t/Image-sph.gz)" ] && echo "  kernel = Image-sph.gz ok" || { echo "  kernel FAIL"; bad=1; }
[ "$(sed -e "s#/t/new/#X/#g" /t/new.args)" = "$(sed -e "s#/t/old/#X/#g" /t/old.args)" ] && echo "  header/cmdline/offsets identical ok" || { echo "  args differ FAIL"; bad=1; }
echo "=== new image $(md5sum /t/new.img | cut -c1-32)"
exit $bad' >> "$L" 2>&1 && ok=1 || ok=0
cat "$L"
[ $ok = 1 ] || { echo "RESULT boot-sph=FAIL"; exit 1; }
cp "$T/new.img" "$HERE/out/boot-hw-perm-modem-sph.img"
echo "RESULT boot-sph=ok out/boot-hw-perm-modem-sph.img $(md5 -q "$HERE/out/boot-hw-perm-modem-sph.img" 2>/dev/null || md5sum "$HERE/out/boot-hw-perm-modem-sph.img" | cut -c1-32)" | tee -a "$L"
