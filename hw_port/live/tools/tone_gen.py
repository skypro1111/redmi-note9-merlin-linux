#!/usr/bin/env python3
# Make a short test tone WAV: silence, tone, silence. 48 kHz, 16 bit, stereo.
# usage: tone_gen.py out.wav freq_hz level_dbfs [pre_s tone_s post_s] [channels: L|R|LR]
import sys, wave, numpy as np
out, f, db = sys.argv[1], float(sys.argv[2]), float(sys.argv[3])
pre, dur, post = (float(x) for x in (sys.argv[4:7] if len(sys.argv) > 6 else (0.5, 1.0, 0.5)))
chs = sys.argv[7] if len(sys.argv) > 7 else "LR"
sr = 48000
t = np.arange(int(dur * sr)) / sr
x = np.sin(2 * np.pi * f * t) * 10 ** (db / 20)
n = int(0.02 * sr)                      # 20 ms fade in and out, no click
env = np.ones_like(x); env[:n] = np.linspace(0, 1, n); env[-n:] = np.linspace(1, 0, n)
x = np.concatenate([np.zeros(int(pre * sr)), x * env, np.zeros(int(post * sr))])
s = np.round(x * 32767).astype("<i2")
st = np.zeros((len(s), 2), "<i2")
if "L" in chs: st[:, 0] = s
if "R" in chs: st[:, 1] = s
w = wave.open(out, "wb"); w.setnchannels(2); w.setsampwidth(2); w.setframerate(sr)
w.writeframes(st.tobytes()); w.close()
print("%s: %.0f Hz at %.0f dBFS, %.2f+%.2f+%.2f s, channels %s" % (out, f, db, pre, dur, post, chs))
