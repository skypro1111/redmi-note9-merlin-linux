#!/bin/bash
# Builds mdprecheck.ko on the Mac, in Docker, against the finished server
# kernel build (/src/linux + /src/out/linux-srv in volume mt6768_radio_src).
# Only an external-module build (M=) is run there; the sources are copied to
# the scratch directory /src/agents/modem/precheck-build and built in place.
# Result: out/mdprecheck.ko (signed with the build tree's module key; it is
# still an out-of-tree module, like the WiFi and camera ones) and
# out/build.log with the evidence:
#   - compiler output
#   - vermagic
#   - undefined symbols of the module (what it can call)
#   - count of register write accessors in the source (must be 0)
#   - files in the kernel trees newer than the start of this build (must be none)
# Run:  ./build.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$HERE/out"
docker run --rm --platform linux/arm64 \
	-v mt6768_radio_src:/src -v "$HERE":/w:ro -v "$HERE/out":/o \
	mt6768-radio-build bash -c '
set -e
KO=/src/out/linux-srv
BD=/src/agents/modem/precheck-build
L=/o/build.log
rm -rf $BD && mkdir -p $BD
trap "cat $L" EXIT
touch $BD/.stamp
sleep 1
cp /w/mdprecheck.c /w/mdprecheck_decode.h /w/Kbuild $BD/
{
echo "=== build of mdprecheck.ko, kernel $(cat $KO/include/config/kernel.release)"
echo "=== sha256 of the sources"
( cd $BD && sha256sum mdprecheck.c mdprecheck_decode.h Kbuild )
echo "=== make (W=1)"
make -s -C /src/linux O=$KO ARCH=arm64 M=$BD KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\[" || true
echo "=== result"
ls -la $BD/mdprecheck.ko
echo "=== vermagic"
modinfo -F vermagic $BD/mdprecheck.ko 2>/dev/null || strings $BD/mdprecheck.ko | grep "^vermagic="
echo "=== undefined symbols (everything the module can call)"
nm -u $BD/mdprecheck.ko
echo "=== register write accessors in the source (must be 0)"
grep -c -E "writel|writeb|writew|writeq|iowrite|__raw_write|regmap_write|regmap_update|regmap_set|regmap_clear|memcpy_toio|memset_io" $BD/mdprecheck.c $BD/mdprecheck_decode.h || true
echo "=== SMC call sites and the operation constant"
grep -n "arm_smccc_smc\|define MDP_OP_READ\|define MDP_SIP_EMIMPU" $BD/mdprecheck.c
echo "=== files in the kernel source or build tree newer than the start of this build (must be none)"
find /src/linux $KO -newer $BD/.stamp -type f 2>/dev/null | head -20
echo "=== (end of list)"
if [ -f $KO/certs/signing_key.pem ] && [ -x $KO/scripts/sign-file ]; then
	cp $BD/mdprecheck.ko $BD/mdprecheck.signed.ko
	$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 $BD/mdprecheck.signed.ko
	cp $BD/mdprecheck.signed.ko /o/mdprecheck.ko
	cp $BD/mdprecheck.ko /o/mdprecheck.unsigned.ko
	echo "=== out/mdprecheck.ko is signed with the build tree module key; out/mdprecheck.unsigned.ko is the same module without the signature"
else
	cp $BD/mdprecheck.ko /o/mdprecheck.ko
	echo "=== NOT signed (no key in the build tree): loading it adds the unsigned-module taint"
fi
echo "=== sha256 of the results"
( cd /o && sha256sum mdprecheck*.ko )
} > $L 2>&1
'
