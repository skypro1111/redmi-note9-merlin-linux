#!/usr/bin/env python3
# Transfer function from the amplifier's voltage monitor (rec2 ch0) to each microphone
# (rec ch0, ch1) in third-octave bands, from a wide-band noise burst, with the coherence
# (1 = the microphone signal in that band comes from the played signal). Numbers only.
# usage: tf_check.py rec_mics.wav rec_vmon.wav
import sys, wave, numpy as np
def load(fn):
    w = wave.open(fn, "rb"); sr, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    x = np.frombuffer(w.readframes(n), "<i2").astype(float).reshape(-1, ch) / 32768; w.close()
    return sr, x
sr, m = load(sys.argv[1]); _, v = load(sys.argv[2])
n = min(len(m), len(v)); m, v = m[:n], v[:n]
e = np.convolve(v[:, 0] ** 2, np.ones(4800) / 4800, "same"); on = np.where(e > e.max() / 4)[0]
a, b = on[0] + 2400, on[-1] - 2400                     # the part where the burst plays
N = 4096; hop = N // 2; win = np.hanning(N)
def spec(x): return np.array([np.fft.rfft(x[i:i + N] * win) for i in range(a, b - N, hop)])
V = spec(v[:, 0]); fr = np.fft.rfftfreq(N, 1 / sr)
print("burst from %.2f to %.2f s, %d segments" % (a / sr, b / sr, len(V)))
print("  band_Hz   ch0: gain_dB coher | ch1: gain_dB coher")
Svv = np.mean(np.abs(V) ** 2, 0)
res = []
for c in (0, 1):
    X = spec(m[:, c]); Sxx = np.mean(np.abs(X) ** 2, 0); Sxv = np.mean(X * np.conj(V), 0)
    res.append((Sxx, Sxv))
fc = 250.0
while fc < 11000:
    k = (fr >= fc / 2 ** (1 / 6)) & (fr < fc * 2 ** (1 / 6)); o = []
    for Sxx, Sxv in res:
        g = 10 * np.log10(np.sum(np.abs(Sxv[k]) ** 2) / np.sum(Svv[k]) ** 2 + 1e-30)
        coh = np.sum(np.abs(Sxv[k]) ** 2) / (np.sum(Sxx[k] * Svv[k]) + 1e-30)
        o.append("%7.1f  %4.2f" % (g, coh))
    print("  %7.0f   %s | %s" % (fc, o[0], o[1]))
    fc *= 2 ** (1 / 3)
