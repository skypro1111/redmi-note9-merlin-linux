#!/bin/sh
# The block-device branch of scripts/vendor_extract.py (partition label check, mount check, size
# of a block device) on real block nodes: read-only loop devices over GPT images, made inside a
# privileged test container (tests/run_blockdev.sh). Not part of tests/run.sh because it needs
# loop devices.
set -e
T=/tmp/bd; rm -rf $T; mkdir -p $T/v/bin $T/v/lib64 $T/v/etc
cp /usr/bin/file $T/v/bin/mnld; cp "$(ls /usr/lib/*/libz.so.1 | head -1)" $T/v/lib64/libmnl.so
printf 'ro.vendor.build.fingerprint=test/fake/fake:14/X/1:user/release-keys\n' > $T/v/build.prop
mke2fs -q -t ext4 -O ^has_journal -b 4096 -d $T/v $T/vendor.img 16M
python3 /w/tests/mk_fake_super.py $T/super.img $T/vendor.img --split > /dev/null
X=/w/scripts/vendor_extract.py
fail() { echo "TEST FAIL: $*"; losetup -D 2>/dev/null; exit 1; }
SZ=$(stat -c %s $T/super.img); SEC=$((SZ / 512))
disk() { python3 /w/tests/mk_gpt_disk.py $1 $2 $3; }   # file, partition name, content
node() {   # loop device -> device node of its first partition (no udev in a container)
	p=$(basename $1)p1
	[ -e /sys/class/block/$p/dev ] || fail "no partition $p"
	[ -b /dev/$p ] || mknod /dev/$p b $(tr ':' ' ' < /sys/class/block/$p/dev)
	echo /dev/$p
}
disk $T/d_super.img super $T/super.img
disk $T/d_other.img userdata $T/super.img
disk $T/d_mounted.img super $T/vendor.img            # a file system under the label "super"
L1=$(losetup -P -r --show -f $T/d_super.img); P1=$(node $L1)
L2=$(losetup -P -r --show -f $T/d_other.img); P2=$(node $L2)
L3=$(losetup -P -r --show -f $T/d_mounted.img); P3=$(node $L3)
grep -q "PARTNAME=super" /sys/class/block/$(basename $P1)/uevent || fail "the test disk has no PARTNAME"

python3 $X --super $P1 --list > $T/list.log 2>&1 || { cat $T/list.log; fail "--list on a block device"; }
grep -q "source: $P1, $SZ bytes, opened read-only" $T/list.log || { cat $T/list.log; fail "size of the block device"; }
grep -q "^vendor .* ext4 " $T/list.log || { cat $T/list.log; fail "vendor not listed"; }
python3 $X --super $P1 --out $T/out --work $T/work > $T/x.log 2>&1 || { cat $T/x.log; fail "extract from a block device"; }
grep -q "RESULT: mnld found, libmnl found" $T/x.log && cmp -s $T/v/bin/mnld $T/out/vendor/bin/mnld || fail "extract result"
echo "ok: list and extract through a read-only block device labelled super ($SZ bytes)"
# through a by-partlabel style symlink, as on the phone
mkdir -p $T/by-partlabel; ln -s $P1 $T/by-partlabel/super
python3 $X --super $T/by-partlabel/super --list > /dev/null 2>&1 || fail "symlink to the device"
echo "ok: symlink to the device is followed"
python3 $X --super $P2 --list > $T/r1.log 2>&1 && fail "accepted a partition labelled userdata"
grep -q "has partition label 'userdata', not 'super'" $T/r1.log || { cat $T/r1.log; fail "label refusal text"; }
python3 $X --super $L1 --list > $T/r2.log 2>&1 && fail "accepted a whole disk"
grep -q "has partition label None, not 'super'" $T/r2.log || { cat $T/r2.log; fail "whole-disk refusal text"; }
echo "ok: refuses another partition label and a whole disk"
mkdir -p $T/mnt; mount -o ro $P3 $T/mnt
python3 $X --super $P3 --list > $T/r3.log 2>&1 && { umount $T/mnt; fail "accepted a mounted device"; }
umount $T/mnt
grep -q "is mounted at $T/mnt" $T/r3.log || { cat $T/r3.log; fail "mount refusal text"; }
echo "ok: refuses a device that is mounted (even read-only)"
for l in $L1 $L2 $L3; do losetup -d $l; done
echo "ALL block-device TESTS PASSED"
