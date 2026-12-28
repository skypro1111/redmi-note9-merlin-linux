#!/usr/bin/env python3
# Impulse response of the path "played file -> each recorded channel" from a noise burst,
# by cross-correlation in the 1-6 kHz band. Shows when the sound arrives at each
# microphone and how long it rings: sound through air is late by 0.03 ms per cm and
# smeared by the speaker and the case; electrical leakage is immediate and compact.
# The first 0.4 s of the recording are ignored (switch-on pop). Prints numbers only.
# usage: ir_check.py rec.wav played.wav
import sys, wave, numpy as np
def load(fn):
    w = wave.open(fn, "rb"); sr, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    x = np.frombuffer(w.readframes(n), "<i2").astype(float).reshape(-1, ch) / 32768; w.close()
    return sr, x
sr, r = load(sys.argv[1]); _, p = load(sys.argv[2])
r[:int(0.4 * sr)] = 0
n = 1 << int(np.ceil(np.log2(len(r) + len(p))))
fr = np.fft.rfftfreq(n, 1 / sr); band = (fr >= 1000) & (fr <= 6000)
P = np.fft.rfft(p[:, 0], n)
env = []
for c in range(r.shape[1]):
    X = np.fft.rfft(r[:, c], n) * np.conj(P) * band
    # analytic signal of the correlation: one-sided spectrum, then magnitude = envelope
    full = np.zeros(n, complex); full[:len(X)] = 2 * X
    env.append(np.abs(np.fft.ifft(full)))
k0 = [int(np.argmax(e[:sr])) for e in env]            # search lags 0..1 s
base = min(k0)
for c, e in enumerate(env):
    pk = e[k0[c]]; noise = np.median(e[:sr])
    w = lambda a, b: np.sum(e[base + int(a * sr / 1000):base + int(b * sr / 1000)] ** 2)
    tot = w(-1, 12)
    print("ch%d: arrival peak at %.3f ms after the file start offset (%+d samples against the earliest channel = %+.2f ms = %+.1f cm of air); peak/median %.0f" % (
        c, k0[c] / sr * 1e3, k0[c] - base, (k0[c] - base) / sr * 1e3, (k0[c] - base) / sr * 34300, pk / noise))
    print("     energy: -1..+0.3 ms %2.0f%%, 0.3..1 ms %2.0f%%, 1..3 ms %2.0f%%, 3..12 ms %2.0f%%" % (
        100 * w(-1, 0.3) / tot, 100 * w(0.3, 1) / tot, 100 * w(1, 3) / tot, 100 * w(3, 12) / tot))
    step = int(0.125 * sr / 1000)
    prof = [e[base + i * step:base + (i + 1) * step].max() / pk for i in range(-4, 28)]
    print("     envelope, 0.125 ms steps from -0.5 ms: " + " ".join("%2.0f" % (99 * v) for v in prof))
