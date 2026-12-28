#!/usr/bin/env python3
"""Client side of the shim test: reads the shim through libmm-glib's MMManager exactly as Phosh
0.46 does (phosh-wwan-mm.c: mm_manager_new + DO_NOT_AUTO_START, first object, mm_modem_get_*,
mm_modem_3gpp_get_operator_name), on the session bus. Prints one JSON line per check point."""
import json, os, sys, time
import gi
gi.require_version("ModemManager", "1.0")
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib, ModemManager as MM  # noqa: E402

conn = Gio.bus_get_sync(Gio.BusType.SESSION, None)
mgr = MM.Manager.new_sync(conn, Gio.DBusObjectManagerClientFlags.DO_NOT_AUTO_START, None)
events = []
mgr.connect("object-added", lambda m, o: events.append("added"))
mgr.connect("object-removed", lambda m, o: events.append("removed"))
ctx = GLib.MainContext.default()


def spin(s):
    end = time.time() + s
    while time.time() < end:
        ctx.iteration(False)
        time.sleep(0.02)


def snap(tag):
    objs = mgr.get_objects()
    if not objs:
        print(json.dumps({"tag": tag, "present": False, "events": events}), flush=True)
        return
    o = objs[0]
    m = o.get_modem()
    g = o.get_modem_3gpp()
    q = m.get_signal_quality()
    print(json.dumps({"tag": tag, "present": True, "path": o.get_object_path(), "quality": list(q),
                      "act": int(m.get_access_technologies()), "state": int(m.get_state()),
                      "unlock": int(m.get_unlock_required()), "sim": m.dup_sim_path(),
                      "operator": g.dup_operator_name() if g else None,
                      "reg": int(g.get_registration_state()) if g else None,
                      "eqid": m.dup_equipment_identifier(), "imei": g.dup_imei() if g else None,
                      "events": events}), flush=True)


snap("start")
for tag in sys.argv[1:]:
    # the test driver changes the status file, then touches <file>.go-<tag>
    while not os.path.exists(os.environ["MD_STATUS"] + ".go-" + tag):
        spin(0.1)
    spin(float(os.environ.get("WAIT_S", "3")))
    snap(tag)
# a method call must be refused
try:
    mgr.get_objects()[0].get_modem().enable_sync(None) if mgr.get_objects() else None
    print(json.dumps({"tag": "enable", "refused": False}))
except GLib.Error as e:
    print(json.dumps({"tag": "enable", "refused": True, "error": e.message[:60]}))
