#!/bin/bash
# Test of nvcopy.sh with SYNTHETIC images only (never the backup NV images).
# Runs in Docker (needs mke2fs/debugfs). Expected output: see NOTES.md, "tests".
set -u
T=$(mktemp -d)
mkdir -p $T/src/nvdata/md/NVRAM/NVD_DATA $T/src/nvcfg/x $T/img
echo "synthetic-1" > $T/src/nvdata/md/NVRAM/NVD_DATA/SECRETNAME_A
head -c 3000 /dev/zero > $T/src/nvcfg/x/SECRETNAME_B
for p in nvdata nvcfg protect1; do
	mkdir -p $T/src/$p
	mke2fs -q -t ext4 -d $T/src/$p $T/img/$p.img 4M >/dev/null 2>&1 || { echo "FAIL mke2fs"; exit 1; }
done
head -c 65536 /dev/zero > $T/img/protect2.img	# not ext4: served as image only
out=$(bash "$(dirname "$0")/../nvcopy.sh" --test $T/img 2>&1); rc=$?
echo "$out"
bad=0
[ $rc = 0 ] || { echo "FAIL rc=$rc"; bad=1; }
echo "$out" | grep -q SECRETNAME && { echo "FAIL a file name reached the terminal"; bad=1; }
echo "$out" | grep -q "synthetic-1" && { echo "FAIL file content reached the terminal"; bad=1; }
[ -f $T/img/out/nvdata/md/NVRAM/NVD_DATA/SECRETNAME_A ] || { echo "FAIL file not unpacked"; bad=1; }
cmp -s $T/img/nvdata.img $T/img/out/img/nvdata.img || { echo "FAIL copy differs"; bad=1; }
[ "$(stat -c %a $T/img/out)" = 700 ] || { echo "FAIL copy dir not 0700"; bad=1; }
out2=$(bash "$(dirname "$0")/../nvcopy.sh" --test $T/img 2>&1); rc2=$?
echo "$out2"
[ $rc2 = 1 ] && echo "$out2" | grep -q "exists" || { echo "FAIL second run did not refuse"; bad=1; }
grep -q "^PART name=protect2 .*fs=none" $T/img/out/MANIFEST || { echo "FAIL non-ext4 image not recognised"; bad=1; }
rm -rf $T
echo "RESULT nvcopy_test=$([ $bad = 0 ] && echo PASS || echo FAIL)"
exit $bad
