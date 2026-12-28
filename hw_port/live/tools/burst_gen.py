#!/usr/bin/env python3
# Make a short band-limited noise burst WAV (1-6 kHz), for measuring the delay between
# the two microphones. usage: burst_gen.py out.wav rms_dbfs [pre_s dur_s post_s [f1 f2]]
import sys, wave, numpy as np
out, db = sys.argv[1], float(sys.argv[2])
pre, dur, post = (float(x) for x in (sys.argv[3:6] if len(sys.argv) > 5 else (0.5, 0.5, 0.5)))
sr = 48000; n = int(dur * sr)
rng = np.random.default_rng(1)
sp = np.fft.rfft(rng.standard_normal(n)); fr = np.fft.rfftfreq(n, 1 / sr)
f1, f2 = (float(v) for v in (sys.argv[6:8] if len(sys.argv) > 7 else (1000, 6000)))
sp[(fr < f1) | (fr > f2)] = 0
x = np.fft.irfft(sp, n); x *= 10 ** (db / 20) / np.sqrt(np.mean(x ** 2))
k = int(0.01 * sr); env = np.ones(n); env[:k] = np.linspace(0, 1, k); env[-k:] = np.linspace(1, 0, k)
x = np.concatenate([np.zeros(int(pre * sr)), x * env, np.zeros(int(post * sr))])
s = np.round(np.clip(x, -1, 1) * 32767).astype("<i2")
w = wave.open(out, "wb"); w.setnchannels(2); w.setsampwidth(2); w.setframerate(sr)
w.writeframes(np.stack([s, s], 1).tobytes()); w.close()
print("%s: noise %.0f-%.0f Hz at %.0f dBFS rms, %.2f+%.2f+%.2f s" % (out, f1, f2, db, pre, dur, post))
