#!/usr/bin/env python3
"""mm-status-shim: a stand-in for ModemManager's D-Bus API, so Phosh's top bar shows the mobile
signal, access technology and operator of our modem, and GNOME Calls can place and take calls.

Voice (run 20): Modem.Voice and Call objects as GNOME Calls 48 uses them
(plugins/provider/mm/: CreateCall -> Call.Start, Accept, Hangup, SendDtmf, DeleteCall, ListCalls,
CallAdded/CallDeleted, Call State/StateReason/Direction/Number + StateChanged, CallWaitingQuery).
They are backed by mobile_mux.py's voice socket (/run/mdmux-voice.sock, MD_VOICE_SOCK), which does
the AT work (ATD/ATA/ATH/+VTS, +CLCC state). Emergency and short numbers are refused here and
again in mobile_mux. Numbers are never logged in full. Modem.Enable / SetPowerState answer
success without doing anything (the modem is managed by modem.service).
The status part below is unchanged.

Source of truth: /run/mobile-data.status (written by mobile-data.service / mobile_mux.py). Apart
from the voice methods the shim sends nothing to the modem: other method calls (Connect, Command,
...) are answered with UnknownMethod or Unsupported. Identifiers are never served (EquipmentIdentifier,
Imei, Imsi, SimIdentifier, Eid are empty strings).

What Phosh 0.46 reads (src/wwan/phosh-wwan-mm.c, through libmm-glib's MMManager, an
ObjectManager client of org.freedesktop.ModemManager1 at /org/freedesktop/ModemManager1):
  Modem:      SignalQuality (ub), AccessTechnologies (u), UnlockRequired (u), State (i), Sim (o)
              (changes followed through PropertiesChanged)
  Modem3gpp:  OperatorName (s)
Every other property of the three interfaces is exported too, with neutral defaults, with the
types of ModemManager 1.24's introspection files.

Objects: /org/freedesktop/ModemManager1 (ObjectManager, Version), and while the status is fresh
(state registered/connected and not older than STALE_S) /org/freedesktop/ModemManager1/Modem/0
(Modem, Modem3gpp) and /org/freedesktop/ModemManager1/SIM/0 (Sim). A stale or missing status
removes the modem (InterfacesRemoved), so Phosh shows no cellular icon rather than an old one;
not while a call exists (the call's origin would vanish in GNOME Calls).

Refuses to run when the modemmanager package is installed (dpkg-query) or the bus name is taken.
Environment (tests): MM_SHIM_BUS=session, MD_STATUS=<file>, STALE_S (120), POLL_S (5),
MD_VOICE_SOCK=<socket>.
"""
import json, os, re, socket, subprocess, sys, time

import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

NAME = "org.freedesktop.ModemManager1"
ROOT = "/org/freedesktop/ModemManager1"
MODEM = ROOT + "/Modem/0"
SIM = ROOT + "/SIM/0"
IM = NAME + ".Modem"
I3 = NAME + ".Modem.Modem3gpp"
IU = NAME + ".Modem.Modem3gpp.Ussd"
IS = NAME + ".Sim"
IV = NAME + ".Modem.Voice"
IC = NAME + ".Call"
CALLS = ROOT + "/Call/"
VOICE_SOCK = os.environ.get("MD_VOICE_SOCK", "/run/mdmux-voice.sock")
STATUS = os.environ.get("MD_STATUS", "/run/mobile-data.status")
STALE_S = int(os.environ.get("STALE_S", "120"))
POLL_S = int(os.environ.get("POLL_S", "5"))

# property name -> type, from ModemManager 1.24 introspection/*.xml
PROPS = {
    NAME: [("Version", "s")],
    IM: [("Sim", "o"), ("SimSlots", "ao"), ("PrimarySimSlot", "u"), ("Bearers", "ao"),
         ("SupportedCapabilities", "au"), ("CurrentCapabilities", "u"), ("MaxBearers", "u"),
         ("MaxActiveBearers", "u"), ("MaxActiveMultiplexedBearers", "u"), ("Manufacturer", "s"),
         ("Model", "s"), ("Revision", "s"), ("CarrierConfiguration", "s"),
         ("CarrierConfigurationRevision", "s"), ("HardwareRevision", "s"), ("DeviceIdentifier", "s"),
         ("Device", "s"), ("Physdev", "s"), ("Drivers", "as"), ("Plugin", "s"), ("PrimaryPort", "s"),
         ("Ports", "a(su)"), ("EquipmentIdentifier", "s"), ("UnlockRequired", "u"),
         ("UnlockRetries", "a{uu}"), ("State", "i"), ("StateFailedReason", "u"),
         ("AccessTechnologies", "u"), ("SignalQuality", "(ub)"), ("OwnNumbers", "as"),
         ("PowerState", "u"), ("SupportedModes", "a(uu)"), ("CurrentModes", "(uu)"),
         ("SupportedBands", "au"), ("CurrentBands", "au"), ("SupportedIpFamilies", "u")],
    I3: [("Imei", "s"), ("RegistrationState", "u"), ("NetworkRejection", "a{sv}"),
         ("OperatorCode", "s"), ("OperatorName", "s"), ("EnabledFacilityLocks", "u"),
         ("SubscriptionState", "u"), ("EpsUeModeOperation", "u"), ("Pco", "a(ubay)"),
         ("InitialEpsBearer", "o"), ("InitialEpsBearerSettings", "a{sv}"),
         ("PacketServiceState", "u"), ("Nr5gRegistrationSettings", "a{sv}")],
    IS: [("Active", "b"), ("SimIdentifier", "s"), ("Imsi", "s"), ("Eid", "s"),
         ("OperatorIdentifier", "s"), ("OperatorName", "s"), ("EmergencyNumbers", "as"),
         ("PreferredNetworks", "a(su)"), ("Gid1", "ay"), ("Gid2", "ay"), ("SimType", "u"),
         ("EsimStatus", "u"), ("Removability", "u")],
    IV: [("Calls", "ao"), ("EmergencyOnly", "b")],
    IU: [("State", "u"), ("NetworkNotification", "s"), ("NetworkRequest", "s")],
    IC: [("State", "i"), ("StateReason", "i"), ("Direction", "i"), ("Number", "s"),
         ("Multiparty", "b"), ("AudioPort", "s"), ("AudioFormat", "a{sv}")],
}

# methods and signals (ModemManager 1.24 introspection); only those listed here reach call()
def _m(name, ins="", outs=""):
    a = "".join('<arg type="%s" direction="in"/>' % t for t in ins.split()) + \
        "".join('<arg type="%s" direction="out"/>' % t for t in outs.split())
    return '<method name="%s">%s</method>' % (name, a)


EXTRA = {
    IM: _m("Enable", "b") + _m("SetPowerState", "u") +
        '<signal name="StateChanged"><arg name="old" type="i"/><arg name="new" type="i"/>'
        '<arg name="reason" type="u"/></signal>',
    IV: _m("ListCalls", "", "ao") + _m("DeleteCall", "o") + _m("CreateCall", "a{sv}", "o") +
        _m("HoldAndAccept") + _m("HangupAndAccept") + _m("HangupAll") + _m("Transfer") +
        _m("CallWaitingSetup", "b") + _m("CallWaitingQuery", "", "b") +
        '<signal name="CallAdded"><arg name="path" type="o"/></signal>'
        '<signal name="CallDeleted"><arg name="path" type="o"/></signal>',
    IU: _m("Initiate", "s", "s") + _m("Respond", "s", "s") + _m("Cancel"),
    IC: _m("Start") + _m("Accept") + _m("Deflect", "s") + _m("JoinMultiparty") + _m("LeaveMultiparty") +
        _m("Hangup") + _m("SendDtmf", "s") +
        '<signal name="DtmfReceived"><arg name="dtmf" type="s"/></signal>'
        '<signal name="StateChanged"><arg name="old" type="i"/><arg name="new" type="i"/>'
        '<arg name="reason" type="u"/></signal>',
}

XML = "<node>" + "".join(
    '<interface name="%s">%s%s</interface>' % (
        i, "".join('<property name="%s" type="%s" access="read"/>' % p for p in props), EXTRA.get(i, ""))
    for i, props in PROPS.items()) + """
<interface name="org.freedesktop.DBus.ObjectManager">
 <method name="GetManagedObjects"><arg name="objects" type="a{oa{sa{sv}}}" direction="out"/></method>
 <signal name="InterfacesAdded"><arg name="object" type="o"/><arg name="interfaces" type="a{sa{sv}}"/></signal>
 <signal name="InterfacesRemoved"><arg name="object" type="o"/><arg name="interfaces" type="as"/></signal>
</interface></node>"""
NODE = Gio.DBusNodeInfo.new_for_xml(XML)
IFACE = {i.name: i for i in NODE.interfaces}

# MM enums used
STATE_SEARCHING, STATE_REGISTERED, STATE_CONNECTED = 7, 8, 11
LOCK_NONE = 1
POWER_ON = 3
CAP_GSM_UMTS, CAP_LTE = 4, 8
PS_DETACHED, PS_ATTACHED = 1, 2
# calls & USSD
CS_UNKNOWN, CS_DIALING, CS_RINGING_OUT, CS_RINGING_IN, CS_ACTIVE, CS_HELD, CS_WAITING, CS_TERMINATED = range(8)
USSD_UNKNOWN, USSD_IDLE, USSD_ACTIVE, USSD_USER_RESPONSE = range(4)
R_UNKNOWN, R_OUTGOING_STARTED, R_INCOMING_NEW, R_ACCEPTED, R_TERMINATED, R_REFUSED_OR_BUSY, R_ERROR = range(7)
DIR_INCOMING, DIR_OUTGOING = 1, 2
CLCC_STATE = {0: CS_ACTIVE, 1: CS_HELD, 2: CS_DIALING, 3: CS_RINGING_OUT, 4: CS_RINGING_IN, 5: CS_WAITING}
ERR = "org.freedesktop.ModemManager1.Error."
EMERGENCY = {"112", "911", "999", "000", "08", "110", "118", "119", "100", "101", "102", "103", "104",
             "15", "17", "18", "190", "192", "193", "197", "199", "113", "117", "122", "123", "933",
             "991", "995", "997", "998"}


def dial_refused(number):
    """Same rule as mobile_mux.dial_refused (which checks again)."""
    n = re.sub(r"[\s\-().]", "", number or "")
    if not re.fullmatch(r"\+?\d+", n):
        return "only + and digits may be dialled"
    d = n.lstrip("+")
    if d in EMERGENCY or d.lstrip("0") in EMERGENCY:
        return "emergency numbers are not dialled by this modem setup"
    if len(d) < 7 or len(d) > 15:
        return "numbers with fewer than 7 or more than 15 digits are refused"
    return None


def red(n):
    """A phone number for the log: last two digits only."""
    return "<num..%s>" % n[-2:] if n and len(n) > 2 else "<num>"


def default(sig):
    """A neutral Python value for a D-Bus signature (for GLib.Variant(sig, value))."""
    if sig in ("s",):
        return ""
    if sig == "o":
        return "/"
    if sig == "b":
        return False
    if sig[0] == "a":
        return {} if sig[1] == "{" else []
    if sig[0] == "(":
        return tuple(default(s) for s in split(sig[1:-1]))
    return 0


def split(sig):
    """Split a signature into complete types."""
    out, i = [], 0
    while i < len(sig):
        j = i
        while sig[j] == "a":
            j += 1
        if sig[j] in "({":
            depth, k = 0, j
            while True:
                depth += sig[k] in "({"
                depth -= sig[k] in ")}"
                k += 1
                if depth == 0:
                    break
            j = k
        else:
            j += 1
        out.append(sig[i:j])
        i = j
    return out


def values(s):
    """Property values (Python) for the three object interfaces from one status dict."""
    reg = s.get("reg", 4) if s.get("reg") in (0, 1, 2, 3, 4, 5) else 4
    state = STATE_CONNECTED if s.get("state") == "connected" else \
        STATE_REGISTERED if reg in (1, 5) else STATE_SEARCHING
    op = s.get("operator") or ""
    v = {IM: {k: default(t) for k, t in PROPS[IM]},
         I3: {k: default(t) for k, t in PROPS[I3]},
         IU: {k: default(t) for k, t in PROPS[IU]},
         IS: {k: default(t) for k, t in PROPS[IS]},
         IV: {k: default(t) for k, t in PROPS[IV]}}
    v[IU].update(State=USSD_IDLE)
    v[IM].update(Sim=SIM, SupportedCapabilities=[CAP_GSM_UMTS | CAP_LTE],
                 CurrentCapabilities=CAP_GSM_UMTS | CAP_LTE, MaxBearers=1, MaxActiveBearers=1,
                 Manufacturer="MediaTek", Model="MT6768 modem (status only)",
                 DeviceIdentifier="merlin-md1-status-shim", Drivers=["ccci"],
                 Plugin="mm-status-shim", PrimaryPort="mdmux", UnlockRequired=LOCK_NONE,
                 State=state, AccessTechnologies=int(s.get("act_mm") or 0),
                 SignalQuality=(int(s.get("quality") or 0), True), PowerState=POWER_ON,
                 SupportedIpFamilies=1)
    v[I3].update(RegistrationState=reg, OperatorName=op,
                 PacketServiceState=PS_ATTACHED if state == STATE_CONNECTED else PS_DETACHED)
    v[IS].update(Active=True, OperatorName=op, SimType=1)
    return v


def fresh(s):
    return bool(s) and s.get("state") in ("registered", "connected") and \
        0 <= time.time() - int(s.get("time", 0)) <= STALE_S


def read_status():
    try:
        return json.load(open(STATUS))
    except (OSError, ValueError):
        return None


def variant(iface, name, val):
    t = dict(PROPS[iface])[name]
    return GLib.Variant(t, val)


class VoiceLink:
    """Client of mobile_mux's voice socket, driven by the GLib main loop."""
    def __init__(self, shim):
        self.shim = shim
        self.sock = None
        self.buf = b""
        self.n = 0
        self.pending = {}          # id -> (callback, deadline)
        self.watch = None
        GLib.timeout_add_seconds(2, self.tick)
        self.connect()

    def up(self):
        return self.sock is not None

    def connect(self):
        if self.sock:
            return
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.connect(VOICE_SOCK)
        except OSError:
            return
        s.setblocking(False)
        self.sock = s
        self.watch = GLib.io_add_watch(s.fileno(), GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR, self.readable)
        print("voice: connected to %s" % VOICE_SOCK, flush=True)
        self.request({"op": "list"}, None)

    def drop(self, why):
        if not self.sock:
            return
        print("voice: link lost (%s)" % why, flush=True)
        try:
            self.sock.close()
        except OSError:
            pass
        self.sock, self.buf = None, b""
        if self.watch:
            GLib.source_remove(self.watch)
            self.watch = None
        for cb, _ in list(self.pending.values()):
            if cb:
                cb({"ok": False, "error": "voice link lost"})
        self.pending = {}
        self.shim.voice_lost()

    def tick(self):
        now = time.time()
        for i, (cb, dl) in list(self.pending.items()):
            if now > dl:
                del self.pending[i]
                if cb:
                    cb({"ok": False, "error": "timeout"})
        self.connect()
        return True

    def request(self, obj, cb, timeout=50):
        if not self.sock:
            if cb:
                cb({"ok": False, "error": "voice channel not available (mobile-data not up?)"})
            return
        self.n += 1
        obj = dict(obj, id=self.n)
        self.pending[self.n] = (cb, time.time() + timeout)
        try:
            self.sock.setblocking(True)
            self.sock.sendall((json.dumps(obj) + "\n").encode())
            self.sock.setblocking(False)
        except OSError as e:
            self.drop(str(e))

    def readable(self, fd, cond):
        try:
            d = self.sock.recv(65536)
        except BlockingIOError:
            return True
        except OSError as e:
            d = b""
        if not d:
            self.watch = None
            self.drop("closed")
            return False
        self.buf += d
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            try:
                m = json.loads(line)
            except ValueError:
                continue
            if "calls" in m:
                self.shim.sync_calls(m["calls"], m.get("ended", []))
            if m.get("ev") == "ussd":
                self.shim.network_ussd(m)
            if m.get("id") in self.pending:
                cb, _ = self.pending.pop(m["id"])
                if cb:
                    cb(m)
        return True


class Shim:
    def __init__(self, conn):
        self.c = conn
        self.v = None        # current values while the modem is exported
        self.ids = []
        self.ids.append(conn.register_object(ROOT, IFACE["org.freedesktop.DBus.ObjectManager"], self.call, None, None))
        self.ids.append(conn.register_object(ROOT, IFACE[NAME], None, self.get, None))
        self.obj = []
        self.calls = {}      # path -> {"state","reason","dir","number","idx","reg","t"}
        self.next = 0
        self.ussd_state = USSD_IDLE
        self.ussd_notif = ""
        self.ussd_req = ""
        self.voice = VoiceLink(self)

    # ---- USSD
    def set_ussd_state(self, state, notif="", req=""):
        changed = {}
        if self.ussd_state != state:
            self.ussd_state = state
            changed["State"] = GLib.Variant("u", state)
        if self.ussd_notif != notif:
            self.ussd_notif = notif
            changed["NetworkNotification"] = GLib.Variant("s", notif)
        if self.ussd_req != req:
            self.ussd_req = req
            changed["NetworkRequest"] = GLib.Variant("s", req)
        if self.v is not None and changed:
            self.v[IU]["State"] = self.ussd_state
            self.v[IU]["NetworkNotification"] = self.ussd_notif
            self.v[IU]["NetworkRequest"] = self.ussd_req
            self.emit(MODEM, "org.freedesktop.DBus.Properties", "PropertiesChanged", "(sa{sv}as)",
                      (IU, changed, []))

    def network_ussd(self, m):
        """Network-initiated USSD: NetworkRequest + USER_RESPONSE, or NetworkNotification + IDLE."""
        text = str(m.get("text") or "")
        print("ussd from the network: state %s, %d characters" % (m.get("state"), len(text)), flush=True)
        if int(m.get("state", USSD_IDLE)) == USSD_USER_RESPONSE:
            self.set_ussd_state(USSD_USER_RESPONSE, req=text)
        else:
            self.set_ussd_state(USSD_IDLE, notif=text)

    # ---- calls
    def call_paths(self):
        return sorted(self.calls, key=lambda p: int(p.rsplit("/", 1)[1]))

    def calls_changed(self):
        if self.v is not None:
            self.v[IV]["Calls"] = self.call_paths()
            self.emit(MODEM, "org.freedesktop.DBus.Properties", "PropertiesChanged", "(sa{sv}as)",
                      (IV, {"Calls": GLib.Variant("ao", self.call_paths())}, []))

    def add_call(self, direction, number, state, reason, idx=None):
        path = CALLS + str(self.next)
        self.next += 1
        self.calls[path] = {"state": state, "reason": reason, "dir": direction, "number": number,
                            "idx": idx, "t": time.time(), "started": 0}
        self.calls[path]["reg"] = self.c.register_object(path, IFACE[IC], self.call, self.get, None)
        # libmm's list_calls() reads the cached Calls property: change it before CallAdded
        self.calls_changed()
        self.emit(MODEM, IV, "CallAdded", "(o)", (path,))
        print("call %s added: %s %s, state %d" % (path.rsplit("/", 1)[1], "out" if direction == DIR_OUTGOING else "in",
                                                   red(number), state), flush=True)
        return path

    def set_state(self, path, state, reason):
        c = self.calls[path]
        if c["state"] == state:
            return
        old = c["state"]
        c["state"], c["reason"] = state, reason
        if state == CS_TERMINATED:
            c["t"] = time.time()
        self.emit(path, "org.freedesktop.DBus.Properties", "PropertiesChanged", "(sa{sv}as)",
                  (IC, {"State": GLib.Variant("i", state), "StateReason": GLib.Variant("i", reason)}, []))
        self.emit(path, IC, "StateChanged", "(iiu)", (old, state, reason))
        print("call %s: state %d -> %d (reason %d)" % (path.rsplit("/", 1)[1], old, state, reason), flush=True)

    def set_number(self, path, number):
        c = self.calls[path]
        if number and c["number"] != number:
            c["number"] = number
            self.emit(path, "org.freedesktop.DBus.Properties", "PropertiesChanged", "(sa{sv}as)",
                      (IC, {"Number": GLib.Variant("s", number)}, []))

    def delete_call(self, path):
        c = self.calls.pop(path, None)
        if not c:
            return
        self.c.unregister_object(c["reg"])
        self.calls_changed()
        self.emit(MODEM, IV, "CallDeleted", "(o)", (path,))
        print("call %s deleted" % path.rsplit("/", 1)[1], flush=True)

    def sync_calls(self, now, ended):
        """Apply a +CLCC list from mobile_mux (idx, dir 0 MO / 1 MT, stat, number)."""
        seen = set()
        for x in now:
            path = next((p for p, c in self.calls.items() if c["idx"] == x["idx"] and c["state"] != CS_TERMINATED), None)
            if path is None and x["dir"] == 0:
                # our own outgoing call that has no modem index yet
                path = next((p for p, c in self.calls.items() if c["idx"] is None and c["dir"] == DIR_OUTGOING
                             and c["state"] in (CS_UNKNOWN, CS_DIALING) and c["started"]), None)
            st = CLCC_STATE.get(x["stat"], CS_ACTIVE)
            if path is None:
                d = DIR_OUTGOING if x["dir"] == 0 else DIR_INCOMING
                path = self.add_call(d, x.get("number", ""), st,
                                     R_INCOMING_NEW if d == DIR_INCOMING else R_OUTGOING_STARTED, x["idx"])
            c = self.calls[path]
            c["idx"] = x["idx"]
            seen.add(path)
            self.set_number(path, x.get("number", ""))
            reason = R_ACCEPTED if st == CS_ACTIVE and c["state"] in (CS_RINGING_IN, CS_RINGING_OUT, CS_DIALING, CS_WAITING) \
                else R_INCOMING_NEW if st in (CS_RINGING_IN, CS_WAITING) \
                else R_OUTGOING_STARTED if st in (CS_DIALING, CS_RINGING_OUT) else c["reason"]
            self.set_state(path, st, reason)
        why = {e["idx"]: e.get("reason") for e in ended}
        for p, c in list(self.calls.items()):
            if p in seen or c["state"] == CS_TERMINATED:
                continue
            if c["idx"] is not None or (c["started"] and time.time() - c["started"] > 15):
                self.set_state(p, CS_TERMINATED, R_REFUSED_OR_BUSY if why.get(c["idx"]) == "busy" else R_TERMINATED)

    def live_calls(self):
        return [p for p, c in self.calls.items() if c["state"] != CS_TERMINATED]

    def voice_lost(self):
        for p in self.live_calls():
            self.set_state(p, CS_TERMINATED, R_ERROR)
        self.set_ussd_state(USSD_IDLE)

    def reap(self):
        for p, c in list(self.calls.items()):
            if c["state"] == CS_TERMINATED and time.time() - c["t"] > 60:
                self.delete_call(p)      # GNOME Calls deletes them itself; this is the fallback
        return True

    # ---- D-Bus callbacks
    def call(self, conn, sender, path, iface, method, params, inv):
        if iface == "org.freedesktop.DBus.ObjectManager" and method == "GetManagedObjects":
            inv.return_value(GLib.Variant("(a{oa{sa{sv}}})", (self.managed(),)))
        elif iface == IM and method in ("Enable", "SetPowerState"):
            inv.return_value(None)           # the modem is run by modem.service: nothing to do
        elif iface == IV:
            self.voice_method(method, params, inv)
        elif iface == IU:
            self.ussd_method(method, params, inv)
        elif iface == IC and path in self.calls:
            self.call_method(path, method, params, inv)
        else:
            inv.return_dbus_error(ERR + "Core.Unsupported", "not supported by mm-status-shim")

    def voice_method(self, method, params, inv):
        if method == "ListCalls":
            inv.return_value(GLib.Variant("(ao)", (self.call_paths(),)))
        elif method == "CreateCall":
            props = params.unpack()[0]
            number = str(props.get("number", ""))
            why = dial_refused(number)
            if why:
                print("CreateCall refused (%s): %s" % (why, red(re.sub(r"\D", "", number))), flush=True)
                inv.return_dbus_error(ERR + "Core.Unauthorized", why)
                return
            path = self.add_call(DIR_OUTGOING, re.sub(r"[\s\-().]", "", number), CS_UNKNOWN, R_UNKNOWN)
            inv.return_value(GLib.Variant("(o)", (path,)))
        elif method == "DeleteCall":
            path = params.unpack()[0]
            c = self.calls.get(path)
            if not c:
                inv.return_dbus_error(ERR + "Core.NotFound", "no such call")
                return
            if c["state"] not in (CS_TERMINATED, CS_UNKNOWN):
                self.voice.request({"op": "hangup", "idx": c["idx"]}, None)
            self.delete_call(path)
            inv.return_value(None)
        elif method == "HangupAll":
            self.voice.request({"op": "hangup_all"}, lambda r: self.reply(inv, r))
        elif method == "CallWaitingQuery":
            inv.return_value(GLib.Variant("(b)", (False,)))
        elif method == "CallWaitingSetup":
            inv.return_value(None)
        else:
            inv.return_dbus_error(ERR + "Core.Unsupported", "not supported by mm-status-shim")

    def ussd_method(self, method, params, inv):
        if method in ("Initiate", "Respond"):
            text = str(params.unpack()[0])
            if not text or any(c in text for c in '\r\n"'):
                inv.return_dbus_error(ERR + "Core.InvalidArgs", "invalid USSD string")
                return
            if method == "Initiate" and (not re.fullmatch(r"[*#][0-9*#+]{0,79}#", text) or
                                         re.match(r"^(\*#06#|\*\*0(4|42|5|52)\*|\*{1,2}03\*|[*#]{1,2}(33|331|332|35|351|330|333|353)[*#])", text)):
                print("ussd initiate refused: %s" % text[:3], flush=True)
                inv.return_dbus_error(ERR + "Core.Unauthorized", "USSD code refused (not a code, or IMEI/PIN/barring)")
                return
            self.set_ussd_state(USSD_ACTIVE)
            op = {"op": "ussd_initiate", "command": text} if method == "Initiate" else \
                 {"op": "ussd_respond", "response": text}
            print("ussd %s: %s" % (method.lower(), re.sub(r"\d{5,}", "<digits>", text) if method == "Initiate"
                                   else "<reply>"), flush=True)

            def done(r):
                if r.get("ok"):
                    st = int(r.get("state", USSD_IDLE))
                    rep = str(r.get("reply") or "")
                    self.set_ussd_state(st)
                    inv.return_value(GLib.Variant("(s)", (rep,)))
                else:
                    self.set_ussd_state(USSD_IDLE)
                    inv.return_dbus_error(ERR + "Core.Failed", str(r.get("error") or "USSD failed"))
            self.voice.request(op, done, timeout=60)
        elif method == "Cancel":
            print("ussd cancel", flush=True)
            self.voice.request({"op": "ussd_cancel"}, lambda r: (self.set_ussd_state(USSD_IDLE), inv.return_value(None)), timeout=15)
        else:
            inv.return_dbus_error(ERR + "Core.Unsupported", "not supported by mm-status-shim")

    def reply(self, inv, r, ok_cb=None):
        if r.get("ok"):
            if ok_cb:
                ok_cb()
            inv.return_value(None)
        else:
            inv.return_dbus_error(ERR + "Core.Failed", str(r.get("error") or "failed"))

    def call_method(self, path, method, params, inv):
        c = self.calls[path]
        if method == "Start":
            if c["dir"] != DIR_OUTGOING or c["state"] != CS_UNKNOWN:
                inv.return_dbus_error(ERR + "Core.WrongState", "call already started")
                return
            c["started"] = time.time()

            def done(r):
                if r.get("ok"):
                    if c["state"] == CS_UNKNOWN:
                        self.set_state(path, CS_DIALING, R_OUTGOING_STARTED)
                    inv.return_value(None)
                else:
                    print("call %s: dial failed: %s" % (path.rsplit("/", 1)[1], r.get("error")), flush=True)
                    self.set_state(path, CS_TERMINATED, R_ERROR)
                    inv.return_dbus_error(ERR + "Core.Failed", str(r.get("error") or "dial failed"))
            print("call %s: start %s" % (path.rsplit("/", 1)[1], red(c["number"])), flush=True)
            self.voice.request({"op": "dial", "number": c["number"]}, done)
        elif method == "Accept":
            if c["state"] not in (CS_RINGING_IN, CS_WAITING):
                inv.return_dbus_error(ERR + "Core.WrongState", "This call was not ringing, cannot accept")
                return
            self.voice.request({"op": "answer"}, lambda r: self.reply(inv, r))
        elif method == "Hangup":
            if c["state"] == CS_TERMINATED:
                inv.return_value(None)
            elif c["state"] == CS_UNKNOWN and not c["started"]:
                self.set_state(path, CS_TERMINATED, R_TERMINATED)
                inv.return_value(None)
            else:
                # with a modem index, the +CLCC list in the reply ends the call (sync_calls);
                # without one (ATD still pending) nothing else would
                op = {"op": "hangup", "idx": c["idx"]} if c["idx"] is not None else {"op": "hangup_all"}
                self.voice.request(op, lambda r: self.reply(inv, r, lambda: c["idx"] is None and self.set_state(
                    path, CS_TERMINATED, R_TERMINATED)))
        elif method == "SendDtmf":
            tones = params.unpack()[0]
            if c["state"] != CS_ACTIVE:
                inv.return_dbus_error(ERR + "Core.WrongState", "call not active")
                return
            self.voice.request({"op": "dtmf", "tones": tones}, lambda r: self.reply(inv, r))
        else:
            inv.return_dbus_error(ERR + "Core.Unsupported", "not supported by mm-status-shim")

    def get(self, conn, sender, path, iface, name):
        if iface == NAME:
            return GLib.Variant("s", "1.24.0")
        if iface == IC:
            c = self.calls.get(path)
            if not c:
                return None
            val = {"State": c["state"], "StateReason": c["reason"], "Direction": c["dir"],
                   "Number": c["number"]}.get(name, default(dict(PROPS[IC])[name]))
            return variant(IC, name, val)
        if self.v is None:
            return None
        return variant(iface, name, self.v[iface][name])

    def managed(self):
        if self.v is None:
            return {}
        return {MODEM: {i: {k: variant(i, k, x) for k, x in self.v[i].items()} for i in (IM, I3, IU, IV)}}

    def emit(self, path, iface, member, sig, val):
        self.c.emit_signal(None, path, iface, member, GLib.Variant(sig, val))

    # export / update / remove
    def update(self):
        s = read_status()
        if not fresh(s):
            if self.v is not None and (self.live_calls() or self.ussd_state != USSD_IDLE):
                return True      # keep the modem (and the call/USSD origin in GNOME Calls) during a call/USSD
            if self.v is not None:
                self.emit(ROOT, "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved", "(oas)", (MODEM, [IM, I3, IU, IV]))
                for i in self.obj:
                    self.c.unregister_object(i)
                self.obj, self.v = [], None
                print("modem removed (status %s)" % ("missing" if not s else "%s, %d s old" % (
                    s.get("state"), time.time() - int(s.get("time", 0)))), flush=True)
            return True
        new = values(s)
        new[IV]["Calls"] = self.call_paths()
        new[IU]["State"] = self.ussd_state
        new[IU]["NetworkNotification"] = self.ussd_notif
        new[IU]["NetworkRequest"] = self.ussd_req
        if self.v is None:
            self.v = new
            self.obj = [self.c.register_object(MODEM, IFACE[IM], self.call, self.get, None),
                        self.c.register_object(MODEM, IFACE[I3], self.call, self.get, None),
                        self.c.register_object(MODEM, IFACE[IU], self.call, self.get, None),
                        self.c.register_object(MODEM, IFACE[IV], self.call, self.get, None),
                        self.c.register_object(SIM, IFACE[IS], self.call, self.get, None)]
            self.emit(ROOT, "org.freedesktop.DBus.ObjectManager", "InterfacesAdded", "(oa{sa{sv}})",
                      (MODEM, self.managed()[MODEM]))
            print("modem exported: %s %s, %d %%, state %d" % (
                new[I3]["OperatorName"], s.get("act"), new[IM]["SignalQuality"][0], new[IM]["State"]), flush=True)
            return True
        for path, ifaces in ((MODEM, (IM, I3, IU, IV)), (SIM, (IS,))):
            for i in ifaces:
                ch = {k: variant(i, k, x) for k, x in new[i].items() if x != self.v[i][k]}
                if ch:
                    self.emit(path, "org.freedesktop.DBus.Properties", "PropertiesChanged", "(sa{sv}as)", (i, ch, []))
        if new[IM]["State"] != self.v[IM]["State"]:
            self.emit(MODEM, IM, "StateChanged", "(iiu)", (self.v[IM]["State"], new[IM]["State"], 0))
        self.v = new
        return True


def modemmanager_installed():
    try:
        r = subprocess.run(["dpkg-query", "-W", "-f=${db:Status-Status}", "modemmanager"],
                           capture_output=True, text=True)
    except OSError:
        return False
    if r.stdout.strip() != "installed":
        return False
    # GNOME Calls depends on the package; it is fine when the daemon itself is masked.
    return os.path.realpath("/etc/systemd/system/ModemManager.service") != "/dev/null"


def main():
    if modemmanager_installed():
        print("mm-status-shim: ModemManager is installed and not masked: refusing (it owns this bus name)")
        return 3
    bus = Gio.BusType.SESSION if os.environ.get("MM_SHIM_BUS") == "session" else Gio.BusType.SYSTEM
    conn = Gio.bus_get_sync(bus, None)
    r = conn.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                       GLib.Variant("(su)", (NAME, 4)), GLib.VariantType("(u)"), Gio.DBusCallFlags.NONE, -1, None)
    if r.unpack()[0] != 1:   # 1 = primary owner; 4 = DO_NOT_QUEUE
        print("mm-status-shim: %s is already owned (ModemManager running?): refusing" % NAME)
        return 3
    shim = Shim(conn)
    shim.update()
    GLib.timeout_add_seconds(POLL_S, shim.update)
    GLib.timeout_add_seconds(10, shim.reap)
    loop = GLib.MainLoop()
    for sig in (2, 15):
        GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, sig, loop.quit)
    print("mm-status-shim: serving %s from %s" % (NAME, STATUS), flush=True)
    loop.run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
