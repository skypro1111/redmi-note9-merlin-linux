#!/bin/bash
# Builds mdstagea.ko on the Mac, in Docker, against the finished server kernel
# build (/src/linux + /src/out/linux-srv in volume mt6768_radio_src). Only an
# external-module build (M=) is run there, in /src/agents/modem/stagea-build.
# Result: out/mdstagea.ko (signed with the build tree's module key),
# out/mdstagea.unsigned.ko, and out/build.log with the evidence:
#   - compiler output, vermagic, undefined symbols
#   - every register write call in the source (must be the one in msa_wr)
#   - words that must not occur in the sources (modem register block, SMC,
#     PMIC, regulator, clock, firmware loading)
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
BD=/src/agents/modem/stagea-build
L=/o/build.log
rm -rf $BD && mkdir -p $BD
trap "cat $L" EXIT
touch $BD/.stamp
sleep 1
cp /w/mdstagea.c /w/mdstagea_seq.h /w/Kbuild $BD/
{
echo "=== build of mdstagea.ko, kernel $(cat $KO/include/config/kernel.release)"
echo "=== sha256 of the sources"
( cd $BD && sha256sum mdstagea.c mdstagea_seq.h Kbuild )
echo "=== make (W=1)"
make -s -C /src/linux O=$KO ARCH=arm64 M=$BD KBUILD_MODPOST_WARN=1 W=1 modules 2>&1 | grep -v "^make\[" || true
echo "=== result"
ls -la $BD/mdstagea.ko
echo "=== vermagic"
modinfo -F vermagic $BD/mdstagea.ko 2>/dev/null || strings $BD/mdstagea.ko | grep "^vermagic="
echo "=== undefined symbols (everything the module can call)"
nm -u $BD/mdstagea.ko
echo "=== register write accessors in the sources (must be exactly one line: writel in msa_wr)"
grep -n -E "writel|writeb|writew|writeq|iowrite|__raw_write|regmap_|memcpy_toio|memset_io" $BD/mdstagea.c $BD/mdstagea_seq.h | grep -v "^[^:]*:[0-9]*: \*\|^[^:]*:[0-9]*:/\*" || true
echo "=== callers of the write hook (must be exactly one: sa_wr in mdstagea_seq.h)"
grep -n "ops->wr(" $BD/mdstagea.c $BD/mdstagea_seq.h
echo "=== things that must not be in the code (comments are stripped first; must print nothing)"
for f in mdstagea.c mdstagea_seq.h; do
	gcc -fpreprocessed -dD -E -P $BD/$f 2>/dev/null | grep -n -E "smccc|0x2000|0x200[fF]|regulator|clk_[a-z]|request_firmware|kernel_read|filp_open|pm_runtime|genpd|sa_wr\(.*SA_REMAP_LOCK|sa_wr\(.*SA_SRCCLKENA|sa_wr\(.*SA_POWERON" | sed "s|^|$f:|" || true
done
echo "=== (end of list)"
echo "=== files in the kernel source or build tree newer than the start of this build (must be none)"
find /src/linux $KO -newer $BD/.stamp -type f 2>/dev/null | head -20
echo "=== (end of list)"
if [ -f $KO/certs/signing_key.pem ] && [ -x $KO/scripts/sign-file ]; then
	cp $BD/mdstagea.ko $BD/mdstagea.signed.ko
	$KO/scripts/sign-file sha256 $KO/certs/signing_key.pem $KO/certs/signing_key.x509 $BD/mdstagea.signed.ko
	cp $BD/mdstagea.signed.ko /o/mdstagea.ko
	cp $BD/mdstagea.ko /o/mdstagea.unsigned.ko
	echo "=== out/mdstagea.ko is signed with the build tree module key; out/mdstagea.unsigned.ko is the same module without the signature"
else
	cp $BD/mdstagea.ko /o/mdstagea.ko
	echo "=== NOT signed (no key in the build tree)"
fi
echo "=== sha256 of the results"
( cd /o && sha256sum mdstagea*.ko )
} > $L 2>&1
'
