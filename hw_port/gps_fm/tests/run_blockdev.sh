#!/bin/bash
# The one test that needs loop devices: a privileged container without network. The loop devices
# live in Docker's Linux VM, read-only, and are detached at the end.
HERE="$(cd "$(dirname "$0")/.." && pwd)"
docker run --rm --privileged --network none --platform linux/arm64 -v "$HERE":/w:ro gps-fm-test sh /w/tests/blockdev_check.sh
