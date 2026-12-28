#!/usr/bin/env python3
"""mobile_data.py up|down|status|test  - LTE data on ccmniN without ModemManager.

MOLY (this modem's firmware) binds a PDN to a ccmni interface only through its
own sequence (taken from the zinwa-q25-linux ModemManager plugin, MT6789/MOLY):
  AT+EAPNLOCK=1, AT+EAPNSET="",1,"","", AT+EAPNSET="<apn>",2,"type=default,...",
  AT+EAPNLOCK=0, AT+ECNCFG=1,,,1,1,1   [optional attach APN: AT+EIAAPN, AT+EIAREG=1]
  AT+EDALLOW=1
  AT+EAPNACT=1,"<apn>","default",0     -> URC +EIF: <id>,"ifup",3,"<ipv4>",...
  AT+EIF=<id>,"ifst","up",3            (the AP acknowledges: interface is up)
  AT+CGCONTRDP                         -> DNS
  interface = ccmni<id % 100>, address <ipv4>/32, MTU 1400, raw IP (no ARP).
Plain AT+CGACT activates a PDN but never binds it (run 15: TX counted, 0 RX).
If EAPNACT is refused, MODE=cgact tries CGDCONT/CGACT and still waits for +EIF.

Environment: APN (default "internet"), SLOT (2 = AT+ESUO=5, 1 = AT+ESUO=4;
default 2: the card is in slot 2), PORT (/dev/ttyC0), IA=1 also sets the attach
APN (EIAAPN/EIAREG, re-attaches), METRIC (default route metric, default 700, so
Wi-Fi/Ethernet stay preferred; ROUTE=0 adds no default route), MODE=eapn|cgact.

Safety: "up" and "test" turn the radio on / send data and need
/run/modem-rf-consent. Identity commands (CGSN, CIMI, CCID, ...) are never
sent, every digit run of 9+ is masked before printing. One user at a time
(/run/mobile-data.lock); nothing else may read the AT port meanwhile.
"""
import fcntl, json, os, re, select, subprocess, sys, time

PORT = os.environ.get("PORT", "/dev/ttyC0")
APN = os.environ.get("APN", "internet")
SLOT = os.environ.get("SLOT", "2")
MODE = os.environ.get("MODE", "eapn")
IA = os.environ.get("IA", "0") == "1"
METRIC = os.environ.get("METRIC", "700")
ROUTE = os.environ.get("ROUTE", "1") == "1"
RUN = os.environ.get("MD_RUN", "/run")  # tests only
STATE = RUN + "/mobile-data.state"
DENY = re.compile(r"CGSN|CIMI|CCID|ICCID|EGMR|CNUM|GSN|EPIN|CLCK|CPWD|CRSM|CSIM", re.I)
FINAL = re.compile(r"^(OK|ERROR|NO CARRIER|\+CME ERROR:.*|\+CMS ERROR:.*)$")
APN_OPTS = ("protocol=IPV4V6;roaming_protocol=IPV4V6;authtype=0;carrier_enabled=1;"
            "max_conns=0;max_conns_time=0;wait_time=0;bearer_bitmask=0;inactive_timer=0")


def mask(s):
    return re.sub(r"\d{9,}", "<masked>", s)


def say(s):
    print("mobile-data: " + mask(s), flush=True)


class At:
    def __init__(self, port):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        try:
            import termios, tty
            tty.setraw(self.fd)
            a = termios.tcgetattr(self.fd)
            a[3] &= ~termios.ECHO
            termios.tcsetattr(self.fd, termios.TCSANOW, a)
        except Exception:
            pass  # CCCI char node: no termios, already raw
        self.buf = ""
        self.urcs = []
        d = os.environ.get("MD_LOGDIR", os.path.join(os.path.dirname(os.path.abspath(__file__)), "runs"))
        os.makedirs(d, exist_ok=True)
        self.log = open(os.path.join(d, time.strftime("mobiledata-%Y%m%d-%H%M%S.log")), "a")

    def _lines(self, timeout):
        end = time.time() + timeout
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], min(0.2, max(0, end - time.time())))
            if r:
                self.buf += os.read(self.fd, 4096).decode(errors="replace")
            while "\n" in self.buf or "\r" in self.buf:
                m = re.search(r"[\r\n]", self.buf)
                line, self.buf = self.buf[:m.start()].strip(), self.buf[m.end():]
                if line:
                    self.log.write("%.3f <- %s\n" % (time.time(), mask(line)))
                    self.log.flush()
                    yield line

    def drain(self, t=0.5):
        for l in self._lines(t):
            self.urcs.append(l)

    def cmd(self, c, timeout=10, quiet=False):
        assert not DENY.search(c), c
        self.log.write("%.3f -> %s\n" % (time.time(), mask(c)))
        os.write(self.fd, (c + "\r").encode())
        body = []
        res = "TIMEOUT"
        prefix = re.match(r"AT([+$%][A-Z0-9]+)", c)
        prefix = prefix.group(1) + ":" if prefix else None
        for l in self._lines(timeout):
            if FINAL.match(l):
                res = l
                break
            if l == c:
                continue  # echo
            if prefix and l.startswith(prefix):
                body.append(l)
            elif l.startswith("+") or l.startswith("^"):
                self.urcs.append(l)
            else:
                body.append(l)
        if not quiet:
            say("%s -> %s%s" % (c, res, (" | " + " | ".join(body)) if body else ""))
        return res, body

    def ok(self, c, timeout=10, quiet=False):
        return self.cmd(c, timeout, quiet)[0] == "OK"

    def wait_urc(self, rx, timeout):
        rx = re.compile(rx)
        for u in self.urcs:
            if rx.search(u):
                return u
        end = time.time() + timeout
        while time.time() < end:
            for l in self._lines(min(1.0, end - time.time())):
                self.urcs.append(l)
                if rx.search(l):
                    return l
        return None


def sh(*a, check=False):
    r = subprocess.run(a, capture_output=True, text=True)
    if r.returncode and check:
        say("command failed: %s: %s" % (" ".join(a), r.stderr.strip()))
    return r


def esuo():
    return "AT+ESUO=%d" % (5 if SLOT == "2" else 4)


def parse_eif(line):
    # +EIF: <id>,"ifup",3,"a.b.c.d"[,...]   or   +EIF: <id>,"ifdown"
    m = re.match(r'\+EIF:\s*(\d+)\s*,\s*"?(ifup|ifdown)"?\s*(?:,\s*"?(\d+)"?\s*,\s*"?([0-9.]+)"?)?', line)
    if not m:
        return None
    return {"id": int(m.group(1)), "up": m.group(2) == "ifup", "type": m.group(3), "addr": m.group(4)}


def parse_epdn(line):
    # +EPDN: <cid>,"new",1,<ifid>,0,<type>,"<addr>"[,"<addr6>"]
    # +EPDN: <cid>,"update",<ifid>,<type>,"<addr>"[,"<addr6>"]
    if not line or not line.startswith("+EPDN:"):
        return None
    f = [x.strip().strip('"') for x in line.split(":", 1)[1].split(",")]
    if len(f) < 4 or not f[0].isdigit() or f[1] not in ("new", "update"):
        return None
    ifid = f[3] if f[1] == "new" else f[2]
    addr = next((x for x in f[4:] if re.fullmatch(r"\d+\.\d+\.\d+\.\d+", x)), None)
    return {"cid": int(f[0]), "ifid": int(ifid) if ifid.isdigit() else None, "addr": addr, "event": f[1]}


def parse_dns(body):
    dns = []
    for l in body:
        f = [x.strip().strip('"') for x in l.split(":", 1)[1].split(",")]
        # +CGCONTRDP: cid,bearer,apn,local[,gw,dns1,dns2,...]
        for x in f[5:7] if len(f) > 5 else []:
            if re.fullmatch(r"\d+\.\d+\.\d+\.\d+", x) and x != "0.0.0.0" and x not in dns:
                dns.append(x)
    return dns


def need_rf_consent():
    if not os.path.exists(RUN + "/modem-rf-consent"):
        say("refused: /run/modem-rf-consent missing (this step transmits)")
        sys.exit(2)


def registered(at):
    for c in ("AT+CEREG?", "AT+CREG?"):
        _, b = at.cmd(c, 5, quiet=True)
        for l in b:
            m = re.match(r"\+C(?:E)?REG:\s*\d+\s*,\s*(\d+)", l)
            if m and m.group(1) in ("1", "5"):
                return l
    return None


def up(at):
    need_rf_consent()
    at.drain()
    at.ok("ATE0")
    if not at.ok(esuo()):
        say("ESUO failed; continuing on the channel's default SIM")
    _, b = at.cmd("AT+CFUN?")
    if any(re.search(r"\+CFUN:\s*0\b", l) for l in b):
        at.ok("AT+CFUN=4", 30)  # run 16: the SIM is off at CFUN 0 after boot; 4 = SIM on, radio off
    for _ in range(30):
        _, b = at.cmd("AT+CPIN?", 5, quiet=True)
        if any("READY" in l for l in b):
            break
        time.sleep(1)
    else:
        say("SIM not READY (check SLOT=%s)" % SLOT)
        return 1
    _, b = at.cmd("AT+CFUN?")
    if not any(re.search(r"\+CFUN:\s*1\b", l) for l in b):
        at.ok("AT+CFUN=1", 30)                       # radio on (transmits)
    # APN profile for EAPNACT (vendor table); failures are reported, not fatal
    at.ok("AT+EGTYPE=4")
    at.ok("AT+EAPNLOCK=1")
    at.ok('AT+EAPNSET="",1,"",""')
    at.ok('AT+EAPNSET="%s",2,"type=default,supl;%s"' % (APN, APN_OPTS))
    at.ok("AT+EAPNLOCK=0")
    at.ok("AT+ECNCFG=1,,,1,1,1")
    if IA:
        at.ok('AT+EIAAPN="%s",0,"IPV4V6","IPV4V6",0,"",""' % APN)
        at.ok("AT+EIAREG=1", 30)
    for _ in range(90):
        r = registered(at)
        if r:
            say("registered: " + r)
            break
        time.sleep(1)
    else:
        say("not registered after 90 s")
        return 1
    at.ok("AT+EDALLOW=1")
    at.urcs = [u for u in at.urcs if not re.match(r"\+(EIF|EPDN|CGEV):", u)]
    activated = None
    cid = None
    if MODE == "eapn":
        if at.ok('AT+EAPNACT=1,"%s","default",0' % APN, 60):
            activated = "eapn"
        else:
            say("EAPNACT refused; trying the CGACT path")
    if not activated:
        at.ok('AT+CGDCONT=1,"IP","%s"' % APN)
        if at.ok("AT+CGACT=1,1", 60):
            activated, cid = "cgact", 1
    if not activated:
        say("PDN activation failed")
        return 1
    # cid of the new PDN: +CGEV: ME PDN ACT <cid> (gen 93 trace: cid 0 for the first PDN)
    u = at.wait_urc(r"^\+CGEV:\s*ME PDN ACT\s+\d+", 5)
    if u:
        cid = int(re.search(r"ACT\s+(\d+)", u).group(1))
    if cid is None:
        cid = 0
    bind = None
    # gen 93 (LR12A, Volla trace): AT+EPDN=<cid>,"ifst",20 -> +EPDN: <cid>,"new",1,<ifid>,0,<type>,"<ipv4>"
    _, b = at.cmd('AT+EPDN=%d,"ifst",20' % cid, 10)
    for l in b + [x for x in at.urcs if x.startswith("+EPDN:")]:
        e = parse_epdn(l)
        if e and e["addr"] and e["ifid"] is not None:
            bind = dict(e, dialect="epdn", cid=cid)
            break
    if not bind:
        # gen 97 (Q25 plugin): URC +EIF: <id>,"ifup",3,"<ipv4>"
        u = at.wait_urc(r'^\+(EIF:\s*\d+\s*,\s*"?ifup|EPDN:\s*\d+\s*,\s*"?(new|update))', 30)
        e = (parse_eif(u) or parse_epdn(u)) if u else None
        if e and e.get("addr"):
            if "ifid" in e:
                bind = dict(e, dialect="epdn", cid=cid)
            else:
                bind = {"ifid": e["id"], "addr": e["addr"], "dialect": "eif", "cid": cid}
    say("URCs so far: " + " | ".join(at.urcs[-20:]))
    if not bind:
        say("no ccmni binding (+EPDN new / +EIF ifup) within 30 s. The PDN is LEFT UP (%s, cid %d) for"
            " inspection; 'down' deactivates it" % (activated, cid))
        json.dump({"mode": activated, "cid": cid, "apn": APN, "slot": SLOT}, open(STATE, "w"))
        return 1
    ifn = "ccmni%d" % (bind["ifid"] % 100)
    say("%s: cid %d ifid %d -> %s, address %s" % (bind["dialect"], cid, bind["ifid"], ifn, bind["addr"]))
    sh("ip", "addr", "flush", "dev", ifn)
    sh("ip", "link", "set", ifn, "mtu", "1400", check=True)
    sh("ip", "link", "set", ifn, "up", check=True)
    sh("ip", "addr", "add", bind["addr"] + "/32", "dev", ifn, check=True)
    # tell the modem the interface is up
    if bind["dialect"] == "epdn":
        at.cmd('AT+EPDN=%d,"ifst",4' % cid, 10)
    else:
        at.ok('AT+EIF=%d,"ifst","up",3' % bind["ifid"])
    _, b = at.cmd("AT+CGCONTRDP=%d" % cid, 10)
    dns = parse_dns(b)
    if not dns:
        _, b = at.cmd("AT+CGCONTRDP", 10)
        dns = parse_dns(b)
    if ROUTE:
        sh("ip", "route", "replace", "default", "dev", ifn, "metric", METRIC, check=True)
    if dns and sh("sh", "-c", "command -v resolvectl").returncode == 0:
        sh("resolvectl", "dns", ifn, *dns, check=True)
        sh("resolvectl", "default-route", ifn, "yes")
    json.dump({"if": ifn, "ifid": bind["ifid"], "cid": cid, "addr": bind["addr"], "apn": APN,
               "dns": dns, "mode": activated, "dialect": bind["dialect"], "slot": SLOT}, open(STATE, "w"))
    say("UP %s %s/32 dns %s route %s (metric %s)" % (ifn, bind["addr"], ",".join(dns) or "none",
                                                   "default" if ROUTE else "none", METRIC))
    return 0


def down_pdn(at, mode, cid):
    if mode == "cgact":
        at.ok("AT+CGACT=0,%d" % cid, 30)
    else:
        at.ok("AT+EAPNACT=0,%d" % cid, 30)


def down(at):
    st = json.load(open(STATE)) if os.path.exists(STATE) else {}
    at.drain()
    at.ok("ATE0")
    at.ok(esuo())
    down_pdn(at, st.get("mode", "eapn"), st.get("cid", 0))
    ifn = st.get("if")
    if ifn:
        sh("resolvectl", "revert", ifn)
        sh("ip", "addr", "flush", "dev", ifn)
        sh("ip", "link", "set", ifn, "down")
    if os.path.exists(STATE):
        os.unlink(STATE)
    say("DOWN %s" % (ifn or "(no state file)"))
    return 0


def status(at):
    at.drain()
    at.ok("ATE0", quiet=True)
    at.ok(esuo())
    for c in ("AT+CPIN?", "AT+CFUN?", "AT+CSQ", "AT+CEREG?", "AT+COPS?", "AT+CGACT?", "AT+CGPADDR"):
        at.cmd(c, 5)
    if os.path.exists(STATE):
        say("state: " + open(STATE).read())
    for i in range(3):
        r = sh("ip", "-s", "-br", "addr", "show", "ccmni%d" % i)
        if r.returncode == 0:
            print(r.stdout.strip())
        r = sh("ip", "-s", "link", "show", "ccmni%d" % i)
        if r.returncode == 0:
            print("  " + " ".join(r.stdout.split()))
    say("URCs: " + " | ".join(at.urcs[-15:]))
    return 0


def test():
    need_rf_consent()
    if not os.path.exists(STATE):
        say("not up")
        return 1
    st = json.load(open(STATE))
    ifn = st["if"]
    print(sh("ip", "-s", "link", "show", ifn).stdout)
    p = sh("ping", "-c", "4", "-W", "3", "-I", ifn, os.environ.get("PING", "1.1.1.1"))
    print(p.stdout + p.stderr)
    if st.get("dns"):
        r = sh("sh", "-c", "command -v dig >/dev/null && dig +time=3 +tries=1 @%s example.com A +short"
               " || getent hosts example.com" % st["dns"][0])
        print("dns:", (r.stdout + r.stderr).strip())
    print(sh("ip", "-s", "link", "show", ifn).stdout)
    return 0 if "bytes from" in p.stdout else 1


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in ("up", "down", "status", "test"):
        print(__doc__)
        return 2
    if sys.argv[1] == "test":
        return test()
    lock = open(RUN + "/mobile-data.lock", "w")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        say("another mobile-data run holds /run/mobile-data.lock")
        return 3
    at = At(PORT)
    return {"up": up, "down": down, "status": status}[sys.argv[1]](at)


if __name__ == "__main__":
    sys.exit(main())
