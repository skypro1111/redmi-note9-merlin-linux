#!/usr/bin/env python3
# audiotool.py: helpers for the MT6358 downlink tests on the Redmi Note 9 (merlin), run ON THE
# PHONE as root. Everything here only reads (debugfs, sysfs) or writes WAV files in /tmp; it
# prints numbers, never audio. Register names and expected values: see ../NOTES.md.
#
#   audiotool.py gen-tone out.wav freq_hz level_dbfs pre_s tone_s post_s [channels: 2|1]
#   audiotool.py gen-dc   out.wav left right seconds     constant level, fraction of full scale
#                                                       (-1..1), with 0.3 s ramps: no click
#   audiotool.py check-tone rec.wav freq_hz pre_s tone_s   tone level against noise, per channel
#   audiotool.py check-burst rec.wav freq_hz pre_s tone_s  the same for a short tone (1 s)
#   audiotool.py pmic [addr ...]        PMIC registers through regmap debugfs (hex addresses)
#   audiotool.py pmic-table earpiece|headphones [volume]   downlink registers against the
#                                       values the driver sequence should leave while playing
#   audiotool.py pmic-mon [n]           the PMIC's MTKAIF receive and DAC input monitors, n times
#   audiotool.py afe                    SoC audio registers with the downlink checks
#   audiotool.py afe-mon [n]            SoC downlink monitors, n times
#   audiotool.py pins                   hardware state of the eight MTKAIF pins of the SoC
#   audiotool.py dapm                   powered DAPM widgets
#   audiotool.py adc name [n]           n readings in mV of a PMIC ADC channel (hp_ofs_cal, acc_det)
import glob, math, os, re, struct, sys, time, wave

DBG = "/sys/kernel/debug"


def die(msg):
    print("audiotool: " + msg, file=sys.stderr)
    sys.exit(2)


# ---------------------------------------------------------------- WAV files
def write_wav(fn, left, right, sr=48000):
    """right = None writes a one channel file."""
    import numpy as np
    ch = 1 if right is None else 2
    st = np.zeros((len(left), ch), "<i2")
    st[:, 0] = np.round(np.clip(left, -1, 1) * 32767)
    if ch == 2:
        st[:, 1] = np.round(np.clip(right, -1, 1) * 32767)
    w = wave.open(fn, "wb"); w.setnchannels(ch); w.setsampwidth(2); w.setframerate(sr)
    w.writeframes(st.tobytes()); w.close()


def gen_tone(fn, f, db, pre, dur, post, channels=2):
    import numpy as np
    sr = 48000
    t = np.arange(int(dur * sr)) / sr
    x = np.sin(2 * np.pi * f * t) * 10 ** (db / 20)
    n = int(0.02 * sr)                          # 20 ms fades, no click
    env = np.ones_like(x); env[:n] = np.linspace(0, 1, n); env[-n:] = np.linspace(1, 0, n)
    x = np.concatenate([np.zeros(int(pre * sr)), x * env, np.zeros(int(post * sr))])
    write_wav(fn, x, x if channels == 2 else None)
    print("%s: %.0f Hz at %.0f dBFS, %.2f+%.2f+%.2f s, %d channel(s)" % (fn, f, db, pre, dur, post, channels))


def gen_dc(fn, left, right, seconds):
    import numpy as np
    sr = 48000
    n = int(seconds * sr); r = int(0.3 * sr)
    env = np.ones(n)
    ramp = 0.5 - 0.5 * np.cos(np.pi * np.arange(r) / r)    # raised cosine, below 2 Hz
    env[:r] = ramp; env[-r:] = ramp[::-1]
    write_wav(fn, env * left, env * right)
    print("%s: DC left %+.3f right %+.3f of full scale, %.1f s" % (fn, left, right, seconds))


def read_wav(fn):
    import numpy as np
    w = wave.open(fn, "rb")
    sr, ch, sw, n = w.getframerate(), w.getnchannels(), w.getsampwidth(), w.getnframes()
    raw = w.readframes(n); w.close()
    if sw != 2:
        die("only 16 bit recordings are handled")
    return sr, np.frombuffer(raw, "<i2").astype(float).reshape(-1, ch) / 32768


def db(v):
    return 20 * math.log10(max(v, 1e-10))


def bin_level(seg, sr, f):
    """Amplitude (peak, 0 dBFS = full scale sine) of one frequency in a segment."""
    import numpy as np
    n = len(seg)
    t = np.arange(n) / sr
    win = np.hanning(n)
    return abs(np.dot(seg * win, np.exp(-2j * np.pi * f * t))) / (win.sum() / 2)


def check_tone(fn, f, pre, dur):
    """Tone level in the tone window against (a) the noise floor in the silence before the tone
    (mean power of the tone frequency and ten neighbour frequencies; one frequency alone
    scatters too much) and (b) the strongest neighbour frequency in the tone window. PASS needs
    both margins. A steady interferer exactly on the tone frequency is not excluded here; the
    caller's control run (same stream, output switched off) excludes it.
    pre = time in the recording at which the tone was sent (at least 2 s), dur = its length
    (at least 1.5 s)."""
    import numpy as np
    sr, x = read_wav(fn)
    need_sil, need_nb = 15.0, 10.0
    # Playback and recording both start with an unknown delay (codec power-up), so the windows
    # keep 0.4 to 0.6 s away from the nominal start and end of the tone. The silence window is
    # the 1.1 s that end 0.6 s before the tone: the caller makes the lead-in long enough that
    # this is well after the start of playback (amplifier power-up click).
    a0, a1 = int((pre + 0.4) * sr), int((pre + dur - 0.5) * sr)
    s0, s1 = int((pre - 1.7) * sr), int((pre - 0.6) * sr)
    if a1 > len(x) or s0 < int(0.3 * sr) or a1 - a0 < sr // 2:
        die("recording too short for these times")
    ok_any = False
    out = []
    for c in range(x.shape[1]):
        y = x[:, c] - x[:, c].mean()
        tone = db(bin_level(y[a0:a1], sr, f))
        offs = (-290, -230, -170, -110, -60, 60, 110, 170, 230, 290)
        sil = db(float(np.sqrt(np.mean([bin_level(y[s0:s1], sr, f + d) ** 2 for d in (0,) + offs]))))
        nb = max(db(bin_level(y[a0:a1], sr, f + d)) for d in offs)
        rms = db(float(np.sqrt(np.mean(y[a0:a1] ** 2))))
        ok = tone - sil >= need_sil and tone - nb >= need_nb
        ok_any |= ok
        out.append((tone, sil, nb, rms, ok))
        print("ch%d: tone %.1f dBFS, noise floor in silence %.1f (margin %.1f, need %.0f), "
              "strongest neighbour %.1f (margin %.1f, need %.0f), rms %.1f dBFS -> %s"
              % (c, tone, sil, tone - sil, need_sil, nb, tone - nb, need_nb, rms, "tone present" if ok else "no tone"))
    if len(out) == 2:
        print("level difference ch0-ch1: %+.1f dB" % (out[0][0] - out[1][0]))
    return 0 if ok_any else 1


def check_burst(fn, f, pre, dur):
    """check_tone for a short tone (about 1 s). The recording is cut into 0.25 s windows every
    0.125 s. Tone level = the best window that starts between 0.2 s before and 0.5 s after the
    nominal tone (start delay of playback unknown). Noise floor = mean power of the tone
    frequency and ten neighbours over the windows between 1.1 and 0.4 s before the tone, which
    the caller keeps clear of the start of playback. PASS per channel: the tone is 15 dB over
    the floor and 10 dB over the strongest neighbour frequency in its own window. Exit 0 if any
    channel passes. pre must be at least 1.5 s."""
    import numpy as np
    sr, x = read_wav(fn)
    need_sil, need_nb = 15.0, 10.0
    offs = (-290, -230, -170, -110, -60, 60, 110, 170, 230, 290)
    n, hop = int(0.25 * sr), int(0.125 * sr)
    if pre < 1.5 or len(x) < int((pre + dur) * sr):
        die("recording too short for these times")
    starts = range(0, len(x) - n + 1, hop)
    tone_w = [i for i in starts if (pre - 0.2) * sr <= i <= (pre + dur + 0.5) * sr - n]
    sil_w = [i for i in starts if (pre - 1.1) * sr <= i and i + n <= (pre - 0.4) * sr]
    ok_any = False
    out = []
    for c in range(x.shape[1]):
        y = x[:, c] - x[:, c].mean()
        lv = [bin_level(y[i:i + n], sr, f) for i in tone_w]
        k = int(np.argmax(lv)); i = tone_w[k]
        tone = db(lv[k])
        nb = max(db(bin_level(y[i:i + n], sr, f + d)) for d in offs)
        sil = db(float(np.sqrt(np.mean([bin_level(y[j:j + n], sr, f + d) ** 2 for j in sil_w for d in (0,) + offs]))))
        seen = sum(1 for v in lv if db(v) >= sil + need_sil)
        ok = tone - sil >= need_sil and tone - nb >= need_nb
        ok_any |= ok
        out.append(tone)
        print("ch%d: dc %+.5f, rms %.1f dBFS; tone %.1f dBFS at %.2f s (in %d of %d windows), noise floor %.1f "
              "(margin %.1f, need %.0f), strongest neighbour %.1f (margin %.1f, need %.0f) -> %s"
              % (c, x[:, c].mean(), db(float(np.sqrt(np.mean(y ** 2)))), tone, i / sr, seen, len(lv), sil,
                 tone - sil, need_sil, nb, tone - nb, need_nb, "tone present" if ok else "no tone"))
    if len(out) == 2:
        print("level difference ch0-ch1: %+.1f dB" % (out[0] - out[1]))
    return 0 if ok_any else 1


# ---------------------------------------------------------------- regmap debugfs
def regmap_file(*patterns):
    for pattern in patterns:
        c = sorted(glob.glob(DBG + "/regmap/*" + pattern + "*/registers"))
        if c:
            return c[0]
    die("no regmap debugfs entry matching %s (is debugfs mounted, are you root?)" % " or ".join("*%s*" % p for p in patterns))


class Pmic:
    """PMIC registers one by one. The pwrap regmap has 16 bit registers with stride 2 and no
    holes, so every line of the debugfs file is 'xxxx: xxxx\\n' (11 bytes) and register r is line
    r/2. Only the lines asked for are read (each read is one pwrap transfer)."""
    def __init__(self):
        self.fn = regmap_file("pwrap")
        self.f = open(self.fn, "rb", buffering=0)

    def rd(self, reg):
        self.f.seek((reg // 2) * 11)
        line = self.f.read(11).decode("ascii", "replace")
        m = re.match(r"([0-9a-f]{4}): ([0-9a-fX]{4})\n", line)
        if not m or int(m.group(1), 16) != reg:
            die("unexpected regmap debugfs line %r for register 0x%04x in %s" % (line, reg, self.fn))
        return None if "X" in m.group(2) else int(m.group(2), 16)


def afe_dump():
    """All SoC audio registers. Not volatile registers come from the regmap cache (what the
    driver wrote); volatile ones (clock gates, monitors) from the hardware, or 'X' when the
    block is runtime suspended."""
    fn = regmap_file("11220000", "audio-controller", "audiosys")
    regs = {}
    for line in open(fn):
        m = re.match(r"([0-9a-f]+): ([0-9a-fX]+)", line)
        if m:
            regs[int(m.group(1), 16)] = None if "X" in m.group(2) else int(m.group(2), 16)
    return fn, regs


def fmt(v, w=4):
    return "-" * w if v is None else "%0*x" % (w, v)


# PMIC downlink registers: (address, name)
PMIC_NAMES = [
    (0x0030, "SMT_CON1"), (0x003c, "DRV_CON3"), (0x0088, "GPIO_DIR0"), (0x00d8, "GPIO_MODE2"),
    (0x07ac, "DCXO_CW14"), (0x220c, "AUD_TOP_CKPDN_CON0"), (0x223a, "AUDNCP_CLKDIV_CON0"),
    (0x223c, "AUDNCP_CLKDIV_CON1"), (0x223e, "AUDNCP_CLKDIV_CON2"), (0x2240, "AUDNCP_CLKDIV_CON3"),
    (0x2242, "AUDNCP_CLKDIV_CON4"), (0x2288, "AFE_UL_DL_CON0"), (0x228a, "AFE_DL_SRC2_CON0_L"),
    (0x2290, "AFE_TOP_CON0"), (0x2292, "AUDIO_TOP_CON0"), (0x2296, "AFUNC_AUD_CON0"),
    (0x229a, "AFUNC_AUD_CON2"), (0x22b4, "AFE_ADDA_MTKAIF_CFG0"), (0x22b6, "AFE_ADDA_MTKAIF_RX_CFG0"),
    (0x22c0, "AFE_SGEN_CFG0"), (0x22c2, "AFE_SGEN_CFG1"), (0x22cc, "AFE_AUD_PAD_TOP"),
    (0x2408, "AUDDEC_ANA_CON0"), (0x240a, "AUDDEC_ANA_CON1"), (0x240c, "AUDDEC_ANA_CON2"),
    (0x2414, "AUDDEC_ANA_CON6"), (0x2416, "AUDDEC_ANA_CON7"), (0x2418, "AUDDEC_ANA_CON8"),
    (0x241a, "AUDDEC_ANA_CON9"), (0x241c, "AUDDEC_ANA_CON10"), (0x241e, "AUDDEC_ANA_CON11"),
    (0x2420, "AUDDEC_ANA_CON12"), (0x2422, "AUDDEC_ANA_CON13"), (0x2424, "AUDDEC_ANA_CON14"),
    (0x2426, "AUDDEC_ANA_CON15"), (0x2488, "ZCD_CON0"), (0x248c, "ZCD_CON2"), (0x248e, "ZCD_CON3"),
    (0x2522, "ACCDET_CON13"),
]

# What must be true while a stream plays: (address, mask, value, group, why). Group D = digital
# part and clocks of the PMIC, E = analog part. Sources: NOTES.md section 3.
COMMON = [
    (0x00d8, 0x0fff, 0x0249, "D", "PMIC MOSI pads in audio mode (playback_gpio_set)"),
    (0x07ac, 0x2000, 0x2000, "D", "26 MHz audio clock buffer on (CLK_BUF)"),
    (0x220c, 0x0066, 0x0000, "D", "AUD, AUDIF, ZCD13M, AUDNCP clocks not gated"),
    (0x2292, 0x00c0, 0x0000, "D", "PDN_AFE and PDN_DAC clear"),
    (0x2288, 0x0001, 0x0001, "D", "AFE_ON"),
    (0x228a, 0x0001, 0x0001, "D", "downlink SRC on (AIF_RX)"),
    (0x2290, 0x0001, 0x0000, "D", "DAC input = normal path, not the sine generator"),
    (0x2296, 0xffff, 0xcba1, "D", "scrambler clock on (mt_aif_in_event)"),
    (0x229a, 0xffff, 0x000b, "D", "SDM power and FIFO on (mt_aif_in_event)"),
    (0x2424, 0x1055, 0x1055, "E", "cap-less LDOs 1.5 V on"),
    (0x2426, 0x0001, 0x0001, "E", "NV regulator -1.2 V on"),
    (0x2422, 0x0011, 0x0001, "E", "AUD_CLK on, AUDGLB not powered down"),
    (0x223c, 0xffff, 0x0001, "E", "NCP: DA_600K_NCP_VA18 on"),
    (0x223e, 0xffff, 0x002c, "E", "NCP clock 604 kHz"),
    (0x2240, 0xffff, 0x0000, "E", "NCP enabled"),
]
EARPIECE = COMMON + [
    (0x2408, 0x000f, 0x0009, "E", "left DAC on"),
    (0x2414, 0xffff, 0x009b, "E", "HS driver on, HS mux = DAC (mt_rcv_event last write)"),
    (0x241a, 0xffff, 0x0001, "E", "DAC low noise mode"),
    (0x241e, 0xffff, 0x4900, "E", "bias current setting"),
    (0x2420, 0xffff, 0x0055, "E", "IBIST on"),
    (0x240c, 0xffff, 0x4000, "E", "AU_REFN ESD resistance reduced"),
]
HEADPHONES = COMMON + [
    (0x2408, 0x00ff, 0x00ff, "E", "both DACs and both HP drivers on"),
    (0x2408, 0x0f00, 0x0a00, "E", "HPL and HPR mux = DAC"),
]


def pmic_table(mode, volume):
    p = Pmic()
    table = EARPIECE if mode == "earpiece" else HEADPHONES
    names = dict(PMIC_NAMES)
    bad = {"D": 0, "E": 0}
    print("PMIC downlink registers while playing (%s):" % mode)
    for reg, mask, want, grp, why in table:
        v = p.rd(reg)
        ok = v is not None and (v & mask) == want
        bad[grp] += not ok
        print("  %s %04x %-20s = %s  want (&%04x)==%04x  %-5s %s" % (grp, reg, names.get(reg, "?"), fmt(v), mask, want, "ok" if ok else "DIFF", why))
    if volume is not None:
        reg = 0x248e if mode == "earpiece" else 0x248c
        v = p.rd(reg)
        want = 0x12 - volume if mode == "earpiece" else (0x12 - volume) | ((0x12 - volume) << 7)
        mask = 0x1f if mode == "earpiece" else 0xf9f
        ok = v is not None and (v & mask) == want
        bad["E"] += not ok
        print("  E %04x %-20s = %s  want (&%04x)==%04x  %-5s amplifier gain as set by the volume control" % (reg, names[reg], fmt(v), mask, want, "ok" if ok else "DIFF"))
    print("for information (differences from the vendor driver, see NOTES.md):")
    for reg, note in ((0x0030, "vendor sets bits 0x0ff0 (Schmitt trigger of the PMIC audio pads); mainline does not"),
                      (0x003c, "mainline writes 0x8888, vendor 0xaaaa (drive of the PMIC MISO pads)"),
                      (0x2522, "mainline writes 0x700e (accdet comparator and MICBIAS1 forced on); the accdet module is expected to leave 0 here"),
                      (0x2418, "trim buffer and HP detect: 0 unless a test uses it")):
        print("  - %04x %-20s = %s  %s" % (reg, names[reg], fmt(p.rd(reg)), note))
    print("PMIC_DIGITAL: %s" % ("PASS" if not bad["D"] else "FAIL (%d differences)" % bad["D"]))
    print("PMIC_ANALOG_REGS: %s" % ("PASS" if not bad["E"] else "FAIL (%d differences)" % bad["E"]))
    return 1 if bad["D"] or bad["E"] else 0


def pmic_mon(n):
    """MTKAIF receive side of the PMIC. Fields (mainline mt6358.h):
    22ae MON1: bit14 sync pin, bit13 data2 pin, bit12 data1 pin (sampled levels), bit11 search
    fail, bit8 invalid flag, [7:0] invalid cycles. 22b2 MON3: received sample, [7:0] ch1,
    [15:8] ch2. 22a4 AFUNC_AUD_MON0: scrambler output to the DAC, [15:8] L, [7:0] R.
    22ac MON0 [11:0]: receive FIFO status. 22aa: bit1 FIFO write full, bit0 read empty.
    22b0 MON2: sample the PMIC sends on the uplink, [7:0] ch1, [15:8] ch2. The uplink is known
    to work, so MON2 during a capture is the control: if it does not move there, these monitor
    registers tell nothing."""
    p = Pmic()
    seen = {r: set() for r in (0x22ae, 0x22b2, 0x22a4, 0x22ac, 0x22aa, 0x22b0)}
    print("  n  MON1(22ae) sync d2 d1 fail inv  MON3(22b2) rx_ch1 rx_ch2  AUD_MON0(22a4)  MON0(22ac) FIFO_LOG(22aa) MON2(22b0)")
    for i in range(n):
        v = {r: p.rd(r) or 0 for r in seen}
        for r in seen:
            seen[r].add(v[r])
        m1, m3 = v[0x22ae], v[0x22b2]
        print("  %2d  %04x       %d    %d  %d  %d    %d    %04x       %02x     %02x      %04x            %04x       %04x           %04x"
              % (i, m1, m1 >> 14 & 1, m1 >> 13 & 1, m1 >> 12 & 1, m1 >> 11 & 1, m1 >> 8 & 1, m3, m3 & 0xff, m3 >> 8, v[0x22a4], v[0x22ac], v[0x22aa], v[0x22b0]))
        time.sleep(0.02)
    pins = set()
    for m1 in seen[0x22ae]:
        pins.add(m1 >> 12 & 7)
    print("MON_SUMMARY rx_values=%s dac_in_values=%s pin_patterns=%d rx_distinct=%d dac_in_distinct=%d tx_distinct=%d tx_values=%s"
          % (",".join("%04x" % x for x in sorted(seen[0x22b2])[:8]), ",".join("%04x" % x for x in sorted(seen[0x22a4])[:8]),
             len(pins), len(seen[0x22b2]), len(seen[0x22a4]), len(seen[0x22b0]), ",".join("%04x" % x for x in sorted(seen[0x22b0])[:8])))


AFE_NAMES = [
    (0x000, "AUDIO_TOP_CON0"), (0x010, "AFE_DAC_CON0"), (0x02c, "AFE_CONN3"), (0x030, "AFE_CONN4"),
    (0x108, "AFE_ADDA_DL_SRC2_CON0"), (0x10c, "AFE_ADDA_DL_SRC2_CON1"), (0x120, "AFE_ADDA_TOP_CON0"),
    (0x124, "AFE_ADDA_UL_DL_CON0"), (0x260, "AFE_ADDA_PREDIS_CON0"), (0xc50, "AFE_ADDA_DL_SDM_DCCOMP_CON"),
    (0xe00, "AFE_ADDA_MTKAIF_CFG0"), (0xe40, "AFE_AUD_PAD_TOP"),
]
AFE_MON = [(0xc60, "DL_SDM_FIFO_MON"), (0xc64, "DL_SRC_LCH_MON"), (0xc68, "DL_SRC_RCH_MON"), (0xc6c, "DL_SDM_OUT_MON"), (0x2ec, "AFE_DAC_MON")]
AFE_CHECKS = [
    (0x000, 1 << 2, 0, "AFE clock not gated (PDN_AFE)"),
    (0x000, 1 << 25, 0, "DAC clock not gated (aud_dac_clk)"),
    (0x000, 1 << 26, 0, "DAC predistortion clock not gated (aud_dac_predis_clk)"),
    (0x010, 0x3, 0x3, "AFE_ON and DL1_ON"),
    (0x02c, 1 << 5, 1 << 5, "DL1_CH1 (I5) routed to ADDA_DL_CH1 (O3)"),
    (0x030, 1 << 6, 1 << 6, "DL1_CH2 (I6) routed to ADDA_DL_CH2 (O4)"),
    (0x108, 0x1, 0x1, "downlink SRC on (ADDA Playback Enable)"),
    (0x108, 0xf << 28, 8 << 28, "downlink rate field = 48 kHz"),
    (0x124, 0x1, 0x1, "ADDA_AFE_ON"),
]


def afe():
    fn, regs = afe_dump()
    print("SoC audio registers (%s):" % fn)
    for reg, name in AFE_NAMES:
        print("  %03x %-28s = %s" % (reg, name, fmt(regs.get(reg), 8)))
    bad = 0
    for reg, mask, want, why in AFE_CHECKS:
        v = regs.get(reg)
        ok = v is not None and (v & mask) == want
        bad += not ok
        print("  check %03x (&%08x)==%08x  %-5s %s" % (reg, mask, want, "ok" if ok else "DIFF", why))
    if regs.get(0) is None:
        print("  AUDIO_TOP_CON0 is not readable: the audio block is runtime suspended, no stream is open")
    print("SOC_AFE: %s" % ("PASS" if not bad else "FAIL (%d differences)" % bad))
    return 1 if bad else 0


def afe_mon(n):
    seen = {r: set() for r, _ in AFE_MON}
    print("  n  " + "  ".join("%-15s" % name for _, name in AFE_MON))
    for i in range(n):
        _, regs = afe_dump()
        for r in seen:
            seen[r].add(regs.get(r))
        print("  %2d  " % i + "  ".join("%-15s" % fmt(regs.get(r), 8) for r, _ in AFE_MON))
    print("AFE_MON_SUMMARY " + " ".join("%s_distinct=%d" % (name, len(seen[r])) for r, name in AFE_MON)
          + " src_l=%s" % ",".join(fmt(x, 8) for x in sorted(seen[0xc64], key=lambda v: v or 0)[:6]))


def pins():
    """pinctrl-paris prints per pin 'NNN: m d o i DD s e p u' = mux mode, direction, output
    level, input level, drive, schmitt, input enable, pull enable, pull up."""
    want = {136: "AUD_CLK_MOSI", 137: "AUD_SYNC_MOSI", 138: "AUD_DAT_MOSI0", 139: "AUD_DAT_MOSI1",
            140: "AUD_CLK_MISO", 141: "AUD_SYNC_MISO", 142: "AUD_DAT_MISO0", 143: "AUD_DAT_MISO1"}
    found = {}
    for fn in glob.glob(DBG + "/pinctrl/*/pins"):
        for line in open(fn, errors="replace"):
            m = re.search(r"\b(\d{3}): (\d)(\d)(\d)(\d)(\d\d)(\d)(\d)(\d)(\d)", line)
            if m and int(m.group(1)) in want:
                found[int(m.group(1))] = m.groups()[1:]
    if not found:
        die("no pin lines found under %s/pinctrl/*/pins" % DBG)
    bad = 0
    print("  pin  name            mode dir out in drive smt ies pullen pullup")
    for p in sorted(want):
        g = found.get(p)
        if not g:
            print("  %d  %-15s not found" % (p, want[p])); bad += p < 140; continue
        ok = g[0] == "1" or p >= 140
        bad += not ok
        print("  %d  %-15s %s    %s   %s   %s  %s    %s   %s   %s      %s   %s"
              % ((p, want[p]) + g + ("" if p >= 140 else ("ok" if ok else "NOT IN AUDIO MODE"),)))
    print("SOC_PINS: %s (pins 136-139 must be in mode 1 while a downlink stream plays)" % ("PASS" if not bad else "FAIL"))
    return 1 if bad else 0


def dapm():
    on = []
    for root, _, files in os.walk(DBG + "/asoc"):
        if os.path.basename(root) != "dapm":
            continue
        for f in files:
            try:
                first = open(os.path.join(root, f), errors="replace").readline()
            except OSError:
                continue
            if re.search(r":\s+On\b", first):
                on.append(f)
    print("powered DAPM widgets: " + ", ".join(sorted(set(on))))
    need = ["Receiver", "RCV Mux", "DACL", "AIF_RX", "ADDA Playback", "DL1"]
    hp = ["Headphone L", "Headphone R", "HPL Mux", "HPR Mux", "DACL", "DACR", "AIF_RX", "ADDA Playback", "DL1"]
    for label, lst in (("earpiece", need), ("headphones", hp)):
        miss = [w for w in lst if w not in on]
        print("DAPM_%s: %s" % (label.upper(), "PASS" if not miss else "missing " + ", ".join(miss)))


def adc(name, n):
    base = "/sys/bus/iio/devices/"
    for d in sorted(os.listdir(base)):
        p = base + d + "/"
        try:
            if open(p + "name").read().strip() != "MT6358":
                continue
        except OSError:
            continue
        for lab in glob.glob(p + "in_voltage*_label"):
            if open(lab).read().strip() == name:
                raw, sc = lab.replace("_label", "_raw"), lab.replace("_label", "_scale")
                scale = float(open(sc).read())
                vals = []
                for _ in range(n):
                    vals.append(float(open(raw).read()) * scale)
                mean = sum(vals) / n
                sd = math.sqrt(sum((v - mean) ** 2 for v in vals) / n)
                print("%s mean_mV=%.2f sd_mV=%.2f n=%d min=%.2f max=%.2f" % (name, mean, sd, n, min(vals), max(vals)))
                return 0
    die("PMIC ADC channel %s not found" % name)


def main():
    a = sys.argv[1:]
    if not a:
        for line in open(__file__).read().split("\n")[1:]:
            if not line.startswith("#"):
                break
            print(line[2:])
        return 2
    c = a[0]
    if c == "gen-tone": gen_tone(a[1], float(a[2]), float(a[3]), float(a[4]), float(a[5]), float(a[6]), int(a[7]) if len(a) > 7 else 2); return 0
    if c == "gen-dc": gen_dc(a[1], float(a[2]), float(a[3]), float(a[4])); return 0
    if c == "check-tone": return check_tone(a[1], float(a[2]), float(a[3]), float(a[4]))
    if c == "check-burst": return check_burst(a[1], float(a[2]), float(a[3]), float(a[4]))
    if c == "pmic":
        p = Pmic(); names = dict(PMIC_NAMES)
        for reg in ([int(x, 16) for x in a[1:]] or [r for r, _ in PMIC_NAMES]):
            print("%04x: %s %s" % (reg, fmt(p.rd(reg)), names.get(reg, "")))
        return 0
    if c == "pmic-table": return pmic_table(a[1], int(a[2]) if len(a) > 2 else None)
    if c == "pmic-mon": pmic_mon(int(a[1]) if len(a) > 1 else 12); return 0
    if c == "afe": return afe()
    if c == "afe-mon": afe_mon(int(a[1]) if len(a) > 1 else 4); return 0
    if c == "pins": return pins()
    if c == "dapm": dapm(); return 0
    if c == "adc": return adc(a[1], int(a[2]) if len(a) > 2 else 8)
    die("unknown command " + c)


if __name__ == "__main__":
    sys.exit(main())
