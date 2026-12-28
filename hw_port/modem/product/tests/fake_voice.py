#!/usr/bin/env python3
"""Stand-in for mobile_mux.py's voice socket (same line protocol), for mm_shim_test.sh.
MO: dial -> dialing, alerting, active in 0.4 s steps. Touch <sock>.ring to get an incoming call,
<sock>.remote-hangup to end the current call from the far side. Every request op is appended to
<sock>.ops (one JSON per line)."""
import json, os, socket, sys, threading, time

path = sys.argv[1]
calls = {}
clients = []
lock = threading.Lock()


def bc(obj):
    with lock:
        for c in list(clients):
            try:
                c.sendall((json.dumps(obj) + "\n").encode())
            except OSError:
                clients.remove(c)


def state(ended=()):
    bc({"ev": "calls", "calls": list(calls.values()), "ended": list(ended)})


def progress():
    for st in (3, 0):
        time.sleep(0.4)
        if 1 in calls:
            calls[1]["stat"] = st
            state()


def watcher():
    while True:
        time.sleep(0.2)
        if os.path.exists(path + ".ring"):
            os.unlink(path + ".ring")
            calls[1] = {"idx": 1, "dir": 1, "stat": 4, "number": "+380671112233"}
            state()
        if os.path.exists(path + ".net-ussd"):
            os.unlink(path + ".net-ussd")
            bc({"ev": "ussd", "status": 0, "state": 1, "text": "Network says hi"})
        if os.path.exists(path + ".remote-hangup"):
            os.unlink(path + ".remote-hangup")
            ended = [{"idx": i, "reason": "terminated"} for i in calls]
            calls.clear()
            state(ended)


def client(s):
    f = s.makefile("r")
    for line in f:
        r = json.loads(line)
        open(path + ".ops", "a").write(json.dumps(r) + "\n")
        op, out = r.get("op"), {"ok": True}
        if op == "dial":
            calls[1] = {"idx": 1, "dir": 0, "stat": 2, "number": r["number"]}
            threading.Thread(target=progress, daemon=True).start()
        elif op == "answer":
            calls[1]["stat"] = 0
        elif op in ("hangup", "hangup_all"):
            calls.clear()
        elif op == "ussd_initiate":       # *100# -> notification; *111# -> a menu (user response)
            if r["command"] == "*111#":
                out.update(reply="1 Balance 2 Exit", state=3)
            else:
                out.update(reply="Balance 12.50 UAH, tel 380671234567", state=1)
        elif op == "ussd_respond":
            out.update(reply="Bye", state=1)
        elif op == "ussd_cancel":
            out.update(state=1)
        out.update(id=r.get("id"), calls=list(calls.values()))
        s.sendall((json.dumps(out) + "\n").encode())


try:
    os.unlink(path)
except OSError:
    pass
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(path)
srv.listen(4)
threading.Thread(target=watcher, daemon=True).start()
while True:
    s, _ = srv.accept()
    with lock:
        clients.append(s)
    threading.Thread(target=client, args=(s,), daemon=True).start()
