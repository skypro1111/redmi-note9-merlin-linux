#!/bin/bash
# Evidence build of the seven CCCI modules (see NOTES.md). Unlike dev_build.sh:
# no KBUILD_MODPOST_WARN (an undefined symbol fails the build), every module is
# signed with the build tree's module key, and the log records what the
# orchestrator needs to check before anything is copied to the phone.
# Only an external-module build (M=) runs, in /src/agents/modem/ccci/evid.
# Result: out/ko/*.ko (signed), out/build.log
# Run:  ./build.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/out/ko"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE/src":/w:ro -v "$HERE/out":/o \
	mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv
BD=/src/agents/modem/ccci/evid
L=/o/build.log
rm -rf $BD && mkdir -p $BD
touch $BD/.stamp
sleep 1
cp -a /w/. $BD/
MODS="ccci_compat_stubs ccci_util_lib ccci_auxadc ccci_md_all ccci_ccif ccci_cldma ccmni"
{
echo "=== evidence build of the CCCI modules, kernel $(cat $KO/include/config/kernel.release)"
echo "=== sha256 over all sources (one line, sorted file list)"
( cd $BD && find . -type f \( -name "*.c" -o -name "*.h" -o -name Kbuild \) | LC_ALL=C sort | xargs sha256sum | sha256sum )
echo "=== make (no KBUILD_MODPOST_WARN)"
set +e
make -s -j8 -C /src/linux O=$KO ARCH=arm64 M=$BD modules > $BD/make.out 2>&1
rc=$?
set -e
grep -E "error|undefined|modpost" $BD/make.out || true
echo "make exit=$rc"
echo "warnings: $(grep -c "warning:" $BD/make.out)  (missing-prototypes: $(grep -c "Wmissing-prototypes" $BD/make.out))"
echo "implicit declarations (must be 0): $(grep -c "implicit-function-declaration" $BD/make.out)"
[ $rc -eq 0 ] || { echo "RESULT build=FAIL"; exit 0; }
echo "=== modules, vermagic, what each needs from outside the set"
for m in $MODS; do
	f=$(find $BD -name "$m.ko" | head -1)
	echo "--- $m.ko $(stat -c %s $f) bytes, vermagic: $(modinfo -F vermagic $f)"
	echo "    depends: $(modinfo -F depends $f)"
done
echo "=== kernel symbols the set imports that the kernel does not export (must print nothing)"
cat $(find $BD -name "*.ko") > /dev/null
for f in $(find $BD -name "*.ko"); do nm -u $f | awk "{print \$2}"; done | sort -u > $BD/und.txt
for f in $(find $BD -name "*.ko"); do nm $f | awk "\$2 ~ /^[TDBR]\$/ {print \$3}"; done | sort -u > $BD/def.txt
awk "{print \$2}" $KO/Module.symvers | sort -u > $BD/kexp.txt
comm -23 $BD/und.txt $BD/def.txt | comm -23 - $BD/kexp.txt | grep -v "^__this_module\$" || true
echo "=== (end of list)"
echo "=== places in the code that start the modem (power_on, let_md_go) and who calls them"
grep -rn "plat_ptr->power_on(\|plat_ptr->let_md_go(\|->ops->start(md\|CCCI_COMMAND_START\|ccci_md_start\b" $BD/eccci --include=*.c | grep -v "^\s*\*" || true
echo "=== the start ioctl and its caller check (comm must be ccci_mdinit)"
grep -n "CCCI_IOC_DO_START_MD\|ccci_mdinit" $BD/eccci/fsm/ccci_fsm_ioctl.c | head
echo "=== files in the kernel source or build tree newer than the start of this build (must be none)"
find /src/linux $KO -newer $BD/.stamp -type f 2>/dev/null | head -20
echo "=== (end of list)"
rm -f /o/ko/*.ko
for m in $MODS; do
	f=$(find $BD -name "$m.ko" | head -1)
	cp $f /o/ko/$m.ko
	$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 /o/ko/$m.ko
done
echo "=== signed (build tree module key); sha256:"
( cd /o/ko && sha256sum *.ko )
echo "RESULT build=OK"
} > $L 2>&1
'
cat "$HERE/out/build.log"
