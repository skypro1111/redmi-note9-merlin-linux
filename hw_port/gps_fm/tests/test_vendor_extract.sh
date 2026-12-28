#!/bin/sh
# Offline test of scripts/vendor_extract.py (run by tests/run.sh inside the test container):
# fake vendor trees as ext4 and as compressed EROFS, inside fake super images with one and two
# extents, header v1.0 and v1.2, and with a damaged primary metadata copy.
set -e
T=/tmp/vx; rm -rf $T; mkdir -p $T/v/bin $T/v/lib64/hw $T/v/lib $T/v/etc/gps $T/v/etc/init $T/v/firmware
V=$T/v
cp /usr/bin/file $V/bin/mnld                          # a real ELF64: NEEDED libmagic.so.1, libc.so.6
cp "$(ls /usr/lib/*/libmagic.so.1 | head -1)" $V/lib64/libmagic.so.1
cp "$(ls /usr/lib/*/libz.so.1 | head -1)" $V/lib64/libmnl.so
ln -s libmnl.so $V/lib64/libmnl_gnss.so
ln -s /system/lib64/libnothere.so $V/lib64/libgpsdangling.so
cp /usr/bin/readelf $V/bin/unrelated_tool
head -c 300000 /dev/urandom > $V/firmware/wifi.bin
printf 'service mnld /vendor/bin/mnld\n    socket mnld stream 660 gps system\n' > $V/etc/init/mnld.rc
printf 'service foo /vendor/bin/foo\n' > $V/etc/init/foo.rc
printf 'PRODUCT=x\n' > $V/etc/gps/config.xml
printf 'ro.vendor.build.fingerprint=test/fake/fake:14/X/1:user/release-keys\nro.vendor.build.version.sdk=34\n' > $V/build.prop
head -c 5000000 /dev/urandom > $V/lib/big_unrelated.so

mke2fs -q -t ext4 -O ^has_journal -b 4096 -d $V $T/vendor_ext4.img 24M
mkfs.erofs -zlz4hc $T/vendor_erofs.img $V > /dev/null
truncate -s %4096 $T/vendor_erofs.img
X=/w/scripts/vendor_extract.py; M=/w/tests/mk_fake_super.py
fail() { echo "TEST FAIL: $*"; exit 1; }
run() {   # name, fake-super options, fs image
	n=$1; shift
	python3 $M $T/super_$n.img "$@" > /dev/null
	python3 $X --image $T/super_$n.img --list > $T/$n.list || fail "$n --list"
	python3 $X --image $T/super_$n.img --out $T/out_$n --work $T/work_$n > $T/$n.log 2>&1 || { cat $T/$n.log; fail "$n extract"; }
	grep -q "RESULT: mnld found, libmnl found" $T/$n.log || { cat $T/$n.log; fail "$n result line"; }
	for f in bin/mnld lib64/libmnl.so lib64/libmagic.so.1 lib64/libmnl_gnss.so etc/gps/config.xml etc/init/mnld.rc build.prop; do
		[ -f $T/out_$n/vendor/$f ] || fail "$n: $f not copied"
	done
	cmp -s $V/bin/mnld $T/out_$n/vendor/bin/mnld || fail "$n: mnld differs"
	cmp -s $V/lib64/libmnl.so $T/out_$n/vendor/lib64/libmnl_gnss.so || fail "$n: symlink target content"
	[ ! -e $T/out_$n/vendor/bin/unrelated_tool ] && [ ! -e $T/out_$n/vendor/etc/init/foo.rc ] && [ ! -e $T/out_$n/vendor/firmware/wifi.bin ] || fail "$n: unrelated file copied"
	grep -q "libc.so.6 (not in vendor)" $T/out_$n/needed.txt || fail "$n: needed.txt"
	grep -q "libgpsdangling.so" $T/out_$n/MANIFEST.txt || fail "$n: dangling symlink not listed"
	grep -q "fingerprint = test/fake" $T/$n.log || fail "$n: fingerprint"
	[ ! -e $T/work_$n ] || fail "$n: work directory left behind"
	echo "ok: $n ($(grep -c . $T/out_$n/MANIFEST.txt) files, $(grep -c . $T/out_$n/vendor_filelist.txt) listed)"
}
run ext4_1 $T/vendor_ext4.img
run ext4_split $T/vendor_ext4.img --split --v12
run erofs_split $T/vendor_erofs.img --split
run ext4_bak $T/vendor_ext4.img --break-primary
grep -q "primary INVALID (header checksum mismatch), backup ok" $T/ext4_bak.list || fail "damaged primary not reported"
# refusals
python3 $X --super $T/super_ext4_1.img --list > $T/r1.log 2>&1 && fail "accepted a file as --super"
grep -q "not a block device" $T/r1.log || fail "refusal text"
head -c 1048576 /dev/zero > $T/zero.img
python3 $X --image $T/zero.img --list > $T/r2.log 2>&1 && fail "accepted an empty image"
grep -q "no valid LP geometry" $T/r2.log || fail "geometry refusal"
# extent table that does not point at a file system: nothing may be copied
python3 - <<PY
d = bytearray(open("$T/super_ext4_1.img", "rb").read())
i = d.find(b"\x53\xef", 0)                      # wipe every ext4 superblock magic at offset 1080 of a block group start
import re
n = 0
for m in re.finditer(b"\x53\xef", bytes(d)):
    if (m.start() - 1080) % 4096 == 0:
        d[m.start():m.start()+2] = b"\0\0"; n += 1
open("$T/super_nofs.img", "wb").write(d)
PY
python3 $X --image $T/super_nofs.img --out $T/out_nofs --work $T/work_nofs > $T/r3.log 2>&1 && fail "copied without a file system signature"
grep -q "no file system signature" $T/r3.log || { cat $T/r3.log; fail "signature refusal"; }
[ ! -e $T/out_nofs ] || fail "output created without a file system"
echo "--- --list output for the two-extent ext4 case:"; cat $T/ext4_split.list
echo "--- tail of the extract log (erofs, two extents):"; tail -22 $T/erofs_split.log
echo "ALL vendor_extract TESTS PASSED"
