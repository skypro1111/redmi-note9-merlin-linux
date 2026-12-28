#!/usr/bin/env python3
"""Offline test of mdspeech.py: framing (mailbox, payload, 128-byte sph_info), header parsing,
listen never writes, serve acks the stock notification set with the EM-request rate limit,
on/off gates (consent, MDSPEECH_SPH=1)."""
import os, re, socket, struct, subprocess, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import mdspeech as ms  # noqa: E402

bad = 0


def check(name, cond):
    global bad
    print(("ok   " if cond else "FAIL ") + name)
    bad += 0 if cond else 1


mb = ms.mailbox(ms.SPH_OFF)
check("mailbox SPH_OFF = ffffffff, 0x2f210000, 5, 0", mb == struct.pack("<IIII", 0xFFFFFFFF, 0x2F210000, 5, 0))
pl = ms.payload(ms.SPH_ON, 25, ms.sph_info(16))
check("sph_info: byte 84 = 1 smart PA, all else zero but [2]", ms.sph_info(16)[84] == 1 and sum(ms.sph_info(16)) == 2)
check("SPH_ON payload: 16 + 6 + 128 bytes, len 134, reserved 0x2f200086, a2a2/25/128, rate enum 1",
      len(pl) == 150 and struct.unpack("<IIII", pl[:16]) == (0, 134, 5, 0x2F200086) and
      struct.unpack("<HHH", pl[16:22]) == (0xA2A2, 25, 128) and pl[22 + 2] == 1)
check("parse mailbox", ms.parse(struct.pack("<IIII", 0xFFFFFFFF, 0xAFA00000, 4, 0))["id"] == 0xAFA0)
check("parse payload", ms.parse(pl)["id"] == 0x2F20 and ms.parse(pl)["dtype"] == 25)

a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
ro = ms.Link(a.fileno(), False)
b.send(struct.pack("<IIII", 0xFFFFFFFF, 0xAFA00000, 4, 0))
ro.hold(0.5)
b.setblocking(False)
try:
    got = b.recv(100)
except BlockingIOError:
    got = None
check("listen (read-only link): notification shown, nothing written", got is None and any("0xafa0" in l for l in ro.log))

rw = ms.Link(a.fileno(), True)
for i in (0xAFA0, 0xAF70, 0xAF75, 0xAF90, 0xAFB5, 0xAF78, 0x1234):
    b.send(struct.pack("<IIII", 0xFFFFFFFF, i << 16, 4, 0))
rw.hold(0.8)
acks = []
while True:
    try:
        acks.append(struct.unpack("<IIII", b.recv(100))[1] >> 16)
    except BlockingIOError:
        break
check("serve: acks 0x2fa0, 0x2f90, 0x2f78 (as the HAL); 0xaf70/0xaf75/0xafb5/unknown not acked",
      acks == [0x2FA0, 0x2F90, 0x2F78])

with tempfile.TemporaryDirectory() as d:
    env = dict(os.environ, MD_RUN=d, MDSPEECH_DEV=os.path.join(d, "nodev"))
    r = subprocess.run([sys.executable, os.path.join(HERE, "..", "mdspeech.py"), "serve", "1"],
                       capture_output=True, text=True, env=env)
    check("serve refused without /run/modem-consent", r.returncode == 2 and "modem-consent" in r.stdout)
    open(os.path.join(d, "modem-consent"), "w").close()
    r = subprocess.run([sys.executable, os.path.join(HERE, "..", "mdspeech.py"), "on", "16"],
                       capture_output=True, text=True, env=env)
    check("on refused without MDSPEECH_SPH=1", r.returncode == 2 and "MDSPEECH_SPH" in r.stdout)

# ---- calls daemon: voice socket events -> route, hostless PCM, SPH_ON; end -> SPH_OFF, undo
import json as _j, importlib
with tempfile.TemporaryDirectory() as d:
    log = os.path.join(d, "log")
    am = os.path.join(d, "amixer")
    open(am, "w").write('#!/bin/sh\necho "amixer $*" >> %s\ncase "$*" in *cget*) echo "  : values=0";; esac\n' % log)
    os.chmod(am, 0o755)
    pc = os.path.join(d, "mdsphpcm")
    open(pc, "w").write('#!/bin/sh\necho "pcm $*" >> %s\necho "RUNNING card $1 device $2 rate $3"\n'
                        'trap "echo pcm-stop >> %s; exit 0" TERM\nwhile :; do sleep 0.1; done\n' % (log, log))
    os.chmod(pc, 0o755)
    vs = os.path.join(d, "v.sock")
    os.environ.update(MDSPEECH_AMIXER=am, MDSPEECH_PCM=pc, MD_VOICE_SOCK=vs, MDSPEECH_CARD="0")
    importlib.reload(ms)
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(vs)
    srv.listen(1)
    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
    sent = []

    def modem():                       # acks SPH_ON / SPH_OFF like the modem
        while True:
            try:
                m = ms.parse(b.recv(4096))
            except OSError:
                return
            sent.append(m["id"])
            if m["id"] in (ms.SPH_ON, ms.SPH_OFF):
                b.send(struct.pack("<IIII", 0xFFFFFFFF, (m["id"] | 0x8000) << 16, 4, 0))
    threading.Thread(target=modem, daemon=True).start()
    link = ms.Link(a.fileno(), True, quiet=True)
    stop = {"now": False}
    th = threading.Thread(target=ms.calls, args=(link, "speaker", 16, True, stop), daemon=True)
    th.start()
    c, _ = srv.accept()
    c.recv(100)                        # the daemon's "list"

    def ev(calls):
        c.sendall((_j.dumps({"ev": "calls", "calls": calls, "ended": []}) + "\n").encode())
        time.sleep(1.5)
    ev([{"idx": 1, "dir": 1, "stat": 4, "number": "+380671112233"}])
    ringing_quiet = ms.SPH_ON not in sent and not os.path.exists(log)
    ev([{"idx": 1, "dir": 1, "stat": 0, "number": "+380671112233"}])
    L = open(log).read()
    up = ("I2S3_CH1 PCM_2_CAP_CH1 Switch" in L and "PCM_2_PB_CH1 ADDA_UL_CH1 Switch" in L and
          "pcm 0 7 16000" in L and ms.SPH_ON in sent)
    order = L.index("I2S3_CH1 PCM_2_CAP_CH1") < L.index("pcm 0 7 16000")
    ev([])
    L = open(log).read()
    down = ms.SPH_OFF in sent and "pcm-stop" in L and L.count("values=") == 0
    restored = L.rfind("cset name=PCM_2_PB_CH1 ADDA_UL_CH1 Switch 0") > L.index("pcm-stop") if "pcm-stop" in L else False
    stop["now"] = True
    th.join(3)
    check("daemon: ringing (stat 4) starts nothing", ringing_quiet)
    check("daemon: active -> uplink + speaker crossbar, hostless PCM hw:0,7 16 kHz, then SPH_ON", up and order)
    check("daemon: no call -> SPH_OFF, PCM helper stopped, saved values restored", down and restored)
    check("daemon: numbers not logged", not any("1112233" in x for x in link.log))
    # OUT=auto: crossbar only, to every output; no amplifier/mic control touched
    open(log, "w").close()
    sent.clear()
    stop["now"] = False
    th = threading.Thread(target=ms.calls, args=(link, "auto", 16, True, stop), daemon=True)
    th.start()
    c, _ = srv.accept()
    c.recv(100)
    ev([{"idx": 2, "dir": 2, "stat": 2, "number": "+380671112233"}])
    L = open(log).read()
    names = set(re.findall(r"cset name=(.*?) Switch on", L))
    auto_ok = (names == {"PCM_2_PB_CH1 ADDA_UL_CH1", "PCM_2_PB_CH2 ADDA_UL_CH2", "ADDA_DL_CH1 PCM_2_CAP_CH1",
                         "ADDA_DL_CH2 PCM_2_CAP_CH1", "I2S3_CH1 PCM_2_CAP_CH1", "I2S3_CH2 PCM_2_CAP_CH1"}
               and "Speaker Switch" not in L and "Mux" not in L and ms.SPH_ON in sent)
    ev([])
    stop["now"] = True
    th.join(3)
    check("daemon OUT=auto (dialing): only the 6 speech crossbar switches, then SPH_ON", auto_ok)

print("RESULT mdspeech_test=%s bad=%d" % ("PASS" if bad == 0 else "FAIL", bad))
sys.exit(1 if bad else 0)
