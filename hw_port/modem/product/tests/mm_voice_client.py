#!/usr/bin/env python3
"""Voice side of the shim test: drives the shim through libmm-glib the way GNOME Calls 48's MM
provider does (mm_object_get_modem_voice, call-added/call-deleted, list_calls, create_call ->
start, accept, hangup, send_dtmf, delete_call, call_waiting_query; call state-changed signal).
Prints one JSON line per step. Argument: the fake voice socket path (for its trigger files)."""
import json, os, sys, time
import gi
gi.require_version("ModemManager", "1.0")
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib, ModemManager as MM  # noqa: E402

sock = sys.argv[1]
ctx = GLib.MainContext.default()


def spin(s, until=None):
    end = time.time() + s
    while time.time() < end:
        ctx.iteration(False)
        if until and until():
            return True
        time.sleep(0.02)
    return False


def out(tag, **kw):
    print(json.dumps(dict(tag=tag, **kw)), flush=True)


conn = Gio.bus_get_sync(Gio.BusType.SESSION, None)
mgr = MM.Manager.new_sync(conn, Gio.DBusObjectManagerClientFlags.DO_NOT_AUTO_START, None)
spin(10, lambda: mgr.get_objects() and mgr.get_objects()[0].get_modem_voice())
o = mgr.get_objects()[0]
voice = o.get_modem_voice()
added, deleted = [], []
voice.connect("call-added", lambda v, p: added.append(p))
voice.connect("call-deleted", lambda v, p: deleted.append(p))
out("voice", present=voice is not None)
try:
    o.get_modem().enable_sync(None)
    out("enable", ok=True)
except GLib.Error as e:
    out("enable", ok=False, error=e.message[:80])
out("waiting", value=conn.call_sync("org.freedesktop.ModemManager1", o.get_object_path(),
                                    "org.freedesktop.ModemManager1.Modem.Voice", "CallWaitingQuery", None,
                                    None, 0, -1, None).unpack()[0])

# emergency / short numbers are refused at CreateCall
ref = []
for n in ("112", "911", "101", "*100#"):
    p = MM.CallProperties.new()
    p.set_number(n)
    try:
        voice.create_call_sync(p, None)
        ref.append(False)
    except GLib.Error:
        ref.append(True)
out("emergency", refused=all(ref), calls=len(voice.list_calls_sync(None)))


def outgoing(number, tag):
    p = MM.CallProperties.new()
    p.set_number(number)
    call = voice.create_call_sync(p, None)
    states = [int(call.get_state())]
    call.connect("state-changed", lambda c, old, new, r: states.append(int(new)))
    first = dict(state=int(call.get_state()), dir=int(call.get_direction()))
    call.start_sync(None)        # GNOME Calls starts UNKNOWN+OUTGOING calls itself
    spin(5, lambda: call.get_state() == MM.CallState.ACTIVE)
    act = int(call.get_state())
    dtmf = True
    try:
        call.send_dtmf_sync("5", None)
    except GLib.Error:
        dtmf = False
    call.hangup_sync(None)
    spin(2, lambda: call.get_state() == MM.CallState.TERMINATED)
    term = int(call.get_state())
    voice.delete_call_sync(call.dup_path(), None)
    spin(1)
    out(tag, first=first, states=states, active=act, dtmf=dtmf, terminated=term,
        left=len(voice.list_calls_sync(None)), added=len(added), deleted=len(deleted))


outgoing("+380 67 123-45-67", "mo1")

# incoming
n0 = len(added)
open(sock + ".ring", "w").close()
spin(5, lambda: len(added) > n0)
calls = voice.list_calls_sync(None)
inc = [c for c in calls if c.dup_path() == (added[-1] if added else None)]
if inc:
    c = inc[0]
    seen = dict(state=int(c.get_state()), dir=int(c.get_direction()), number=c.dup_number(),
                reason=int(c.get_state_reason()))
    c.accept_sync(None)
    spin(2, lambda: c.get_state() == MM.CallState.ACTIVE)
    act = int(c.get_state())
    open(sock + ".remote-hangup", "w").close()
    spin(4, lambda: c.get_state() == MM.CallState.TERMINATED)
    out("mt", seen=seen, active=act, terminated=int(c.get_state()), reason=int(c.get_state_reason()))
    voice.delete_call_sync(c.dup_path(), None)
else:
    out("mt", seen=None)
spin(1)
outgoing("0671234567", "mo2")        # a second call after the first two (no stale call left)

# USSD as GNOME Calls 48 (calls-mm-origin.c): mm_object_get_modem_3gpp_ussd, initiate/respond/
# cancel, g-properties-changed with State / NetworkNotification / NetworkRequest
u = o.get_modem_3gpp_ussd()
changed = []
if u:
    u.connect("g-properties-changed", lambda x, ch, inv: changed.append(sorted(ch.keys())))
    try:
        u.initiate_sync("*123*0671234567#", None)   # a code carrying a number: not logged in full
    except GLib.Error:
        pass
    r1 = u.initiate_sync("*100#", None)
    spin(1, lambda: int(u.get_state()) == 1)
    st1 = int(u.get_state())
    r2 = u.initiate_sync("*111#", None)
    spin(1, lambda: int(u.get_state()) == 3)
    st2 = int(u.get_state())
    r3 = u.respond_sync("2", None)
    spin(1, lambda: int(u.get_state()) == 1)
    st3 = int(u.get_state())
    try:
        u.initiate_sync("*#06#", None)
        bad = "accepted"
    except GLib.Error as e:
        bad = e.message
    n = len(changed)
    open(sock + ".net-ussd", "w").close()
    spin(3, lambda: u.get_network_notification() == "Network says hi")
    out("ussd", present=True, r1=r1, st1=st1, r2=r2, st2=st2, r3=r3, st3=st3, bad=bad,
        notif=u.get_network_notification(), changed=len(changed) > n)
else:
    out("ussd", present=False)
