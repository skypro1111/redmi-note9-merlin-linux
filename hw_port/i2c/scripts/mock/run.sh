#!/bin/bash
# run.sh MODE args... : inside the container
rm -f /m/seq /m/ringbody /m/kmsg /m/armed /m/dbg/i2c/i2c-*/xfer_ring; : > /m/kmsg
export PATH=/m/bin:$PATH PARM=/m/parm SYSI2C=/m/sys DBG=/m/dbg KMSG=/m/kmsg
SH=${SH:-dash}; command -v dash >/dev/null || SH="bash --posix"
$SH /w/scripts/phone/i2c_vnd_test.sh "$@"; echo "exit=$? shell=$SH"
