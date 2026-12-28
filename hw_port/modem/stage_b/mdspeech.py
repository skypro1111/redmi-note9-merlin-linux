#!/usr/bin/env python3
"""mdspeech.py - the modem's speech mailbox on /dev/ccci_aud (CCCI_PCM_TX 5 / RX 4), run 20.

Stock: the audio HAL (SpeechMessengerNormal / SpeechDriverNormal in audio.primary.*.so) keeps
/dev/ccci_aud open, acknowledges the modem's notifications and sends SPH_ON / SPH_OFF around
every call. Without SPH_ON the modem runs no speech codec to the AFE PCM 2 interface, so a call
connects but is silent. Reported by others (q25 / Marathon-Shell, MT6789 Advan X1): with nobody
answering ccci_aud, the modem may reject incoming calls as busy.

Wire format, CONFIRMED from this phone's HAL (vendor lib64/hw/audio.primary.mt6768.so,
SpeechMessengerNormal::speechMessageToCcciMessage, SpeechDriverNormal, getSyncType; run 21):
  mailbox  : u32 0xFFFFFFFF, u32 (msg_id << 16) | p16, u32 5, u32 p32               (16 bytes)
  payload  : u32 0, u32 len, u32 5, u32 (msg_id << 16) | len,
             then u16 0xA2A2, u16 data_type, u16 size, data   (len = size + 6, size < 3435)
  SPH_ON  0x2F20 = payload, data_type 25 (0x19), sph_info_t 128 bytes (SpeechOnByApplication)
  SPH_OFF 0x2F21 = mailbox, p16 = p32 = 0 (SpeechOffByApplication)
  AP messages of sync type "need ack" (2F02/03/08/0A/20/21/2B/30/31/3A-41/43/44/48/49/79/7B/80/
  B0/B1/B4/B6/B7) are answered by the modem with id | 0x8000.
  Modem control messages that need an AP ack (sync 0x91), each acked with mailbox(id & 0x7FFF, 0, 0):
    0xAFA0 modem alive (processModemAlive), 0xAF78 EPOF (processModemEPOF),
    0xAF90 network codec info (processNetworkCodecInfo). 0xAFB5 (eCall) is sync 0x91 too but
    processModemControlMessage does not handle it (only 0xAF70-0xAFA0, 0xAFE4): logged only.
  Not acked (sync 0x90, notifications): 0xAF70, 0xAF75, 0xAFE4. Modem data messages 0xAF50/51/
  57/58/59 (no ack) and 0xAF60/62/64/66/67/B8 (answered with data: PCM2way, recording, BGS,
  eCall; none of those features is used here, so they are logged and not answered).
  sph_info_t (configSpeechInfo): [0] application (0 normal, 2 loopback), [1] BT info (0 no BT),
  [2] sample-rate enum (8/16/32/48 kHz = 0/1/2/3; AudioALSASpeechPhoneCallController::open uses
  48 kHz for handset/speaker/headset, 8/16 kHz only for Bluetooth SCO), [3] opendsp 0, [4] param path, [5] param
  valid (0 = no parameters in shared memory: the HAL's own path when parameters are disabled),
  [6] u16 / [8] u16 parameter index/length, [10] u16 ext_dev_info (smart-PA echo reference
  type, 0 none), [12] loopback flag, [13] loopback delay, [14] u16 echo-ref delay ms,
  [16] mic delay ms, [17] driver param, [18] u16 enhancement mask, [84] number of smart PAs (1).
  The stock HAL also writes speech parameters to shared memory (/dev/ccci_raw_audio) before
  SPH_ON; this tool does not (byte 5 = 0), so the modem runs its default enhancement.

Modes (one at a time; nothing else may have /dev/ccci_aud open):
  listen [S]       read-only (O_RDONLY): print every message header for S s (default 60) or
                   until Ctrl-C. Never writes. First phone step.
  serve [S]        O_RDWR: like listen, and ack the modem's notifications the way the stock HAL
                   does (0xAFA0, 0xAF78, 0xAF90; see above).
                   Needs /run/modem-consent. WRITES TO THE MODEM: crash risk, orchestrator only.
  on <8|16|32> [S] SPH_ON (normal call application, 8/16/32 kHz), hold S s while serving, then
                   SPH_OFF. Needs /run/modem-consent and MDSPEECH_SPH=1. Only after the AFE PCM 2
                   path is clocked (see ccci/NOTES.md, call audio): the modem's speech DSP
                   without PCM clock is untested.
  off              SPH_OFF only. Same gates as on.
  calls            the daemon (mdspeech.service, run 21), settings from the environment:
                   MODE=listen (read-only, default) | serve (acks; while a call is up: route +
                   hostless PCM, no SPH_ON) | on (same plus SPH_ON/SPH_OFF), OUT=auto|speaker|earpiece,
                   RATE=48. Call up = +CLCC active/held/dialing/alerting from
                   /run/mdmux-voice.sock. Order up: amixer route (values saved), mdsphpcm on the
                   Hostless_Speech PCM (hw:<mt6768 card>,7) until it prints RUNNING, SPH_ON.
                   Down: SPH_OFF, stop mdsphpcm, restore the saved control values. No SPH_ON
                   when the PCM did not start.
Output: one line per message, no payload contents beyond 16 bytes of hex.
Environment: MDSPEECH_DEV (default /dev/ccci_aud), MD_RUN (default /run).
"""
import json, os, re, select, signal, socket, struct, subprocess, sys, time

DEV = os.environ.get("MDSPEECH_DEV", "/dev/ccci_aud")
RUN = os.environ.get("MD_RUN", "/run")
CH_TX = 5
MAILBOX = 0xFFFFFFFF
SYNC = 0xA2A2
SPH_ON, SPH_OFF, ACK = 0x2F20, 0x2F21, 0x8000
DT_SPH_INFO = 25
AUTO_ACK = (0xAFA0, 0xAF78, 0xAF90)    # sync 0x91 and handled in processModemControlMessage
EM_REQ, EM_EVERY_S = None, 10.0                # (0xAF70 needs no ack on this HAL)
RATE = {8: 0, 16: 1, 32: 2, 48: 3}


def mailbox(msg, p16=0, p32=0):
    return struct.pack("<IIII", MAILBOX, (msg << 16) | p16, CH_TX, p32)


def payload(msg, dtype, data):
    n = len(data) + 6
    return struct.pack("<IIII", 0, n, CH_TX, (msg << 16) | n) + struct.pack("<HHH", SYNC, dtype, len(data)) + data


def sph_info(rate_khz, app=0):
    """sph_info_t, 128 bytes: application, bt_info, sample_rate_enum, opendsp_flag,
    sph_param_path, sph_param_valid (0: modem defaults), ...; the rest zero."""
    b = bytearray(128)
    b[0] = app
    b[2] = RATE[rate_khz]
    b[84] = 1          # one smart PA (CS35L41), as configSpeechInfo sets it
    return bytes(b)


def parse(buf):
    """-> dict(kind, id, p16, p32 | dtype, size, n) or None if shorter than a header."""
    if len(buf) < 16:
        return None
    h0, h1, ch, h3 = struct.unpack("<IIII", buf[:16])
    if h0 == MAILBOX:
        return {"kind": "mailbox", "id": h1 >> 16, "p16": h1 & 0xFFFF, "p32": h3, "ch": ch, "n": len(buf)}
    d = {"kind": "payload", "id": h3 >> 16, "len": h1, "ch": ch, "n": len(buf), "sync": None,
         "dtype": None, "size": None}
    if len(buf) >= 22:
        d["sync"], d["dtype"], d["size"] = struct.unpack("<HHH", buf[16:22])
    return d


def show(m, raw):
    if m["kind"] == "mailbox":
        return "rx mailbox id 0x%04x p16 0x%04x p32 0x%08x ch %d" % (m["id"], m["p16"], m["p32"], m["ch"])
    return "rx payload id 0x%04x len %d sync %s type %s size %s (%d bytes) head %s" % (
        m["id"], m["len"], m["sync"] is not None and "0x%04x" % m["sync"], m["dtype"], m["size"], m["n"],
        raw[16:32].hex())


class Link:
    def __init__(self, fd, write, quiet=False):
        self.fd, self.write, self.em_last = fd, write, -1e9
        self.log = []
        self.quiet = quiet          # daemon: first 3 of each id, then a count every 60 s
        self.seen, self.last_sum = {}, time.time()

    def say(self, s):
        print("mdspeech: " + s, flush=True)
        self.log.append(s)

    def send(self, b, what):
        assert self.write, "read-only mode"
        os.write(self.fd, b)
        if not (self.quiet and what.startswith("ack ") and self.seen.get(int(what[4:], 16) | 0x8000, 0) > 3):
            self.say("tx " + what)

    def recv(self, timeout):
        r, _, _ = select.select([self.fd], [], [], max(0.0, timeout))
        if not r:
            return None
        raw = os.read(self.fd, 4096)
        m = parse(raw)
        if not m:
            self.say("rx short read %d bytes" % len(raw))
            return None
        n = self.seen[m["id"]] = self.seen.get(m["id"], 0) + 1
        if not self.quiet or n <= 3 or (m["id"] & 0x7FFF) in (SPH_ON, SPH_OFF):
            self.say(show(m, raw))
        if self.quiet and time.time() - self.last_sum > 60:
            self.last_sum = time.time()
            self.say("rx counts: " + ", ".join("0x%04x %d" % kv for kv in sorted(self.seen.items())))
        if self.write and m["id"] in AUTO_ACK:
            if m["id"] == EM_REQ:
                if time.time() - self.em_last < EM_EVERY_S:
                    return m
                self.em_last = time.time()
            self.send(mailbox(m["id"] & 0x7FFF), "ack 0x%04x" % (m["id"] & 0x7FFF))
        return m

    def hold(self, secs, until=None):
        end = time.time() + secs
        while time.time() < end:
            m = self.recv(min(0.5, end - time.time()))
            if m and until and m["id"] == until:
                return True
        return False


# ---------------------------------------------------------------- calls: the daemon (run 21)
VOICE_SOCK = os.environ.get("MD_VOICE_SOCK", os.path.join(RUN, "mdmux-voice.sock"))
SPEECH_STATES = (0, 1, 2, 3)        # +CLCC active, held, dialing, alerting (ringback is in-band)
HERE = os.path.dirname(os.path.abspath(__file__))
AMIXER = os.environ.get("MDSPEECH_AMIXER", "amixer")
PCM_HELPER = os.environ.get("MDSPEECH_PCM", os.path.join(HERE, "mdsphpcm"))
# Crossbar of the speech path: microphones (ADDA UL) -> PCM 2 -> modem, modem -> PCM 2 -> ADDA DL
# (earpiece, headphones) and I2S3 (loudspeaker amplifier). Mono downlink: CH1 to both channels.
UPLINK = [("PCM_2_PB_CH1 ADDA_UL_CH1 Switch", "on"), ("PCM_2_PB_CH2 ADDA_UL_CH2 Switch", "on")]
DL_ADDA = [("ADDA_DL_CH1 PCM_2_CAP_CH1 Switch", "on"), ("ADDA_DL_CH2 PCM_2_CAP_CH1 Switch", "on")]
DL_I2S3 = [("I2S3_CH1 PCM_2_CAP_CH1 Switch", "on"), ("I2S3_CH2 PCM_2_CAP_CH1 Switch", "on")]
# microphone, amplifier and mux values of the UCM devices (hw_port/audio/ucm2, HiFi.conf)
MIC = [("Headset Mic Switch", "off"), ("Mic Type Mux", "ACC"), ("ADC L Mux", "Left Preamplifier"),
       ("ADC R Mux", "Right Preamplifier"), ("PGA L Mux", "AIN0"), ("PGA R Mux", "AIN2"),
       ("PGA Volume", "2,2"), ("Internal Mic Switch", "on")]
DOWNLINK = {
    # auto: only the speech crossbar, to every output. Which output and microphone are powered
    # stays with PipeWire's UCM devices, i.e. with callaudiod / the speaker button of GNOME Calls
    # (callaudiod switches the sink port: Earpiece/Headphones in a call, Speaker on request).
    "auto": UPLINK + DL_ADDA + DL_I2S3,
    # forced (no PipeWire/callaudiod): also the amplifier and microphones; restored afterwards
    "speaker": UPLINK + DL_I2S3 + MIC + [("PCM Source", "ASP"), ("Analog PCM Volume", "10"),
                                         ("Digital PCM Volume", "817"), ("Speaker Switch", "on")],
    "earpiece": UPLINK + DL_ADDA + MIC + [("DAC In Mux", "Normal Path"), ("RCV Mux", "Voice Playback"),
                                          ("Handset Volume", "8"), ("Earpiece Switch", "on")],
}


def sound_card():
    try:
        for l in open("/proc/asound/cards"):
            m = re.match(r"\s*(\d+)\s+\[.*\]:\s*(\S+)", l)
            if m and "mt6768" in l:
                return m.group(1)
    except OSError:
        pass
    return os.environ.get("MDSPEECH_CARD", "0")


class Speech:
    """Follows the voice socket; while a call is up: route, hostless PCM, SPH_ON; after: undo."""
    def __init__(self, link, out, rate, sph):
        self.link, self.out, self.rate, self.sph = link, out, rate, sph
        self.card = os.environ.get("MDSPEECH_CARD") or sound_card()
        self.dev = os.environ.get("MDSPEECH_DEV_PCM", "7")
        self.saved = []
        self.pcm = None
        self.on = False

    def amixer(self, *a):
        return subprocess.run([AMIXER, "-c", self.card] + list(a), capture_output=True, text=True)

    def route(self):
        self.saved = []
        for name, val in DOWNLINK[self.out]:
            r = self.amixer("cget", "name=%s" % name)
            cur = re.findall(r"^\s*: values=(.*)$", r.stdout, re.M)
            if r.returncode or not cur:
                self.link.say("route: control '%s' not found" % name)
                continue
            self.saved.append((name, cur[0]))   # enums come back as item indexes, cset takes them
            w = self.amixer("-q", "cset", "name=%s" % name, val)
            if w.returncode:
                self.link.say("route: cset '%s' %s failed: %s" % (name, val, w.stderr.strip()[:80]))
        self.link.say("route: %s (%d controls)" % (self.out, len(self.saved)))

    def unroute(self):
        for name, val in reversed(self.saved):
            self.amixer("-q", "cset", "name=%s" % name, val)
        self.link.say("route: restored %d controls" % len(self.saved))
        self.saved = []

    def start(self):
        self.route()
        try:
            self.pcm = subprocess.Popen([PCM_HELPER, self.card, self.dev, str(self.rate * 1000)],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        except OSError as e:
            self.link.say("hostless PCM: %s" % e)
            self.pcm = None
        ok = False
        if self.pcm:
            r, _, _ = select.select([self.pcm.stdout], [], [], 3)
            line = self.pcm.stdout.readline().strip() if r else ""
            ok = line.startswith("RUNNING")
            self.link.say("hostless PCM hw:%s,%s %d kHz: %s" % (self.card, self.dev, self.rate, line or "no answer in 3 s"))
        if not ok:
            self.link.say("speech path not clocked: SPH_ON not sent")
        elif not self.sph:
            self.link.say("SPH_ON not sent (MODE=serve; MODE=on sends it)")
        else:
            self.link.send(payload(SPH_ON, DT_SPH_INFO, sph_info(self.rate)), "SPH_ON %d kHz" % self.rate)
            self.on = True
            self.link.say("SPH_ON %s" % ("acked" if self.link.hold(3.0, ACK | SPH_ON) else "NOT acked in 3 s"))

    def stop(self):
        if self.on:
            self.link.send(mailbox(SPH_OFF), "SPH_OFF")
            self.link.say("SPH_OFF %s" % ("acked" if self.link.hold(2.0, ACK | SPH_OFF) else "not acked in 2 s"))
            self.on = False
        if self.pcm:
            self.pcm.terminate()
            try:
                self.pcm.wait(5)
            except subprocess.TimeoutExpired:
                self.pcm.kill()
            self.pcm = None
        self.unroute()


def calls(link, out, rate, sph, stop):
    """The daemon loop: ack ccci_aud always; follow the voice socket."""
    sp = Speech(link, out, rate, sph)
    sock, buf, active, last_try = None, b"", False, 0
    try:
        while not stop["now"]:
            if sock is None and time.time() - last_try > 2:
                last_try = time.time()
                try:
                    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    sock.connect(VOICE_SOCK)
                    sock.sendall(b'{"id": 1, "op": "list"}\n')
                    link.say("voice socket connected")
                except OSError:
                    sock = None
            fds = [link.fd] + ([sock] if sock else [])
            r, _, _ = select.select(fds, [], [], 0.5)
            if link.fd in r:
                link.recv(0)
            if sock and sock in r:
                d = sock.recv(65536)
                if not d:
                    link.say("voice socket closed")
                    sock.close()
                    sock, buf = None, b""
                    want = False
                else:
                    buf += d
                    want = active
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        try:
                            m = json.loads(line)
                        except ValueError:
                            continue
                        if "calls" in m:
                            want = any(c.get("stat") in SPEECH_STATES for c in m["calls"])
                if want and not active:
                    link.say("call up: speech on")
                    sp.start()
                    active = True
                elif not want and active:
                    link.say("no call: speech off")
                    sp.stop()
                    active = False
    finally:
        if active:
            sp.stop()


def need(path, why):
    if not os.path.exists(os.path.join(RUN, path)):
        print("mdspeech: refused: %s/%s missing (%s)" % (RUN, path, why))
        sys.exit(2)


def main(argv):
    if len(argv) < 2 or argv[1] not in ("listen", "serve", "on", "off", "calls"):
        print(__doc__)
        return 2
    mode = argv[1]
    if mode == "calls":
        return daemon()
    write = mode != "listen"
    if write:
        need("modem-consent", "writes to the modem")
    if mode in ("on", "off") and os.environ.get("MDSPEECH_SPH") != "1":
        print("mdspeech: refused: SPH_ON/OFF needs MDSPEECH_SPH=1 (experimental, see the doc)")
        return 2
    try:
        fd = os.open(DEV, os.O_RDWR if write else os.O_RDONLY)
    except OSError as e:
        print("mdspeech: %s: %s" % (DEV, e))
        return 1
    link = Link(fd, write)
    st = {"on": False}
    link.say("%s on %s (%s)" % (mode, DEV, "read-write" if write else "read-only, never writes"))
    try:
        if mode in ("listen", "serve"):
            link.hold(float(argv[2]) if len(argv) > 2 else 60.0)
        elif mode == "on":
            rate = int(argv[2]) if len(argv) > 2 else 16
            if rate not in RATE:
                print("mdspeech: rate must be 8, 16, 32 or 48")
                return 2
            link.hold(1.0)                   # ack what is queued first (stock HAL order)
            st["on"] = True
            link.send(payload(SPH_ON, DT_SPH_INFO, sph_info(rate)), "SPH_ON %d kHz" % rate)
            if not link.hold(3.0, ACK | SPH_ON):
                link.say("SPH_ON: no ack in 3 s")
            else:
                link.say("SPH_ON acked; holding")
                link.hold(float(argv[3]) if len(argv) > 3 else 30.0)
            st["on"] = False
            link.send(mailbox(SPH_OFF), "SPH_OFF")
            link.say("SPH_OFF %s" % ("acked" if link.hold(2.0, ACK | SPH_OFF) else "not acked in 2 s"))
        elif mode == "off":
            link.send(mailbox(SPH_OFF), "SPH_OFF")
            link.say("SPH_OFF %s" % ("acked" if link.hold(2.0, ACK | SPH_OFF) else "not acked in 2 s"))
    except KeyboardInterrupt:
        if st["on"]:
            link.send(mailbox(SPH_OFF), "SPH_OFF (interrupted)")
            link.hold(2.0, ACK | SPH_OFF)
    finally:
        os.close(fd)
    return 0


def daemon():
    """mdspeech.py calls: MODE (listen | serve | on, default listen), OUT (auto | speaker | earpiece,
    default auto), RATE (8 | 16 | 32 | 48 kHz, default 48 as the stock HAL)."""
    mode = os.environ.get("MODE", "listen")
    out = os.environ.get("OUT", "auto")
    rate = int(os.environ.get("RATE", "48"))
    if mode not in ("listen", "serve", "on") or out not in DOWNLINK or rate not in RATE:
        print("mdspeech: bad MODE/OUT/RATE")
        return 2
    if mode != "listen":
        need("modem-consent", "writes to the modem")
    try:
        fd = os.open(DEV, os.O_RDWR if mode != "listen" else os.O_RDONLY)
    except OSError as e:
        print("mdspeech: %s: %s" % (DEV, e))
        return 1
    stop = {"now": False}
    for sg in (signal.SIGTERM, signal.SIGINT):
        signal.signal(sg, lambda *a: stop.update(now=True))
    link = Link(fd, mode != "listen", quiet=True)
    link.say("calls daemon: MODE=%s OUT=%s RATE=%d kHz, %s, voice socket %s" % (
        mode, out, rate, DEV, VOICE_SOCK))
    try:
        if mode == "listen":
            while not stop["now"]:
                link.recv(0.5)
        else:
            calls(link, out, rate, mode == "on", stop)
    finally:
        os.close(fd)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
