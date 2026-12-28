#!/bin/bash
# Run 21 (call audio): the server kernel with ../ccci/patches/0001-0003 (Hostless_Speech FE, its
# I2S3 speaker routes, AFE pointer guard), WITHOUT touching /src/linux or /src/out/linux-srv:
#   1. copies both (cp -a, mtimes kept) to /src/agents/modem/k/{linux,out} in the Docker volume
#      (skipped when the copy exists; FRESH=1 redoes it),
#   2. applies the patches to the copy (skipped when already applied),
#   3. builds Image.gz with the copies mounted AT THE ORIGINAL PATHS (volume subpaths), so the
#      kbuild command lines equal the running kernel's and only the patched files recompile.
# Same .config and release string (7.4.0-rc5-next-20261203mt6768-srv1+), same module signing key
# (the copied build dir), so /lib/modules and /usr/local/lib/modem/<release> stay valid.
# Output: out/Image-sph.gz, out/kernel-sph.log.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
P="$HERE/../ccci/patches"
mkdir -p "$HERE/out"
L="$HERE/out/kernel-sph.log"
docker run --rm --platform linux/arm64 -v mt6768_radio_src:/src -v "$P":/p:ro mt6768-radio-build bash -c '
set -e
K=/src/agents/modem/k
if [ "${FRESH:-0}" = 1 ] || [ ! -d $K/linux ] || [ ! -d $K/out ]; then
	rm -rf $K; mkdir -p $K; cp -a /src/linux $K/linux; cp -a /src/out/linux-srv $K/out; echo "copied the tree and build dir"
fi
cd $K/linux
for f in /p/0001-*.patch /p/0002-*.patch /p/0003-*.patch; do
	if patch -p1 -R --dry-run -s -f < $f >/dev/null 2>&1; then echo "already applied: $(basename $f)"
	else patch -p1 -s < $f; echo "applied: $(basename $f)"; fi
done' > "$L" 2>&1
docker run --rm --platform linux/arm64 \
	--mount type=volume,src=mt6768_radio_src,dst=/src/linux,volume-subpath=agents/modem/k/linux \
	--mount type=volume,src=mt6768_radio_src,dst=/src/out/linux-srv,volume-subpath=agents/modem/k/out \
	-v "$HERE/out":/o mt6768-radio-build bash -c '
set -e
cd /src/linux; O=/src/out/linux-srv
echo "release: $(make O=$O ARCH=arm64 -s kernelrelease)"
make O=$O ARCH=arm64 -j"$(nproc)" Image.gz 2>&1 | grep -E "CC |LD |warning:|error:|Error" | tail -40
cp $O/arch/arm64/boot/Image.gz /o/Image-sph.gz
strings $O/vmlinux | grep -m1 "Linux version"' >> "$L" 2>&1
cat "$L"
grep -q "release: 7.4.0-rc5-next-20261203mt6768-srv1+" "$L" || { echo "RESULT kernel-sph=FAIL (release string)"; exit 1; }
echo "RESULT kernel-sph=ok out/Image-sph.gz $(md5 -q "$HERE/out/Image-sph.gz")"
