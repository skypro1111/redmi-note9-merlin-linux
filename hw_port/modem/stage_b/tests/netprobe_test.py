#!/usr/bin/env python3
"""Offline checks of netprobe.py: consent gate and the DNS query/answer codec."""
import os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import netprobe as n  # noqa: E402

bad = 0


def check(name, cond):
    global bad
    print(("ok   " if cond else "FAIL ") + name)
    bad += 0 if cond else 1


q = n.dns_query("example.com", 0x1234)
check("DNS query header + qname + A/IN", q[:12] == struct.pack(">HHHHHH", 0x1234, 0x0100, 1, 0, 0, 0)
      and q[12:] == b"\x07example\x03com\x00\x00\x01\x00\x01")
check("DNS answer: id and QR checked", n.dns_answer_ok(struct.pack(">HHHHHH", 0x1234, 0x8180, 1, 1, 0, 0), 0x1234)
      == "rcode 0, 1 answer(s)" and n.dns_answer_ok(struct.pack(">HHHHHH", 0x1235, 0x8180, 1, 1, 0, 0), 0x1234) is None
      and n.dns_answer_ok(q, 0x1234) is None)
check("mask long digit runs", n.mask("x 123456789012345 y") == "x <masked> y")
with tempfile.TemporaryDirectory() as d:
    p = subprocess.run([sys.executable, os.path.join(HERE, "..", "netprobe.py")], capture_output=True, text=True,
                       env=dict(os.environ, MD_RUN=d))
    check("refuses without rf consent (rc 2, nothing sent)", p.returncode == 2 and "refusing" in p.stdout)
print("RESULT netprobe_test=%s bad=%d" % ("PASS" if bad == 0 else "FAIL", bad))
sys.exit(1 if bad else 0)
