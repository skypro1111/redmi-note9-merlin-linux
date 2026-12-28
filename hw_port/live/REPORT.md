# Live check of hardware that had a driver but was never tried

Agent `live`, 2026-12-12 00:05 to 00:35 Kyiv time, over USB (`pssh`), kernel
`7.4.0-rc5-next-20261203mt6768-srv1+ #2`. Userland only (no reboot, no module load). Saved by the
orchestrator from the agent's final message.

## Summary

| # | Item | Verdict | Proof | Still unverified | Needs the user |
|---|---|---|---|---|---|
| 1a | Loudspeaker (CS35L41, SPI3 / I2S3) | **works** | amp ID `0x35a40` rev `b2`; a 2317 Hz tone at -50 dBFS appears in both mics only while it plays, 30 dB over the floor; gone with `Speaker Switch` off or the amp muted; amp current monitor shows the tone | loudness and distortion at normal level; no speaker protection firmware loaded | listen once |
| 1b | Built-in microphones (MT6358 AIN0, AIN2) | **work** | hear the speaker with a resonant, per-mic frequency response; hear the vibration motor; the unconnected AIN1 hears neither | which channel is top / bottom; speech quality | speak near each |
| 1c | Earpiece | **cannot be judged without the user** (leans silent) | route powers up (`Receiver: On`, `mt_rcv_event`), but no tone in either mic up to -10 dBFS at +8 dB, nor from the codec's sine generator | whether any sound comes out | ear to the earpiece |
| 1d | Headphones, headset mic | **cannot be judged without the user** | routes power up, streams open | all of it; there is no jack detection (no input device, no accdet driver) | plug a headset |
| 2a | `bmi160` (spi1.0) | **does not work** | chip ID register reads `0x00` (expected `0xd1`); accel constant `1280, 0, 0`, gyro `0, 0, 0`; `in_accel_scale` gives `EINVAL` | why | none |
| 2b | `stk3337` light/proximity | **works** (chip alive) | ID `0x5f`; light follows gain: 3, 21, 90, 366; proximity 25, 50, 102, 203 | reaction to light and a hand | cover it, shine a light |
| 2c | Magnetometer AK09918 | **works** (chip alive), scale suspect | driver requires WIA2 = `0x0c`; noise 4 to 9 LSB; steady vector | field reads 225 to 340 µT (the phone's magnets); driver scale looks 1.5 times high | rotate the phone |
| 2d | PMIC ADC (MT6358) | **works**, one channel fails | `bat_adc` 4364.8 mV against `hwstat` 4.367 V; 13 of 14 channels read | `batt_v` (ch 13): `Connection timed out` | none |
| 2e | SoC ADC | **works** | ch 0, 1, 4 feed the thermistor zones (38, 32, 34 °C) | ch 5 to 15 unknown | none |
| 3 | microSD | **host works, no card detected** | `mmc1` = `11240000.mmc`, no card, power off; card-detect GPIO 18 low with pull-up, polarity as stock (`cd_level = 1`) | a real card | insert one |
| 4 | KVM | **works** | guest log: `smccc: KVM: hypervisor services detected`; busybox prompt 0.75 s after start | guest disk and network | none |
| 5a | RTC (`mt6358-rtc`) | **works** | `ioctl(RTC_SET_TIME) was successful`; `since_epoch` equals `date +%s` | keeping time powered off | none |
| 5b | Keys | **cannot be judged without the user** | Volume Down 114, Volume Up 115, Power 116 | that presses arrive | press under `evtest` |
| 5c | Vibration (`regulator-haptic`) | **works** | 0.4 s pulse: mics show a line running 140, 205, 150 Hz, 25 dB over the floor; AIN1 control stays at the floor; `vibr` off after | felt strength | none |
| 5d | Torch (`white:torch`, GPIO 152) | **cannot be judged without the user** | GPIO goes high, then low | whether it lights | look at it |
| 5e | Backlight (`ktd3137`) | **chip works; brightness at maximum, powered on** | ID `0x18`; `brightness=2047`, `max=2047`, `bl_power=0`; registers 4/5 follow a write | whether the LEDs light | look at the screen |
| 6a | Bluetooth | **works** (scan) | `hci0` powered, BR/EDR + LE; 12 devices in 8 s | pairing, audio | none |
| 6b | USB | device mode; host mode possible, not switched | musb dual role, `dr_mode = otg`, role switch = `device`, Type-C `wusb3801` port `dual`, OTG VBUS regulator present | host mode | OTG adapter, Mac unplugged |
| 7 | IR transmitter (`/dev/lirc1`) | **cannot be judged without the user** | `ir-ctl -S nec:0x0401` returned 0 | whether it emits | view through a phone camera |

**Backlight:** not at 0 and not powered off. The chip answers with the right ID and holds full
brightness. DRM reports CRTC `enable=1 active=1` with a framebuffer on plane 0, 1080x2340, and
`consoleblank=0`. `/sys/class/graphics/fb0/blank` reads 4, which the agent could not reconcile with
the active CRTC. If the screen is dark, the cause is not the brightness setting.

## 1. Sound

Use `hw:mt6768sound,N` (card 0 is the ALSA loopback). PCM 0 `Playback_1`, PCM 3 `Capture_1`, PCM 4
`Capture_2`. Without routes a PCM does not open (`ASoC: no backend DAIs enabled for Playback_1`).

| Path | Controls |
|---|---|
| Loudspeaker | `I2S3_CH1 DL1_CH1 Switch`, `I2S3_CH2 DL1_CH2 Switch` on; `PCM Source` = `ASP`; `Speaker Switch` on; `Digital PCM Volume` (817 = 0 dB, 0.125 dB a step); `Analog PCM Volume` 0. Only the left channel is played. |
| Earpiece | `ADDA_DL_CH1 DL1_CH1 Switch`, `ADDA_DL_CH2 DL1_CH2 Switch` on; `RCV Mux` = `Voice Playback`; `Handset Volume` 0..18; `Earpiece Switch` on |
| Headphones | the two `ADDA_DL` switches; `HPL Mux`, `HPR Mux` = `Audio Playback`; `Headphone Volume`; `Headphone Switch` on |
| Built-in mics | `UL1_CH1 ADDA_UL_CH1 Switch`, `UL1_CH2 ADDA_UL_CH2 Switch` on; `Mic Type Mux` = `ACC`; `ADC L Mux` = `Left Preamplifier`, `ADC R Mux` = `Right Preamplifier`; `PGA L Mux` = `AIN0`, `PGA R Mux` = `AIN2`; `PGA Volume` 0..4 (6 dB a step); `Internal Mic Switch` on |
| Headset mic | same, with `PGA L Mux` = `AIN1`, `Headset Mic Switch` on |
| Amp monitors | `UL2_CH1 I2S0_CH1 Switch`, `UL2_CH2 I2S0_CH2 Switch` on: `Capture_2` carries VMON (ch 0) and IMON (ch 1) |

`tools/sound-setup` sets these (`speaker`, `earpiece`, `headphones`, `mic`, `headset-mic`,
`monitor`, `off`, `status`). Every profile opened its stream on the phone.

Speaker and microphone proof (tone 2317 Hz, 1 s, analysed on the phone):

| Run | Tone in the mics (ch0 / ch1), dBFS |
|---|---|
| -50 dBFS | -78.7 / -77.0 (floor -110) |
| `Speaker Switch` off | absent (-112 / -99) |
| amp muted (`Digital PCM Volume` 0) | absent (-108 / -103) |
| -40 dBFS | -69.7 / -68.3 |
| -40 dBFS, `PGA L Mux` = `AIN1` (unconnected) | absent on that channel (-100); -68.6 on the other |
| -40 dBFS, `PGA Volume` 0, 2, 4 | -81.1, -69.1, -57.2 |

Amp monitors during the -40 dBFS tone: VMON -62.2 dBFS, IMON -63.9 dBFS (current flows in the coil).
Frequency response VMON to mic differs per mic (peak at 2 kHz on ch0, 2.5 kHz on ch1), so it is
sound, not electrical leakage. Not explained: both mics hear the speaker at about the same level
with the first arrival at the same sample (fits conduction through the body).

Other observations: noise floor about -70 dBFS (the codec's own, high); a steady 175 Hz line at
-83 dBFS on AIN0/AIN2; `DMIC` gives digital silence; `PGA Volume` reads back `0,0` when no capture
runs, so `alsactl store` after a capture saves 0; every capture starts with a 100 ms pop; no DSP
firmware, so no speaker protection (`sound-setup speaker` defaults to -10 dB; nothing was played
above -35 dBFS).

Earpiece: DAPM shows `Receiver`, `RCV Mux`, `DACL`, `AIF_RX`, `ADDA Playback`, `DL1` all `On`; the
tone is absent at every level up to -10 dBFS at `Handset Volume` 18; `DAC In Mux` = `Sgen` gives no
line either. The whole MT6358 downlink is therefore unproven, and headphones use the same one.
Follow-up: compare the receiver sequence and MTKAIF downlink of mainline
`sound/soc/codecs/mt6358.c` with the vendor `/k/kernel/sound/soc/codecs/mt6358.c`.

Headset: `Headphone L/R: On` while playing; no jack device exists (the machine driver declares
`headset_jack` and never registers it). PMIC channel `acc_det` reads 1703 mV.

## 2. Sensors

- `bmi160`: regmap `spi1.0` shows `0: 00`. Stock has no device on SPI1 (`stock-spi.txt`: spi0.0
  touch, spi2.0 fingerprint, spi3.0 amp, spi5.0 secure element) and runs motion sensors behind the
  sensor hub (`CONFIG_CUSTOM_KERNEL_SENSORHUB=y`, `CONFIG_NANOHUB=y`). The node on SPI1 in our
  device tree does not match the hardware.
- `stk3337`: regmap `3e: 5f`. `in_intensity_clear_raw` is always 0. The light value did not move
  with backlight 2047 / 1024 or the torch.
- Magnetometer: raw x -222.9, y 168.4, z -1474.0. The scale 0.002244 is the AK09912 formula with a
  sensitivity byte of `0xff`; the AK09918 has none (data sheet 0.15 µT/LSB, from memory).
- PMIC ADC, mV: bat_adc 4364.8, cdt_v 541.0, batt_temp 1223.4, chip_temp 681.2, acc_det 1703.3,
  dcxo_v 6.6, tsx_temp 631.2, hp_ofs_cal 2.4, dcxo_temp 684.9, bif_v 2795.8, vcore/vproc/vgpu_temp
  658. **The battery reads 4.365 V while the charger float is 4100 mV and status is `Full`.**
- SoC ADC, mV: ch0 224, ch1 277, ch2 520, ch3 179, ch4 259, ch10 and ch11 1301, the rest 9.

## 3. microSD

`mmc1` ios: `clock 0 Hz, power mode 0 (off)`. `gpio-18 (cd) in lo IRQ`, pull-up.
`cd-gpios = <&pio 18 0>`, as in stock. No `mmc1` line in the log.

## 4. KVM

`tools/kvm-guest-test Image.gz [cpus]`: qemu 10.0, `-accel kvm -cpu host -M virt,gic-version=host
-smp 2 -m 512 -nodefaults`, the host's own `Image.gz` and a busybox initramfs. The host kernel has
no PL011 and no PCI, so the console is `hvc0` on virtio-mmio. Guest log: `psci: PSCIv1.3 detected`,
`smccc: KVM: hypervisor services detected`, busybox shell at 0.75 s, `poweroff -f`, qemu exit 0.
Host saw 156611 exits. Pinned to cores 6-7 the guest reads the A75 MIDR.

## 5. RTC, keys, vibration, torch

- RTC: `hwclock --systohc --utc --noadjfile`; boots in the journal start with sane times.
- Keys: `event0` `mt6779-keypad` has 114; `event1` `mtk-pmic-keys` has 115 and 116; `event2`
  `regulator-haptic` is force feedback.
- Vibration: `tools/ff_pulse.py /dev/input/event2 400 32768`.
- Torch: `max_brightness` is 1 (no lower level). Three pulses (0.03, 0.5, 0.5 s).

## 6. Bluetooth, USB

- `hci0`, version 12, manufacturer 70, `powered ssp br/edr le secure-conn`.
- USB: udc `configured`, `high-speed`, `b_peripheral`. Type-C `data_role=host [device]`,
  `power_role=source [sink]`, `port_type=[dual]`. Host mode would come from an OTG adapter through
  `wusb3801`, or `echo host > /sys/class/usb_role/11200000.usb-role-switch/role`. Not tried.

## 7. For the orchestrator

Devices with a device-tree node and no driver (`devices_deferred` is empty): `spi0.0`
`novatek,nt36672a-ts` (touchscreen), `mt6358-gauge`, `1400e000.wdma`, `14013000.dither`.

Absent: `/sys/class/remoteproc` and `rpmsg` empty (no sensor hub); `nfc`, `gnss`, `extcon` classes
empty; fingerprint and secure element have no SPI device; no modem; no accdet. IR transmitter `rc1`
= `pwm-ir-tx` untested for light. `smb1351_usb` hwmon has no readings.

Findings:
- **Kernel log loses the start of every boot.** `CONFIG_DEBUG_DRIVER=y` with a 128 KiB buffer, and
  U-Boot's command line replaces the built-in one that had `log_buf_len=16M`. Add
  `log_buf_len=16M` to U-Boot's `bootargs` or drop `CONFIG_DEBUG_DRIVER`.
- **WiFi was at -93 to -94 dBm on 5785 MHz** and passed about 1 kB/s; an `apt` download stalled for
  5 minutes.

## What was changed on the phone

Stays: packages `alsa-utils` (+ `libatopology2t64`, `libfftw3-single3`), `evtest`,
`util-linux-extra`, `busybox-static`, `qemu-system-arm` with its dependencies (111 MB, only for the
guest test; remove with `apt-get purge qemu-system-arm qemu-system-common qemu-system-data
busybox-static && apt-get autoremove`). `alsa-restore.service` and `alsa-state.service` came with
`alsa-utils`. The RTC was set from the system clock. `apt` ran through a SOCKS forward of the ssh
session over USB, so downloads went through the Mac's network; nothing of that is configured on the
phone.

Restored: mixer back to the boot state (byte-identical to the snapshot), sensor gains 6.4,
backlight 2047, torch 0, `vibr` off; all test files and every recording deleted (none left the
phone); no service touched. `dmesg -C` was run several times (`journalctl -k` has the whole log).

Emitted: about 30 tone or noise bursts of 1 to 1.5 s, four vibration pulses, three torch pulses,
one IR code.

## Files

`tools/sound-setup`, `tools/kvm-guest-test`, `tools/sensors_read.py`, `tools/ff_pulse.py`,
`tools/tone_gen.py`, `tools/burst_gen.py`, `tools/playrec.sh`, `tools/tone_check.py`,
`tools/tf_check.py`, `tools/ir_check.py`, `tools/xcorr_check.py`, `asound.state.speaker-mic`,
`asound.state.boot-default`.

## For the user to do by hand

1. Look at the screen: any backlight glow at `brightness` 2047?
2. Earpiece: `sound-setup earpiece 8`, play a tone, hold the phone to the ear.
3. Loudspeaker at normal level: `sound-setup speaker -10`, `aplay -D hw:mt6768sound,0 file.wav`.
4. Torch: `echo 1 > /sys/class/leds/white:torch/brightness`, look, `echo 0`.
5. Keys: `evtest /dev/input/event0` and `event1`, press each.
6. Light and proximity: cover the top of the screen while reading `in_proximity_raw` and
   `in_illuminance_raw` in `/sys/bus/iio/devices/iio:device3/`.
7. Magnetometer: turn the phone through a full circle while reading `in_magn_*_raw`.
8. Headset: plug one in, try `sound-setup headphones` and `sound-setup headset-mic`.
9. microSD: insert a card, watch `dmesg` and `/sys/class/mmc_host/mmc1/`.
10. IR: `ir-ctl -d /dev/lirc1 -S nec:0x0401` while viewing the LED through another phone's camera.
