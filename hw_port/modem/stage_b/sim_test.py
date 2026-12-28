#!/usr/bin/env python3
"""sim_test.py [PORT] - run 15: why is the SIM "not inserted"?

Needs the modem READY (stageb.sh start) and, for the CFUN=1 step, the radio
consent file /run/modem-rf-consent. PORT defaults to /dev/ttyC0 (CCCI_UART2,
the AT channel). It is a CCCI char device: no termios needed (tried, ignored).

Sequence (each step's reply + every URC that arrives is printed):
  1. AT+CFUN?  AT+ESIMS?  AT+CPIN?                  (state as found)
  2. AT+CFUN=0 (5 s), AT+CFUN=4, wait 15 s                         (radio OFF, SIM interface on:
                                                     the modem activates the SIM
                                                     here without transmitting)
     AT+ESIMS?  AT+CPIN?  AT+EUSIM?  AT+ESIMIND?
  3. only with /run/modem-rf-consent: AT+CFUN=1, wait 20 s,
     AT+ESIMS?  AT+CPIN?  AT+CSQ  AT+CREG?  AT+CEREG?  AT+COPS?
  4. AT+CFUN=4                                      (radio off again)
After steps 2 and 3 it prints the mdsimwatch lines (VSIM1/2 enable/output,
hot-plug pins, SIM pin activity) logged since that step began.

Privacy: identity commands (CGSN, CIMI, CCID, ICCID, EGMR, CNUM) are never
sent; every run of 9+ digits in any reply or URC is masked before it is
printed or logged; raw replies are not stored.
"""
import os, re, select, subprocess, sys, time

port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyC0"
DENY = re.compile(r"CGSN|CIMI|CCID|ICCID|EGMR|CNUM|GSN", re.I)
here = os.path.dirname(os.path.abspath(__file__))
os.makedirs(os.path.join(here, "runs"), exist_ok=True)
log = open(os.path.join(here, "runs", time.strftime("simtest-%Y%m%d-%H%M%S.log")), "w")


def out(s):
    s = re.sub(r"\d{9,}", "<digits masked>", s)
    print(s)
    log.write(s + "\n")
    log.flush()


fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
try:
    import termios
    a = termios.tcgetattr(fd)
    a[3] &= ~(termios.ECHO | termios.ICANON)
    termios.tcsetattr(fd, termios.TCSANOW, a)
except Exception:
    pass


def rd(t):
    buf, end = b"", time.time() + t
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            buf += os.read(fd, 4096)
    return buf.decode(errors="replace")


def at(cmd, wait=2.0):
    assert not DENY.search(cmd), cmd
    os.write(fd, (cmd + "\r").encode())
    txt = rd(wait)
    out(">> " + cmd)
    for l in txt.splitlines():
        if l.strip():
            out("   " + l.strip())


def kmark(tag):
    m = "simtest-mark-%s-%d" % (tag, time.time())
    try:
        open("/dev/kmsg", "w").write(m + "\n")
    except OSError:
        pass
    return m


def watch_since(m, title):
    try:
        d = subprocess.run(["dmesg"], capture_output=True, text=True).stdout.splitlines()
    except Exception:
        return
    seen = False
    lines = []
    for l in d:
        if m in l:
            seen = True
            continue
        if seen and ("mdsimwatch:" in l or "ccci rpc:" in l):
            lines.append(l[l.find("md") if "mdsimwatch:" in l else l.find("ccci rpc"):])
    out("-- %s: %d mdsimwatch/rpc lines since the step began" % (title, len(lines)))
    for l in lines[-40:]:
        out("   " + l)


# drop queued URCs, then state as found
rd(0.5)
out("== 1. state as found")
for c in ("ATE0", "AT+CFUN?", "AT+ESIMS?", "AT+CPIN?"):
    at(c)

out("== 2. AT+CFUN=0 (5 s), then AT+CFUN=4 (radio off, SIM on: forces a new SIM power-up), 15 s of URCs")
m = kmark("cfun4")
at("AT+CFUN=0", 5)
at("AT+CFUN=4", 15)
for c in ("AT+ESIMS?", "AT+CPIN?", "AT+EUSIM?", "AT+ESIMIND?"):
    at(c)
watch_since(m, "after CFUN=4")

if os.path.exists("/run/modem-rf-consent"):
    out("== 3. AT+CFUN=1 (RADIO ON: transmit-capable), 20 s of URCs")
    m = kmark("cfun1")
    at("AT+CFUN=1", 20)
    for c in ("AT+ESIMS?", "AT+CPIN?", "AT+CSQ", "AT+CREG?", "AT+CEREG?", "AT+COPS?"):
        at(c, 3)
    watch_since(m, "after CFUN=1")
    out("== 4. AT+CFUN=4 (radio off again)")
    at("AT+CFUN=4", 3)
else:
    out("== 3. skipped: no /run/modem-rf-consent (CFUN=1 turns the radio on)")
log.close()
print("sim_test: log", log.name, "(digits >= 9 masked)")
