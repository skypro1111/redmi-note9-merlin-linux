# MT6358 audio on the Redmi Note 9 (merlin): earpiece, headphones, jack detection

Agent `audio`, offline. Sections 1 to 8 were written before anything here had run on the
phone. "Proven" below means proven by reading and comparing source, device trees and the live
agent's report; everything that needs the hardware is listed as a live check with its expected
output.

Update after the first live run (results in `hw_port/TEST_LOG.md`, section "Audio"): the
downlink checks pass up to the PMIC analog registers (LINK "UNCLEAR"), `dl_dc_test.sh earpiece`
says RESPONDS (HSP/HSN move by +86 / -87 mV), the microphones still hear no earpiece tone, so
what is left is acoustic and needs a listener. `mt6358_accdet.ko` loads; the unit reset does
not clear `ACCDET_CON13` (the driver's own write does), so the assumption of section 6.2 was
wrong in that point and the fallback write is what counts. Plug and key tests are still open.

Section 9 (ALSA UCM profile for PipeWire) was added afterwards.

Abbreviations for sources:

| Tag | File |
|---|---|
| VC | vendor `/k/kernel/sound/soc/codecs/mt6358.c` |
| VA | vendor `/k/kernel/sound/soc/mediatek/mt6768/mt6768-dai-adda.c` |
| VM | vendor `/k/kernel/sound/soc/mediatek/mt6768/mt6768-mt6358.c` |
| VD | vendor `/k/kernel/drivers/misc/mediatek/accdet/mt6358/accdet.c` |
| VR | vendor `/k/kernel/drivers/misc/mediatek/accdet/mt6358/reg_accdet.h` |
| MC | mainline `/src/linux/sound/soc/codecs/mt6358.c` (and `mt6358.h` for addresses) |
| MA | mainline `/src/linux/sound/soc/mediatek/mt6768/mt6768-dai-adda.c` |
| SD | stock device tree, `device_backups/redmi/mainline_prep_20261211/info/` (decompiled) |
| BD | booted device tree `mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-camera.dtb` |

## 1. What is in this directory

| Path | What |
|---|---|
| `sound-setup` | copy of `hw_port/live/tools/sound-setup` with reworked `earpiece` and `headphones` modes (headphones default to the lowest gain), new `auto` and `jack` modes |
| `tools/dl_checks.sh` | ordered, read-only check of the downlink: one run says at which stage it breaks |
| `tools/earpiece_loop_test.sh` | earpiece tone recorded by the built-in microphones, with a control run; prints PASS or FAIL |
| `tools/dl_dc_test.sh` | electrical test of earpiece or headphone output through the PMIC trim buffer and ADC, with a control of the measurement path itself (not read-only, needs `mt6358_audprobe.ko`) |
| `tools/audiotool.py` | the helper all three use (WAV generation, tone analysis, register, pin and DAPM readers) |
| `tools/jack_state.py` | jack switch state and events of the accdet input device |
| `mt6358_accdet/` | out-of-tree jack detection driver, its `Makefile`, device tree fragment `mt6358-accdet.dtsi` |
| `mt6358_audprobe/` | out-of-tree test helper (trim buffer control, named register dump) |
| `ucm2/conf.d/mt6768-sound/` | ALSA UCM2 profile of the card (`mt6768-sound.conf`, `HiFi.conf`), section 9 |
| `wireplumber.conf.d/51-mt6768-disable-loopback.conf` | WirePlumber rule that hides the ALSA loopback card |
| `tools/ucm_test.sh` | on the phone: `check`, `mono`, `install`, `uninstall`, `status` for the UCM profile |
| `tools/ucm_validate.sh`, `tools/ucm_check_csets.py`, `ucm2/validate.log` | offline checks of the profile (Docker on the Mac) and their last output |
| `out/*.ko`, `build.sh`, `build.log` | both modules built against `/src/out/linux-srv` (vermagic `7.4.0-rc5-next-20261203mt6768-srv1+`), no warnings with `W=1` |

## 2. Proven and not proven

Proven by comparison of source (scripts over the headers, diff of the functions):

- Register addresses and bit positions: mainline `mt6358.h` against the vendor header, 0
  different values; `mt6768-reg.h`, 0 of 1214 different; `mt6768-interconnection.h`, 0 different.
- The earpiece power-up sequence `mt_rcv_event` is the same write for write (MC 1341-1471,
  VC 2414-2544). So are `mt_aif_in_event` (MC 851, VC 1444-1479), `mt_sgen_event` (MC 812,
  VC 1405-1442), the DAPM widget and route tables of the downlink (VC 3449-3791), the ADDA DAI
  (`hw_params`, widgets, clock supplies; MA against VA), the MTKAIF protocol (protocol 1 in both,
  VM 305-307, mainline machine driver line 34), the audiosys clock gate bits.
- The booted device tree gives the eight MTKAIF pins the same function as stock (pins 136-143,
  function 1), each state name points to the right pins, and no other node uses those pins.
- Both modules compile and link against the running kernel; the device tree fragment passes
  `cpp` and the kernel's `dtc` together with stub `pmic` and `pmic_adc` nodes.
- The analysis code of the tests gives the right verdicts on simulated input (section 5.1,
  and fake register and ADC data for the two other scripts).

Not proven (needs the phone):

- **Why the earpiece is silent.** The two drivers do the same thing, so the cause is not a
  wrong register in the codec sequence. It is one of the differences of section 4 or a hardware
  fact; `tools/dl_checks.sh` splits these.
- That the earpiece is wired to the MT6358 pins HSP/HSN at all. This rests on a public
  `audio_device.xml` of a third-party "mt6768-common" Android tree (`receiver_output`: `RCV Mux`
  = `Voice Playback`), which is generic for the platform. No audio configuration file of this
  phone is in `device_backups/`.
- The accdet driver: logic is a line by line port, but never run. The polarity of the jack
  switch, the interrupt delivery through the mainline PMIC interrupt driver and the key voltage
  thresholds without the efuse offset are untested.
- What the PMIC monitor registers and the trim buffer show in detail (sections 4.3 and 5.2).
  Both tests therefore carry a control and can end as "inconclusive".
- That the reset of the accdet unit clears `ACCDET_CON13` (section 6.2).
- The level and frequency of the PMIC sine generator (section 4.2).

## 3. The routes and every register behind them

### 3.1 Mixer sequence

Earpiece (`sound-setup earpiece [0-18]`):

```
amixer -c mt6768sound cset name='ADDA_DL_CH1 DL1_CH1 Switch' on
amixer -c mt6768sound cset name='ADDA_DL_CH2 DL1_CH2 Switch' on
amixer -c mt6768sound cset name='DAC In Mux' 'Normal Path'
amixer -c mt6768sound cset name='RCV Mux' 'Voice Playback'
amixer -c mt6768sound cset name='Handset Volume' 8        # 0..18 = -10..+8 dB
amixer -c mt6768sound cset name='Earpiece Switch' on
aplay -D hw:mt6768sound,0 file.wav                         # 48 kHz, 2 ch, S16_LE; left channel is used
```

Headphones (`sound-setup headphones [0-18]`, default 0):

```
amixer -c mt6768sound cset name='ADDA_DL_CH1 DL1_CH1 Switch' on
amixer -c mt6768sound cset name='ADDA_DL_CH2 DL1_CH2 Switch' on
amixer -c mt6768sound cset name='DAC In Mux' 'Normal Path'
amixer -c mt6768sound cset name='HPL Mux' 'Audio Playback'
amixer -c mt6768sound cset name='HPR Mux' 'Audio Playback'
amixer -c mt6768sound cset name='Headphone Volume' 0,0     # 0..18 = -10..+8 dB
amixer -c mt6768sound cset name='Headphone Switch' on
```

The volume is set before the pin switch because the amplifier power-up writes the stored gain
(`ZCD_CON3 = ana_gain`, MC 1341ff = VC 2478; headphones ramp to it). The live agent used the
same controls; the mixer sequence is not what is missing.

### 3.2 Route, element by element

| Step | Control or widget | Register | Vendor line | Mainline |
|---|---|---|---|---|
| DL1 to ADDA | `ADDA_DL_CH1 DL1_CH1 Switch` | SoC `AFE_CONN3` (0x2c) bit 5 (I5 to O3) | VA 122, route VA 522 | MA 24, 201 |
| | `ADDA_DL_CH2 DL1_CH2 Switch` | SoC `AFE_CONN4` (0x30) bit 6 (I6 to O4) | VA 138, route VA 524 | MA 34ff |
| SoC downlink on | `ADDA Enable` | `AFE_ADDA_UL_DL_CON0` (0x124) bit 0 | VA 491 | MA 177 |
| | `ADDA Playback Enable` | `AFE_ADDA_DL_SRC2_CON0` (0x108) bit 0; its event switches pins 136-139 | VA 495, 226/231 | MA 181, 114/118 |
| SoC clocks | `aud_dac_clk`, `aud_dac_predis_clk` | `AUDIO_TOP_CON0` (0x0) bits 25, 26; AFE bit 2 | VA 515-516, 552-553 | same names, `clk-mt6768-audio.c` |
| SoC stream setup | `hw_params` | `AFE_ADDA_PREDIS_CON0/1` = 0; `AFE_ADDA_DL_SRC2_CON0` = rate<<28 (48 kHz = 8) and filter bits; `..._CON1` = 0xf74f0000 | VA 621-657 | MA 291ff |
| SoC pins | states `aud_clk_mosi_on` (136, 137), `aud_dat_mosi_on` (138, 139), function 1 | pinmux | SD 687-700, 755ff: one state `aud_dat_mosi_on` covers 136-139 | BD: two states, same pins and function |
| Link | MTKAIF protocol 1 | none (defaults) | VM 305-307 | machine driver line 34 |
| PMIC pads | `playback_gpio_set` | `GPIO_MODE2` (0xd8) = 0x0249; vendor also `SMT_CON1` (0x30) bits 0x0ff0 | VC 590-602 | MC 111 (no `SMT_CON1`) |
| PMIC clocks | `CLK_BUF` | `DCXO_CW14` (0x7ac) bit 13 | VC 3451 | same table |
| | `AUDNCP_CK`, `ZCD13M_CK`, `AUD_CK`, `AUDIF_CK` | `AUD_TOP_CKPDN_CON0` (0x220c) bits 6, 5, 1, 2 cleared | VC 3462-3475 | same |
| | `AUDIO_TOP_AFE_CTL`, `_DAC_CTL`, `_PWR_CLK`, `_PDN_RESERVED` | PMIC `AUDIO_TOP_CON0` (0x2292) bits 7, 6, 2, 0 cleared | VC 3493-3515 | same |
| PMIC digital | `AFE_ON` | `AFE_UL_DL_CON0` (0x2288) bit 0 | VC 3521 | same |
| | `AIF_RX` | `AFE_DL_SRC2_CON0_L` (0x228a) bit 0; event: `AFUNC_AUD_CON2` (0x229a) = 0x0006, `AFUNC_AUD_CON0` (0x2296) = 0xcba1, `CON2` = 0x0003, 0x000b | VC 3526, 1444-1479 | MC 851 |
| | `DAC In Mux` = `Normal Path` | `AFE_TOP_CON0` (0x2290) bit 0 = 0 | route VC 3734 | MC 631-645, 2208 |
| DAC | `DACL` from `DAC In Mux` | none | VC 3743 | same |
| Earpiece | `RCV Mux` = `Voice Playback`, `Receiver` | `mt_rcv_event`, next table | VC 3570, 3772-3773 | MC 1341, 2246-2247 |
| Headphones | `HPL Mux`, `HPR Mux` = `Audio Playback` | `mtk_hp_enable`, last write `AUDDEC_ANA_CON0` = 0x3aff | VC 1527, 3758-3766 | MC 888, 2232-2233 |
| Machine | `Earpiece Switch`, `Headphone Switch` | pin switches after `Receiver`, `Headphone L/R` | (Android uses no pin switches) | machine driver |
| Regulator | `Avdd` = `ldo_vaud28` 2.8 V | enabled at codec probe | always on in the vendor PMIC setup | BD `Avdd-supply` |

`mt_rcv_event`, power-up (VC line; the mainline text at MC 1341-1471 is identical):

| Reg | Value | VC | Meaning |
|---|---|---|---|
| `AUDDEC_ANA_CON2` 0x240c | 0x4000 | 2429 | reduce ESD resistance of AU_REFN |
| `AUDNCP_CLKDIV_CON1` 0x223c | 0x0001 | 2432 | DA_600K_NCP_VA18 on |
| `AUDNCP_CLKDIV_CON2` 0x223e | 0x002c | 2434 | NCP clock 604 kHz |
| `AUDNCP_CLKDIV_CON0` 0x223a | 0x0001 | 2436 | toggle RG_DIVCKS_CHG |
| `AUDNCP_CLKDIV_CON4` 0x2242 | 0x0003 | 2438 | NCP soft start |
| `AUDNCP_CLKDIV_CON3` 0x2240 | 0x0000 | 2440 | NCP on |
| `AUDDEC_ANA_CON14` 0x2424 | bits 0x1055 set | 2444 | cap-less LDOs 1.5 V |
| `AUDDEC_ANA_CON15` 0x2426 | 0x0001 | 2447 | NV regulator -1.2 V |
| `ZCD_CON0` 0x2488 | 0x0000 | 2450 | AUD_ZCD off |
| `AUDDEC_ANA_CON6` 0x2414 | 0x0010 | 2454 | HS short-circuit protection off |
| `AUDDEC_ANA_CON12` 0x2420 | 0x0055 | 2457, 2462 | IBIST on, bias current |
| `AUDDEC_ANA_CON11` 0x241e | 0x4900 | 2459 | HP DR bias current |
| `AUDDEC_ANA_CON6` | 0x0090 | 2464 | HS stability enhance |
| `AUDDEC_ANA_CON9` 0x241a | 0x0000 | 2467 | HP main CMFB loop off |
| `AUDDEC_ANA_CON10` 0x241c | 0x0000 | 2470 | CMFB resistor, cap size |
| `AUDDEC_ANA_CON6` | 0x0092, 0x0093 | 2473, 2475 | HS driver bias, core |
| `ZCD_CON3` 0x248e | stored gain | 2478 | HS gain (0x12 - control value) |
| `AUDDEC_ANA_CON13` 0x2422 | bit 0 set | 2482 | AUD_CLK |
| `AUDDEC_ANA_CON0` 0x2408 | 0x0009 | 2486 | left DAC on |
| `AUDDEC_ANA_CON9` | 0x0001 | 2488 | DAC low-noise mode |
| `AUDDEC_ANA_CON6` | 0x009b | 2490 | HS mux to the DAC |

`tools/audiotool.py pmic-table earpiece` compares the phone with the end state of this table.

## 4. Why the earpiece is silent: what differs, and how to decide

### 4.1 Real differences between mainline and vendor (none proven to be the cause)

| # | Difference | Source | What decides it |
|---|---|---|---|
| a | Vendor sets the Schmitt triggers of the PMIC audio pads, `SMT_CON1` (0x30) bits 0x0ff0, in `playback_gpio_set` and `capture_gpio_set`; mainline never does | VC 599-601, MC 111 | `dl_checks.sh` LINK stage; register 0x0030 is printed. If LINK fails and bits 0x0ff0 are 0, this is the first suspect |
| b | SoC pins: stock uses one state for 136-139 with `drive-strength = <3>` and `input-schmitt-enable` on the clock pins; mainline two states with `drive-strength = <4>` | SD 687-768, BD | SOC_PINS stage (mode, drive, Schmitt per pin) |
| c | Mainline codec init writes `ACCDET_CON13` (0x2522) = 0x700e and `DRV_CON3` (0x3c) = 0x8888; vendor writes `DRV_CON3` = 0xaaaa and not the accdet register | MC 2325-2329, VC 6677-6679 | not on the downlink path (MISO pad drive, accdet); explains the 1703 mV on `acc_det`: MICBIAS1 is forced on |
| d | The SoC audio registers use the syscon regmap that the clock gate driver shares, with a flat cache that is cache-only while runtime suspended; a clock gate write during that time is dropped | mainline `mt6768-afe-pcm.c` 891-892, 911-912, 1001-1039 | SOC_AFE stage reads the gate bits from the hardware (`AUDIO_TOP_CON0` is volatile) while the stream plays |
| e | No DC trim, no HP efuse calibration, no DC compensation in mainline | VC 4146-4456, 4810-4877, 6695-6754 | affects offset and pop, not silence |
| f | `hp_pull_down(false)` stops at step 1 in mainline, at 0 in the vendor | MC 271, VC 881 | headphones only, small |
| g | The vendor runs with the whole Android audio HAL; which PMIC or SoC bits it sets outside these drivers is unknown. Stock `dmesg` has no audio lines, `pmic_initial_setting.c` no audio registers | | nothing found |

### 4.2 About the earlier sine generator test

The live agent heard nothing with `DAC In Mux` = `Sgen` either. That does not localise the
fault: `mt_sgen_event` leaves the amplitude divider at 0 and the frequency divider at 1
(`AFE_SGEN_CFG0` bits [15:12] = 0, `AFE_SGEN_CFG1` = 0x0001; MC 832-836 = VC 1405-1442). If the
PMIC generator follows the convention of the SoC generator (assumed, not verified) that is about
-42 dBFS at about 750 Hz: quiet, and away from the 2 to 2.5 kHz where the microphones are
sensitive. The DC method of section 5.2 replaces it.

### 4.3 The ordered live check

`tools/dl_checks.sh [earpiece|headphones]` (root, about 30 s, read-only apart from the mixer
route, three silent streams and one 3 s capture to `/dev/null`). Stages follow the signal; the first that fails is the place:

| Stage | What is read | PASS means | FAIL means |
|---|---|---|---|
| KLOG | `dmesg`, error-like lines of the audio path | no pinctrl or clock error | read the lines |
| DAPM | `/sys/kernel/debug/asoc/*/dapm/*` | `Receiver`, `RCV Mux`, `DACL`, `AIF_RX`, `ADDA Playback`, `DL1` on | route not set (already seen as PASS by the live agent) |
| SOC_PINS | `/sys/kernel/debug/pinctrl/*/pins`, pins 136-143 | 136-139 in function 1 during the stream | pinctrl state not applied: device tree or `mt6768-afe-gpio.c` |
| SOC_AFE | regmap debugfs of `11220000`: `AUDIO_TOP_CON0` bits 2, 25, 26 clear; `AFE_DAC_CON0` bits 0, 1; `AFE_CONN3` bit 5; `AFE_CONN4` bit 6; `AFE_ADDA_DL_SRC2_CON0` bit 0 and rate 8; `AFE_ADDA_UL_DL_CON0` bit 0; plus the downlink monitors 0xc60-0xc6c | SoC is clocked and routed | SoC driver or clock problem (difference d) |
| LINK | PMIC `AFE_ADDA_MTKAIF_MON3` (0x22b2, received sample), `MON1` (0x22ae, pin levels and error flags), for three streams: +DC, zero, -DC (0.2137 of full scale, not a round number, so that any 8 bits of the sample differ). Control (stage 2b): `MON2` (0x22b0, sample sent on the uplink) during a 3 s capture | the received value is steady within a stream and differs between the streams | FAIL only if the receive monitor is frozen for every content while the uplink monitor moves during the capture: samples do not reach the PMIC, differences a, b, or the PMIC pad mode `GPIO_MODE2` |
| PMIC_DIGITAL | 0xd8, 0x7ac, 0x220c, 0x2292, 0x2288, 0x228a, 0x2290, 0x2296, 0x229a against section 3.2 | PMIC clocks and digital downlink are on | a DAPM supply or event did not take effect |
| PMIC_ANALOG_REGS | 0x2408-0x2426, NCP, `ZCD_CON3` against the `mt_rcv_event` table | DAC and HS amplifier registers hold the sequence | sequence not applied or overwritten |

LINK has two more outcomes. UNCLEAR: the received value varies within one stream, so data
moves but nothing says it is the right data; go on to the next stages. INCONCLUSIVE: the receive
monitor is frozen and the uplink monitor is frozen during a capture too, so these registers do
not work as their names suggest and the link stays undecided.

All PASS leaves two causes: the analog output does not work although its registers are right
(`dl_dc_test.sh` then says NO RESPONSE, which points there without proving it), or the output
works and the earpiece is not on HSP/HSN (`dl_dc_test.sh` says RESPONDS and the loop test still
fails): a hardware question for the user's ear and the schematic.

Limits of this check, stated plainly: the meaning of the monitor fields comes from the field
names in `mt6358.h` only (`MTKAIF_RXIF_OUT_CH1/2`, `MTKAIF_TXIF_IN_CH1/2`,
`MTKAIFRX_V3_SYNC_IN`, ...); which 8 bits of the sample they show is not documented, and they
may not be live at all. That is why LINK FAIL needs the uplink control, and why the patch of
section 6.4 item 1 should follow only a LINK FAIL, not an INCONCLUSIVE. Registers of the SoC
that are not volatile are shown from the regmap cache (what the driver wrote), not from the
hardware.

## 5. Self-tests without ears

Rules built into all of them: lowest useful level, a few seconds, recordings only in a temporary
directory under `/tmp` that is removed on exit (also on Ctrl-C), output is numbers only.

### 5.1 Earpiece loop test (`tools/earpiece_loop_test.sh`)

- Route `earpiece` at `Handset Volume` 10 (0 dB), microphones `mic 4` (24 dB, channel 0 = AIN0,
  channel 1 = AIN2).
- 2317 Hz, 2 s, at -40, then -30, then -20 dBFS; stops at the first level that is detected.
  2317 Hz sits in the range where the live agent measured the microphones to be most sensitive
  and is not a multiple of the 175 Hz line.
- Timing: the recording runs 6 s, playback starts 0.5 s later with 2.5 s of digital silence,
  so the tone is sent at 3.0 s. The silent reference is taken from 1.3 to 2.4 s, at least
  0.8 s after the amplifier powered up (its click is not in the reference).
- Measure: level of the tone frequency in a 1.1 s window inside the tone, against (1) the noise
  floor in the silent window (mean power of the tone frequency and ten neighbours) and (2) the
  strongest of the ten neighbouring frequencies (60 to 290 Hz away) in the tone window.
- **Pass: at least 15 dB over (1) and 10 dB over (2) on at least one microphone, and no tone in
  the control run** (same stream, `Earpiece Switch` off). The control excludes a route that
  bypasses the earpiece amplifier.
- Basis for the numbers: the live agent's noise floor is about -70 dBFS broadband, which is
  about -110 dBFS in one narrow frequency bin. Simulation with that noise, a 175 Hz line, a
  click at the start of playback and a random timing error of up to 0.35 s, 150 runs each:
  no tone, detected 0 times; tone at -100 dBFS 0, at -96 dBFS 14, at -93 dBFS 112, at -90 dBFS
  148, at -80 dBFS 150. So a tone 20 dB under the broadband noise is found, and silence is
  not taken for a tone. The loudspeaker gave 30 dB over the floor at -50 dBFS; an earpiece is
  much weaker, hence the three levels.
- The script also prints the level difference between the two microphones. Sound from the
  earpiece should be clearly stronger in the top microphone; equal levels would point to
  electrical crosstalk (assumption: AIN2 is the top microphone).

### 5.2 Electrical test, earpiece and headphones (`tools/dl_dc_test.sh`)

Headphones have no acoustic loop, and the earpiece question should not depend on microphones.
The MT6358 can measure its own outputs: the "trim buffer" (`AUDDEC_ANA_CON8` 0x2418: input
select bits [3:0], gain [5:4], enable bit 6; VC 3864-3905) connects HPL, HPR, HSP, HSN, LOLP or
LOLN to the ADC channel `hp_ofs_cal` (mainline IIO device `MT6358`). The vendor uses it for the
headphone offset trim (VC 4810-4877, with ADC averaging 256: `AUXADC_CON10` bits [2:0] = 7,
VC 4816).

The vendor also sets "Trim buffer VA28 reference", `AUDDEC_ANA_CON9` (0x241a) bit 1, before it
uses the buffer (VC 4323-4325, 2135-2137). The codec rewrites that register when an output
powers up, so the helper sets the bit after the stream has started.

Step 1, control of the measurement path: during a silent stream the ADC is read with the buffer
off and with the buffer on ground, AU_REFN and AVSS28 at 0 and 18 dB. If no two readings
differ, the path does not work as assumed and the test ends as INCONCLUSIVE.

Step 2: a constant level (0, +0.2, -0.2 of full scale, 0.3 s raised-cosine ramps, so there is
nothing audible) at the lowest gain, pins read through the buffer.

- **RESPONDS: on one output pin the readings for +0.2 and -0.2 differ by more than 5 mV and
  more than 8 times the spread.** This proves the chain PCM to SoC to MTKAIF to DAC to
  amplifier output without sound.
- NO RESPONSE: the buffer reacts in step 1 but the pins do not follow the stream. It points to
  the output and is not a proof (next paragraph).
- INCONCLUSIVE: see step 1.

The three writes have no mainline control, so `mt6358_audprobe.ko` provides
`/sys/kernel/debug/mt6358-audprobe/trimbuf`; it saves and restores the three fields it
touches. Estimated DC current through a 32 ohm earpiece at -10 dB gain: a few mA for 6 s per
stream.

Not known: how the buffer represents a pin voltage below ground (the outputs are ground
centred), the real scale, and whether the buffer works with only the supplies of a playback
path on (the vendor runs it inside its own trim power-up, VC 4146-4341). The verdict uses only
the difference between the two polarities. The method was never run.

Other electrical evidence for headphones:

- Presence and type of the plug: accdet (section 6): HP_EINT comparator, microphone line
  comparator, `acc_det` ADC channel (live value 1703 mV with nothing plugged, because of
  difference c).
- Headphone impedance: the vendor `detect_impedance` (VC 6001-6187) needs the special
  amplifier mode `mtk_hp_impedance_enable` (VC 2086-2148) and the SoC DC compensation
  registers. Mainline has the mux item `HP Impedance` but no code behind it (MC 1283ff handles
  only `Audio Playback` and `LoudSPK Playback`). Not ported; the DC test above already proves
  the amplifier output, and accdet proves the plug.

## 6. Jack detection: `mt6358_accdet.ko`

### 6.1 What it takes

Mainline has `sound/soc/codecs/mt6359-accdet.c` only. It cannot be reused: the MT6359 block
sits at 0x2688 with a different register set, the MT6358 block at 0x2508-0x2540 (VR 60-88).
The mainline MT6358 MFD (`drivers/mfd/mt6397-core.c`, `mt6358_devs[]`) has no accdet cell, the
booted device tree no node, and `CONFIG_OF_OVERLAY` is off. The PMIC interrupt driver does serve
the three interrupts (`include/linux/mfd/mt6358/core.h`: `MT6358_IRQ_ACCDET` = 133,
`_EINT0` = 134, `_EINT1` = 135, enable register `AUD_TOP_INT_CON0`, status
`AUD_TOP_INT_STATUS0`, bits 5, 6, 7 as in VR 99-116).

So the driver is a port of the vendor driver (2538 lines) reduced to what `merlin_defconfig`
builds (`CONFIG_ACCDET_EINT_IRQ=y`, `CONFIG_ACCDET_SUPPORT_EINT0=y`, `CONFIG_MTK_PMIC_WRAP_HAL=y`,
no four-key, no CDD thresholds; no moisture detection because the stock node has no
`moisture-water-r`). It is about 1090 lines, loads without any device tree change (it creates its own
platform device and takes the regmap and interrupt domain from the PMIC MFD device), and also
binds to the node of `mt6358_accdet/mt6358-accdet.dtsi` when that is in the device tree.
Every statement carries the vendor line as a comment (`V:` = VD, `R:` = VR).

Reported through an input device `MT6358 Headset Jack`: `SW_HEADPHONE_INSERT`,
`SW_MICROPHONE_INSERT`, `KEY_PLAYPAUSE`, `KEY_VOLUMEUP`, `KEY_VOLUMEDOWN`. State is also in
`/sys/kernel/debug/mt6358-accdet/{status,regs,mic_mv}`.

### 6.2 Registers written, with the vendor line

| When | Register | Value | VD line |
|---|---|---|---|
| init | `AUD_TOP_RST_CON0` 0x2220 | bit 1 set, then cleared (reset of the accdet unit) | 2091-2093 |
| init | `ACCDET_PWM_WIDTH` 0x250e, `ACCDET_PWM_THRESH` 0x2510 | 0x4ff (0x500 - 1, SD `headset-mode-setting`) | 2097-2098 |
| init | `ACCDET_EN_DELAY_NUM` 0x2512 | 0x81f0 (fall 1 << 15, rise 0x1f0) | 2099-2100 |
| init | `AUDENC_ANA_CON10` 0x239c | OR 0x64: MICBIAS1 2.6 V (`accdet-mic-vol` 6 << 4), low power bit 2 | 2103-2105 |
| init | `AUDENC_ANA_CON11` 0x239e | OR 0x0807 (mode 1, ACC) | 2108-2112, VR 129 |
| init | `AUDENC_ANA_CON6` 0x2394 | OR bits 5, 6 (analog fast discharge, level-low polarity) | 2130-2135 |
| init | `ACCDET_HW_MODE_DFF` 0x2538 | clear bit 2, set bit 4 (software mode) | 2162-2164 |
| init | `ACCDET_EINT0_CTL` 0x2526 | PWM threshold 6 << 8, width 2 << 12 | 2170-2176 |
| init | `ACCDET_STATE_SWCTRL` 0x250c | OR bits 3, 11 (EINT0 PWM enable, idle) | 2178-2180 |
| init | `ACCDET_CTRL` 0x250a | OR bit 2 (EINT0 enable) | 2184 |
| each plug in | `ACCDET_CTRL` | bit 1 pulse | 2241-2244 |
| each plug in | `ACCDET_DEBOUNCE0/1/3/4` 0x2514, 0x2516, 0x251a, 0x251c | 0x800, 0x800, 0x20, 0x44 | 2248-2252 |
| each plug in | `ACCDET_STATE_SWCTRL` | OR 0x0700, then OR 0x0807; `ACCDET_CTRL` OR bit 0 | 1262-1266, 1166-1173 |
| plug out | `ACCDET_STATE_SWCTRL` | clear 0x0700, clear 0x07; `ACCDET_CTRL` clear bit 0 | 1284-1286, 1180-1196 |
| EINT0 interrupt | `ACCDET_IRQ_STS` 0x2520 | polarity bit 14 toggled; clear bit 10 set, then cleared; `AUD_TOP_INT_STATUS0` 0x2234 = bit 6 | 1124-1143, 1037-1063 |
| accdet interrupt | `ACCDET_IRQ_STS` | clear bit 8 set, then cleared; `AUD_TOP_INT_STATUS0` = bit 5 | 1015-1034 |
| EINT0 interrupt | `ACCDET_EINT0_CTL` bits [6:3] | 0x1 after plug in, 0xe after plug out (debounce) | 1081-1092, 1517-1524 |
| cable is a headset | `ACCDET_DEBOUNCE3` | 0x20 * 30; `ACCDET_DEBOUNCE0` = 0x400 | 1367-1376 |
| 6 s after a 3-pole plug | `ACCDET_STATE_SWCTRL`, `ACCDET_CTRL` | accdet off again | 1228-1239 |

Read: `ACCDET_STATE_RG` 0x2524 bits [7:6] = comparator state A, B (VD 1326-1327): 3 = open,
1 = microphone, 0 = shorted (3-pole plug, or a button). Key voltage from the `acc_det` ADC
channel (VD 736-754) against the stock thresholds 80, 220, 400 mV (VD 875-886, SD 2977).

Deviations from the vendor, on purpose: key codes (vendor sends `BTN_1`/`BTN_2` for up/down,
VD 889-913); a headset sets both switches (vendor only the microphone one, VD 943); the status
bit wait is 2 ms instead of 400 us; the efuse offset of the ADC channel (VD 766-770) is a
module parameter `auxadc_offset_mv`, default 0, because mainline has no MT6358 efuse reader;
the unit reset uses `update_bits` on bit 1 instead of writing the whole register.

`ACCDET_CON13` (0x2522, `ACCDET_CONTROL_RG` at VR 73): the mainline codec writes 0x700e there
(difference c), the vendor accdet driver never touches the register and so runs with its reset
value. Assumed, not read anywhere: that value is 0 and the unit reset restores it. The driver
therefore reads the register after the reset, writes 0 if it is not 0 (its only write without a
vendor line), and logs all three values (`ACCDET_CONTROL_RG (0x2522): 0x.... at load, 0x....
after the unit reset, 0x.... now`). With 0 there the `acc_det` channel should read about 0 mV
with nothing plugged instead of 1703 mV. If the register cannot be brought to 0, the comparator
and the bias stay forced on by software, which is not the vendor's operating mode, and plug type
and key results are not to be trusted. Unloading the module puts the old value and the three
analog fields back.

### 6.3 MICBIAS1 ownership (headset microphone, FM)

- Fact from the source: the vendor accdet driver never sets the power bit `AUDENC_ANA_CON10`
  bit 0. It selects the voltage and the low-power mode at init (VD 2103-2105) and enables the
  bias PWM of the accdet unit (`ACCDET_STATE_SWCTRL` bit 2 and the idle bits, VD 1166-1173,
  1262-1266). Inferred from the bit names, not from a datasheet: the accdet unit switches
  MICBIAS1 itself in pulses through that PWM.
- The codec owns bit 0: capture from AIN1 writes the whole register, 0x0061 or 0x0161
  (MC 1585-1591 = VC 2854-2860), which keeps 2.6 V but clears the low-power bit; capture stop
  clears only bit 0 (MC 1738-1740 = VC 3018-3020). If the inference above holds, stopping a
  recording does not take the bias away from accdet while a headset is plugged. Either way the
  two drivers write this register exactly as the vendor pair does.
- With a 3-pole plug the unit and the pulsed bias are switched off after 6 s (VD 1228-1239);
  with a 4-pole headset the pulsed bias stays on for button detection.
- For the FM agent: plug state is available as `SW_HEADPHONE_INSERT` or
  `/sys/kernel/debug/mt6358-accdet/status` (`cable:` line). Whether the FM antenna path needs
  MICBIAS1 at all on this board is not known from the sources read here.

### 6.4 What belongs in the next kernel build

Nothing is required for the tests: both modules load on the running kernel. For a permanent
setup, in order of value:

1. Only if `dl_checks.sh` ends with LINK FAIL (not INCONCLUSIVE) and register 0x0030 shows
   bits 0x0ff0 clear (difference a): in `sound/soc/codecs/mt6358.c`,
   `playback_gpio_set()` add `regmap_update_bits(priv->regmap, 0x30 /* MT6358_SMT_CON1 */,
   0x0ff0, 0x0ff0);` and the same in `capture_gpio_set()` (VC 599-601, 631-633), and clear
   it in the two reset functions (VC 618, 650).
2. Remove the write of `ACCDET_CON13` = 0x700e from `mt6358_codec_init_reg()` (MC 2325-2326)
   once accdet is used; it forces MICBIAS1 on permanently.
3. Device tree: add `mt6358_accdet/mt6358-accdet.dtsi`, and install the module (or build the
   driver in). With the node present the module autoloads by its compatible string.
4. Jack as an ALSA jack: the machine driver declares `headset_jack` and never registers it. A
   clean version registers it with `snd_soc_card_jack_new_pins()` and lets the accdet driver
   report through `snd_soc_jack_report()`; that needs the accdet driver to be a codec component
   or to get the jack pointer from the machine driver, so it is a change inside the tree, not a
   module. The input device of this module carries the same information.

Kernel config: nothing missing for these modules (`CONFIG_IIO`, `CONFIG_MEDIATEK_MT6359_AUXADC`,
`CONFIG_INPUT_EVDEV`, `CONFIG_DEBUG_FS`, `CONFIG_MFD_MT6397`, `CONFIG_MODULES` are set;
`CONFIG_MODULE_SIG` is on but not forced, so an unsigned module loads and taints).
`CONFIG_SND_SOC_MT6359_ACCDET` is off and would not help.

## 7. Live checks wanted (run as root on the phone)

Copy `sound-setup`, `tools/` and `out/` to one directory on the phone, keeping the layout.

| # | Command | Expected | If not |
|---|---|---|---|
| 1 | `ls /sys/kernel/debug/regmap/ \| grep -E 'pwrap\|1122'` | two entries | tell me the names; the tools search `*pwrap*` and `*11220000*` |
| 2 | `python3 tools/audiotool.py pmic 2522 239c 0030 003c` | `2522: 700e`, `003c: 8888` | codec init differs from the source read |
| 3 | `tools/dl_checks.sh earpiece` | result block, first failing stage (section 4.3) | that stage is the fault |
| 4 | `tools/earpiece_loop_test.sh` | `EARPIECE_LOOP: PASS: ...` | `FAIL: no tone ...` = still silent |
| 5 | `tools/dl_dc_test.sh earpiece` (not read-only) | `MEASUREMENT_PATH: ALIVE ...` and `DL_DC: RESPONDS ...` with hsp and hsn moving in opposite directions | `NO RESPONSE` = points to the DAC or amplifier, not a proof; `INCONCLUSIVE` = the method does not work on this chip as assumed, send the whole output |
| 6 | `insmod out/mt6358_accdet.ko; dmesg \| tail -3` | `mt6358-accdet mt6358-accdet: ready: irq accdet N, eint0 M, ...` and `ACCDET_CONTROL_RG (0x2522): 0x700e at load, 0x0000 after the unit reset, 0x0000 now` | probe error text; `after the unit reset` not 0 = the reset does not clear it (the driver then writes 0); `now` not 0 = bias still forced by software, results not to be trusted |
| 6b | `python3 tools/audiotool.py pmic 2522; python3 tools/audiotool.py adc acc_det 4` | `2522: 0000`, `acc_det` near 0 mV with nothing plugged | 1703 mV = MICBIAS1 still forced on |
| 7 | `tools/jack_state.py` | `HEADPHONE=0 MICROPHONE=0`, `eint_state=plug_out cable=No_device` (nothing plugged) | `plug_in` with nothing plugged = polarity wrong |
| 8 | `grep accdet /proc/interrupts` | two lines; counts stay still | counts running up = interrupt not clearing: `rmmod mt6358_accdet` |
| 9 | with a headset (user): `tools/jack_state.py watch 60`, plug, press each button, unplug | `SW_HEADPHONE_INSERT 1`, `SW_MICROPHONE_INSERT 1`, `KEY_PLAYPAUSE 1/0`, `KEY_VOLUMEUP 1/0`, `KEY_VOLUMEDOWN 1/0`, both switches 0 | wrong key = thresholds or ADC offset: `cat /sys/kernel/debug/mt6358-accdet/status` shows the voltage of the last key |
| 10 | with headphones plugged (user): `./sound-setup headphones; tools/dl_dc_test.sh headphones` | `RESPONDS` on hpl and hpr | as 5 |

User only: plug a headset and press its buttons (9); listen to the earpiece once
(`./sound-setup earpiece 8; aplay -D hw:mt6768sound,0 tone.wav`) if 5 says RESPONDS but 4 fails;
listen on headphones, starting at `sound-setup headphones 0`.

## 8. Risks

- `mt6358_accdet.ko` writes PMIC audio registers (table 6.2) and was never run. A wrong switch
  polarity gives a wrong plug state, not damage. If an interrupt status bit does not clear, the
  PMIC interrupt thread keeps running (check 8); unload the module.
- The module clears `ACCDET_CON13` (by the unit reset or by its own write), which removes the
  MICBIAS1 that the mainline codec forces on; `acc_det` will read another value than 1703 mV.
  That the vendor runs with 0 there is assumed.
- Both self-tests that read PMIC internals (`dl_checks.sh` LINK stage, `dl_dc_test.sh`) rest on
  register meanings taken from names. Their controls turn a wrong assumption into
  "inconclusive", but a PASS or RESPONDS is the only strong result.
- Key thresholds are the stock ones but without the efuse offset (at most about 64 mV): a
  borderline key can be misread.
- `dl_dc_test.sh` and `dl_checks.sh` put a small DC current through the earpiece or headphones
  for 6 s per stream at the lowest gain; they start and stop with ramps. The amplifier's own
  power-up click is the same as for any playback.
- `dl_dc_test.sh` is not read-only (three PMIC fields, restored).
- The expected-value tables are built from the driver sequence. A "DIFF" is a finding to look
  at, not automatically the fault.
- No suspend or resume handling in the accdet module (the server does not suspend).

## 9. ALSA UCM2 profile for PipeWire / WirePlumber (Phosh)

Goal: PipeWire offers loudspeaker, earpiece, headphones and the microphones of the
`mt6768-sound` card instead of only the snd-aloop "Loopback" device. Nothing of this section
has run on the phone.

Sources read for it (Debian trixie source packages, the versions on the phone):
`PW` = pipewire 1.4.2 `spa/plugins/alsa/acp/alsa-ucm.c`, `AL` = alsa-lib 1.2.14
`src/ucm/main.c`, `WP` = wireplumber 0.5.8 `scripts/monitors/alsa.lua`,
`UD` = pipewire 1.4.2 `spa/plugins/alsa/alsa-udev.c`.

### 9.1 Where alsa-lib looks

`ucm2/ucm.conf` of alsa-ucm-conf 1.2.14 tries `conf.d/${CardDriver}/${CardLongName}.conf`, then
`conf.d/${CardDriver}/${CardDriver}.conf`. Driver, name and long name of the card are all
`mt6768-sound` (`sound/soc/mediatek/mt6768/mt6768-mt6358.c` line 314, no `model` property in the
device tree, no DMI), the card id is `mt6768sound`. So the file is
`conf.d/mt6768-sound/mt6768-sound.conf`. Debian keeps the real files under `ucm2/MediaTek/...`
and puts a link into `conf.d`; `ucm_test.sh install` does the same:

```
/usr/share/alsa/ucm2/MediaTek/mt6768-sound/mt6768-sound.conf
/usr/share/alsa/ucm2/MediaTek/mt6768-sound/HiFi.conf
/usr/share/alsa/ucm2/conf.d/mt6768-sound/mt6768-sound.conf -> ../../MediaTek/mt6768-sound/mt6768-sound.conf
/etc/wireplumber/wireplumber.conf.d/51-mt6768-disable-loopback.conf
```

Live check of the name: `ucm_test.sh status` prints `card driver name: mt6768-sound`.

### 9.2 What PipeWire does with a UCM card, and what that forces

| Fact | Source | Consequence in the profile |
|---|---|---|
| For every profile PipeWire sets the verb and then opens each PCM, with no device enabled yet | PW 2559-2617 (`ucm_probe_profile_set`, `mapping_open_pcm` at 2589 and 2609) | the verb alone must leave both PCMs usable |
| A front end PCM of this card without a complete route cannot be prepared | `sound/soc/soc-pcm.c` 2812-2814, "ASoC: no backend DAIs enabled ... possibly missing ALSA mixer-based routing or UCM profile" (printed once); live report: "Without routes a PCM does not open" | `SectionVerb` `EnableSequence` sets a full default route: loudspeaker and built-in microphones |
| PipeWire never runs a `BootSequence` | no `_boot` or `_defaults` in PW or `acp.c` | nothing is put there (the mt8183 profile of alsa-ucm-conf relies on it) |
| Setting the verb that is already active does nothing; the test of the card ends with the verb set to inactive, and activating a profile sets it again | AL 2521-2523; PW 2637-2638, 1736-1739 | the verb's `EnableSequence` runs once for the test of all six profiles and once more when a profile becomes active; each time it resets every control the profile uses. Its `DisableSequence` runs in between and leaves everything off |
| Two devices with the same `PlaybackPCM` (or `CapturePCM`) are never in one profile | PW 1505-1553, test at 1539 | one profile per pair of output and input: 3 x 2 = 6 profiles named `HiFi (<devices>)` (PW 2313-2360) |
| Profile priority = verb priority + playback priorities + capture priorities | PW 2352 | Speaker 300 and Mic 300 are the highest, so `HiFi (Speaker, Mic)` is the default |
| On a profile change the devices that are not in the new profile are disabled, then the port of the new one is enabled | PW 1758-1767, 1776-1800, `acp.c` 1474 | each `EnableSequence` first switches the other outputs (inputs) off; each `DisableSequence` only touches controls no other device uses, so the order does not matter |
| Disabling a device that is not enabled does nothing | AL 1421 | the default route of the verb is not removed by any `_disdev`; the `EnableSequence` of the other devices removes it |
| No jack control on the card: its 116 controls (`hw_port/live/asound.state.speaker-mic`) contain none; `mt6358_accdet.ko` reports through an input device, which PipeWire's UCM code does not read (it only knows `JackControl`, PW 2102-2125) | | no `JackControl`. Headphones and Headset are always offered, never chosen automatically, and rank below Speaker and Mic |
| `Digital PCM Volume` of the amplifier goes to +12 dB and the amplifier runs without protection firmware (live report) | card dump: range 0 - 913, 817 = 0 dB | no `PlaybackMixerElem` / `PlaybackVolume` for any device: gains are fixed in the sequences and PipeWire uses software volume, which cannot exceed the fixed level |

### 9.3 The devices

All control names and values are those of the installed `/usr/local/bin/sound-setup`
(`mainline_boot/rootfs/overlay/usr/local/bin/sound-setup`), which the live agent tested.

| UCM device | PCM | Route (`sound-setup` mode) | Fixed gain | Priority |
|---|---|---|---|---|
| `Speaker` | `hw:${CardId},0` Playback_1 | `speaker`: `I2S3_CH1 DL1_CH1 Switch`, `I2S3_CH2 DL1_CH2 Switch` on, `PCM Source` ASP, `Speaker Switch` on | `Digital PCM Volume` 737 (-10 dB), `Analog PCM Volume` 0 | 300 |
| `Headphones` | same | `headphones`: `ADDA_DL_CH1 DL1_CH1 Switch`, `ADDA_DL_CH2 DL1_CH2 Switch` on, `DAC In Mux` Normal Path, `HPL Mux` / `HPR Mux` Audio Playback, `Headphone Switch` on | `Headphone Volume` 4,4 (-6 dB) | 200 |
| `Earpiece` | same | `earpiece`: ADDA switches on, `DAC In Mux` Normal Path, `RCV Mux` Voice Playback, `Earpiece Switch` on | `Handset Volume` 8 (-2 dB) | 100 |
| `Mic` | `hw:${CardId},3` Capture_1 | `mic`: `UL1_CH1 ADDA_UL_CH1 Switch`, `UL1_CH2 ADDA_UL_CH2 Switch` on, `Mic Type Mux` ACC, `ADC L Mux` Left Preamplifier, `ADC R Mux` Right Preamplifier, `PGA L Mux` AIN0, `PGA R Mux` AIN2, `Internal Mic Switch` on | `PGA Volume` 2,2 (12 dB) | 300 |
| `Headset` | same | `headset-mic`: as `Mic` but `PGA L Mux` AIN1, `PGA R Mux` None, `Headset Mic Switch` on | `PGA Volume` 2,2 | 200 |

The headphone gain is the 4 of the installed `sound-setup`, not the 0 of the copy in this
directory: with PipeWire the software volume is in front of it (WirePlumber starts a new sink
well below full volume).

The verb's `DisableSequence` is `sound-setup off`.

### 9.4 The WirePlumber rule

`monitor.alsa.rules` with `matches = [ { api.alsa.card.name = "Loopback" } ]` and
`device.disabled = true`. `api.alsa.card.name` is the short card name PipeWire's udev monitor
sets (UD 526-527, `snd_card_get_name`); snd-aloop's is "Loopback". The rule is applied in WP
line 478 and a device with `device.disabled` is skipped at 480-484, so the card gets no device,
no nodes, and cannot be the default. Programs that open the loopback card through ALSA are not
affected.

### 9.5 What was validated offline, and what was not

`tools/ucm_validate.sh` (output in `ucm2/validate.log`):

- A. All 123 `cset` lines: the control exists in the dump stored on the phone, the value count
  matches, enumerated values are item names of that control, integers are in range, and every
  control is one `sound-setup` uses. The mixer state after each sequence was computed for the
  verb alone, all six device pairs, every switch between devices in both orders, both devices
  disabled, and the verb disabled: 50 states, each with exactly the expected playback and
  capture route. `UCM_CSETS: PASS`.
- B. alsa-lib 1.2.14 of Debian trixie parses the profile in the installed layout (through the
  `conf.d` link) and reports verb `HiFi`, the five devices, their PCMs, priorities, channels
  and conflicting devices. Without a card alsa-lib cannot expand `${CardId}`, so the parsed
  copy has `${CardId}` replaced by `mt6768sound`; the delivered file is otherwise identical.
  `UCM_PARSE_OFFLINE: PASS`.
- C. The WirePlumber rule is valid SPA JSON (`spa-json-dump`); the property and the action
  were read in the WirePlumber and PipeWire source. `WP_RULE_SYNTAX: PASS`.
- D. `ucm_test.sh` was run against stand-ins for the card: all PASS path, missing tone, a
  failing sequence, a busy PCM, `mono`, `install`, `status`, `uninstall`.
  `UCM_TEST_DRY_RUN: PASS`. This checks the script, not the phone.
- E. The real `alsaucm` in batch mode was driven through the script's own command functions
  with a copy of the profile that has no `cset` lines: `set _verb`, `_enadev`, `_disdev`, the
  `get _verb` answer the script waits for, `reset`, `quit`; alsa-lib also refuses to enable
  Speaker while Headphones is enabled (`ConflictingDevice` works). `UCM_BATCH_SESSION: PASS`.

Not validated (no card, no PipeWire session off the phone):

- that the csets execute and that both PCMs open with the verb alone (`ucm_test.sh check`,
  line `UCM_VERB_PROBE`);
- everything PipeWire and WirePlumber do with the profile: the six profiles and their names,
  which one becomes active, node names, software volume, that the loopback rule matches;
- that the session user may write the mixer of the card (normally granted to the active
  session by logind);
- Headphones and Headset with a real headset; the earpiece making sound;
- whether today's "Built-in Audio with no usable sink" is the failed PCM test of section 9.2.
  It fits (no route at start, PCM cannot be prepared), but it was not looked at on the phone.

### 9.6 Limits

- No automatic switch to headphones: there is no jack control (9.2). The user picks the
  output in the sound settings (a profile change). A real fix belongs in the kernel: register
  the machine driver's `headset_jack` and report into it (section 6.4 item 4), then add
  `JackControl "Headphone Jack"` / `"Headset Mic Jack"` to the two devices and raise their
  priorities above Speaker and Mic.
- Loudspeaker and earpiece play the left channel of a stereo stream only (the amplifier takes
  the first I2S slot; the earpiece is on the left DAC). The card has no control that mixes
  both channels into the first one for I2S3. If `ucm_test.sh mono` says PASS, a one channel
  stream reaches the loudspeaker; then `PlaybackChannels 1` in `SectionDevice."Speaker"` (and
  "Earpiece") makes PipeWire mix both channels down. Not set now because a one channel stream
  was never tried on this card.
- The headset microphone is on channel 0 only, channel 1 is silent.
- Fixed gains: the loudspeaker cannot be louder than -10 dB digital at the lowest amplifier
  gain. To change it, edit `Digital PCM Volume` in `HiFi.conf` (8 steps per dB, 817 = 0 dB).
- Only the `HiFi` verb. No voice call verb (no modem audio route is known), the amplifier
  monitors (Capture_2) are not offered.
- PipeWire tests the PCMs with the loudspeaker route at every start: the amplifier is powered
  for a moment with digital silence.
- The profile and `sound-setup` write the same controls. Do not run `sound-setup` while
  PipeWire uses the card; PipeWire will not notice and its idea of the route goes wrong. If a
  boot unit calls `sound-setup` or `alsactl restore` for this card, it is harmless before the
  session starts (the verb resets everything) but must not run later.
- After `install` the phone can make system sounds for the first time (notifications, key
  feedback). To keep it quiet at night, as the session user:
  `wpctl set-mute @DEFAULT_AUDIO_SINK@ 1` (undo with `0`).

For the next root file system image (this agent may not edit `mainline_boot/`), four files:

```
hw_port/audio/ucm2/conf.d/mt6768-sound/mt6768-sound.conf -> rootfs/overlay/usr/share/alsa/ucm2/MediaTek/mt6768-sound/mt6768-sound.conf
hw_port/audio/ucm2/conf.d/mt6768-sound/HiFi.conf         -> rootfs/overlay/usr/share/alsa/ucm2/MediaTek/mt6768-sound/HiFi.conf
link rootfs/overlay/usr/share/alsa/ucm2/conf.d/mt6768-sound/mt6768-sound.conf -> ../../MediaTek/mt6768-sound/mt6768-sound.conf
hw_port/audio/wireplumber.conf.d/51-mt6768-disable-loopback.conf -> rootfs/overlay/etc/wireplumber/wireplumber.conf.d/
```

### 9.7 On the phone

Copy `tools/`, `ucm2/`, `wireplumber.conf.d/` keeping the layout; as root:

| # | Command | Expected | If not |
|---|---|---|---|
| 1 | `tools/ucm_test.sh check` (one faint 1 s tone at -50 dBFS on the loudspeaker) | `UCM_PARSE: PASS`, `UCM_VERB_PROBE: PASS`, `UCM_SPEAKER_TONE: PASS`, `UCM_DEVICES_OPEN: PASS`, exit 0 | PARSE: alsa-lib does not find or read the profile (output above the line). VERB_PROBE: the verb's route is not enough, PipeWire will reject the card. SPEAKER_TONE: route set but no sound. DEVICES_OPEN: the named device's sequence or route fails. "PCM ... is in use": stop PipeWire for the test |
| 2 | `tools/ucm_test.sh install`, then `systemctl restart phosh`; if the user's sound services survived that, as the session user `systemctl --user restart wireplumber pipewire` | file list, then instructions | |
| 3 | as the session user: `wpctl status` | one audio device for the card, no "Loopback"; a sink with "Speaker" marked `*`; a source "Internal Microphones" | `journalctl --user -b -u wireplumber -u pipewire \| grep -i -E 'ucm\|mt6768\|profile'`, `dmesg \| grep 'no backend DAIs'` |
| 4 | optional: `tools/ucm_test.sh mono` (one more such tone; stop PipeWire first) | `UCM_SPEAKER_MONO: PASS` | keep `PlaybackChannels 2` |

User only: choose Headphones in the sound settings with a headset plugged and listen (start
low); choose Earpiece and listen. `tools/ucm_test.sh uninstall` removes everything.
