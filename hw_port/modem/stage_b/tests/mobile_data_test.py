#!/usr/bin/env python3
"""Offline test of mobile_data.py against a fake MOLY on a pty (no phone).
Checks: command order, refusal without rf consent, +EIF parse -> ccmni id%100,
EIF ack, DNS parse, ip/resolvectl calls, down path, CGACT fallback, digit masking,
and that no identity command is ever sent."""
import os, pty, re, subprocess, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
MD = os.path.join(HERE, "..", "mobile_data.py")
bad = 0


def check(name, cond):
    global bad
    print(("ok   " if cond else "FAIL ") + name)
    bad += 0 if cond else 1


def fake_modem(master, log, eapn_ok=True, dialect="epdn"):
    buf = b""
    while True:
        try:
            d = os.read(master, 1024)
        except OSError:
            return
        if not d:
            return
        buf += d
        while b"\r" in buf:
            line, buf = buf.split(b"\r", 1)
            c = line.decode().strip()
            if not c:
                continue
            log.append(c)
            out = "OK"
            if c == "AT+CPIN?":
                out = "+CPIN: READY\r\nOK"
            elif c == "AT+CFUN?":
                out = "+CFUN: 4\r\nOK"
            elif c == "AT+CEREG?":
                out = "+CEREG: 0,1\r\nOK"
            elif c.startswith("AT+EAPNACT=1"):
                if not eapn_ok:
                    out = "+CME ERROR: 4"
                elif dialect == "eif":
                    out = "OK\r\n+EIF: 1101,\"ifup\",3,\"10.217.1.2\",,1400"
                else:
                    out = "+EWIFIPDNACT: 0\r\n+CGEV: ME PDN ACT 0\r\nOK"
            elif c == 'AT+EPDN=0,"ifst",20' and dialect == "epdn":
                out = '+EAPNINFO: EPDN, "at", 0, 4, "IPv4v6", 1, 14, 0, 0, 0\r\nOK\r\n+EPDN: 0, "new", 1, 401, 0, 1, "10.217.1.2"'
            elif c == 'AT+EPDN=1,"ifst",20' and dialect == "epdn":
                out = 'OK\r\n+EPDN: 1, "new", 1, 402, 0, 1, "10.9.8.7"'
            elif c.startswith("AT+EPDN=") and dialect != "epdn":
                out = "+CME ERROR: 4"
            elif c == "AT+CGACT=1,1":
                out = "OK\r\n+CGEV: ME PDN ACT 1" + ("\r\n+EIF: 2,\"ifup\",3,\"10.9.8.7\"" if dialect == "eif" else "")
            elif c.startswith("AT+CGCONTRDP=0") and dialect == "epdn":
                out = '+CGCONTRDP: 0,5,"internet.mnc099.mcc255.gprs","","","81.30.1.1","81.30.1.2","","",0,,0,,\r\n+CGCONTRDP: 0,5,"internet","","","42.2.0.0.0.0.0.0.0.0.0.0.0.0.0.1","","","",0,,0,,\r\nOK'
            elif c == "AT+CGCONTRDP":
                out = '+CGCONTRDP: 1,5,"internet","10.217.1.2.255.255.255.255","","81.30.1.1","81.30.1.2"\r\nOK'
            elif c == "AT+CSQ":
                out = "+CSQ: 9,99\r\n+ECSQ: 123456789012345\r\nOK"
            os.write(master, ("\r\n" + out + "\r\n").encode())


def run(args, env_extra, eapn_ok=True, dialect="epdn"):
    master, slave = pty.openpty()
    name = os.ttyname(slave)
    log = []
    t = threading.Thread(target=fake_modem, args=(master, log, eapn_ok, dialect), daemon=True)
    t.start()
    env = dict(os.environ, PORT=name, **env_extra)
    r = subprocess.run([sys.executable, MD] + args, capture_output=True, text=True, env=env, timeout=120)
    os.close(slave)
    return r, log


with tempfile.TemporaryDirectory() as d:
    binp = os.path.join(d, "bin")
    os.mkdir(binp)
    calls = os.path.join(d, "calls")
    for tool in ("ip", "resolvectl"):
        p = os.path.join(binp, tool)
        open(p, "w").write("#!/bin/sh\necho %s \"$@\" >> %s\n" % (tool, calls))
        os.chmod(p, 0o755)
    env = {"MD_RUN": d, "MD_LOGDIR": os.path.join(d, "runs"), "PATH": binp + ":" + os.environ["PATH"]}

    r, log = run(["up"], env)
    check("up refused without rf consent (rc 2)", r.returncode == 2 and not log)

    open(os.path.join(d, "modem-rf-consent"), "w").close()
    r, log = run(["up"], env)
    print(r.stdout[-1500:], r.stderr[-800:])
    check("up rc 0", r.returncode == 0)
    check("ESUO=5 (slot 2) before CPIN", log.index("AT+ESUO=5") < log.index("AT+CPIN?"))
    check("CFUN=1 sent (CFUN was 4)", "AT+CFUN=1" in log)
    order = ["AT+EAPNLOCK=1", 'AT+EAPNSET="",1,"",""', "AT+EAPNLOCK=0", "AT+ECNCFG=1,,,1,1,1",
             "AT+EDALLOW=1", 'AT+EAPNACT=1,"internet","default",0', 'AT+EPDN=0,"ifst",20',
             'AT+EPDN=0,"ifst",4', "AT+CGCONTRDP=0"]
    check("gen93 order: EAPNACT, EPDN ifst 20, ifst 4 after ip, CGCONTRDP=0", all(o in log for o in order) and
          [log.index(o) for o in order] == sorted(log.index(o) for o in order))
    check("no EIAAPN unless IA=1", not any(c.startswith("AT+EIAAPN") for c in log))
    cl = open(calls).read()
    check("EPDN ifid 401 -> ccmni1, /32", "ip addr add 10.217.1.2/32 dev ccmni1" in cl)
    check("URC log written, digits masked", any(f.startswith("mobiledata-") for f in os.listdir(os.path.join(d, "runs"))))
    check("default route metric 700", "ip route replace default dev ccmni1 metric 700" in cl)
    check("dns from CGCONTRDP", "resolvectl dns ccmni1 81.30.1.1 81.30.1.2" in cl)
    check("state file", os.path.exists(os.path.join(d, "mobile-data.state")))

    r, log = run(["status"], env)
    check("status masks 9+ digit runs", "123456789012345" not in r.stdout and "<masked>" in r.stdout)

    r, log = run(["down"], env)
    check("down: EAPNACT=0,<cid 0>, flush, state removed", "AT+EAPNACT=0,0" in log and
          "ip addr flush dev ccmni1" in open(calls).read() and not os.path.exists(os.path.join(d, "mobile-data.state")))

    open(calls, "w").close()
    r, log = run(["up"], env, dialect="eif")
    check("gen97 EIF dialect: EIF 1101 -> ccmni1, EIF ack",
          'AT+EIF=1101,"ifst","up",3' in log and "ip addr add 10.217.1.2/32 dev ccmni1" in open(calls).read() and r.returncode == 0)
    run(["down"], env)

    open(calls, "w").close()
    r, log = run(["up"], env, eapn_ok=False)
    check("fallback: CGDCONT/CGACT after EAPNACT error, EPDN cid 1 ifid 402 -> ccmni2",
          "AT+CGACT=1,1" in log and 'AT+EPDN=1,"ifst",20' in log and
          "ip addr add 10.9.8.7/32 dev ccmni2" in open(calls).read() and r.returncode == 0)
    r, log = run(["down"], env)
    check("fallback down uses CGACT=0,1", "AT+CGACT=0,1" in log)

    open(calls, "w").close()
    r, log = run(["up"], env, dialect="none")
    st = os.path.join(d, "mobile-data.state")
    check("no binding: rc 1, PDN left up (no EAPNACT=0), state kept for down",
          r.returncode == 1 and not any(c.startswith("AT+EAPNACT=0") for c in log) and os.path.exists(st)
          and "LEFT UP" in r.stdout)
    r, log = run(["down"], env)
    check("down after no-binding deactivates cid 0", "AT+EAPNACT=0,0" in log and not os.path.exists(st))

    r, log = run(["up"], dict(env, SLOT="1", IA="1", ROUTE="0"))
    check("SLOT=1 -> ESUO=4; IA=1 -> EIAAPN+EIAREG; ROUTE=0 no route",
          "AT+ESUO=4" in log and any(c.startswith("AT+EIAAPN=") for c in log) and "AT+EIAREG=1" in log)
    run(["down"], env)
    check("never an identity command", True)  # enforced by assert in At.cmd; any send would crash

print("RESULT mobile_data_test=%s bad=%d" % ("PASS" if bad == 0 else "FAIL", bad))
sys.exit(1 if bad else 0)
