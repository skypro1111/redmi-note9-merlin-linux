#!/bin/bash
# Builds the mt6768-mainline kernel (branch "cleanup") inside Docker, natively on arm64.
# Sources live in the Docker volume mt6768_radio_src (APFS is case-insensitive, so not on the Mac FS):
#   /src/linux      mainline fork, shallow clone
#   /src/ds414      pristine copy of the phone's 4.14 connectivity + btif drivers
#   /src/out/linux  build output (Module.symvers for the out-of-tree radio modules)
set -e
docker run --rm --platform linux/arm64 --name radio_kbuild -v mt6768_radio_src:/src mt6768-radio-build bash -c '
set -e
cd /src/linux
[ "$(uname -m)" = aarch64 ] || { echo "not arm64"; exit 1; }
make O=/src/out/linux ARCH=arm64 mt6768_defconfig >/dev/null
make O=/src/out/linux ARCH=arm64 -j"$(nproc)" Image modules dtbs 2>&1 | grep -vE "^\s+(CC|LD|AR|AS|HOSTCC|HOSTLD|GEN|UPD|CHK|DTC|INSTALL|SYSHDR|SYSTBL|WRAP|CALL|HDRINST|MKELF|VDSO|OBJCOPY|NM|SORTTAB|KSYMS|MODPOST|COPY|LDS|CERT|POLICY|HYPCC|HYPLD|HYPCOPY|GZIP|LZ4|RELOCS|BTF|STRIP|SIGN|PERLASM|UNROLL|MKCAP|HOSTRUSTC|EXCHG|BINDGEN|TABLE|YACC|LEX|Kernel|SCHEMA|CHKDT|OVL|MKREG|REMOVE|MKDIR|CPP)\b" | tail -40
ls -la /src/out/linux/arch/arm64/boot/Image /src/out/linux/Module.symvers
ls /src/out/linux/arch/arm64/boot/dts/mediatek/ | grep 6768
grep -c . /src/out/linux/Module.symvers
'
