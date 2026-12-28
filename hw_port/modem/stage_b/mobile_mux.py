#!/usr/bin/env python3
"""mobile_mux.py up|probe  - LTE data the way Android does it: 3GPP 27.010 CMUX on
ttyC0 plus a minimal NetAgent (run 17).

Why: on this firmware the modem's NetAgent talks to the AP's NetAgent on two
dedicated mux channels, never on plain ttyC0. Stock (merlin V12.5.4 vendor):
  vendor/etc/init/gsm0710muxd.rc: gsm0710muxd -s /dev/ttyC0 -f 512 -n 8 -m basic
  gsm0710muxd sends AT+CMUX=0,0,5,<-f> (basic mode; literal "AT+CMUX=%d,%d,%d,%d"
  with 0,0 and globals 5 / frame size) and maps names to DLCIs with the table
  {dlci, 512, name} at file offset 0xf794:
    SIM1: pttycmd4 1, pttynoti 2, pttycmd1 3, pttycmd2 4, pttycmd3 5, atci1 26, ...
    SIM2: ptty2cmd4 6, ptty2noti 7, ptty2cmd1 8, ptty2cmd2 9, ptty2cmd3 10, atci2 27, ...
    NetAgent: pttynwcmd 45, pttynwurc 44
  libmtk-ril.so netagent_io_init() opens /dev/radio/pttynwcmd and pttynwurc;
  NetAgentService handles URCs "+EIF: <id>, ifup|ifchg|ipadd|ipchg|ipdel, ..."
  and answers 'AT+EIF=%d, "ifst", %s, %d', 'AT+EIF=%d, "ipadd", %d, "..."'.
So the SIM is chosen by the DLCI (no ESUO) and +EIF only appears on DLCI 44.

Run 18 (run 17: AT+EPDN=0,"ifst",20 held until deactivation, no +EIF at all):
  NetAgentService::init() -> netagent_io_init() (opens nwcmd/nwurc) ->
  syncCapabilityToModem()      : AT+EIFCONFIG=3  (sync_capability_alloc sets cmd
                                 0xc9; netagent_io_send case 0xc9 (0x3dbb40) ->
                                 0x3dc824: constant 3 into "AT+EIFCONFIG=%d")
  syncNAPTRCapabilityToModem() : AT+ENAPTRCONFIG=1
  syncSpiQueryToModem()        : AT+EIPSPI?
  all on pttynwcmd, at RIL start (before radio on). Run 17 sent EIFCONFIG=1 on
  DLCI 9 after the PDN was up. Now NA_INIT is sent on DLCI 45 right after the
  channels open. Stock per-call path (requestSetupDataCall): activatePdn
  (AT+EAPNACT=1,...) -> updatePdnInformation(aid, 3, 0x10) = AT+EPDN=aid,"ifst",20
  with nothing in between, so the data AT sequence itself already matched.
  The held EPDN now goes on its own DLCI (SIM cmd3) so a late final can't be
  taken as the answer of another command (run 17: the ERROR seen after
  EAPNACT=0,0 was the held EPDN's; EAPNACT=0,0 itself answered OK).

"up" (needs /run/modem-rf-consent; transmits):
  enter CMUX (or reuse a CMUX session left open by an earlier run), open DLCI 0,
  the SIM's cmd/noti/at/cmd3 DLCIs and 45/44 (+ MSC), NA_INIT on 45,
  CFUN=4 -> wait CPIN READY (SIM is off at CFUN 0) -> CFUN=1, APN table, wait
  registration, EDALLOW, EAPNACT=1,"<apn>","default",0, EPDN addr, then
  AT+EPDN=<cid>,"ifst",20 (cmd3 DLCI, not awaited) while serving
  "+EIF: <id>, ifup ..." -> configure ccmni<id % 100> (/32, MTU 1400, route),
  AT+EIF=<id>, "ifst", "up", <type> on DLCI 45 (stock confirmInterfaceState;
  "ipadd" is only answered to an ipadd URC). Then ifst 4, CGCONTRDP (DNS), and
  it stays in the foreground serving NetAgent URCs and a PTY for manual AT on
  the same SIM (DLCI "at", /run/mdmux-at) until SIGINT/SIGTERM; on exit:
  EAPNACT=0,<cid>, late EPDN final drained, ccmni down.
  The CMUX session is LEFT OPEN by default (run 17: after CLD, acked c1 01, plain
  AT on ttyC0 never answered again). The next mobile_mux run finds no plain AT
  answer, sends SABM on DLCI 0 and reuses the session. Plain-AT tools
  (mobile_data.py, sim_test.py) need a modem restart afterwards.
  MUX_CLOSE=1: close down (CLD) at exit, log raw bytes for 5 s, retry plain AT.
"probe": enter/reuse CMUX, open the DLCIs, NA_INIT on 45, ATI/CPIN?/CFUN? on
  the SIM channel, listen PROBE_S s on every channel. Starts nothing radio-wise.

Environment as mobile_data.py: APN, SLOT (default 2), PORT, IA, METRIC, ROUTE.
  NA_INIT  "stock" (default: EIFCONFIG=3; ENAPTRCONFIG=1; EIPSPI?), "eif"
           (EIFCONFIG=3 only), "none", or a ';'-separated AT list
  DALLOW   "1" (default, AT+EDALLOW=1: stock single-SIM boot form),
           "msim" (AT+EDALLOW=2,<SLOT>: stock requestSyncDataSettingsToMd with
           default data SIM = SLOT; dual-SIM builds with mtk_data_config=1 send
           neither EDALLOW=1 nor =3 at boot), "none"
  EXTRA_AT (';'-separated AT sent after registration, before EAPNACT; run 19:
  AT+CSCON=1 so RRC connected/idle URCs are printed; denied commands skipped),
  DNS_ROUTE 1 (default: resolvectl default-route yes on the ccmni) / 0,
  STATUS_S (30; 0 = no status queries at all): /run/mobile-data.status (JSON: state, operator, access
  technology, CSQ signal, registration; no identifiers, no cell ids) is
  rewritten that often while up; "up" leaves with rc 4 when the network drops
  the PDN (+CGEV NW/ME PDN DEACT <cid>, +CGEV NW DETACH, +EIF ifdown), so a
  service manager can restart it,
  MUX_CLOSE 0 (default) / 1, EIF_WAIT_S (40), PROBE_S (20), IFACE, MUX_N1,
  EXTRA_DLCI  comma list of more DLCIs to open (SIM2: 6,27,42,54,55,56,57); log only.
Every frame line is logged to runs/mobilemux-*.log; digit runs >= 9 masked;
identity commands are refused.

Voice (CS calls, for the mm-status-shim's Modem.Voice; run 20):
  VOICE_DLCI (default 9 = SIM2 cmd2, where the manual ATD; of milestone 1 went) is owned
  by a voice thread; the manual-AT pty moved to PTY_DLCI (default 6 = SIM2 cmd4).
  VOICE_DLCI=0 disables voice. The thread serves /run/mdmux-voice.sock (0600, one JSON
  object per line): requests {"id":n,"op":"dial","number":s} / "answer" / "hangup"
  [,"idx":i] / "hangup_all" / "dtmf","tones":s / "list"; replies {"id":n,"ok":b,
  "error":s,"calls":[...]}; events {"ev":"calls","calls":[{"idx","dir"(0 MO,1 MT),
  "stat"(27.007 +CLCC),"number"}],"ended":[{"idx","reason"}]}. Call state comes from
  AT+CLCC, re-read on every call URC (RING, +CRING, +CLIP, +ECPI, NO CARRIER, BUSY, ...,
  tapped on every SIM2 DLCI) and every second while a call exists (VOICE_IDLE_S, 5 s,
  otherwise). Init on the voice DLCI (VOICE_INIT, as the stock RIL's call-control setup):
  AT+CMEE=1, AT+CMOD=0, ATS0=0, AT+CCWA=1, AT+CMUT=0, AT+CLIP=1, AT+CRC=1, AT+ECPI=4294967295,
  AT+EAIC=2 (failures only logged). With EAIC=2 the modem announces an incoming call with
  +EAIC: <id>,<number>,<type>,<mode>,<seq> and waits for AT+EAIC=0,<id>,<seq> (approve), which
  the voice thread sends at once (VOICE_EAIC=0: neither).
  USSD (run 21): ops ussd_initiate / ussd_respond / ussd_cancel; replies {"reply", "state"
  (1 idle, 3 user response)}; network-initiated +CUSD -> event {"ev": "ussd", "status",
  "state", "text"}. AT+CUSD (CSCS "GSM") first, the stock AT+ECUSD (CSCS "UCS2") as fallback.
  Dialling: only "+"/digits, 7..15 digits after normalisation; ATDE/ATDER, emergency and
  short numbers (112, 911, 101-104, ...) are refused here and on the pty.
  Phone numbers are never logged in full (ATD, quoted numbers, +VTS: last 2 digits kept).
  While a call exists, a PDN loss (rc 4) is deferred until the call ends.
"""
import fcntl, json, os, queue, re, select, signal, socket, sys, threading, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mobile_data as md  # noqa: E402

PORT = md.PORT
SLOT = md.SLOT
DLCI = {"1": {"cmd": 3, "noti": 2, "at": 4, "ep": 5},
        "2": {"cmd": 8, "noti": 7, "at": 9, "ep": 10}}[SLOT if SLOT in ("1", "2") else "2"]
NWCMD, NWURC = 45, 44
N1 = int(os.environ.get("MUX_N1", "512"))
STATE = md.STATE
STATUS = md.RUN + "/mobile-data.status"   # JSON for modem-status / waybar / the MM shim
STATUS_S = float(os.environ.get("STATUS_S", "30"))
DNS_ROUTE = os.environ.get("DNS_ROUTE", "1") == "1"   # resolvectl default-route on the ccmni
NA_SETS = {"stock": ["AT+EIFCONFIG=3", "AT+ENAPTRCONFIG=1", "AT+EIPSPI?"],
           "eif": ["AT+EIFCONFIG=3"], "none": []}
_na = os.environ.get("NA_INIT", "stock")
NA_INIT = NA_SETS.get(_na, [c.strip() for c in _na.split(";") if c.strip()])
DALLOW = os.environ.get("DALLOW", "1")
MUX_CLOSE = os.environ.get("MUX_CLOSE", "0") == "1"
VOICE_DLCI = int(os.environ.get("VOICE_DLCI", str(DLCI["at"])))
PTY_DLCI = int(os.environ.get("PTY_DLCI", "6" if SLOT != "1" else "1"))
VOICE_SOCK = md.RUN + "/mdmux-voice.sock"
VOICE_IDLE_S = float(os.environ.get("VOICE_IDLE_S", "5"))
# incoming calls: stock RIL call setup (RmcCallControlCommonRequestHandler): the modem announces an
# incoming call with +EAIC and waits for AT+EAIC=0,<call_id>,<seq_no> (approve). VOICE_EAIC=0 skips
# AT+EAIC=2 (and with it the approval).
VOICE_EAIC = os.environ.get("VOICE_EAIC", "1") == "1"
VOICE_INIT = ["ATE0", "AT+CMEE=1", "AT+CMOD=0", "ATS0=0", "AT+CCWA=1", "AT+CMUT=0", "AT+CLIP=1",
              "AT+CRC=1", "AT+ECPI=4294967295"] + (["AT+EAIC=2"] if VOICE_EAIC else [])
# USSD: "cusd" = AT+CUSD=1,"<code>",15 with AT+CSCS="GSM", falling back to the stock RIL's
# AT+ECUSD=2,1,"<UCS2 hex>",72,"" with AT+CSCS="UCS2" when the modem answers ERROR or +CUSD: 4;
# "ecusd" = the stock way only.
USSD_MODE = os.environ.get("USSD_MODE", "cusd")

# ---- phone numbers: never logged in full, never an emergency number dialled
EMERGENCY = {"112", "911", "999", "000", "08", "110", "118", "119", "100", "101", "102", "103",
             "104", "15", "17", "18", "190", "192", "193", "197", "199", "113", "117", "122",
             "123", "911", "933", "991", "995", "997", "998"}


def _red(n):
    return "<num..%s>" % n[-2:] if len(n) > 2 else "<num>"


def mask_call(s):
    """Mask phone numbers in a log line: ATD strings, quoted numbers (+CLIP, +CLCC, +ECPI,
    +CCWA), AT+VTS tones. Then the general >= 9 digit mask."""
    s = re.sub(r"(ATD[ER]?)([^;\r\n]*)", lambda m: m.group(1) + _red(re.sub(r"\D", "", m.group(2))),
               s, flags=re.I)
    s = re.sub(r'"(\+?[0-9*#]{3,})"', lambda m: '"%s"' % _red(m.group(1)), s)
    s = re.sub(r"(VTS=)\"?[0-9A-D*#]\"?", r"\1<tone>", s, flags=re.I)
    return md.mask(s)


def dial_refused(number):
    """None if number may be dialled, else the reason. Normalises spaces/-/()/. first."""
    n = re.sub(r"[\s\-().]", "", number or "")
    if not re.fullmatch(r"\+?\d+", n):
        return "only + and digits may be dialled (no MMI/USSD codes, no letters)"
    d = n.lstrip("+")
    if d in EMERGENCY or d.lstrip("0") in EMERGENCY:
        return "emergency number refused"
    if len(d) < 7:
        return "numbers shorter than 7 digits are refused (emergency/short codes)"
    if len(d) > 15:
        return "number too long"
    return None


def at_refused(line):
    """For raw AT text (pty, EXTRA_AT): identity commands, and any dial command whose dial
    string fails dial_refused (ATDE/ATDER, ATDL, ATD>, tone/pulse modifiers, emergency and short
    numbers). Whitespace is ignored and basic commands are parsed the V.250 way, so chained
    forms (ATE0D112;  AT D 112;  AT+CMEE=1;D112) are caught too."""
    if md.DENY.search(line):
        return "identity command"
    t = re.sub(r"\s", "", line).upper()
    i = t.find("AT")
    if i < 0:
        return None
    for seg in t[i + 2:].split(";"):
        j = 0
        while j < len(seg):
            ch = seg[j]
            if ch in "+%$^*#":
                break                      # extended command: rest of this segment is its argument
            if ch == "D":
                r = dial_refused(seg[j + 1:])
                return ("dial: " + r) if r else None
            if ch == "&":
                j += 2
            elif ch == "S":
                j += 1
                while j < len(seg) and (seg[j].isdigit() or seg[j] in "=?"):
                    j += 1
                continue
            else:
                j += 1
            while j < len(seg) and seg[j].isdigit():
                j += 1
    return None


_md_say = md.say
md.say = lambda s: _md_say(mask_call(s))    # every console line of this process masks numbers too

CALL_URC = re.compile(r"^(RING|\+CRING|\+CLIP|\+ECPI|NO CARRIER|BUSY|NO ANSWER|NO DIALTONE|\+CLCC|"
                      r"\+CCWA|\+CSSI|\+CSSU|\+ESPEECH|\+EVOCD|\+CDU|\+ECCP|\+CIEV|\+EAIC)\b")
CUSD_RE = re.compile(r'^\+CUSD:\s*(\d+)(?:\s*,\s*"(.*)"(?:\s*,\s*(\d+))?)?\s*$', re.S)


def dcs_alphabet(dcs):
    """3GPP 23.038 CBS data coding scheme -> "gsm7" | "8bit" | "ucs2"."""
    if dcs is None:
        return "gsm7"
    g = dcs >> 4
    if dcs == 0x11:
        return "ucs2"                     # UCS2 preceded by a 2-character language
    if g in (0x4, 0x5, 0x6, 0x7, 0x9):    # general coding / message with UDH: bits 3..2
        return {0: "gsm7", 1: "8bit", 2: "ucs2"}.get((dcs >> 2) & 3, "gsm7")
    if g == 0xF:
        return "8bit" if dcs & 4 else "gsm7"
    return "gsm7"


def ussd_text(txt, dcs, cscs="GSM"):
    """Decode the <str> of +CUSD. With AT+CSCS="UCS2" the modem gives every non-8-bit string as
    UCS2 hex (as the stock RIL expects); with "GSM" only UCS2/8-bit strings come as hex."""
    alpha = dcs_alphabet(dcs)
    ishex = bool(re.fullmatch(r"(?:[0-9A-Fa-f]{2})+", txt or ""))
    try:
        if ishex and alpha == "8bit":
            return bytes.fromhex(txt).decode("latin-1")
        if ishex and (alpha == "ucs2" or cscs == "UCS2") and len(txt) % 4 == 0:
            t = txt[4:] if dcs == 0x11 else txt
            return bytes.fromhex(t).decode("utf-16-be", errors="replace").replace("\x00", " ")
    except ValueError:
        pass
    return txt


# MMI codes that are not sent as USSD: IMEI display (identity data, never read), PIN/PIN2/PUK
# changes and call barring (passwords; AT+CPWD/AT+CLCK territory, on the deny list)
USSD_DENY = re.compile(r"^(\*#06#|\*\*0(4|42|5|52)\*|\*{1,2}03\*|[*#]{1,2}(33|331|332|35|351|330|333|353)[*#])")


def ussd_refused(code):
    """None if code may be sent as USSD, else the reason. A USSD string never sets up a call, so
    short codes such as *101# or *112# (balance codes of some operators) are allowed."""
    if not re.fullmatch(r"[*#][0-9*#+]*#", code or ""):
        return "not a USSD code"
    if USSD_DENY.match(code):
        return "MMI code refused (IMEI, PIN or barring)"
    return None


def ucs2_hex(text):
    return text.encode("utf-16-be").hex().upper()


def parse_cusd(line, cscs="GSM"):
    """Parse a complete +CUSD URC -> (status_int, decoded_text, dcs_int_or_None) or None."""
    m = CUSD_RE.match(line)
    if not m:
        return None
    st = int(m.group(1))
    txt = m.group(2) if m.group(2) is not None else ""
    dcs = int(m.group(3)) if m.group(3) is not None else None
    return st, ussd_text(txt, dcs, cscs), dcs


EAIC_RE = re.compile(r'^\+EAIC:\s*(\d+)\s*,\s*("[^"]*"|[^,]*)\s*,\s*(\d*)\s*,\s*(\d+)\s*,\s*(\d+)')


def parse_eapninfo_ifid(line):
    """Parse +EAPNINFO: EPDN, "at", <cid>, <...>, "<proto>", <ifid>, ... -> int ifid or None."""
    m = re.match(r'^\+EAPNINFO:\s*EPDN\s*,\s*"[^"]*"\s*,\s*\d+\s*,\s*\d+\s*,\s*"[^"]*"\s*,\s*(\d+)\b', line)
    return int(m.group(1)) if m else None

# 3GPP 27.010 FCS (reflected CRC-8, poly 0x07)
CRC = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ 0xE0 if c & 1 else c >> 1
    CRC.append(c)


def fcs(bs):
    c = 0xFF
    for b in bs:
        c = CRC[c ^ b]
    return 0xFF - c


SABM, UA, DM, DISC, UIH = 0x2F, 0x63, 0x0F, 0x43, 0xEF
PF = 0x10


class Mux:
    def __init__(self, port, log):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        try:
            import tty
            tty.setraw(self.fd)
        except Exception:
            pass
        self.log = log
        self.q = {}
        self.ctl = queue.Queue()
        self.buf = b""
        self.stop = False
        self.wlock = threading.Lock()
        self.th = None

    def L(self, s):
        self.log.write("%.3f %s\n" % (time.time(), mask_call(s)))
        self.log.flush()

    # ---- plain AT before CMUX
    def plain(self, c, t=5):
        os.write(self.fd, (c + "\r").encode())
        self.L("plain -> " + c)
        end, out = time.time() + t, b""
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.2)
            if r:
                out += os.read(self.fd, 4096)
                if re.search(rb"\r\n(OK|ERROR|\+CME ERROR[^\r]*)\r\n", out):
                    break
        s = out.decode(errors="replace")
        self.L("plain <- " + s.replace("\r", "\\r").replace("\n", "\\n"))
        return s

    # ---- framing
    def frame(self, dlci, ctrl, data=b"", cr=1):
        addr = (dlci << 2) | (cr << 1) | 1
        n = len(data)
        ln = bytes([(n << 1) | 1]) if n < 128 else bytes([(n << 1) & 0xFE, n >> 7])
        hdr = bytes([addr, ctrl]) + ln
        f = b"\xF9" + hdr + data + bytes([fcs(hdr)]) + b"\xF9"
        with self.wlock:
            os.write(self.fd, f)

    def send(self, dlci, data):
        for i in range(0, len(data), N1):
            self.frame(dlci, UIH, data[i:i + N1])

    def reader(self):
        while not self.stop:
            r, _, _ = select.select([self.fd], [], [], 0.2)
            if not r:
                continue
            try:
                self.buf += os.read(self.fd, 4096)
            except OSError as e:
                self.L("read error %s" % e)
                time.sleep(0.2)
                continue
            self.parse()

    def parse(self):
        b = self.buf
        while True:
            i = b.find(b"\xF9")
            if i < 0:
                b = b""
                break
            b = b[i:]
            while b[1:2] == b"\xF9":
                b = b[1:]
            if len(b) < 5:
                break
            addr, ctrl = b[1], b[2]
            if b[3] & 1:
                n, h = b[3] >> 1, 4
            else:
                if len(b) < 6:
                    break
                n, h = (b[3] >> 1) | (b[4] << 7), 5
            if len(b) < h + n + 2:
                break
            data = b[h:h + n]
            if b[h + n + 1] != 0xF9:
                self.L("bad frame end, resync")
                b = b[1:]
                continue
            b = b[h + n + 2:]
            dlci = addr >> 2
            c = ctrl & ~PF
            if dlci == 0:
                self.ctl.put((c, data))
                if c == UIH and data:
                    self.control(data)
            else:
                self.q.setdefault(dlci, queue.Queue()).put((c, data))
                if c == UIH:
                    self.L("dlci %d <- %s" % (dlci, data.decode(errors="replace").replace("\r", "\\r").replace("\n", "\\n")))
                else:
                    self.L("dlci %d ctrl 0x%02x" % (dlci, c))
        self.buf = b

    def control(self, data):
        t = data[0]
        if t & 0x02:  # command from the modem: answer with C/R cleared
            self.L("ctl cmd 0x%02x %s" % (t, data.hex()))
            self.frame(0, UIH, bytes([t & ~0x02]) + data[1:])
        else:
            self.L("ctl resp 0x%02x %s" % (t, data.hex()))

    def start(self):
        self.th = threading.Thread(target=self.reader, daemon=True)
        self.th.start()

    def open(self, dlci, timeout=3):
        q = self.ctl if dlci == 0 else self.q.setdefault(dlci, queue.Queue())
        self.frame(dlci, SABM | PF)
        end = time.time() + timeout
        while time.time() < end:
            try:
                c, _ = q.get(timeout=max(0.05, end - time.time()))
            except queue.Empty:
                break
            if c == UA:
                if dlci:
                    # MSC: DV RTR RTC set, FC clear
                    self.frame(0, UIH, bytes([0xE3, 0x05, (dlci << 2) | 3, 0x8D]))
                self.L("dlci %d open" % dlci)
                return True
            if c == DM:
                self.L("dlci %d refused (DM)" % dlci)
                return False
            if c == UIH and dlci:
                q.put((c, _))
                time.sleep(0.05)
        self.L("dlci %d: no UA" % dlci)
        return False

    def close_down(self):
        try:
            self.frame(0, UIH, bytes([0xC3, 0x01]))  # CLD
            time.sleep(0.5)
        finally:
            self.halt()

    def halt(self):
        self.stop = True
        if self.th:
            self.th.join(2)
            self.th = None

    def raw_log(self, t):
        """After close-down: log whatever raw bytes ttyC0 still delivers (hex)."""
        end = time.time() + t
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.2)
            if r:
                try:
                    d = os.read(self.fd, 4096)
                except OSError as e:
                    self.L("raw read error %s" % e)
                    break
                self.L("raw <- %s" % d.hex())


class Chan:
    """An AT channel on one DLCI with the mobile_data.At interface."""
    def __init__(self, mux, dlci, name):
        self.m, self.d, self.name = mux, dlci, name
        self.q = mux.q.setdefault(dlci, queue.Queue())
        self.buf = ""
        self.urcs = []

    def _lines(self, timeout):
        end = time.time() + timeout
        while True:
            while re.search(r"[\r\n]", self.buf):
                m = re.search(r"[\r\n]", self.buf)
                line, self.buf = self.buf[:m.start()].strip(), self.buf[m.end():]
                if line:
                    yield line
            left = end - time.time()
            if left <= 0:
                return
            try:
                c, data = self.q.get(timeout=min(0.2, left))
            except queue.Empty:
                continue
            if c == UIH:
                self.buf += data.decode(errors="replace")

    def drain(self, t=0.3):
        for l in self._lines(t):
            self.urcs.append(l)

    def cmd(self, c, timeout=10, quiet=False):
        assert not md.DENY.search(c), c
        self.m.L("dlci %d -> %s" % (self.d, c))
        self.m.send(self.d, (c + "\r").encode())
        body, res = [], "TIMEOUT"
        p = re.match(r"AT([+$%][A-Z0-9]+)", c)
        p = p.group(1) + ":" if p else None
        for l in self._lines(timeout):
            if md.FINAL.match(l):
                res = l
                break
            if l == c:
                continue
            if p and l.startswith(p) and p != "+EIF:":   # AT+EIF= has no +EIF: body; keep URCs
                body.append(l)
            elif l.startswith("+") or l.startswith("^"):
                self.urcs.append(l)
            else:
                body.append(l)
        if not quiet:
            md.say("[%s] %s -> %s%s" % (self.name, c, res, (" | " + " | ".join(body)) if body else ""))
        return res, body

    def ok(self, c, timeout=10, quiet=False):
        return self.cmd(c, timeout, quiet)[0] == "OK"

    def send(self, c):
        assert not md.DENY.search(c), c
        self.m.L("dlci %d -> %s (no wait)" % (self.d, c))
        self.m.send(self.d, (c + "\r").encode())

    def wait_urc(self, rx, timeout):
        rx = re.compile(rx)
        for u in self.urcs:
            if rx.search(u):
                self.urcs.remove(u)
                return u
        for l in self._lines(timeout):
            if rx.search(l):
                return l
            self.urcs.append(l)
        return None


def parse_eif(line):
    # gen 93 netagent: +EIF: <id>, ifup, <type>, "<addr>"...  (quotes optional)
    m = re.match(r'\+EIF:\s*(\d+)\s*,\s*"?([a-z]+)"?\s*(.*)$', line)
    if not m:
        return None
    rest = [x.strip().strip('"') for x in m.group(3).lstrip(",").split(",")] if m.group(3) else []
    typ = next((x for x in rest if x.isdigit()), None)
    addr = next((x for x in rest if re.fullmatch(r"\d+\.\d+\.\d+\.\d+", x)), None)
    return {"id": int(m.group(1)), "ev": m.group(2), "type": int(typ) if typ else None, "addr": addr, "raw": rest}


def bring_up(ifn, addr, dns):
    md.sh("ip", "addr", "flush", "dev", ifn)
    md.sh("ip", "link", "set", ifn, "mtu", "1400", check=True)
    md.sh("ip", "link", "set", ifn, "up", check=True)
    if addr:
        md.sh("ip", "addr", "add", addr + "/32", "dev", ifn, check=True)
    if md.ROUTE:
        md.sh("ip", "route", "replace", "default", "dev", ifn, "metric", md.METRIC, check=True)
    if dns and md.sh("sh", "-c", "command -v resolvectl").returncode == 0:
        md.sh("resolvectl", "dns", ifn, *dns, check=True)
        md.sh("resolvectl", "default-route", ifn, "yes" if DNS_ROUTE else "no")


# 3GPP AcT of +COPS/+CEREG -> name; and the ModemManager access technology bits
ACT = {0: ("gsm", 1 << 1), 1: ("gsm", 1 << 1), 2: ("umts", 1 << 5), 3: ("edge", 1 << 4),
       4: ("hsdpa", 1 << 6), 5: ("hsupa", 1 << 7), 6: ("hspa", 1 << 8), 7: ("lte", 1 << 14),
       13: ("5gnr", 1 << 15)}


def read_status(at):
    """Signal, operator and registration from the SIM's command DLCI. Only CSQ,
    COPS? and CEREG?/CREG? are sent; cell and area ids are not kept."""
    s = {"rssi": None, "dbm": None, "quality": 0, "operator": "", "act": "", "act_mm": 0, "reg": 4}
    _, b = at.cmd("AT+CSQ", 5, quiet=True)
    for l in b:
        m = re.match(r"\+CSQ:\s*(\d+)", l)
        if m and int(m.group(1)) <= 31:
            r = int(m.group(1))
            s.update(rssi=r, dbm=-113 + 2 * r, quality=min(100, r * 100 // 31))
    _, b = at.cmd("AT+COPS?", 5, quiet=True)
    for l in b:
        m = re.match(r'\+COPS:\s*\d+\s*,\s*\d+\s*,\s*"([^"]*)"\s*(?:,\s*(\d+))?', l)
        if m:
            s["operator"] = md.mask(m.group(1))
            if m.group(2) is not None and int(m.group(2)) in ACT:
                s["act"], s["act_mm"] = ACT[int(m.group(2))]
    for c in ("AT+CEREG?", "AT+CREG?"):
        _, b = at.cmd(c, 5, quiet=True)
        m = next((re.match(r"\+C(?:E)?REG:\s*\d+\s*,\s*(\d+)", l) for l in b if re.match(r"\+C(?:E)?REG:", l)), None)
        if m:
            s["reg"] = int(m.group(1))
            if s["reg"] in (1, 5):
                break
    return s


def write_status(state, at=None, ifn=None, addr=None):
    """Atomic JSON in /run/mobile-data.status. state: starting|registered|connected|down."""
    s = {"time": int(time.time()), "state": state, "slot": SLOT, "if": ifn, "addr": addr}
    if at is not None:
        try:
            s.update(read_status(at))
        except Exception as e:  # never let the status kill the data session
            s["error"] = str(e)
    if ifn:
        try:
            base = "/sys/class/net/%s/statistics/" % ifn
            s["rx_bytes"] = int(open(base + "rx_bytes").read())
            s["tx_bytes"] = int(open(base + "tx_bytes").read())
        except OSError:
            pass
    try:
        tmp = STATUS + ".tmp"
        with open(tmp, "w") as f:
            json.dump(s, f)
        os.chmod(tmp, 0o644)
        os.replace(tmp, STATUS)
    except OSError:
        pass
    return s


def cld_raw(m):
    """27.010 close-down sent blind (stock muxd: 'Modem does not respond to AT
    commands, trying close mux mode'): CLD on DLCI 0, then DISC on DLCI 0."""
    for dl, ctrl, data in ((0, UIH, bytes([0xC3, 0x01])), (0, DISC | PF, b"")):
        m.frame(dl, ctrl, data)
        time.sleep(0.3)


def enter(log):
    m = Mux(PORT, log)
    r = m.plain("AT", 3)
    reused = False
    if "OK" not in r:
        # run 17: the modem stays in CMUX mode after a run (and after CLD). Try
        # to reuse the session: SABM on DLCI 0 answered with UA.
        md.say("no answer to plain AT: trying to reuse an open CMUX session (SABM DLCI 0)")
        m.buf = b""
        m.start()
        if m.open(0, 3):
            reused = True
            md.say("CMUX session reused (modem was still in mux mode)")
        else:
            m.halt()
            m.stop = False
            md.say("no CMUX session either; sending close-down and retrying plain AT")
            cld_raw(m)
            r = m.plain("AT", 3)
            if "OK" not in r:
                md.say("still no answer on %s; stop here (modem restart: stageb.sh stop + RAM boot)" % PORT)
                return None
    if not reused:
        m.plain("ATE0")
        r = m.plain("AT+CMUX=0,0,5,%d" % N1)
        if "OK" not in r:
            md.say("AT+CMUX refused: %s" % r.strip())
            cld_raw(m)      # harmless if mux mode was never entered
            return None
        # stock muxd scans for "+CMUX: READY" ("new modem, start to init control channel")
        end, extra = time.time() + 2, r
        while time.time() < end and "+CMUX: READY" not in extra:
            rr, _, _ = select.select([m.fd], [], [], 0.2)
            if rr:
                extra += os.read(m.fd, 4096).decode(errors="replace")
        md.say("AT+CMUX OK; '+CMUX: READY' %s" % ("seen" if "+CMUX: READY" in extra else "not seen (continuing)"))
        m.start()
        if not m.open(0):
            md.say("CMUX: control channel did not open; close-down")
            m.close_down()
            return None
    want = [DLCI["cmd"], DLCI["noti"], DLCI["at"], DLCI["ep"], NWCMD, NWURC]
    want += [d for d in (VOICE_DLCI, PTY_DLCI) if 0 < d < 64 and d not in want]
    opened = {d: m.open(d) for d in want}
    # EXTRA_DLCI="6,27,42,54,55,56,57": open more channels; whatever arrives there is only logged
    for d in [int(x) for x in os.environ.get("EXTRA_DLCI", "").split(",") if x.strip().isdigit()]:
        if d and d not in opened and d < 64:
            opened[d] = m.open(d)
    md.say("CMUX up; DLCI open: %s" % ", ".join("%d=%s" % (k, "yes" if v else "NO") for k, v in opened.items()))
    if not opened[DLCI["cmd"]]:
        md.say("SIM command channel did not open; close-down")
        m.close_down()
        return None
    return m, opened


def pty_bridge(m, dlci, voice=None):
    mfd, sfd = os.openpty()
    try:
        import tty
        tty.setraw(sfd)
    except Exception:
        pass
    path = os.ttyname(sfd)
    try:
        if os.path.islink("/run/mdmux-at"):
            os.unlink("/run/mdmux-at")
        os.symlink(path, "/run/mdmux-at")
    except OSError:
        pass

    def pump():
        mq = m.q.setdefault(dlci, queue.Queue())
        inbuf, outbuf = b"", ""
        while not m.stop:
            r, _, _ = select.select([mfd], [], [], 0.1)
            if r:
                inbuf += os.read(mfd, 1024)
                # whole command lines only, so ATD<number>; can be checked before it is sent
                while re.search(rb"[\r\n]", inbuf):
                    i = re.search(rb"[\r\n]", inbuf).start()
                    line, inbuf = inbuf[:i], inbuf[i + 1:]
                    if not line.strip():
                        continue
                    why = at_refused(line.decode(errors="replace"))
                    if why:
                        md.say("pty: refused (%s): %s" % (why, line.decode(errors="replace")))
                        os.write(mfd, ("\r\nERROR (refused by mobile_mux: %s)\r\n" % why).encode())
                    else:
                        m.send(dlci, line + b"\r")
                if len(inbuf) > 1024:
                    inbuf = b""
            try:
                while True:
                    c, data = mq.get_nowait()
                    if c == UIH:
                        t = data.decode(errors="replace")
                        os.write(mfd, md.mask(t).encode())
                        if voice:
                            outbuf += t
                            *lines, outbuf = re.split(r"[\r\n]", outbuf)
                            for l in lines:
                                ls = l.strip()
                                if not ls:
                                    continue
                                if voice.feed_ussd_line("pty", ls):
                                    continue
                                if CALL_URC.match(ls):
                                    voice.feed(ls)
            except queue.Empty:
                pass
    threading.Thread(target=pump, daemon=True).start()
    return path


VFINAL = re.compile(r"^(OK|ERROR|BUSY|NO ANSWER|NO CARRIER|NO DIALTONE|CONNECT.*|\+CME ERROR:.*)$")
CLCC = re.compile(r'^\+CLCC:\s*(\d+)\s*,\s*(\d)\s*,\s*(\d)\s*,\s*(\d+)\s*,\s*(\d)(?:\s*,\s*"([^"]*)")?')


class Voice:
    """Call control on its own DLCI, served on a unix socket (see the module doc)."""
    def __init__(self, m, dlci, path=None):
        self.ch = Chan(m, dlci, "voice")
        self.m = m
        self.path = path or VOICE_SOCK
        self.req = queue.Queue()
        self.urcq = queue.Queue()
        self.clients = []
        self.lock = threading.Lock()
        self.calls = {}           # idx -> {"idx","dir","stat","number"}
        self.end_hint = None      # (reason, time) from BUSY / NO ANSWER / NO CARRIER
        self.stop = False
        self.srv = None
        self.busy = False
        self.ussd_active = False
        self.ussd_q = queue.Queue()
        self.ussd_partial = {}    # chan_name -> partial +CUSD string
        self.cscs = None          # character set last set on the voice DLCI (None: not set yet)
        self.ussd_via = None      # "cusd" | "ecusd" while a session is open
        self.eaic = []            # (call_id, seq_no) waiting for AT+EAIC=0
        self.last_urc = 0.0
        self.th = None

    # ---- helpers
    def active(self):
        """A call or USSD session exists, a request is being handled, or a call URC came in the last 15 s
        (covers ATD/RING before the first +CLCC lists the call)."""
        return bool(self.calls) or self.busy or self.ussd_active or time.time() - self.last_urc < 15

    def feed(self, line):
        """A call URC seen on another DLCI (thread safe)."""
        self.urcq.put(line)

    def feed_ussd_line(self, chan_name, line):
        """Collect single- or multi-line +CUSD URCs from any DLCI (thread safe)."""
        buf = self.ussd_partial.get(chan_name)
        if buf is not None:
            buf += "\n" + line
            if re.search(r'"\s*(?:,\s*\d+)?\s*$', buf):
                del self.ussd_partial[chan_name]
                self.ussd_q.put(buf)
            else:
                self.ussd_partial[chan_name] = buf
            return True
        if line.startswith("+CUSD:"):
            if line.count('"') == 1:
                self.ussd_partial[chan_name] = line
            else:
                self.ussd_q.put(line)
            return True
        return False

    def vcmd(self, c, timeout=10, dial=False):
        """AT on the voice DLCI. NO CARRIER/BUSY/NO ANSWER end only ATD/ATA; elsewhere they
        are URCs. Returns (final, body)."""
        assert not md.DENY.search(c), c
        self.m.L("dlci %d -> %s" % (self.ch.d, c))
        self.m.send(self.ch.d, (c + "\r").encode())
        body, res = [], "TIMEOUT"
        for l in self.ch._lines(timeout):
            if l == c:
                continue
            if VFINAL.match(l) and (dial or l in ("OK", "ERROR") or l.startswith("+CME ERROR")):
                res = l
                break
            if l.startswith("+CUSD:") or self.ussd_partial.get("voice") is not None:
                if self.feed_ussd_line("voice", l):
                    continue
            if CALL_URC.match(l) and not l.startswith("+CLCC"):
                self.urc(l)
            else:
                body.append(l)
        md.say("[voice] %s -> %s" % (c, res))
        return res, body

    def urc(self, l):
        if l.startswith("+EAIC"):
            m = EAIC_RE.match(l)
            if m and VOICE_EAIC:
                self.eaic.append((int(m.group(1)), int(m.group(5))))
        if l.startswith(("BUSY", "NO ANSWER")):
            self.end_hint = ("busy", time.time())
        elif l.startswith("NO CARRIER") and not self.end_hint:
            self.end_hint = ("terminated", time.time())
        md.say("[voice] urc " + l)
        self.last_urc = time.time()
        self.poll_now = True

    def send_to(self, s, obj):
        try:
            s.sendall((json.dumps(obj) + "\n").encode())
            return True
        except OSError:
            return False

    def broadcast(self, obj):
        with self.lock:
            self.clients = [s for s in self.clients if self.send_to(s, obj)]

    # ---- socket side
    def serve(self):
        try:
            os.unlink(self.path)
        except OSError:
            pass
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        old = os.umask(0o177)
        try:
            srv.bind(self.path)
        finally:
            os.umask(old)
        os.chmod(self.path, 0o600)
        srv.listen(4)
        srv.settimeout(0.5)
        self.srv = srv
        while not self.stop:
            try:
                s, _ = srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with self.lock:
                self.clients.append(s)
            threading.Thread(target=self.client, args=(s,), daemon=True).start()

    def client(self, s):
        buf = b""
        while not self.stop:
            try:
                d = s.recv(4096)
            except OSError:
                break
            if not d:
                break
            buf += d
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                try:
                    r = json.loads(line)
                except ValueError:
                    self.send_to(s, {"ok": False, "error": "bad json"})
                    continue
                self.req.put((s, r))
        with self.lock:
            if s in self.clients:
                self.clients.remove(s)
        try:
            s.close()
        except OSError:
            pass

    # ---- modem side
    def init(self):
        for c in VOICE_INIT:
            self.vcmd(c, 5)

    def approve(self):
        """Approve incoming calls announced by +EAIC (stock: RtcCallController::approveIncoming)."""
        while self.eaic:
            cid, seq = self.eaic.pop(0)
            res, _ = self.vcmd("AT+EAIC=0,%d,%d" % (cid, seq), 5)
            md.say("[voice] incoming call %d approved (seq %d): %s" % (cid, seq, res))
            self.poll_now = True

    def unsolicited_ussd(self):
        """Network-initiated USSD (no session of ours waiting): to the clients."""
        while True:
            try:
                raw = self.ussd_q.get_nowait()
            except queue.Empty:
                return
            p = parse_cusd(raw, self.cscs)
            if not p:
                continue
            st, text, dcs = p
            md.say("[voice] network USSD status=%d dcs=%s len=%d" % (st, dcs, len(text)))
            self.ussd_active = st == 1
            if st != 1 and self.ussd_via == "ecusd" and self.cscs == "UCS2":
                self.vcmd('AT+CSCS="GSM"', 5)
                self.cscs = "GSM"
            if st != 1:
                self.ussd_via = None
            self.broadcast({"ev": "ussd", "status": st,
                            "state": 3 if st == 1 else 1, "text": text})

    def clcc(self):
        res, body = self.vcmd("AT+CLCC", 5)
        if res != "OK":
            return
        now = {}
        for l in body:
            mt = CLCC.match(l)
            if mt and mt.group(4) == "0":               # mode 0 = voice
                i = int(mt.group(1))
                now[i] = {"idx": i, "dir": int(mt.group(2)), "stat": int(mt.group(3)),
                          "number": mt.group(6) or ""}
        ended = []
        for i in self.calls:
            if i not in now:
                why = self.end_hint[0] if self.end_hint and time.time() - self.end_hint[1] < 30 else "terminated"
                ended.append({"idx": i, "reason": why})
        if now != self.calls or ended:
            self.calls = now
            md.say("[voice] calls: %s%s" % (
                ", ".join("%d dir %d stat %d" % (c["idx"], c["dir"], c["stat"]) for c in now.values()) or "none",
                (" ended " + ", ".join("%d %s" % (e["idx"], e["reason"]) for e in ended)) if ended else ""))
            self.broadcast({"ev": "calls", "calls": list(now.values()), "ended": ended})
            if not now:
                self.end_hint = None

    def hangup(self, idx=None):
        """End one call (idx) or all. An OK is not trusted: +CLCC must stop listing the call.
        Order: AT+CHLD=1<idx> when other calls exist, ATH, AT+CHLD=0 (ringing/waiting: reject),
        AT+CHLD=1<idx>."""
        self.clcc()
        c = self.calls.get(idx) if isinstance(idx, int) else None
        seq = []
        if c and len(self.calls) > 1:
            seq.append("AT+CHLD=1%d" % idx)
        seq.append("ATH")
        if (c and c["stat"] in (4, 5)) or (idx is None and any(x["stat"] in (4, 5) for x in self.calls.values())):
            seq.append("AT+CHLD=0")
        for i in ([idx] if c else list(self.calls)):
            seq.append("AT+CHLD=1%d" % i)
        last = "nothing to hang up"
        for cmd in seq:
            if not (self.calls.get(idx) if c else self.calls):
                return {"ok": True}
            last, _ = self.vcmd(cmd, 15)
            if last == "OK":
                time.sleep(0.3)
                self.clcc()
        gone = not (self.calls.get(idx) if c else self.calls)
        return {"ok": gone, "error": None if gone else "call still listed by AT+CLCC after %s (%s)" % (seq, last)}

    def ussd_cmd(self, via, text):
        """Send one USSD string; returns the final result code."""
        cs = "UCS2" if via == "ecusd" else "GSM"
        if self.cscs != cs:
            r, _ = self.vcmd('AT+CSCS="%s"' % cs, 5)
            if r == "OK":
                self.cscs = cs
        if via == "ecusd":
            return self.vcmd('AT+ECUSD=2,1,"%s",72,""' % ucs2_hex(text), 15)[0]
        return self.vcmd('AT+CUSD=1,"%s",15' % text, 15)[0]

    def ussd_wait(self, secs):
        end = time.time() + secs
        while time.time() < end and not self.stop and not self.m.stop:
            try:
                return self.ussd_q.get(timeout=0.05)
            except queue.Empty:
                pass
            for l in self.ch._lines(0.1):
                if not self.feed_ussd_line("voice", l):
                    if CALL_URC.match(l):
                        self.urc(l)
            while True:                   # call URCs from other DLCIs; an incoming call
                try:                      # announced meanwhile is approved at once
                    self.urc(self.urcq.get_nowait())
                except queue.Empty:
                    break
            if self.eaic:
                self.approve()
        return None

    def ussd_end(self):
        if self.ussd_via == "ecusd" and self.cscs == "UCS2":
            r, _ = self.vcmd('AT+CSCS="GSM"', 5)
            if r == "OK":
                self.cscs = "GSM"
        self.ussd_via = None
        self.ussd_active = False

    def do_ussd(self, op, text=""):
        """USSD session for the shim (Modem3gpp.Ussd). Replies may hold balances and numbers: only
        their length is logged; the AT lines go through the >= 9 digit mask."""
        if op == "ussd_cancel":
            if self.ussd_via == "ecusd":
                self.vcmd("AT+ECUSD=2,2", 5)
            else:
                self.vcmd("AT+CUSD=2", 5)
            self.ussd_end()
            return {"ok": True, "state": 1}
        if not text or len(text) > 160 or any(c in text for c in '\r\n"') or not text.isprintable():
            return {"ok": False, "error": "invalid USSD string"}
        if op == "ussd_initiate":
            why = ussd_refused(text)
            if why:
                md.say("[voice] ussd refused: %s" % why)
                return {"ok": False, "error": why}
        elif not self.ussd_active:
            return {"ok": False, "error": "no USSD session waiting for a reply"}
        while True:                       # stale replies
            try:
                self.ussd_q.get_nowait()
            except queue.Empty:
                break
        self.ussd_partial.clear()
        self.ussd_active = True
        try:
            if op == "ussd_initiate" or not self.ussd_via:
                order = ["ecusd"] if USSD_MODE == "ecusd" else ["cusd", "ecusd"]
                if not text.isascii():
                    order = ["ecusd"]
            else:
                order = [self.ussd_via]
            raw, res = None, "not sent"
            for via in order:
                res = self.ussd_cmd(via, text)
                if res != "OK":
                    md.say("[voice] ussd via %s: %s" % (via, res))
                    continue
                self.ussd_via = via
                raw = self.ussd_wait(20.0)
                if raw is not None and (parse_cusd(raw, self.cscs) or (None,))[0] == 4 and via != order[-1]:
                    md.say("[voice] ussd via %s: +CUSD: 4 (not supported), trying the next way" % via)
                    raw = None
                    continue
                break
            if raw is None:
                if self.ussd_via:
                    self.do_ussd("ussd_cancel")
                self.ussd_end()
                return {"ok": False, "error": "USSD failed (%s)" % res if res != "OK" else
                        "USSD timeout (no reply from the network)"}
            parsed = parse_cusd(raw, self.cscs)
            if not parsed:
                self.ussd_end()
                return {"ok": False, "error": "USSD reply not understood"}
            st, reply, dcs = parsed
            md.say("[voice] ussd via %s: status=%d dcs=%s len=%d" % (self.ussd_via, st, dcs, len(reply)))
            if st == 1:
                return {"ok": True, "reply": reply, "state": 3}
            self.ussd_end()
            if st in (0, 2):
                return {"ok": True, "reply": reply, "state": 1}
            err_map = {3: "another client answered", 4: "operation not supported",
                       5: "network time out"}
            return {"ok": False, "error": err_map.get(st, "USSD error (status %d)" % st)}
        except Exception:
            self.ussd_end()
            raise

    def do(self, r):
        op = r.get("op")
        if op == "list":
            return {"ok": True}
        if op in ("ussd_initiate", "ussd_respond", "ussd_cancel"):
            return self.do_ussd(op, r.get("command") or r.get("response") or "")
        if op == "dial":
            why = dial_refused(r.get("number", ""))
            if why:
                md.say("[voice] dial refused: %s" % why)
                return {"ok": False, "error": why}
            n = re.sub(r"[\s\-().]", "", r["number"])
            self.end_hint = None
            res, _ = self.vcmd("ATD%s;" % n, 40, dial=True)
            return {"ok": res == "OK", "error": None if res == "OK" else res}
        if op == "answer":
            res, _ = self.vcmd("ATA", 30, dial=True)
            return {"ok": res in ("OK", "CONNECT"), "error": None if res in ("OK", "CONNECT") else res}
        if op in ("hangup", "hangup_all"):
            return self.hangup(r.get("idx") if op == "hangup" else None)
        if op == "dtmf":
            t = r.get("tones", "")
            if not re.fullmatch(r"[0-9A-D*#]{1,32}", t):
                return {"ok": False, "error": "bad dtmf"}
            for ch in t:
                res, _ = self.vcmd("AT+VTS=%s" % ch, 10)
                if res != "OK":
                    return {"ok": False, "error": res}
            return {"ok": True}
        return {"ok": False, "error": "unknown op"}

    def run(self):
        self.poll_now = True
        last = 0
        try:
            self.init()
        except Exception as e:     # keep serving even if init fails
            md.say("[voice] init: %s" % e)
        while not self.stop and not self.m.stop:
            try:
                s, r = self.req.get(timeout=0.1)
                self.busy = True
                try:
                    out = self.do(r)
                except Exception as e:
                    out = {"ok": False, "error": "internal: %s" % e}
                finally:
                    self.busy = False
                out["id"] = r.get("id")
                self.poll_now = True
                self.clcc()
                last = time.time()
                out["calls"] = list(self.calls.values())
                self.send_to(s, out)
            except queue.Empty:
                pass
            for l in self.ch._lines(0.05):
                if self.feed_ussd_line("voice", l):
                    continue
                if CALL_URC.match(l):
                    self.urc(l)
                else:
                    self.m.L("[voice] unexpected: %s" % l)
            while True:
                try:
                    self.urc(self.urcq.get_nowait())
                except queue.Empty:
                    break
            if self.eaic:
                self.approve()
            if not self.ussd_q.empty():
                self.unsolicited_ussd()
            gap = 1.0 if self.calls else VOICE_IDLE_S
            if self.poll_now or time.time() - last >= gap:
                self.poll_now = False
                last = time.time()
                self.clcc()

    def start(self):
        threading.Thread(target=self.serve, daemon=True).start()
        self.th = threading.Thread(target=self.run, daemon=True)
        self.th.start()
        md.say("voice: DLCI %d, socket %s" % (self.ch.d, self.path))

    def close(self):
        """Stop serving; a call must not outlive its control path: hang up whatever +CLCC
        still lists, then close the clients (the shim marks their calls terminated)."""
        self.stop = True
        if self.th:
            self.th.join(45)               # a pending ATD may take its full timeout
        if not self.m.stop:
            try:
                self.clcc()
                if self.calls:
                    md.say("voice: stopping with a call up: hanging up")
                    self.hangup(None)
            except Exception as e:
                md.say("voice: hangup at stop: %s" % e)
        try:
            os.unlink(self.path)
        except OSError:
            pass
        if self.srv:
            try:
                self.srv.close()
            except OSError:
                pass
        with self.lock:
            for c in self.clients:
                try:
                    c.close()
                except OSError:
                    pass
            self.clients = []


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in ("up", "probe"):
        print(__doc__)
        return 2
    if sys.argv[1] == "up":
        md.need_rf_consent()
    lock = open(md.RUN + "/mobile-data.lock", "w")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        md.say("another mobile-data/mux run holds the lock")
        return 3
    d = os.environ.get("MD_LOGDIR", os.path.join(os.path.dirname(os.path.abspath(__file__)), "runs"))
    os.makedirs(d, exist_ok=True)
    log = open(os.path.join(d, time.strftime("mobilemux-%Y%m%d-%H%M%S.log")), "a")
    r = enter(log)
    if not r:
        return 1
    m, opened = r
    stop = {"now": False}
    signal.signal(signal.SIGTERM, lambda *a: stop.update(now=True))
    signal.signal(signal.SIGINT, lambda *a: stop.update(now=True))
    signal.signal(signal.SIGHUP, lambda *a: stop.update(now=True))
    at = Chan(m, DLCI["cmd"], "sim%s" % SLOT)
    noti = Chan(m, DLCI["noti"], "noti")
    nwc = Chan(m, NWCMD, "nwcmd")
    nwu = Chan(m, NWURC, "nwurc")
    if opened.get(DLCI["ep"]):
        ep = Chan(m, DLCI["ep"], "epdn")
    else:
        ep = at
        md.say("WARNING: DLCI %d (epdn) did not open; AT+EPDN ifst 20 goes on the SIM command "
               "DLCI %d (as run 17), its late final may arrive there" % (DLCI["ep"], DLCI["cmd"]))
    st = {"cid": 0, "mode": None, "ep_pending": False, "opened": opened}
    rc = 0
    try:
        na_init(nwc)
        if sys.argv[1] == "probe":
            for c in ("ATI", "AT+CPIN?", "AT+CFUN?", "AT+CEREG?"):
                at.cmd(c, 5)
            nwc.cmd("AT", 3)
            end = time.time() + float(os.environ.get("PROBE_S", "20"))
            while time.time() < end and not stop["now"]:
                for ch in (noti, nwu, at, nwc, ep):
                    ch.drain(0.3)
            for ch in (at, noti, nwu, nwc, ep):
                md.say("[%s] URCs: %s" % (ch.name, " | ".join(ch.urcs[-15:])))
            return 0
        rc = up(at, noti, nwc, nwu, ep, st, stop, m)
    finally:
        if st.get("voice"):
            st["voice"].close()
        if sys.argv[1] == "up" and st.get("mode"):
            if st.get("ep_pending") and ep is at:
                at.send("AT+EAPNACT=0,%d" % st["cid"])
                finals = []
                for l in at._lines(30):
                    if md.FINAL.match(l):
                        finals.append(l)
                        if len(finals) == 2:
                            break
                    else:
                        at.urcs.append(l)
                md.say("[%s] AT+EAPNACT=0,%d with the held EPDN on the same DLCI: finals %s "
                       "(first = held EPDN, second = EAPNACT)" % (at.name, st["cid"], finals))
                st["ep_pending"] = False
            else:
                at.cmd("AT+EAPNACT=0,%d" % st["cid"], 30)
            if st.get("ep_pending"):
                late = None
                for l in ep._lines(10):
                    if md.FINAL.match(l):
                        late = l
                        break
                    ep.urcs.append(l)
                md.say("[epdn] held AT+EPDN ifst 20 final after deactivation: %s" % (late or "none in 10 s"))
            for ch in (at, noti):
                ch.drain(1)
                for u in ch.urcs:
                    if re.match(r"\+(CGEV|EPDN|EIF)", u):
                        md.say("[%s] %s" % (ch.name, u))
            if st.get("if"):
                md.sh("resolvectl", "revert", st["if"])
                md.sh("ip", "addr", "flush", "dev", st["if"])
                md.sh("ip", "link", "set", st["if"], "down")
            if os.path.exists(STATE):
                os.unlink(STATE)
        if sys.argv[1] == "up":
            write_status("down")
        if MUX_CLOSE:
            m.close_down()
            m.raw_log(5)
            ok = False
            for _ in range(3):
                if "OK" in m.plain("AT", 3):
                    ok = True
                    break
                time.sleep(1)
            md.say("CMUX closed down (MUX_CLOSE=1); plain AT on %s afterwards: %s" %
                   (PORT, "OK" if ok else "NO ANSWER (modem restart needed for plain-AT tools)"))
        else:
            m.halt()
            md.say("CMUX session left open on %s (default; MUX_CLOSE=1 closes it). The next "
                   "mobile_mux run reuses it; plain-AT tools need a modem restart." % PORT)
    return rc


def na_ipadd(nwc, e):
    """Stock confirmIpAddOrDel answers an ipadd URC with
    AT+EIF=<id>, "ipadd", <addr_type>, "<addr>" (IPv4 only here)."""
    if e["addr"]:
        nwc.cmd('AT+EIF=%d, "ipadd", %d, "%s"' % (e["id"], e["type"] if e["type"] is not None else 1, e["addr"]), 10)
    else:
        md.say("ipadd URC without an IPv4 address (IPv6?): not answered: %s" % ",".join(e["raw"]))


def na_init(nwc):
    """What NetAgentService::init() sends on pttynwcmd at RIL start."""
    for c in NA_INIT:
        nwc.cmd(c, 10)          # prints "[nwcmd] <cmd> -> <final> | <body>"


def up(at, noti, nwc, nwu, ep, st, stop, m):
    at.ok("ATE0")
    _, b = at.cmd("AT+CFUN?")
    if any(re.search(r"\+CFUN:\s*0\b", l) for l in b):
        at.ok("AT+CFUN=4", 30)                       # SIM on, radio off
    for _ in range(30):
        _, b = at.cmd("AT+CPIN?", 5, quiet=True)
        if any("READY" in l for l in b):
            break
        time.sleep(1)
    else:
        md.say("SIM not READY on the SLOT=%s channel" % SLOT)
        return 1
    _, b = at.cmd("AT+CFUN?")
    if not any(re.search(r"\+CFUN:\s*1\b", l) for l in b):
        at.ok("AT+CFUN=1", 60)                       # radio on (transmits)
    at.ok("AT+EGTYPE=4")
    at.ok("AT+EAPNLOCK=1")
    at.ok('AT+EAPNSET="",1,"",""')
    at.ok('AT+EAPNSET="%s",2,"type=default,supl;%s"' % (md.APN, md.APN_OPTS))
    at.ok("AT+EAPNLOCK=0")
    at.ok("AT+ECNCFG=1,,,1,1,1")
    if md.IA:
        at.ok('AT+EIAAPN="%s",0,"IPV4V6","IPV4V6",0,"",""' % md.APN)
        at.ok("AT+EIAREG=1", 30)
    for _ in range(90):
        r = md.registered(at)
        if r:
            md.say("registered: " + r)
            break
        time.sleep(1)
    else:
        md.say("not registered after 90 s")
        return 1
    if STATUS_S > 0:
        at.cmd("AT+COPS=3,0", 5, quiet=True)        # operator as long name (format only, no reselection)
        write_status("registered", at)
    else:
        write_status("registered")
    for c in [x.strip() for x in os.environ.get("EXTRA_AT", "").split(";") if x.strip()]:
        if md.DENY.search(c) or at_refused(c) or not c.upper().startswith("AT"):
            md.say("EXTRA_AT: refusing %r" % c)
            continue
        at.cmd(c, 10)                                # run 19: e.g. AT+CSCON=1
    if DALLOW == "msim":
        at.ok("AT+EDALLOW=2,%s" % SLOT)
    elif DALLOW != "none":
        at.ok("AT+EDALLOW=1")
    if not at.ok('AT+EAPNACT=1,"%s","default",0' % md.APN, 60):
        md.say("EAPNACT failed")
        return 1
    st["mode"] = "eapn"
    u = at.wait_urc(r"\+CGEV:\s*ME PDN ACT\s+\d+", 5) or noti.wait_urc(r"\+CGEV:\s*ME PDN ACT\s+\d+", 3)
    if u:
        st["cid"] = int(re.search(r"ACT\s+(\d+)", u).group(1))
    # address first (run 16: answered right after EAPNACT)
    _, b = at.cmd('AT+EPDN=%d,"addr"' % st["cid"], 10)
    addr = None
    for l in b:
        a = re.findall(r'"(\d+\.\d+\.\d+\.\d+)"', l)
        if a:
            addr = a[0]
    # stock requestSetupDataCall: activatePdn -> AT+EPDN=<aid>,"ifst",20 (0x10|4).
    # Run 17: held until deactivation (then ERROR). Send it on its own DLCI,
    # not awaited, and serve every channel meanwhile.
    md.say("PDN active, cid %d, address %s; AT+EPDN ifst 20 (DLCI %d) and serving NetAgent" %
           (st["cid"], addr, DLCI["ep"]))
    ep.send('AT+EPDN=%d,"ifst",20' % st["cid"])
    st["ep_pending"] = True
    chans = [ep, at, noti, nwu, nwc] if ep is not at else [at, noti, nwu, nwc]
    eif, epdn, eapn_ifid, result, ifn = None, None, None, None, None
    end = time.time() + float(os.environ.get("EIF_WAIT_S", "40"))
    while time.time() < end and not stop["now"] and (result is None or (eif is None and epdn is None)):
        for ch in chans:
            parked = [u for u in ch.urcs if u.startswith("+EIF:")]
            for u in parked:
                ch.urcs.remove(u)
            for l in parked + list(ch._lines(0.1)):
                if ch is ep and md.FINAL.match(l):
                    result = l
                    st["ep_pending"] = False
                    md.say("[%s] AT+EPDN ifst 20 -> %s" % (ch.name, l))
                    continue
                if l.startswith("+EIF:"):
                    md.say("[%s] %s" % (ch.name, l))
                    e = parse_eif(l)
                    if e and e["ev"] in ("ifup", "ifchg") and eif is None:
                        eif = e
                        if e["addr"]:
                            addr = e["addr"]
                        ifn = "ccmni%d" % (e["id"] % 100)
                        bring_up(ifn, addr, [])
                        typ = e["type"] if e["type"] is not None else 1
                        # stock: configureNetworkInterface(UP) -> confirmInterfaceState
                        nwc.cmd('AT+EIF=%d, "ifst", "up", %d' % (e["id"], typ), 10)
                    elif e and e["ev"] == "ipadd":
                        na_ipadd(nwc, e)
                elif l.startswith("+EPDN:"):
                    md.say("[%s] %s" % (ch.name, l))
                    e = md.parse_epdn(l)
                    if e and e["ifid"] is not None and epdn is None:
                        epdn = e
                        if e["addr"]:
                            addr = addr or e["addr"]
                elif re.match(r"\+(CGEV|EAPNINFO|EWIFIPDNACT|CSCON|ELCE)", l):
                    md.say("[%s] %s" % (ch.name, l))
                    if l.startswith("+EAPNINFO:") and eapn_ifid is None:
                        eapn_ifid = parse_eapninfo_ifid(l)
                else:
                    ch.urcs.append(l)
    if result is None:
        for l in ep._lines(3):  # late reply
            if md.FINAL.match(l):
                result = l
                st["ep_pending"] = False
                md.say("[%s] AT+EPDN ifst 20 -> %s (late)" % (ep.name, l))
                break
            ep.urcs.append(l)
    if result is None:
        md.say("AT+EPDN ifst 20 still pending after the wait (DLCI %d stays reserved for it; continuing)" % DLCI["ep"])
    if not ifn:
        if epdn:
            ifn = "ccmni%d" % (epdn["ifid"] % 100)
            md.say("no +EIF; binding from +EPDN ifid %d" % epdn["ifid"])
        elif eapn_ifid is not None:
            ifn = "ccmni%d" % (eapn_ifid % 100)
            md.say("no +EIF/+EPDN; binding from +EAPNINFO ifid %d -> %s" % (eapn_ifid, ifn))
        else:
            ifn = os.environ.get("IFACE", "ccmni0")
            md.say("no interface id from the modem; using %s (IFACE=...). PDN left up" % ifn)
        bring_up(ifn, addr, [])
    st["if"] = ifn
    if result == "OK":
        ep.cmd('AT+EPDN=%d,"ifst",4' % st["cid"], 15)   # Volla: after the interface is configured
    _, b = at.cmd("AT+CGCONTRDP=%d" % st["cid"], 10)
    dns = md.parse_dns(b)
    if dns and md.sh("sh", "-c", "command -v resolvectl").returncode == 0:
        md.sh("resolvectl", "dns", ifn, *dns, check=True)
        md.sh("resolvectl", "default-route", ifn, "yes" if DNS_ROUTE else "no")
    md.say("bind: %s address %s dns %s (eif %s, epdn %s)" % (ifn, addr, ",".join(dns) or "none",
                                                          eif and eif["id"], epdn and epdn["ifid"]))
    json.dump({"if": ifn, "cid": st["cid"], "addr": addr, "dns": dns, "mode": "mux", "slot": SLOT,
               "eif": eif}, open(STATE, "w"))
    if VOICE_DLCI and st["opened"].get(VOICE_DLCI):
        st["voice"] = Voice(m, VOICE_DLCI)
        st["voice"].start()
    elif VOICE_DLCI:
        md.say("voice: DLCI %d did not open; no call control" % VOICE_DLCI)
    voice = st.get("voice")
    if PTY_DLCI and PTY_DLCI != VOICE_DLCI and st["opened"].get(PTY_DLCI):
        path = pty_bridge(m, PTY_DLCI, voice)
    else:
        path = "none (DLCI %d not open or used by voice)" % PTY_DLCI
    md.say("UP %s %s/32; serving NetAgent. Manual AT (same SIM, DLCI %d): %s (/run/mdmux-at). "
           "Stop with Ctrl-C or kill (deactivates; mux left open unless MUX_CLOSE=1)." % (ifn, addr, PTY_DLCI, path))
    last = time.time()
    st_last = 0
    while not stop["now"]:
        for ch in (nwu, noti, at, nwc):
            ch.drain(0.3)
        for l in (ep._lines(0.1) if ep is not at else []):
            md.say("[%s] %s" % (ep.name, l))
            if st["ep_pending"] and md.FINAL.match(l):
                st["ep_pending"] = False
                if l == "OK":
                    ep.cmd('AT+EPDN=%d,"ifst",4' % st["cid"], 15)
        for u in [x for ch in (nwu, noti, at, nwc) for x in ch.urcs if x.startswith("+EIF:")]:
            for ch in (nwu, noti, at, nwc):
                if u in ch.urcs:
                    ch.urcs.remove(u)
            md.say("nwurc: " + u)
            e = parse_eif(u)
            if e and e["ev"] in ("ifup", "ifchg"):
                if e["id"] % 100 != int(ifn[5:]):
                    md.say("+EIF for ccmni%d while %s is bound: configuring it too" % (e["id"] % 100, ifn))
                    bring_up("ccmni%d" % (e["id"] % 100), e["addr"], [])
                nwc.cmd('AT+EIF=%d, "ifst", "up", %d' % (e["id"], e["type"] if e["type"] is not None else 1), 10)
            elif e and e["ev"] == "ipadd":
                na_ipadd(nwc, e)
            elif e and e["ev"] == "ifdown" and e["id"] % 100 == int(ifn[5:]):
                st["lost"], st["lost_t"] = "+EIF ifdown", time.time()
                md.say("%s went down (+EIF ifdown)" % ifn)
        lost = None
        for ch in (noti, at, nwu):
            for u in ch.urcs:
                if voice and voice.feed_ussd_line(ch.name, u):
                    continue
                if voice and CALL_URC.match(u):
                    voice.feed(u)
        for ch in (noti, at, nwu):
            for u in ch.urcs:
                if re.match(r"\+CGEV:\s*(NW|ME)\s+PDN\s+DEACT\s+%d\b" % st["cid"], u) or \
                        re.match(r"\+CGEV:\s*NW\s+DETACH", u):
                    lost = u
            for u in ch.urcs[-5:]:
                if re.match(r"\+(EIF|EPDN|CGEV|EAPNINFO|CSCON|ELCE)", u):
                    md.say("[%s] %s" % (ch.name, u))
            ch.urcs.clear()
        if lost and not st.get("lost"):
            st["lost"] = lost
            st["lost_t"] = time.time()
            md.say("PDN lost (%s)" % lost)
        if st.get("lost") and voice and time.time() - st.get("lost_t", 0) < 5:
            pass                           # a call may be just starting (CSFB): look again shortly
        elif st.get("lost"):
            if voice and voice.active():
                if not st.get("deferred"):
                    st["deferred"] = True
                    md.say("a call is up: leaving after it ends")
            else:
                md.say("PDN lost (%s): leaving, so the service restarts" % st["lost"])
                return 4
        if STATUS_S <= 0 or (ep is at and st["ep_pending"]):
            if not st_last:     # no polling: one status without modem queries
                st_last = time.time()
                write_status("connected", None, ifn, addr)
        elif time.time() - st_last > STATUS_S:
            st_last = time.time()
            write_status("connected", at, ifn, addr)
        if time.time() - last > 30:
            last = time.time()
            r = md.sh("ip", "-s", "-o", "link", "show", ifn).stdout.split()
            md.say("alive; %s %s" % (ifn, " ".join(r[-30:]) if r else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
