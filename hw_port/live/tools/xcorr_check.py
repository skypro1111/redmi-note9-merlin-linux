#!/usr/bin/env python3
# Delay between the two channels of a recording, and of each channel against the played
# file, by cross-correlation in the 1-6 kHz band. Prints numbers only.
# The first 0.4 s of the recording are ignored (switch-on pop).
# usage: xcorr_check.py rec.wav played.wav
import sys, wave, numpy as np
def load(fn):
    w = wave.open(fn, "rb"); sr, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    x = np.frombuffer(w.readframes(n), "<i2").astype(float).reshape(-1, ch) / 32768; w.close()
    return sr, x
def bp(y, sr):
    sp = np.fft.rfft(y); fr = np.fft.rfftfreq(len(y), 1 / sr); sp[(fr < 1000) | (fr > 6000)] = 0
    return np.fft.irfft(sp, len(y))
def xc(a, b, maxlag):
    # lag > 0: b is later than a. Normalised peak and the ratio to the next best peak.
    n = len(a); f = np.fft.rfft(a, 2 * n); g = np.fft.rfft(b, 2 * n)
    c = np.fft.irfft(np.conj(f) * g, 2 * n); c = np.concatenate([c[-maxlag:], c[:maxlag + 1]])
    c /= np.sqrt(np.sum(a * a) * np.sum(b * b)) + 1e-20
    k = int(np.argmax(np.abs(c))); pk = c[k]
    side = np.abs(c).copy(); side[max(0, k - 8):k + 9] = 0
    return k - maxlag, pk, np.abs(pk) / (side.max() + 1e-20)
sr, r = load(sys.argv[1]); _, p = load(sys.argv[2])
r[:int(0.4 * sr)] = 0        # the microphone bias switch-on pop is in the first 0.1 s
a, b = bp(r[:, 0], sr), bp(r[:, 1], sr)
ref = np.zeros(len(a)); m = min(len(ref), len(p)); ref[:m] = bp(p[:m, 0], sr)
env = np.convolve(a * a + b * b, np.ones(2400) / 2400, "same")
print("band 1-6 kHz rms: ch0 %.1f dBFS, ch1 %.1f dBFS; loudest 50 ms at %.2f s" % (
    10 * np.log10(np.mean(a * a) + 1e-20), 10 * np.log10(np.mean(b * b) + 1e-20), np.argmax(env) / sr))
lag, pk, ratio = xc(a, b, 480)
print("ch1 against ch0: lag %+d samples = %+.3f ms = %+.1f cm of air; correlation %.2f; peak/next %.1f" % (
    lag, lag / sr * 1e3, lag / sr * 34300, pk, ratio))
for c, y in ((0, a), (1, b)):
    lag, pk, ratio = xc(ref, y, sr)
    print("ch%d against the played file: lag %+d samples = %+.2f ms; correlation %.2f; peak/next %.1f" % (c, lag, lag / sr * 1e3, pk, ratio))
