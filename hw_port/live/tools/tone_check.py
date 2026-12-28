#!/usr/bin/env python3
# Analyse a recording on the phone: per window, the level of the whole signal and of one
# frequency. Prints numbers only; the recording itself never leaves the phone.
# usage: tone_check.py rec.wav freq_hz [window_s]
import sys, wave, numpy as np
fn, f = sys.argv[1], float(sys.argv[2])
win = float(sys.argv[3]) if len(sys.argv) > 3 else 0.25
w = wave.open(fn, "rb"); sr, ch, sw, n = w.getframerate(), w.getnchannels(), w.getsampwidth(), w.getnframes()
raw = w.readframes(n); w.close()
if sw == 2: x = np.frombuffer(raw, "<i2").astype(float) / 32768
elif sw == 4: x = np.frombuffer(raw, "<i4").astype(float) / 2147483648
elif sw == 3:
    b = np.frombuffer(raw, np.uint8).reshape(-1, 3).astype(np.int32)
    v = b[:, 0] | (b[:, 1] << 8) | (b[:, 2] << 16); v = np.where(v >= 1 << 23, v - (1 << 24), v)
    x = v.astype(float) / 8388608
x = x.reshape(-1, ch)
print("%s: %d Hz, %d ch, %d bit, %.2f s; looking for %.0f Hz" % (fn, sr, ch, sw * 8, len(x) / sr, f))
def db(v): return 20 * np.log10(max(v, 1e-10))
N = int(win * sr)
for c in range(ch):
    y = x[:, c]
    print(" ch%d: dc %+.5f, rms %.1f dBFS, peak %.1f dBFS" % (c, y.mean(), db(np.sqrt(np.mean((y - y.mean()) ** 2))), db(np.abs(y).max())))
    print("   t(s)   rms_dBFS  tone_dBFS  floor_dBFS  tone-floor  strongest_Hz")
    for i in range(0, len(y) - N + 1, N):
        seg = y[i:i + N] - y[i:i + N].mean()
        sp = np.abs(np.fft.rfft(seg * np.hanning(N))) / (N / 4)      # amplitude, hann corrected
        fr = np.fft.rfftfreq(N, 1 / sr)
        k = int(round(f * N / sr))
        tone = sp[k - 1:k + 2].max()
        band = (fr > 300) & (fr < 8000) & (np.abs(fr - f) > 60)       # median of the rest = floor
        floor = np.median(sp[band])
        kmax = np.argmax(np.where(fr > 150, sp, 0))
        print("   %5.2f  %8.1f  %9.1f  %10.1f  %10.1f  %12.0f" % (i / sr, db(np.sqrt(np.mean(seg ** 2))), db(tone), db(floor), db(tone) - db(floor), fr[kmax]))
