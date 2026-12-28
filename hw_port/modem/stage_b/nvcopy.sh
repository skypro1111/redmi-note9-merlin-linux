#!/bin/bash
# nvcopy.sh - makes the COPY of the modem's NV data that mdfsd serves.
# For the phone (Debian, root). Stage C step C1.
#
#   nvcopy.sh            copy, then unpack the copies into directories
#   nvcopy.sh --test DIR the same against image files in DIR (nvdata.img,
#                        nvcfg.img, protect1.img, protect2.img) instead of
#                        the partitions; used by tests/nvcopy_test.sh with
#                        synthetic images
#
# What it touches:
#   reads   /dev/disk/by-partlabel/{nvdata,nvcfg,protect1,protect2}, after
#           blockdev --setro on each; opened read-only by dd (iflag=direct)
#   writes  only below /var/lib/modem/nv-copy (mode 0700):
#             img/<name>.img     exact copy of the partition
#             <name>/            its files, unpacked by debugfs rdump from the
#                                image FILE (no mount, no kernel file system,
#                                no journal replay on anything)
#             MANIFEST           per partition: size, sha256 of partition and
#                                copy, number of files, bytes of files
# What it never does: write a partition, mount anything, print the content
# or the names of the files (names and sizes go to MANIFEST, 0600, not to
# the terminal). A second run refuses if the copy exists (mdfsd may have
# changed it; nothing here overwrites a copy): move it away first.
#
# Exit: 0 ok; 1 refused/failed; 3 a tool is missing.
set -u
ROOT=/var/lib/modem/nv-copy
PARTS="nvdata nvcfg protect1 protect2"
SRC_DIR=""
if [ "${1:-}" = "--test" ]; then
	SRC_DIR="${2:?--test needs a directory}"
	ROOT="${NVCOPY_ROOT:-$SRC_DIR/out}"
fi
die() { echo "RESULT nvcopy=refused why=$*"; exit 1; }

[ "$(id -u)" = 0 ] || [ -n "$SRC_DIR" ] || die "run as root"
for t in dd sha256sum debugfs blockdev stat od; do
	command -v $t >/dev/null 2>&1 || { echo "RESULT nvcopy=refused why=$t missing (apt install e2fsprogs coreutils util-linux)"; exit 3; }
done
[ -e "$ROOT" ] && die "$ROOT exists; move it away first (this script never overwrites a copy)"

src_of() { if [ -n "$SRC_DIR" ]; then echo "$SRC_DIR/$1.img"; else echo "/dev/disk/by-partlabel/$1"; fi; }

# 1. every source present; partitions set read-only at the block layer
for p in $PARTS; do
	s=$(src_of $p)
	[ -e "$s" ] || die "$s missing"
	if [ -z "$SRC_DIR" ]; then
		blockdev --setro "$(readlink -f "$s")" || die "blockdev --setro $s failed"
		[ "$(blockdev --getro "$(readlink -f "$s")")" = 1 ] || die "$s is not read-only after --setro"
	fi
done
umask 077
mkdir -p "$ROOT/img" || die "cannot create $ROOT"
chmod 700 "$ROOT"
M="$ROOT/MANIFEST"
: > "$M"
for p in $PARTS; do
	s=$(src_of $p)
	img="$ROOT/img/$p.img"
	if [ -z "$SRC_DIR" ]; then
		dd if="$s" of="$img" bs=1M iflag=direct status=none || die "dd $p failed"
	else
		dd if="$s" of="$img" bs=1M status=none || die "dd $p failed"
	fi
	h1=$(sha256sum < "$s" | cut -c1-64)
	h2=$(sha256sum < "$img" | cut -c1-64)
	sz=$(stat -c %s "$img")
	[ "$h1" = "$h2" ] || die "$p: copy differs from the source"
	mkdir -p "$ROOT/$p"
	# ext4 image file -> directory, user space only
	# ext4 superblock magic 0xef53 at byte 1080 (debugfs exits 0 even on garbage)
	if [ "$(od -An -tx2 -j1080 -N2 "$img" | tr -d ' ')" = "ef53" ]; then
		err=$(debugfs -R "rdump / $ROOT/$p" "$img" 2>&1 >/dev/null | grep -v "^debugfs [0-9]")
		[ -z "$err" ] || die "$p: debugfs rdump reported errors"
		fs=ext4
	else
		fs=none		# not ext4 (e.g. a raw protect partition): served as the image only
	fi
	nf=$(find "$ROOT/$p" -type f | wc -l)
	nb=$(find "$ROOT/$p" -type f -printf "%s\n" | awk '{s+=$1} END {print s+0}')
	echo "PART name=$p size=$sz fs=$fs files=$nf bytes=$nb sha256_src=$h1 sha256_copy=$h2" >> "$M"
	find "$ROOT/$p" -type f -printf "FILE $p %s %P\n" | LC_ALL=C sort -k4 >> "$M"
	echo "PART name=$p size=$sz fs=$fs files=$nf bytes=$nb copy=identical"
done
chmod 600 "$M"
sync
echo "RESULT nvcopy=ok root=$ROOT (names and sizes: $M, never printed here)"
