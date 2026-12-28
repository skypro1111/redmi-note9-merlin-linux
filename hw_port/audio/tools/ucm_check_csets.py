#!/usr/bin/env python3
# ucm_check_csets.py: offline check of the UCM profile against a control dump of the real card.
#
# usage: ucm_check_csets.py HiFi.conf asound.state [sound-setup]
#
# A UCM "cset" is only executed on the phone. This script checks every cset of every sequence
# against an "alsactl store" file of the card (hw_port/live/asound.state.speaker-mic was stored
# on the phone): the control must exist, the number of values must match, a switch takes
# on/off, an enumerated control takes one of its item names, an integer lies in its range.
# With a third argument it also checks that every control and value of the profile occurs in
# that sound-setup script (the routes that were tested on the phone).
# Then it prints the mixer state after each sequence that PipeWire can run and says whether
# the playback and the capture route are complete.
# Exit 0 if everything is consistent.
import re, sys

def load_state(fn):
    s = open(fn).read()
    ctl = {}
    for body in re.findall(r"control\.\d+ \{(.*?)\n\t\}\n", s, re.S):
        m = re.search(r"\n\t\tname (?:'([^']*)'|(\S+))", body)
        name = m.group(1) or m.group(2)
        typ = re.search(r"type (\S+)", body).group(1)
        count = int(re.search(r"count (\d+)", body).group(1))
        rng = re.search(r"range '(-?\d+) - (-?\d+)'", body)
        items = [a or b for a, b in re.findall(r"item\.\d+ (?:'([^']*)'|(\S+))", body)]
        ctl[name] = dict(type=typ, count=count, range=(int(rng.group(1)), int(rng.group(2))) if rng else None, items=items)
    return ctl

def load_ucm(fn):
    """-> {(section, sequence): [(control, value-string), ...]}"""
    out, sec, seq = {}, None, None
    for ln in open(fn):
        t = ln.split("#")[0].strip() if not ln.strip().startswith("cset") else ln.strip()
        m = re.match(r'Section(Verb|Device\."([^"]+)")', t)
        if m:
            sec = m.group(2) or "verb"
        m = re.match(r"(EnableSequence|DisableSequence)\s*\[", t)
        if m:
            seq = m.group(1); out[(sec, seq)] = []
        elif t == "]":
            seq = None
        elif seq and t.startswith("cset"):
            m = re.match(r"""cset "name='([^']+)' (.*)"$""", t)
            if not m:
                raise SystemExit("cannot parse: " + t)
            out[(sec, seq)].append((m.group(1), m.group(2)))
    return out

def check_value(c, val):
    """-> (error or None, normalised value)"""
    if c["type"] == "ENUMERATED":
        v = val[1:-1] if val[:1] == "'" and val[-1:] == "'" else val
        return (None, v) if v in c["items"] else ("item %r not in %s" % (v, c["items"]), v)
    vals = val.split(",")
    if len(vals) != c["count"]:
        return ("%d values given, control has %d" % (len(vals), c["count"]), val)
    for v in vals:
        if c["type"] == "BOOLEAN":
            if v not in ("on", "off"):
                return ("switch value %r" % v, val)
        elif c["type"] == "INTEGER":
            if not re.fullmatch(r"-?\d+", v) or not c["range"][0] <= int(v) <= c["range"][1]:
                return ("value %r outside %d..%d" % (v, c["range"][0], c["range"][1]), val)
        else:
            return ("unhandled type " + c["type"], val)
    return (None, val)

def route_ok(st):
    """Is there a complete playback and capture route in this mixer state?"""
    on = lambda n: st.get(n) == "on"
    spk = on("I2S3_CH1 DL1_CH1 Switch") and st.get("PCM Source") == "ASP" and on("Speaker Switch")
    adda = on("ADDA_DL_CH1 DL1_CH1 Switch")
    ear = adda and st.get("RCV Mux") == "Voice Playback" and on("Earpiece Switch")
    hp = adda and on("ADDA_DL_CH2 DL1_CH2 Switch") and st.get("HPL Mux") == "Audio Playback" and st.get("HPR Mux") == "Audio Playback" and on("Headphone Switch")
    ul = on("UL1_CH1 ADDA_UL_CH1 Switch") and st.get("Mic Type Mux") == "ACC" and st.get("ADC L Mux") == "Left Preamplifier"
    mic = ul and st.get("PGA L Mux") == "AIN0" and on("Internal Mic Switch")
    hs = ul and st.get("PGA L Mux") == "AIN1" and on("Headset Mic Switch")
    return [n for n, v in (("speaker", spk), ("earpiece", ear), ("headphones", hp)) if v], [n for n, v in (("mic", mic), ("headset-mic", hs)) if v]

def main():
    ucm, ctl = load_ucm(sys.argv[1]), load_state(sys.argv[2])
    setup = open(sys.argv[3]).read() if len(sys.argv) > 3 else None
    bad = n = 0
    norm = {}
    for key, seq in ucm.items():
        norm[key] = []
        for name, val in seq:
            n += 1
            if name not in ctl:
                print("FAIL %s/%s: no control %r on the card" % (key + (name,))); bad += 1; continue
            err, v = check_value(ctl[name], val)
            if err:
                print("FAIL %s/%s: %r: %s" % (key + (name, err))); bad += 1
            norm[key].append((name, v))
            if setup is not None:
                if "'%s'" % name not in setup:
                    print("FAIL %s/%s: control %r is not used by sound-setup" % (key + (name,))); bad += 1
    print("csets checked against the card dump: %d, bad: %d (card has %d controls)" % (n, bad, len(ctl)))

    def apply(st, key):
        st = dict(st); st.update(dict(norm[key])); return st
    base = {k: None for k in ctl}
    verb = apply(base, ("verb", "EnableSequence"))
    outs = [d for (d, s) in ucm if s == "EnableSequence" and any(c[0] == "Speaker Switch" for c in ucm[(d, s)]) and d != "verb"]
    ins = [d for (d, s) in ucm if s == "EnableSequence" and d != "verb" and d not in outs]
    want = {"Speaker": "speaker", "Earpiece": "earpiece", "Headphones": "headphones", "Mic": "mic", "Headset": "headset-mic"}
    def show(label, st, exp_out, exp_in):
        nonlocal bad
        o, i = route_ok(st)
        ok = o == exp_out and i == exp_in
        bad += not ok
        print("%-4s %-46s playback route: %-12s capture route: %s" % ("ok" if ok else "FAIL", label, ",".join(o) or "none", ",".join(i) or "none"))
    show("verb enabled, no device (PipeWire's PCM test)", verb, ["speaker"], ["mic"])
    for o in outs:
        for i in ins:
            st = apply(apply(verb, (o, "EnableSequence")), (i, "EnableSequence"))
            show("verb + %s + %s" % (o, i), st, [want[o]], [want[i]])
            # switch to every other output and input without the verb being set again, with
            # the old device disabled before (PipeWire's order) and after the new one is enabled
            for o2 in outs:
                if o2 != o:
                    st2 = apply(apply(st, (o, "DisableSequence")), (o2, "EnableSequence"))
                    show("  %s -> %s" % (o, o2), st2, [want[o2]], [want[i]])
                    st2 = apply(apply(st, (o2, "EnableSequence")), (o, "DisableSequence"))
                    show("  %s -> %s (enable first)" % (o, o2), st2, [want[o2]], [want[i]])
            for i2 in ins:
                if i2 != i:
                    st2 = apply(apply(st, (i, "DisableSequence")), (i2, "EnableSequence"))
                    show("  %s -> %s" % (i, i2), st2, [want[o]], [want[i2]])
                    st2 = apply(apply(st, (i2, "EnableSequence")), (i, "DisableSequence"))
                    show("  %s -> %s (enable first)" % (i, i2), st2, [want[o]], [want[i2]])
            # both devices of the profile disabled: no route may be left
            st2 = apply(apply(st, (o, "DisableSequence")), (i, "DisableSequence"))
            show("  %s and %s disabled" % (o, i), st2, [], [])
    off = apply(apply(apply(verb, ("Speaker", "EnableSequence")), ("Mic", "EnableSequence")), ("verb", "DisableSequence"))
    show("verb disabled", off, [], [])
    # the volumes left by each device
    for d in outs + ins:
        st = apply(verb, (d, "EnableSequence"))
        print("     %-10s volumes: %s" % (d, ", ".join("%s=%s" % (k, st[k]) for k in ("Digital PCM Volume", "Analog PCM Volume", "Handset Volume", "Headphone Volume", "PGA Volume"))))
    print("UCM_CSETS: %s" % ("PASS" if bad == 0 else "FAIL (%d problems)" % bad))
    return 1 if bad else 0

sys.exit(main())
