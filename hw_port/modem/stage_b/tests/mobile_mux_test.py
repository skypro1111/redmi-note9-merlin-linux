#!/usr/bin/env python3
"""Offline test of mobile_mux.py against a fake CMUX modem on a pty (no phone).
Checks the 27.010 framing (FCS, SABM/UA, UIH, MSC, CLD), DLCI routing (SIM2 cmd 8,
noti 7, at 9, epdn 10, NetAgent 45/44), the stock NetAgent init on DLCI 45 before
EAPNACT, CFUN=4 before CPIN, +EIF ifup on DLCI 44 -> ccmni<id%100>, the ifst
answer on DLCI 45 (no unsolicited ipadd), reuse of an open CMUX session, the
mux left open by default, MUX_CLOSE=1, and deactivation on SIGTERM.
Fake modem = run-17 behaviour: AT+EPDN ifst 20 is held; without AT+EIFCONFIG=3
on DLCI 45 no +EIF comes and the held command ends with ERROR at deactivation
(EAPNACT=0 itself answers OK). With it, +EIF -> answer -> +EPDN new + OK is the
hypothesis under test, so the up/EIF part shows self-consistency only."""
import os, pty, re, signal, subprocess, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import mobile_mux as mm  # noqa: E402

bad = 0


def check(name, cond):
    global bad
    print(("ok   " if cond else "FAIL ") + name)
    bad += 0 if cond else 1


# known vector: 27.010 example SABM on DLCI 0 = F9 03 3F 01 1C F9
check("FCS of SABM dlci0 = 0x1C", mm.fcs(bytes([0x03, 0x3F, 0x01])) == 0x1C)


class _M:
    def __init__(self):
        self.q = {}

    def L(self, s):
        pass

    def send(self, d, b):
        pass


_m = _M()
_c = mm.Chan(_m, 45, "nwcmd")
_c.q.put((mm.UIH, b'\r\n+EIF: 1102, ifup, 1, "10.0.0.3"\r\n\r\nOK\r\n'))
_r, _b = _c.cmd('AT+EIF=1101, "ifst", "up", 1', 2, quiet=True)
check("Chan.cmd: +EIF URC during AT+EIF= is kept as URC, not body", _r == "OK" and not _b and
      _c.urcs == ['+EIF: 1102, ifup, 1, "10.0.0.3"'])


_c2 = mm.Chan(_m, 8, "sim2")
_c2.q.put((mm.UIH, b'\r\n+CSQ: 20,99\r\n\r\nOK\r\n\r\n+COPS: 0,0,"Test Op",7\r\n\r\nOK\r\n'
                    b'\r\n+CEREG: 2,1,"1A2B","01234ABCD",7\r\n\r\nOK\r\n'))
_s = mm.read_status(_c2)
check("read_status: CSQ 20 -> -73 dBm 64 %, LTE, operator, home; no cell id kept",
      _s["dbm"] == -73 and _s["quality"] == 64 and _s["act"] == "lte" and _s["act_mm"] == 16384 and
      _s["operator"] == "Test Op" and _s["reg"] == 1 and "1A2B" not in str(_s))


_bad_at = ["ATD112;", "AT D112;", "ATE0D112;", "AT+CMEE=1;D112;", "atd 1 1 2;", "ATDE112;", "ATDER112;",
           "ATDT0671234567;", "ATDL;", "ATD>1;", "ATD*100#;", "ATD101;", "ATDP911", "ATS0=0D112;", "AT&FD112;"]
_ok_at = ["AT+CSQ", "ATD+380671234567;", "ATE0", "AT+EDALLOW=1", "AT+CGDCONT?", "ATH", "ATA", "ATS0=0",
          "AT+CMOD=0", "AT&F", "ATI"]
check("at_refused: emergency/short/ATDE/chained/modifier dial forms refused",
      all(mm.at_refused(x) for x in _bad_at))
check("at_refused: normal AT and a full number pass", not any(mm.at_refused(x) for x in _ok_at))
check("mask_call: ATD, quoted numbers, VTS masked (7-digit too)",
      "5551234" not in mm.mask_call('ATD5551234; +CLCC: 1,0,2,0,0,"5551234",129 AT+VTS=7') and
      "VTS=<tone>" in mm.mask_call("AT+VTS=7"))


_u = "Меню: 1 Баланс".encode("utf-16-be").hex().upper()
check("ussd_text: GSM7 text as is, dcs 72 UCS2 hex, 0x11 language skip, 8-bit hex, CSCS UCS2 -> hex for dcs 15",
      mm.ussd_text("Balance 5.00", 15) == "Balance 5.00" and mm.ussd_text(_u, 72) == "Меню: 1 Баланс" and
      mm.ussd_text("656E" + _u, 0x11) == "Меню: 1 Баланс" and mm.ussd_text("48690A", 0x44) == "Hi\n" and
      mm.ussd_text("20241231", 15) == "20241231" and mm.ussd_text(_u, 15, "UCS2") == "Меню: 1 Баланс")
check("ussd_refused: *100#, *101#, *112#, menu codes pass; *#06#, PIN, barring, numbers refused",
      not any(mm.ussd_refused(x) for x in ("*100#", "*101#", "*112#", "*111*2#", "#100#", "**21*+380671234567#")) and
      all(mm.ussd_refused(x) for x in ("*#06#", "**04*1234*5678*5678#", "**03*330*1111*2222*2222#", "**042*1#", "*33*0000#", "#331#",
                                       "112", "*100", "ATD*100#", '*100#"')))
check("+EAIC parse: call id and seq no", mm.EAIC_RE.match('+EAIC: 1,"+380671112233",145,0,7').group(1, 5) == ("1", "7"))


class Fake:
    def __init__(self, master, mux=False, refuse=(), drop=False):
        self.fd = master
        self.drop = drop
        self.csq = 0
        self.refuse = refuse
        self.mux = mux
        self.eifcfg = False
        self.held = False
        self.buf = b""
        self.log = []          # (dlci, text) commands received
        self.opened = []
        self.ctl = []
        self.cfun = 0
        self.cld = False
        self.vcalls = []
        self.approved = []
        self.pending_mt = ""

    def w(self, b):
        os.write(self.fd, b)

    def frame(self, dlci, ctrl, data=b"", cr=1):
        addr = (dlci << 2) | (cr << 1) | 1
        n = len(data)
        ln = bytes([(n << 1) | 1]) if n < 128 else bytes([(n << 1) & 0xFE, n >> 7])
        hdr = bytes([addr, ctrl]) + ln
        self.w(b"\xF9" + hdr + data + bytes([mm.fcs(hdr)]) + b"\xF9")

    def reply(self, dlci, txt):
        self.frame(dlci, mm.UIH, ("\r\n" + txt + "\r\n").encode(), cr=0)

    def at(self, dlci, c):
        self.log.append((dlci, c))
        if c == "AT+CFUN?":
            return "+CFUN: %d\r\n\r\nOK" % self.cfun
        if c.startswith("AT+CFUN="):
            self.cfun = int(c[-1])
            return "OK"
        if c == "AT+CPIN?":
            return "+CPIN: READY\r\n\r\nOK" if self.cfun >= 4 and dlci == 8 else "+CME ERROR: 14"
        if c == "AT+CEREG?":
            return "+CEREG: 0,1\r\n\r\nOK"
        if c.startswith("AT+EIFCONFIG=") and dlci == 45:
            self.eifcfg = c == "AT+EIFCONFIG=3"
            return "OK"
        if c.startswith("AT+EAPNACT=1"):
            self.frame(8, mm.UIH, b"\r\nOK\r\n\r\n+CGEV: ME PDN ACT 0\r\n", cr=0)
            return None
        if c.startswith("AT+EAPNACT=0"):
            if self.held:          # run 17: the held EPDN ends with ERROR
                self.held = False
                self.reply(8 if 10 in self.refuse else 10, "ERROR")
            self.frame(8, mm.UIH, b"\r\n+CGEV: ME PDN DEACT 0\r\n\r\nOK\r\n", cr=0)
            return None
        if c == 'AT+EPDN=0,"ifst",20':
            self.held = True       # run 17: no answer while NetAgent is silent
            if self.eifcfg:        # hypothesis: registered NetAgent gets +EIF
                self.frame(44, mm.UIH, b'\r\n+EIF: 1101, ifup, 1, "10.217.1.2"\r\n', cr=0)
            return None
        if c.startswith('AT+EIF=1101, "ifst", "up"') and self.held:
            self.held = False
            self.reply(45, "OK")
            self.frame(10, mm.UIH, b'\r\n+EPDN: 0, "new", 1, 1101, 0, 1, "10.217.1.2"\r\n\r\nOK\r\n', cr=0)
            return None
        if c == 'AT+EPDN=0,"addr"':
            return '+EPDN: 0,"addr",1,"10.217.1.2"\r\n\r\nOK'
        if c.startswith("AT+CGCONTRDP=0"):
            return '+CGCONTRDP: 0,5,"internet","","","81.30.1.1","81.30.1.2","","",0,,0,,\r\n\r\nOK'
        if c == "AT+CSQ":
            self.csq += 1
            if self.drop and self.csq == 3:   # the network drops the PDN while serving
                self.frame(7, mm.UIH, b"\r\n+CGEV: NW PDN DEACT 0\r\n", cr=0)
            return "+CSQ: 20,99\r\n\r\nOK"
        if c == "AT+COPS?":
            return '+COPS: 0,0,"Test Op",7\r\n\r\nOK'
        if c == "ATI":
            return "MTK2\r\n123456789012345\r\n\r\nOK"
        if c.startswith("AT+CUSD=1,"):
            code = c.split('"')[1]
            if code == "*200#":
                return "ERROR"                   # -> the stock AT+ECUSD way
            ans = {"*100#": '+CUSD: 0,"Balance 12.50 UAH, tel 380671234567",15',
                   "*111#": '+CUSD: 1,"%s",72' % "Меню: 1 Баланс".encode("utf-16-be").hex().upper(),
                   "1": '+CUSD: 2,"Bye",15'}.get(code, "+CUSD: 4")
            threading.Timer(0.3, lambda: self.frame(7, mm.UIH, ("\r\n%s\r\n" % ans).encode(), cr=0)).start()
            return "OK"
        if c.startswith("AT+ECUSD=2,1,"):
            code = bytes.fromhex(c.split('"')[1]).decode("utf-16-be")
            ans = '+CUSD: 0,"%s",15' % ("Code %s ok" % code).encode("utf-16-be").hex().upper()
            threading.Timer(0.3, lambda: self.frame(9, mm.UIH, ("\r\n%s\r\n" % ans).encode(), cr=0)).start()
            return "OK"
        if c.startswith("AT+EAIC=0,"):
            self.approved.append(c)
            num = self.pending_mt
            self.vcalls = [{"idx": 1, "dir": 1, "stat": 4, "num": num}]
            threading.Timer(0.2, lambda: self.frame(7, mm.UIH, ('\r\nRING\r\n\r\n+CLIP: "%s",145,"",0,"",0\r\n' % num).encode(), cr=0)).start()
            return "OK"
        if c == "AT+CLCC":
            for v in self.vcalls:       # MO: dialing -> alerting -> active, one step per poll
                if v["dir"] == 0 and v["stat"] in (2, 3):
                    v["stat"] = {2: 3, 3: 0}[v["stat"]]
            return "".join('+CLCC: %d,%d,%d,0,0,"%s",145\r\n' % (v["idx"], v["dir"], v["stat"], v["num"])
                           for v in self.vcalls) + "\r\nOK"
        if c.startswith("ATD"):
            self.vcalls = [{"idx": 1, "dir": 0, "stat": 2, "num": c[3:].rstrip(";")}]
            return "OK"
        if c == "ATA":
            for v in self.vcalls:
                v["stat"] = 0
            return "OK"
        if c == "ATH":
            self.vcalls = []
            return "OK"
        return "OK"

    def incoming_eaic(self, num):
        """MTK: +EAIC first; RING/+CLIP only after AT+EAIC=0,<id>,<seq>."""
        self.pending_mt = num
        self.frame(7, mm.UIH, ('\r\n+EAIC: 1,"%s",145,0,7\r\n' % num).encode(), cr=0)

    def incoming(self, num):
        self.vcalls = [{"idx": 1, "dir": 1, "stat": 4, "num": num}]
        self.frame(7, mm.UIH, ('\r\nRING\r\n\r\n+CLIP: "%s",145,"",0,"",0\r\n' % num).encode(), cr=0)

    def remote_hangup(self):
        self.vcalls = []
        self.frame(7, mm.UIH, b"\r\nNO CARRIER\r\n", cr=0)

    def run(self):
        while True:
            try:
                d = os.read(self.fd, 4096)
            except OSError:
                return
            if not d:
                return
            if not self.mux:
                self.buf += d
                while b"\r" in self.buf:
                    line, self.buf = self.buf.split(b"\r", 1)
                    c = line.decode().strip()
                    if not c:
                        continue
                    self.log.append((-1, c))
                    if c.startswith("AT+CMUX="):
                        self.w(b"\r\nOK\r\n")
                        self.mux = True
                        self.buf = b""
                        break
                    self.w(b"\r\nOK\r\n")
                if self.mux and self.buf:
                    pass
                continue
            self.buf += d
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
            addr, ctrl, l0 = b[1], b[2], b[3]
            n, h = (l0 >> 1, 4) if l0 & 1 else ((l0 >> 1) | (b[4] << 7), 5)
            if len(b) < h + n + 2:
                break
            data = b[h:h + n]
            if b[h + n] != mm.fcs(b[1:h]):
                self.ctl.append("BADFCS")
            b = b[h + n + 2:]
            dlci, c = addr >> 2, ctrl & ~mm.PF
            if c == mm.SABM and dlci in self.refuse:
                self.frame(dlci, mm.DM | mm.PF, cr=1)
            elif c == mm.SABM:
                self.opened.append(dlci)
                self.frame(dlci, mm.UA | mm.PF, cr=1)
            elif c == mm.UIH and dlci == 0:
                self.ctl.append(data.hex())
                if data[:1] == b"\xC3":
                    self.cld = True
                    self.mux = False
            elif c == mm.UIH:
                for cmdl in data.decode().split("\r"):
                    if cmdl.strip():
                        r = self.at(dlci, cmdl.strip())
                        if r:
                            self.reply(dlci, r)
        self.buf = b


def run(args, env, until=None, mux=False, refuse=(), drop=False):
    master, slave = pty.openpty()
    f = Fake(master, mux, refuse, drop)
    threading.Thread(target=f.run, daemon=True).start()
    e = dict(os.environ, PORT=os.ttyname(slave), **env)
    p = subprocess.Popen([sys.executable, os.path.join(HERE, "..", "mobile_mux.py")] + args,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=e)
    out = ""
    t0 = time.time()
    while time.time() - t0 < 90:
        line = p.stdout.readline()
        if not line:
            break
        out += line
        if until and until in line:
            time.sleep(1)
            p.send_signal(signal.SIGTERM)
            until = None
    out += p.stdout.read() or ""
    p.wait(timeout=60)
    return p.returncode, out, f


with tempfile.TemporaryDirectory() as d:
    binp = os.path.join(d, "bin")
    os.mkdir(binp)
    calls = os.path.join(d, "calls")
    for tool in ("ip", "resolvectl"):
        p = os.path.join(binp, tool)
        open(p, "w").write("#!/bin/sh\necho %s \"$@\" >> %s\n" % (tool, calls))
        os.chmod(p, 0o755)
    env = {"MD_RUN": d, "MD_LOGDIR": os.path.join(d, "runs"), "PATH": binp + ":" + os.environ["PATH"]}

    rc, out, f = run(["up"], env)
    check("up refused without rf consent", rc == 2 and not f.log)

    rc, out, f = run(["probe"], dict(env, PROBE_S="2"))
    check("probe: AT+CMUX=0,0,5,512 sent in plain mode", (-1, "AT+CMUX=0,0,5,512") in f.log)
    check("probe: SABM on 0, 8, 7, 9, 10, 45, 44", all(x in f.opened for x in (0, 8, 7, 9, 10, 45, 44)))
    check("probe: MSC sent for DLCI 8 (e3 05 23 8d)", "e305238d" in f.ctl)
    check("probe: no FCS errors", "BADFCS" not in f.ctl)
    nw = [c for dl, c in f.log if dl == 45]
    check("probe: stock NetAgent init on DLCI 45 in order",
          nw[:3] == ["AT+EIFCONFIG=3", "AT+ENAPTRCONFIG=1", "AT+EIPSPI?"])
    check("probe: mux left open by default (no CLD)", not f.cld and "left open" in out)
    check("probe: ATI digits masked", "123456789012345" not in out)

    rc, out, f = run(["probe"], dict(env, PROBE_S="1", NA_INIT="eif"), mux=True)
    check("reuse: open session reused, no AT+CMUX", "session reused" in out and
          not any(c.startswith("AT+CMUX") for _, c in f.log) and 0 in f.opened)
    check("reuse: NA_INIT=eif sends only EIFCONFIG=3", [c for dl, c in f.log if dl == 45][:1] == ["AT+EIFCONFIG=3"]
          and "AT+ENAPTRCONFIG=1" not in [c for _, c in f.log])

    rc, out, f = run(["probe"], dict(env, PROBE_S="1", MUX_CLOSE="1"))
    check("MUX_CLOSE=1: CLD sent and reported", f.cld and "closed down (MUX_CLOSE=1)" in out)

    open(os.path.join(d, "modem-rf-consent"), "w").close()
    rc, out, f = run(["up"], env, until="serving NetAgent")
    print(out[-2500:])
    cmds = [c for dl, c in f.log if dl == 8]
    allc = [c for dl, c in f.log]
    check("CFUN=4 before CPIN READY, then CFUN=1", "AT+CFUN=4" in cmds and cmds.index("AT+CFUN=4") < cmds.index("AT+CFUN=1"))
    check("data commands on SIM2 DLCI 8", 'AT+EAPNACT=1,"internet","default",0' in cmds and "AT+EDALLOW=1" in cmds)
    check("EIFCONFIG=3 on DLCI 45 before EAPNACT", (45, "AT+EIFCONFIG=3") in f.log and
          allc.index("AT+EIFCONFIG=3") < allc.index('AT+EAPNACT=1,"internet","default",0'))
    ep = [c for dl, c in f.log if dl == 10]
    check("EPDN ifst 20 then ifst 4 on DLCI 10", ep[:2] == ['AT+EPDN=0,"ifst",20', 'AT+EPDN=0,"ifst",4'])
    check("held EPDN reply arrived (OK after the NetAgent answer)", "AT+EPDN ifst 20 -> OK" in out)
    nw = [c for dl, c in f.log if dl == 45]
    check("NetAgent answers ifst up on DLCI 45, no unsolicited ipadd",
          'AT+EIF=1101, "ifst", "up", 1' in nw and not any("ipadd" in c for c in nw))
    cl = open(calls).read()
    check("+EIF 1101 -> ccmni1 /32 + route + dns", "ip addr add 10.217.1.2/32 dev ccmni1" in cl and
          "ip route replace default dev ccmni1 metric 700" in cl and "resolvectl dns ccmni1 81.30.1.1 81.30.1.2" in cl)
    check("SIGTERM: EAPNACT=0,0 OK, ccmni down, mux left open", "AT+EAPNACT=0,0 -> OK" in out and
          "ip link set ccmni1 down" in cl and not f.cld)
    check("rc 0", rc == 0)

    os.unlink(calls)
    rc, out, f = run(["up"], dict(env, NA_INIT="none", DALLOW="msim", EIF_WAIT_S="3"), until="serving NetAgent")
    print(out[-1500:])
    cmds = [c for dl, c in f.log if dl == 8]
    check("NA_INIT=none: nothing on DLCI 45 before EAPNACT; DALLOW=msim -> AT+EDALLOW=2,2",
          not [c for dl, c in f.log if dl == 45] and "AT+EDALLOW=2,2" in cmds and "AT+EDALLOW=1" not in cmds)
    check("run-17 case: EPDN held, bound to IFACE default ccmni0", "still pending" in out and
          "ip addr add 10.217.1.2/32 dev ccmni0" in open(calls).read())
    check("run-17 case: EAPNACT=0,0 -> OK, held EPDN final ERROR reported separately",
          "AT+EAPNACT=0,0 -> OK" in out and "held AT+EPDN ifst 20 final after deactivation: ERROR" in out)
    check("run-17 case: no ifst 4 after a held EPDN", 'AT+EPDN=0,"ifst",4' not in [c for _, c in f.log])

    rc, out, f = run(["up"], dict(env, NA_INIT="none", EIF_WAIT_S="2", EXTRA_DLCI="6,27",
                                          EXTRA_AT="AT+CSCON=1; AT+CGSN ;AT+ELCE?"),
                     until="serving NetAgent", refuse=(10,))
    print(out[-1200:])
    check("DLCI 10 refused: loud warning, EPDN ifst 20 on DLCI 8", "did not open" in out and
          (8, 'AT+EPDN=0,"ifst",20') in f.log)
    check("DLCI 10 refused: teardown reports both finals (held ERROR, EAPNACT OK)",
          "finals ['ERROR', 'OK']" in out)
    check("EXTRA_DLCI=6,27 opened", 6 in f.opened and 27 in f.opened)
    allc = [c for _, c in f.log]
    check("EXTRA_AT: CSCON=1 and ELCE? sent before EAPNACT, CGSN refused",
          "AT+CSCON=1" in allc and "AT+ELCE?" in allc and "AT+CGSN" not in allc and "refusing" in out and
          allc.index("AT+CSCON=1") < allc.index('AT+EAPNACT=1,"internet","default",0'))

    os.unlink(calls)
    stat = os.path.join(d, "mobile-data.status")
    rc, out, f = run(["up"], dict(env, STATUS_S="1", DNS_ROUTE="0", EIF_WAIT_S="3"), drop=True)
    print(out[-1200:])
    import json as _j
    sj = _j.load(open(stat))
    check("PDN drop: +CGEV NW PDN DEACT 0 -> rc 4 after deactivation", rc == 4 and "PDN lost" in out and
          "AT+EAPNACT=0,0 -> OK" in out)
    check("status: COPS format set, CSQ/COPS read, file says down at the end",
          "AT+COPS=3,0" in [c for _, c in f.log] and sj["state"] == "down")
    check("DNS_ROUTE=0: resolvectl default-route no", "resolvectl default-route ccmni1 no" in open(calls).read())

    rc, out, f = run(["up"], dict(env, STATUS_S="0", EIF_WAIT_S="2"), until="serving NetAgent")
    allc = [c for _, c in f.log]
    check("STATUS_S=0: no CSQ/COPS queries", not any(c in ("AT+CSQ", "AT+COPS?", "AT+COPS=3,0") for c in allc) and rc == 0)

    # ---- voice (run 20): socket protocol, CLCC state, emergency refusal, masking, deferral
    import json as _j, socket as _so
    os.unlink(calls)
    master, slave = pty.openpty()
    f = Fake(master)
    threading.Thread(target=f.run, daemon=True).start()
    e = dict(os.environ, PORT=os.ttyname(slave), **dict(env, EIF_WAIT_S="2", STATUS_S="0", VOICE_IDLE_S="1"))
    p = subprocess.Popen([sys.executable, os.path.join(HERE, "..", "mobile_mux.py"), "up"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=e)
    vout = []
    threading.Thread(target=lambda: [vout.append(l) for l in p.stdout], daemon=True).start()
    sock = os.path.join(d, "mdmux-voice.sock")
    t0 = time.time()
    while time.time() - t0 < 40 and not any(l.startswith("mobile-data: UP ") for l in vout):
        time.sleep(0.2)
    time.sleep(1)
    check("voice: DLCI 9 and pty DLCI 6 opened", 9 in f.opened and 6 in f.opened and os.path.exists(sock))
    if not os.path.exists(sock):
        print("".join(vout)[-3000:])
    vs = _so.socket(_so.AF_UNIX, _so.SOCK_STREAM)
    vs.connect(sock)
    vs.settimeout(15)
    rf = vs.makefile("r")
    evs = []

    def req(o):
        vs.sendall((_j.dumps(o) + "\n").encode())
        while True:
            m = _j.loads(rf.readline())
            if m.get("id") == o["id"]:
                return m
            evs.append(m)

    def wait_ev(pred, t=10):
        end = time.time() + t
        while time.time() < end:
            for m in evs:
                if pred(m):
                    evs.remove(m)
                    return m
            try:
                vs.settimeout(max(0.1, end - time.time()))
                evs.append(_j.loads(rf.readline()))
            except (OSError, ValueError):
                pass
        return None

    init = [c for dl, c in f.log if dl == 9]
    check("voice init on DLCI 9: stock call setup incl. CLIP, CRC, CCWA, ECPI, EAIC=2",
          all(x in init for x in ("AT+CLIP=1", "AT+CRC=1", "AT+CCWA=1", "ATS0=0", "AT+ECPI=4294967295",
                                  "AT+EAIC=2")))
    refused = [req({"id": i, "op": "dial", "number": n}) for i, n in
               enumerate(("112", "911", "+112", "101", "*100#", "12345", "0112"), 1)]
    check("voice: emergency / short / MMI numbers refused, nothing dialled",
          all(not r["ok"] for r in refused) and not any(c.startswith("ATD") for _, c in f.log))
    r = req({"id": 20, "op": "dial", "number": "+380 67 123-45-67"})
    check("voice: dial -> ATD+380671234567; on DLCI 9", r["ok"] and (9, "ATD+380671234567;") in f.log)
    ev = wait_ev(lambda m: m.get("ev") == "calls" and any(c["stat"] == 0 for c in m["calls"]))
    check("voice: CLCC poll drives MO dialing -> alerting -> active", ev is not None and
          ev["calls"][0]["dir"] == 0 and ev["calls"][0]["number"] == "+380671234567")
    r = req({"id": 21, "op": "dtmf", "tones": "1#"})
    check("voice: DTMF -> AT+VTS=1, AT+VTS=#", r["ok"] and (9, "AT+VTS=1") in f.log and (9, "AT+VTS=#") in f.log)
    f.frame(7, mm.UIH, b"\r\n+CGEV: NW PDN DEACT 0\r\n", cr=0)
    time.sleep(7)
    check("voice: PDN loss during a call is deferred", p.poll() is None and
          any("leaving after it ends" in l for l in vout))
    r = req({"id": 22, "op": "hangup", "idx": 1})
    check("voice: hangup -> ATH, call ended", r["ok"] and (9, "ATH") in f.log and r["calls"] == [])
    p.wait(timeout=40)
    check("voice: deferred PDN loss -> rc 4 after the call", p.returncode == 4)
    vs.close()
    out = "".join(vout)
    logs = "".join(open(os.path.join(d, "runs", x)).read() for x in os.listdir(os.path.join(d, "runs")))
    check("voice: number never in full in stdout or mux log", "1234567" not in out + logs and
          "<num..67>" in logs)

    # incoming call + pty refusal
    master, slave = pty.openpty()
    f = Fake(master, mux=True)
    threading.Thread(target=f.run, daemon=True).start()
    e["PORT"] = os.ttyname(slave)
    p = subprocess.Popen([sys.executable, os.path.join(HERE, "..", "mobile_mux.py"), "up"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=e)
    vout = []
    threading.Thread(target=lambda: [vout.append(l) for l in p.stdout], daemon=True).start()
    t0 = time.time()
    while time.time() - t0 < 40 and not any(l.startswith("mobile-data: UP ") for l in vout):
        time.sleep(0.2)
    time.sleep(1)
    vs = _so.socket(_so.AF_UNIX, _so.SOCK_STREAM)
    vs.connect(sock)
    rf = vs.makefile("r")
    evs = []
    f.incoming("+380671112233")
    ev = wait_ev(lambda m: m.get("ev") == "calls" and m["calls"] and m["calls"][0]["stat"] == 4)
    check("voice: RING/+CLIP on DLCI 7 -> incoming call (dir 1, stat 4, number for the shim)",
          ev is not None and ev["calls"][0]["dir"] == 1 and ev["calls"][0]["number"] == "+380671112233")
    r = req({"id": 30, "op": "answer"})
    check("voice: answer -> ATA, active", r["ok"] and (9, "ATA") in f.log and r["calls"][0]["stat"] == 0)
    f.remote_hangup()
    ev = wait_ev(lambda m: m.get("ev") == "calls" and m.get("ended"))
    check("voice: NO CARRIER -> ended", ev is not None and ev["calls"] == [] and ev["ended"][0]["idx"] == 1)
    # MTK approval: +EAIC -> AT+EAIC=0,<id>,<seq> -> RING
    f.incoming_eaic("+380671112244")
    ev = wait_ev(lambda m: m.get("ev") == "calls" and m["calls"] and m["calls"][0]["stat"] == 4)
    check("voice: +EAIC on DLCI 7 -> AT+EAIC=0,1,7 on DLCI 9 -> incoming call listed",
          ev is not None and f.approved == ["AT+EAIC=0,1,7"] and (9, "AT+EAIC=0,1,7") in f.log)
    r = req({"id": 31, "op": "hangup", "idx": 1})
    # USSD
    r = req({"id": 40, "op": "ussd_initiate", "command": "*100#"})
    check("ussd: *100# -> AT+CUSD=1,\"*100#\",15, reply from +CUSD on DLCI 7, state idle",
          r["ok"] and r["reply"].startswith("Balance 12.50") and r["state"] == 1 and
          (9, 'AT+CUSD=1,"*100#",15') in f.log)
    r = req({"id": 41, "op": "ussd_initiate", "command": "*111#"})
    check("ussd: menu (+CUSD: 1, dcs 72 UCS2) -> decoded, state user-response",
          r["ok"] and r["reply"] == "Меню: 1 Баланс" and r["state"] == 3)
    r = req({"id": 42, "op": "ussd_respond", "response": "1"})
    check("ussd: respond -> +CUSD: 2 -> idle", r["ok"] and r["reply"] == "Bye" and r["state"] == 1)
    r = req({"id": 43, "op": "ussd_initiate", "command": "*200#"})
    check("ussd: AT+CUSD ERROR -> CSCS UCS2 + AT+ECUSD=2,1,<hex>,72 fallback, decoded, CSCS back to GSM",
          r["ok"] and r["reply"] == "Code *200# ok" and
          any(c.startswith('AT+ECUSD=2,1,"002A') for _, c in f.log) and
          [c for _, c in f.log if c.startswith("AT+CSCS")][-1] == 'AT+CSCS="GSM"')
    r = req({"id": 44, "op": "ussd_initiate", "command": "*#06#"})
    r2 = req({"id": 45, "op": "ussd_respond", "response": "1"})
    check("ussd: *#06# refused, respond without a session refused, nothing sent",
          not r["ok"] and not r2["ok"] and not any("*#06#" in c for _, c in f.log))
    f.frame(7, mm.UIH, b'\r\n+CUSD: 0,"Promo 380671234567",15\r\n', cr=0)
    ev = wait_ev(lambda m: m.get("ev") == "ussd")
    check("ussd: network-initiated +CUSD -> ussd event", ev is not None and ev["text"].startswith("Promo")
          and ev["state"] == 1)
    ptyp = [re.search(r"DLCI 6\): (\S+)", l) for l in vout]
    ptyp = [x.group(1) for x in ptyp if x]
    ok = False
    if ptyp:
        fd = os.open(ptyp[0], os.O_RDWR | os.O_NOCTTY)
        os.write(fd, b"ATD112;\r")
        time.sleep(1)
        ans = os.read(fd, 4096).decode(errors="replace")
        os.write(fd, b"AT+CSQ\r")
        time.sleep(1)
        ok = "refused" in ans and not any(c.startswith("ATD") for _, c in f.log) and (6, "AT+CSQ") in f.log
        os.close(fd)
    check("pty (DLCI 6): ATD112; refused, other AT passes", ok)
    p.send_signal(signal.SIGTERM)
    p.wait(timeout=40)
    out = "".join(vout)
    logs = "".join(open(os.path.join(d, "runs", x)).read() for x in os.listdir(os.path.join(d, "runs")))
    check("voice: incoming number never in full in stdout or log", "1112233" not in out + logs and
          "1112244" not in out + logs)
    check("ussd: reply texts not on stdout (journal); numbers in them masked in the mux log too",
          "Balance 12.50" not in out and "Promo" not in out and "380671234567" not in out + logs)

    # SIGTERM with a call up: hung up before the PDN teardown, socket clients closed
    master, slave = pty.openpty()
    f = Fake(master, mux=True)
    threading.Thread(target=f.run, daemon=True).start()
    e["PORT"] = os.ttyname(slave)
    p = subprocess.Popen([sys.executable, os.path.join(HERE, "..", "mobile_mux.py"), "up"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=e)
    vout = []
    threading.Thread(target=lambda: [vout.append(l) for l in p.stdout], daemon=True).start()
    t0 = time.time()
    while time.time() - t0 < 40 and not any(l.startswith("mobile-data: UP ") for l in vout):
        time.sleep(0.2)
    time.sleep(1)
    vs = _so.socket(_so.AF_UNIX, _so.SOCK_STREAM)
    vs.connect(sock)
    rf = vs.makefile("r")
    evs = []
    f.incoming("+380671112233")
    req({"id": 40, "op": "answer"})
    p.send_signal(signal.SIGTERM)
    p.wait(timeout=60)
    allc = [c for _, c in f.log]
    vs.settimeout(2)
    try:
        rest = rf.read()              # returns only at EOF (server closed the client)
        closed = '"ended"' in rest or rest == ""
    except OSError:
        closed = False
    if "ATH" not in allc or not closed:
        print("".join(vout)[-2500:], allc[-12:], closed)
    check("voice: SIGTERM with a call up -> ATH before EAPNACT=0, clients closed",
          "ATH" in allc and allc.index("ATH") < allc.index("AT+EAPNACT=0,0") and closed)

print("RESULT mobile_mux_test=%s bad=%d" % ("PASS" if bad == 0 else "FAIL", bad))
sys.exit(1 if bad else 0)
