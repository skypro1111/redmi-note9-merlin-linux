#!/bin/bash
# Runs the offline tests in a container without network. The image `gps-fm-test` is
# debian:trixie-slim + python3 python3-numpy python3-pytest e2fsprogs erofs-utils binutils file
# (tests/Dockerfile; built once with: docker build -t gps-fm-test tests/). The block-device
# branch of vendor_extract.py has its own run: tests/run_blockdev.sh.
HERE="$(cd "$(dirname "$0")/.." && pwd)"
docker run --rm --network none --platform linux/arm64 -v "$HERE":/w:ro gps-fm-test sh -c '
set -e
for t in /w/tests/test_*.sh; do echo "=== $t"; sh $t; done'
