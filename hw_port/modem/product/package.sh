#!/bin/bash
# Builds out/pkg: the package that install.sh installs (on the phone, or into an image tree by
# mainline_boot/rootfs_build.sh). Run ../stage_b/build.sh first: lib/ is its out/deploy.
#   out/pkg/{install.sh, lib/, overlay/, SHA256SUMS}   and out/modem-pkg.tar
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../stage_b/out/deploy"
[ -x "$SRC/stageb.sh" ] || { echo "no $SRC (run ../stage_b/build.sh)"; exit 1; }
P="$HERE/out/pkg"
rm -rf "$P"; mkdir -p "$P"
cp -a "$SRC" "$P/lib"
rm -rf "$P/lib/mm"	# the ModemManager rule draft is not installed (see README.md, ModemManager)
cp -a "$HERE/overlay" "$P/overlay"
cp "$HERE/install.sh" "$P/"
chmod 755 "$P/install.sh" "$P/overlay/usr/local/sbin/"* "$P/overlay/usr/local/bin/"*
( cd "$P" && find . -type f ! -name SHA256SUMS | LC_ALL=C sort | xargs shasum -a 256 ) > "$P/SHA256SUMS"
( cd "$HERE/out" && COPYFILE_DISABLE=1 tar -cf modem-pkg.tar --exclude='._*' pkg )
echo "out/pkg: $(find "$P" -type f | wc -l | tr -d ' ') files; out/modem-pkg.tar $(shasum -a 256 "$HERE/out/modem-pkg.tar" | cut -c1-16)…"
