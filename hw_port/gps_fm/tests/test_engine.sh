#!/bin/sh
# Offline test of the engine tree (run by tests/run.sh inside the test container, no network):
# upstream's own tests against the untouched and the patched copy, then the tools and the
# wrapper end to end against tests/fake_gps_chip.py.
set -e
T=/tmp/eng; rm -rf $T; mkdir -p $T; cp -r /w/engine $T/engine; cp -r /w/tests $T/tests
fail() { echo "TEST FAIL: $*"; exit 1; }
cd $T/engine/upstream && python3 -m pytest -q -p no:cacheprovider tests 2>&1 | tail -2
# the same tests against the patched copy
mkdir -p $T/p && cp -r $T/engine/upstream/tests $T/p/tests && cp -r $T/engine/opengps $T/p/opengps
cd $T/p && python3 -m pytest -q -p no:cacheprovider tests 2>&1 | tail -1 | grep -q passed || fail "upstream tests against the patched copy"
echo "ok: upstream tests pass against the patched copy"
# merlin.patch really is the difference between the two copies
cd $T/engine
for f in stpgps fwload gpscfg fwextract ogps pvt ephem navmsg logreplay; do diff -u upstream/opengps/$f.py opengps/$f.py; done | grep -v '^\(---\|+++\) ' > $T/now.diff || true
grep -v '^\(--- \|+++ \|diff \)' merlin.patch > $T/shipped.diff
cmp -s $T/now.diff $T/shipped.diff || fail "merlin.patch is not the difference between upstream/opengps and opengps"
echo "ok: merlin.patch is exactly the difference between the untouched and the running copy"

FAKE="python3 $T/tests/fake_gps_chip.py"
G=$T/engine/gps-engine-test
export GPS_RUN=$T/run GPS_DEV=$T/gps0
# 1. handshake against the three kinds of chip
$FAKE $GPS_DEV --mode ok --secs 6 > $T/f1.log & sleep 0.5
sh $G handshake > $T/h_ok.log 2>&1 || { cat $T/h_ok.log; fail "handshake ok-mode"; }
grep -q "PASS: the GPS boot ROM answered FE08 with FE31" $T/h_ok.log || fail "handshake pass line"
wait
# without a firmware file the handshake announces this phone's image (header read from libmnl.so)
grep -q "FE08 code 31941 words, start 0x8000, exec 0x8004, key 123, announced 49 messages, u16\[29\] 3, u16\[30\] 1, u16\[49\] 0x0a5e" $T/f1.log || { cat $T/f1.log; fail "handshake did not send the MT6768 header"; }
$FAKE $GPS_DEV --mode silent --secs 5 > /dev/null & sleep 0.5
sh $G handshake > $T/h_silent.log 2>&1 && fail "handshake passed against a silent chip"
grep -q "FAIL: no byte came back" $T/h_silent.log || { cat $T/h_silent.log; fail "silent diagnosis"; }
wait
$FAKE $GPS_DEV --mode garbage --secs 5 > /dev/null & sleep 0.5
sh $G handshake > $T/h_garb.log 2>&1 && fail "handshake passed against garbage"
grep -q "no AA F0 ... AA 0F frame" $T/h_garb.log || { cat $T/h_garb.log; fail "garbage diagnosis"; }
wait
echo "ok: handshake (answering, silent and wrongly framed chip)"
# 2. firmware search: a library with the known head but an unknown image; one without it
python3 - <<PY
import os
head = bytes.fromhex("fb417bf3fb41c982fb414681fb412681")
# every byte value occurs, 0xAA and 0xDE often: escaping doubles them, frames exceed 2048 bytes
img = head + bytes([0xAA, 0xDE] * 20000) + os.urandom(61440 - 16 - 40000)
open("$T/libmnl_fake.so", "wb").write(b"\x7fELF" + bytes(4096) + img + bytes(100) + head + os.urandom(3000))
open("$T/libmnl_none.so", "wb").write(b"\x7fELF" + os.urandom(50000))
open("$T/fw.bin", "wb").write(img)
PY
sh $G fw $T/libmnl_fake.so > $T/fw1.log 2>&1 || { cat $T/fw1.log; fail "fw report"; }
grep -q "16-byte head .*: 2 occurrence" $T/fw1.log && grep -q "distance to the next head: 61540" $T/fw1.log || { cat $T/fw1.log; fail "fwfind candidates"; }
[ ! -e $T/run/gps_core.bin ] || fail "an unknown image was written"
sh $G fw $T/libmnl_none.so > $T/fw2.log 2>&1 && fail "fw passed without a head"
echo "ok: firmware search reports candidates and writes nothing"
# the cutting rule of the stock loader (fwimage.py) and the unchanged upstream configuration
python3 - <<PY || fail "fragment rule"
import sys, importlib.util
sys.path.insert(0, "$T/engine/opengps")
import fwimage, gpscfg
z = bytes(1400)
def st(n, size=1400):                               # a piece with n bytes that need escaping
    return bytes([0xAA, 0xDE] * (n // 2) + [0xAA] * (n % 2)) + bytes(size - n)
L = lambda code: [len(p) for p in fwimage.pieces(code)]
assert L(z * 3) == [1400, 1400, 1400]
assert L(z + st(13) + z) == [1400, 1400, 1400]
assert L(z + st(14) + z) == [1400, 700, 700, 1400]
assert L(z + st(14, 882)) == [1400, 882]            # last piece: 14 + 882 <= 1413, not split
assert L(z + st(14, 1400)) == [1400, 700, 700]      # last piece: 14 + 1400 > 1413
assert L(z + st(40, 1374)) == [1400, 700, 674]
assert L(z + bytes(1)) == [1400, 1]
assert b"".join(fwimage.pieces(z + st(14) + st(40, 1374))) == z + st(14) + st(40, 1374)
spec = importlib.util.spec_from_file_location("up", "$T/engine/upstream/opengps/gpscfg.py")
up = importlib.util.module_from_spec(spec); spec.loader.exec_module(up)
t = fwimage.Image(bytes(range(256)) * 240)          # 61440 bytes without a header, like the MT6755 file
assert not t.has_header and len(t.pieces) == 44 and t.profile is None
assert gpscfg.build() == up.build() == gpscfg.build(image=t, profile="mt6755")
assert gpscfg.build(True) == up.build(True) == gpscfg.build(True, image=t)
print("ok: pieces are cut by the stock loader's rule; the MT6755 configuration is byte for byte upstream's")
PY
# 3. boot: configuration, the chunks, start, listen
$FAKE $GPS_DEV --mode ok --secs 12 > $T/f3.log & sleep 0.5
sh $G boot $T/fw.bin 4 > $T/boot.log 2>&1 || { cat $T/boot.log; fail "boot"; }
grep -q "PASS: the core keeps talking" $T/boot.log || fail "boot pass line"
wait
WANT=$(python3 -c "
import sys, hashlib; sys.path.insert(0, '$T/engine/opengps'); import fwimage
i = fwimage.Image(open('$T/fw.bin', 'rb').read())
print('announced %d messages' % len(i.pieces)); print('%d firmware chunks in order, %d bytes, sha256 %s' % (len(i.pieces), len(i.code), i.sha256))")
grep -q "$(echo "$WANT" | sed -n 1p)" $T/f3.log && grep -q "$(echo "$WANT" | sed -n 2p)" $T/f3.log || { cat $T/f3.log; echo "$WANT"; fail "the chip did not get the image whole, in the announced number of messages"; }
# the size of each write() of a frame that is longer than one STP packet may be
python3 - <<PY || fail "write sizes"
import os, sys, tty
sys.path.insert(0, "$T/engine/opengps")
import fwload, stpgps
m, s = os.openpty(); tty.setraw(s)
c = fwload.Chip(os.ttyname(s))
sizes, real = [], os.write
def rec(fd, data):
    sizes.append(len(data)); return real(fd, data)
fwload.os.write = rec
for n, want in ((700, 1), (1100, 2)):               # 1400 and 2200 payload bytes, every one escaped
    payload = bytes([0xAA, 0xDE] * n)
    del sizes[:]
    fwload.os.write = rec
    c.send(0xFE0C, b"\x01\x00" + payload)
    fwload.os.write = real
    got = b""
    while len(got) < sum(sizes):
        got += os.read(m, 65536)
    assert got == stpgps.encode(0xFE0C, b"\x01\x00" + payload), "bytes changed on the way"
    assert max(sizes) <= 4095 and len(sizes) == want, sizes
    print("ok: a %d-byte frame goes out as write(s) of %s bytes, unchanged" % (len(got), sizes))
# an I/O error while reading (whole-chip reset) ends in a diagnosis, not a traceback
import handshake, io, contextlib
def eio(fd, n):
    raise OSError(5, "Input/output error")
fwload.os.read = eio
sys.argv = ["handshake.py", "--dev", os.ttyname(s), "--tries", "1"]
buf = io.StringIO()
with contextlib.redirect_stdout(buf):
    rc = handshake.main()
fwload.os.read = os.read
assert rc == 1 and "FAIL: I/O error" in buf.getvalue() and "transport:" in buf.getvalue(), buf.getvalue()
print("ok: read error during the handshake is reported with the counters")
PY
echo "ok: boot ($(echo "$WANT" | sed -n 2p | cut -d, -f1,2): image arrived whole)"
# the real library of this phone, when the extracted vendor files are there
LIB=/w/vendor_files/vendor/lib/libmnl.so
if [ -s $LIB ]; then
	sh $G fw $LIB > $T/fw3.log 2>&1 || { cat $T/fw3.log; fail "fw on the phone's libmnl.so"; }
	grep -q "MT6768_E1 DSP .* 63890 bytes at offset 1995974" $T/fw3.log && grep -q "49 FE0C messages (6 of 700 bytes), sha256 065aca38ea66c88b179525844a5ff121e36234284caaa50f62dcb1ce81ff3523" $T/fw3.log || { cat $T/fw3.log; fail "MT6768 image"; }
	$FAKE $GPS_DEV --mode ok --secs 12 > $T/f5.log & sleep 0.5
	sh $G boot $T/run/gps_core.bin 4 > $T/boot68.log 2>&1 || { cat $T/boot68.log; fail "boot with the MT6768 image"; }
	wait
	grep -q "config  : profile mt6768, LNA pin 94 (device tree value" $T/boot68.log || { cat $T/boot68.log; fail "profile line"; }
	grep -q "FE08 code 31941 words, start 0x8000, exec 0x8004, key 123, announced 49 messages, u16\[29\] 3, u16\[30\] 1, u16\[49\] 0x0a5e" $T/f5.log \
		&& grep -q "49 firmware chunks in order, 63882 bytes, sha256 065aca38ea66c88b179525844a5ff121e36234284caaa50f62dcb1ce81ff3523" $T/f5.log || { cat $T/f5.log; fail "MT6768 image at the chip"; }
	rm -f $T/run/gps_core.bin
	echo "ok: the phone's libmnl.so: MT6768_E1 image cut, announced and delivered in 49 messages, sha256 as recorded"
else
	echo "skipped: $LIB is not there (the MT6768 image test needs the extracted vendor files)"
fi
# a core that starts and then says nothing must fail the "keeps talking" line
$FAKE $GPS_DEV --mode quiet --secs 10 > /dev/null & sleep 0.5
sh $G boot $T/fw.bin 4 > $T/boot_quiet.log 2>&1 && fail "boot passed against a core that went quiet"
grep -q "PASS: core start: FE42 received" $T/boot_quiet.log && grep -q "FAIL: only 0 epoch/status messages" $T/boot_quiet.log || { cat $T/boot_quiet.log; fail "quiet diagnosis"; }
wait
# a chip that never answers the configuration: no traceback, the counters instead
$FAKE $GPS_DEV --mode silent --secs 6 > /dev/null & sleep 0.5
sh $G boot $T/fw.bin 2 > $T/boot_silent.log 2>&1 && fail "boot passed against a silent chip"
grep -q "^FAILED: no " $T/boot_silent.log && grep -q "^transport: " $T/boot_silent.log && ! grep -q Traceback $T/boot_silent.log || { cat $T/boot_silent.log; fail "silent boot diagnosis"; }
wait
echo "ok: boot fails with a diagnosis against a quiet core and a silent chip"
# 4. the engine itself, cold, 6 s; its output must not reach the console
$FAKE $GPS_DEV --mode ok --secs 14 > $T/f4.log & sleep 0.5
sh $G sky $T/fw.bin 6 > $T/sky.log 2>&1 || { cat $T/sky.log; tail -5 $T/run/console.txt; fail "sky"; }
wait
grep -q "PASS: no-sky criterion" $T/sky.log || fail "sky pass line"
grep -q "satellites reported: 3, of them locked at least once: 0, best C/N0: 41 dB-Hz" $T/sky.log || { cat $T/sky.log; fail "satellite summary"; }
grep -qE "FIX|coarse position|[0-9]+\.[0-9]{4,}" $T/sky.log && { cat $T/sky.log; fail "the wrapper printed a position-like number"; }
[ "$(stat -c %a $T/run/console.txt)" = 600 ] || fail "console file mode"
echo "ok: engine run against the fake chip"; echo "--- sky output:"; cat $T/sky.log
# with fix lines in the engine's output (planted: the stand-in cannot give a real fix):
# counted, not shown; shown only on request
printf 'COLD FIX 12:00:00 5 sats 12.345678 98.765432 h=100 rms 3.0 m -> switching to aided tracking\nFIX 12:00:01 6 sats  12.345678 98.765432 h=100  sigma 2.0 m  speed 0.0 m/s\nfixes: 1, median 12.345678 98.765432 h=100\n' >> $T/run/console.txt
sh $G summary > $T/sum1.log 2>&1 || { cat $T/sum1.log; fail "summary"; }
grep -q "position fix: YES (2 fix lines" $T/sum1.log || { cat $T/sum1.log; fail "fix not counted"; }
grep -q "12.345678" $T/sum1.log && fail "summary printed coordinates without being asked"
GPS_SHOW_POSITION=1 sh $G summary > $T/sum2.log 2>&1
grep -q "^FIX 12:00:01 6 sats  12.345678 98.765432" $T/sum2.log && grep -q "^fixes: 1, median 12.345678" $T/sum2.log || { cat $T/sum2.log; fail "position not shown on request"; }
echo "ok: fix counted; coordinates shown only with GPS_SHOW_POSITION=1"
echo "ALL engine TESTS PASSED"
