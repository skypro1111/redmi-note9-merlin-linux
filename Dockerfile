# Reproducible arm64 Linux kernel, TF-A, U-Boot & driver build container
# Build with:
#   docker build --platform linux/arm64 -t mt6768-radio-build .
FROM debian:trixie-slim

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential bc bison flex libssl-dev libelf-dev libncurses-dev \
    device-tree-compiler kmod cpio gzip zstd xz-utils lz4 \
    python3 python3-dev python3-setuptools python3-pip python3-venv \
    swig libgnutls28-dev uuid-dev xxd git curl ca-certificates \
    rsync mkbootimg e2fsprogs parted mmdebstrap \
    gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
