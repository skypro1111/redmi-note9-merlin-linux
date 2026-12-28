#!/usr/bin/env python3
"""netprobe.py - run-19 uplink/downlink split on a bound ccmni (TRANSMITS).

Sends a few packets out of the ccmni interface (bound with SO_BINDTODEVICE, so
nothing leaves via WiFi) and records what came back, with the interface
counters before and after:
  1. UDP DNS query (A example.com) to each --dns server (operator DNS).
  2. TCP connect (one SYN plus kernel retries) to each --tcp host:port. Point it
     at a host where the user can run tcpdump (e.g. the project VPS on an open
     port): a SYN seen there proves uplink end to end.
  3. ICMP ping -I <if> to each --ping target (iputils ping, 3 x).
  4. IPv6 state of the interface (addresses, routes, any RA-learned prefix).
Needs /run/modem-rf-consent (MD_RUN overrides /run for tests). Read-only
otherwise: changes no addresses or routes. Log: runs/netprobe-<Kyiv time>.log.
Usage: netprobe.py [--if ccmni0] [--dns a,b] [--tcp host:port,...] [--ping a,b]
"""
import argparse, os, random, re, socket, struct, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
RUN = os.environ.get("MD_RUN", "/run")
SO_BINDTODEVICE = 25


def kyiv():
    os.environ["TZ"] = "Europe/Kyiv"
    time.tzset()
    return time.strftime("%Y%m%d-%H%M%S")


def mask(s):
    return re.sub(r"\d{9,}", "<masked>", s)


class Log:
    def __init__(self, path):
        self.f = open(path, "w") if path else None

    def __call__(self, s):
        s = "%s %s" % (time.strftime("%H:%M:%S"), mask(s))
        print(s, flush=True)
        if self.f:
            self.f.write(s + "\n")
            self.f.flush()


def dns_query(name, qid):
    q = struct.pack(">HHHHHH", qid, 0x0100, 1, 0, 0, 0)
    for part in name.split("."):
        q += bytes([len(part)]) + part.encode()
    return q + b"\x00" + struct.pack(">HH", 1, 1)


def dns_answer_ok(data, qid):
    if len(data) < 12:
        return None
    rid, flags, qd, an = struct.unpack(">HHHH", data[:8])
    if rid != qid or not flags & 0x8000:
        return None
    return "rcode %d, %d answer(s)" % (flags & 0xF, an)


def counters(ifn):
    try:
        base = "/sys/class/net/%s/statistics/" % ifn
        return {k: int(open(base + k).read()) for k in ("rx_packets", "tx_packets", "rx_dropped", "tx_dropped")}
    except OSError:
        return {}


def bound(ifn, fam, typ):
    s = socket.socket(fam, typ)
    s.setsockopt(socket.SOL_SOCKET, SO_BINDTODEVICE, ifn.encode())
    return s


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--if", dest="ifn", default="ccmni0")
    ap.add_argument("--dns", default="80.255.64.23,80.255.64.24")
    ap.add_argument("--tcp", default="")
    ap.add_argument("--ping", default="1.1.1.1")
    ap.add_argument("--name", default="example.com")
    a = ap.parse_args(argv)
    if not os.path.exists(os.path.join(RUN, "modem-rf-consent")):
        print("netprobe: refusing, %s/modem-rf-consent missing (this transmits)" % RUN)
        return 2
    os.makedirs(os.path.join(HERE, "runs"), exist_ok=True)
    log = Log(os.path.join(HERE, "runs", "netprobe-%s.log" % kyiv()))
    ifn = a.ifn
    if not os.path.isdir("/sys/class/net/%s" % ifn):
        log("no interface %s" % ifn)
        return 1
    c0 = counters(ifn)
    log("start epoch %.3f (match against mobilemux-*.log stamps)" % time.time())
    log("interface %s counters before %s" % (ifn, c0))
    res = []
    for srv in [x for x in a.dns.split(",") if x]:
        qid = random.randint(1, 0xFFFF)
        r = "no reply in 4 s"
        try:
            s = bound(ifn, socket.AF_INET, socket.SOCK_DGRAM)
            s.settimeout(4)
            t0 = time.time()
            s.sendto(dns_query(a.name, qid), (srv, 53))
            try:
                while True:
                    data, peer = s.recvfrom(2048)
                    ok = dns_answer_ok(data, qid)
                    if ok:
                        r = "REPLY from %s in %.0f ms: %s" % (peer[0], (time.time() - t0) * 1000, ok)
                        break
            except socket.timeout:
                pass
            s.close()
        except OSError as e:
            r = "error %s" % e
        log("DNS %s A %s -> %s" % (srv, a.name, r))
        res.append(("dns " + srv, r.startswith("REPLY")))
    for hp in [x for x in a.tcp.split(",") if x]:
        host, port = hp.rsplit(":", 1)
        try:
            s = bound(ifn, socket.AF_INET, socket.SOCK_STREAM)
            s.settimeout(8)
            t0 = time.time()
            e = s.connect_ex((host, int(port)))
            r = "connected in %.0f ms" % ((time.time() - t0) * 1000) if e == 0 else \
                "errno %d (%s) after %.1f s" % (e, os.strerror(e), time.time() - t0)
            s.close()
        except (OSError, ValueError) as ex:
            e, r = -1, "error %s" % ex
        log("TCP SYN %s:%s -> %s (check tcpdump on that host for the SYN)" % (host, port, r))
        res.append(("tcp " + hp, e == 0))
    for t in [x for x in a.ping.split(",") if x]:
        p = subprocess.run(["ping", "-I", ifn, "-c", "3", "-W", "2", t], capture_output=True, text=True)
        tail = " | ".join(l for l in p.stdout.splitlines() if "transmitted" in l or "bytes from" in l)
        log("PING %s -> rc %d %s" % (t, p.returncode, tail or p.stderr.strip()))
        res.append(("ping " + t, p.returncode == 0))
    for cmd in (["ip", "-6", "addr", "show", "dev", ifn], ["ip", "-6", "route", "show", "dev", ifn]):
        p = subprocess.run(cmd, capture_output=True, text=True)
        log("%s:\n%s" % (" ".join(cmd), p.stdout.rstrip() or "(empty)"))
    c1 = counters(ifn)
    log("interface %s counters after %s; delta %s" % (ifn, c1, {k: c1.get(k, 0) - c0.get(k, 0) for k in c0}))
    log("RESULT netprobe %s" % ", ".join("%s=%s" % (n, "reply" if ok else "none") for n, ok in res))
    return 0


if __name__ == "__main__":
    sys.exit(main())
