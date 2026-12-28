# CCCI port: audit (stage B, task 1)

The tree in `src/` is the Samsung SM-A055F 6.6 vendor ECCCI (gen93, MD_GENERATION 6293), built
out of tree as seven modules against the server kernel `7.4.0-rc5-next-20261203mt6768-srv1+`.
Original sources: volume `mt6768_radio_src`, `/src/samsung66/kernel/kernel_device_modules-6.6`.
Changes to vendor files are marked `mainline port` in the code. Everything else that is ours lives
in `src/compat/`.

## Builds

| script | what | result |
|---|---|---|
| `dev_build.sh` | dev loop, `-k`, `KBUILD_MODPOST_WARN=1` | `out/dev.log` |
| `build.sh` | evidence build: no MODPOST_WARN, all seven modules signed with the build tree's key | `out/ko/*.ko`, `out/build.log` |

`out/build.log` (2026-12-12): make exit 0, 0 implicit declarations, 123 warnings (119 missing
prototypes in vendor code), no import that the kernel does not export, no file in `/src/linux` or
`/src/out/linux-srv` changed. Load order, from `depends`:
`ccci_compat_stubs, ccci_util_lib, ccci_auxadc, ccmni, ccci_md_all, ccci_ccif, ccci_cldma`.
The earlier blocker `mrdump_mini_add_extra_file` undefined (ccci_md_all.ko would not load) is now
a stub.

## 1. compat: what is real and what is fake

| item | file | real or fake | runtime risk |
|---|---|---|---|
| `proc_create` → debugfs file under `/sys/kernel/debug/ccci/` | ccci_compat.h:94, ccci_stubs.c:33 | real | none; `ccci_dump` is read there |
| syscore_ops trampoline | ccci_stubs.c:72-103 | real | suspend/resume hooks untested |
| `strncpy`, `in_irq`, timer renames, `hrtimer_init` → `hrtimer_setup` | ccci_compat.h:32-66 | real | the hrtimer gets a nop callback until the vendor sets one (as the vendor code does) |
| `of_get_named_gpio` | ccci_stubs.c:119 | real, reduced: returns the pin cell | correct for one pin controller (MT6768) |
| **MD1 power domain on/off** | `md1_pwr_seq.h`, `ccci_md1_pwr.c` (new) | real | see 1a |
| `md_reg_dump` module parameter (default 0) | ccci_md1_pwr.c | real switch | see 1b |
| `ccci_compat_gpio_get_value` → 0 | ccci_stubs.c:141 | **fake** | modem RPC "get GPIO value" always reads 0 (e.g. SIM hot-plug level): a SIM may look absent or present wrongly. Stage D. |
| EMI MPU / SMPU violation register, clear, dump | ccci_stubs.c:153-175 | **fake** | a modem memory violation is not reported to CCCI. The TF-A regions still block it. |
| `slbc_*` → -ENODEV | ccci_stubs.c:186-204 | fake | system-level cache not used; vendor code handles the error |
| `set_rps_map` → 0 | ccci_stubs.c:215 | fake | ccmni RPS not set; performance only |
| `mrdump_mini_add_extra_file` → 0 | ccci_stubs.c:228 | fake | no crash-dump registration |
| `__weak vmap_reserved_mem` → NULL | ccci_util_lib_fo.c:559 | fake (vendor) | any block that is in the linear map cannot be mapped: all our blocks are no-map, so ioremap is used |
| `__weak md_cd_check_md_DCM`, `dump_emi_latency`, `battery_get_bat_voltage` | cldma.c:1894,2033, fsm_ioctl.c:28 | fake (vendor) | debug only; battery voltage to modem = weak default |
| `ccci_util_dummy.c` (spm_ap_mdsrc_req, clk_buf_*, …) | not built | absent | see 1b |

### 1a. The MD1 power domain (was broken for gen93)
`md_cd_power_on()` used `pm_runtime_get_sync()` when `COMMON_CLK_PG_LEGACY` is not set, but for
gen93 `md_cd_get_modem_hw_info()` returns before `pm_runtime_enable()`
(`md_sys1_platform.c`, "skip dummy clk enable for md gen93"), so get_sync fails with -EACCES and
the start aborts. Both calls now go to `ccci_compat_md1_mtcmos(on)`:
- on: vendor 4.14 `clk-mt6768-pg.c:997-1032` then bus-protection release `:925-944` (order
  `:3061-3063`); refuses unless the domain is off the way our off leaves it;
- off: the stage A sequence P1-P12 (`../stage_a/mdstagea_seq.h`, from this phone's LK);
- every write passes a filter (`m1_write_allowed`): only MD1_PWR_CON bits 0-4,8, MD_SRAM_ISO_CON
  bit 0, MD_EXTRA_PWR_CON bit 0, the three bus-protection bits; every wait is bounded (100 ms).
- host test `../stage_b/tests/pwr_test.c` (in `../stage_b/build.sh`): PASS, 21 checks.
No `power-domains` property on the CCCI nodes (genpd would switch the domain with the mainline
sequence, which lacks MD_SRAM_ISO_CON). genpd keeps its own idea of the domain state; nothing
else is a consumer, and `genpd_power_off_unused` runs only once at boot.

### 1b. Hang paths and what was done
| path | where | change |
|---|---|---|
| `while(1)` on `md_top_Pll` reg 0, `while` on 0xC00 bit 14, `do..while` 0x10 = 0x100010, `while` clkSW 0x84 bit 15 | `md1_pll_init` | bounded (~1 s each); `md_cd_power_on` switches the domain off again and returns -ETIMEDOUT before the boot slave enable (also when MTCMOS on fails) |
| MD2PERI prot ready wait | `md1_pre_access_md_reg` | bounded, same flag |
| PERI2MD / MD2PERI waits | `md1_post_access_md_reg` (after boot slave enable) | bounded busy wait, logs |
| modem register dump (0x2000xxxx, 0x10006000…) after HS1 timeout or exception, without AP_MDSRC_REQ (SMC unserved by mainline TF-A, SPM callback NULL) | `md_cd_dump_debug_register` | returns at once unless `ccci_compat_stubs md_reg_dump=1` |
| MD WDT ioremap 0x200f0100 never unmapped, no NULL check | `md_cd_power_on` | checked and unmapped |
| CCIF IRQs requested at probe while CCIF clocks are off | `ccci_hif_ccif.c:1737` | **open**: if a line is active at probe the ISR reads a gated block. Stock did the same after LK. Watch `/proc/interrupts` in `stageb.sh check` (live check L3) |
| stop before the first start: GATED broadcast → CLDMA clear on rings never set up (NULL `tr_ring`, run 1 oops) | `md_cd_clear_all_queue`, `md_cldma_clear`, `cldma_stop` | return while `cldma_state == NONE` |
| `iio_read_channel_raw` unsupported by mainline mt6577_auxadc (probe failed in run 1) | `ccci_auxadc.c` | read PROCESSED, derive the code |
| EE dumper `aed_md_exception_api` with clock lock | `mdee_dumper_v5.c:105-130` | not built (no CONFIG_MTK_AEE_FEATURE) |

`ccci_map_phy_addr` (ccci_util_lib_fo.c:566-586, CONFIG_ARM64 branch) uses `pfn_is_map_memory`,
so no-map blocks go to `ioremap_wc`; the weak `vmap_reserved_mem` is never reached for them.

## 2. Data the code expects from LK, and how we give it instead

Read by `ccci_util_lib` at insmod (`collect_lk_boot_arguments`, `ccci_util_lib_fo.c:801`). Without
the property `get_modem_is_enabled()` is 0 and the mddriver probe stops; the
`RESERVEDMEM_OF_DECLARE` fallback never runs in a module.

| LK provided | we provide | where |
|---|---|---|
| DT `ccci,modem_info_v2` on the `mediatek,mddriver` node (LE struct: base, size, err, version ≥ 3, tags, ld_flag) | static bytes in the overlay; base 0x79ff0000, size 0x610, v3, 12 tags | `../stage_b/mdccci.dtso` |
| tag block in no-map memory (must not be in the linear map) | `mdldr.ko` writes it at 0x79ff0000 (tail of the no-map shared block) | `../stage_b/mdldr_plan.h` |
| tags `hdr_count`, `hdr_tbl_inf` (base 0xae000000, size = mem_size 0x7e00000, md_type = image_type 12) | same | LK `ccci_ld_md_ass.c:342-355` |
| `md1img` = md_img_size (0x1704f20), `md1_chk` = 512-byte check header | copied from md1rom before drdi overwrites it | |
| `ccb_info` 0x76000000/0xc00000, `md1_smem_cahce_offset` 224 MiB | same | LK `ccci_lk_load_img_plat.c:925-933` |
| `smem_layout` 0x78000000/16 MiB, `md1_phy_cap` 0, `smem_dfd_size` 0x70000, `smem_align_padding_size` 0 | same | stock log + vendor table |
| `smem_amms_pos_size` (header says 0x400000) | 0: AMMS POS needs TF-A calls mainline lacks (`mdldr amms_pos_size=`) | ccci_fsm.c:577 |
| `retrieve_num` + padding given back to Linux | 0: padding stays reserved | |
| `md_mpu_inf/num` | not given; the kernel does not read them; TF-A sets the regions | |
| image loaded at 0xae000000 / 0xaf596880 / 0xb5000000 | `mdldr.ko mode=load` from the md1img partition | stock log lines 19, 70, 87 |
| remap BANK0/BANK4, lock | `mdldr.ko`, confined to the two blocks; lock never set | |
| EMI MPU regions for the modem | new TF-A (`../tfa/`), checked by `stageb.sh` | |
| `ap_platform`, `md_generation` | DT `mediatek,ap-plat-info`, `mediatek,md-generation` | |
| md_init `CCCI_IOC_SET_BOOT_DATA` (SBP code, RAT string, log mode) | **not sent**: zeros (SBP 0, no RAT check) | stage C2/D |

## 3. Hardware touched outside the modem, CCIF and CLDMA blocks
All in `md_cd_power_on()` (only reached through `CCCI_IOC_DO_START_MD`):
- SPM 0x10006320/394/398 and infracfg_ao bus protection 0x2a0-0x2ac: our MTCMOS code (filtered);
- topckgen 0x10000000 reg 0, bits 8 and 9 cleared (`md_cd_topclkgen_on`, power-flow-config bit
  set by default) and set again at power off;
- infracfg_ao 0xf0c (`INFRA_AO_MD_SRCCLKENA`) low byte = 0x21 (power-flow-config bit 0);
- infracfg_ao 0x370 bit 0 (AP2MD dummy), 0x2a8/0x2ac bit 6, 0x2a0 bit 7 (pre/post access);
- apmixedsys 0x1000c000 reg 0 bit 1 set (26 MHz low-pass filter) in `md1_pll_init`;
- SMCs `MTK_SIP_KERNEL_CCCI_CONTROL` (CCIF clock, flight mode, clock request, EMI bus): the project
  TF-A has no handler and prints an error on a clock-gated UART0, which hangs EL3 (run 2). None is issued
  any more: `ccci_compat_smc()` answers SMC_UNK (see ../stage_b/NOTES.md, run 2);
- regulators: the code sets none (no `*-supply` in our DT; dvfsrc-vcore absent → vcore not held
  at maximum during boot). Stock 4.14 had the PMIC wrapper set vmodem/vsram_md and the RF rails at
  every power-on. In the base DT `vmodem`, `vsram_others`, `vs1`, `vs2`, `vxo22`, `vbif28` are
  always-on; `vpa`, `vrf12`, `vrf18`, `vfe28`, `vsim1`, `vsim2` are not, have no consumer, and the
  regulator core switches unused ones off 30 s after boot (cmdline has `clk_ignore_unused
  pd_ignore_unused`, not `regulator_ignore_unused`). So the RF front end and both SIM slots are
  probably unpowered: the modem can boot to HS1/HS2 but should not see the SIM or transmit until
  stage D gives it these rails. `stageb.sh check` prints their state (read only);
- `irq_set_irq_wake` on CCIF and MD WDT lines.
Nothing in probe or init writes any of these: the only path to `power_on`/`let_md_go` is
`fsm_routine_start` ← `CCCI_COMMAND_START` ← `CCCI_IOC_DO_START_MD` (ccci_fsm_ioctl.c:634-650),
accepted only from a task named `ccci_mdinit*` (grep in `out/build.log`).
`md_start_platform` (called in `md_cd_start` before power on) returns early for gen93 after
ioremaps only.

## 4. Kernel config needs (already in the server kernel; checked by the build)
`CONFIG_MODULES`, `CONFIG_MODULE_SIG` (modules are signed), `CONFIG_IIO` + `CONFIG_MEDIATEK_MT6577_AUXADC`
(md_auxadc), `CONFIG_DEBUG_FS` (ccci_dump), `CONFIG_OF_OVERLAY` not needed (static dtb),
`CONFIG_CRC32` (mdldr). Not needed: CONFIG_MTK_AEE_*, CONFIG_MTK_EMI, PG_LEGACY clocks.

## Run 18 (12.12.2026) and the run-19 kit: control plane done, no downlink

Run 18: EIFCONFIG=3 on DLCI 45 registered NetAgent; +EIF ifup / mtu, +EPDN new,
ifst 20 OK, ifst 4 OK, LHIF remap (RPC 0x400D) done; ccmni0 up with the /32.
Ping: tx 6..8, rx 0. AP CLDMA RX q0 armed (SO_STATUS 1, RQSAR0 = RQCPR0 =
0x405ea000, L2RIMR0 0x18 = q0 unmasked, L2RISAR0 0) and never moved.

Offline analysis for run 19:
- mdcldma v1 mislabelled registers (per eccci/hif/cldma_reg.h): PDN +0x010 is
  UL_START_ADDR_4MSB (0x111 = TX rings q0..q2 above 4 GB), not the current
  pointer (+0x014); AO +0x000/+0x010 are not UL_*_BK_0 (+0x004/+0x018).
  Fixed in v2.
- EMI MPU (hypothesis 1): stock set_ap_region_permission (emi/mt6768/
  mpu_platform.c, region 31) also forbids D1 and D7 on AP DRAM (and is stricter
  for D2/D3/D5), so our regions 28/30/31 (apc0 0x00a00028) are not stricter
  than stock. Assumes the same master-to-domain map as stock ATF (not
  compared). TX completions (HWO cleared by the AP CLDMA in Linux DRAM) show the
  AP CLDMA can write Linux memory. No EL3 change indicated; v2 reads
  EMI_MPUS/MPUT/MPUT_2ND (CEN_EMI 0x10219000 +0x1F0/+0x1F8/+0x1FC, vendor
  decode master = &0xffff, domain = >>21 &0xf) to settle it.
- Runtime features (hypothesis 2): run-18 ccci_dump shows feature 0x14
  (AP_CCMNI_MTU) sent with 0xDF0 (= NET_RX_BUF 3584 - 16), matching DL_MTU
  0xE00; CCCI_FAST_HEADER off. The RX ring address lives only in RQSAR0; there
  is no ring handshake to miss.
- UL format (hypothesis 3): struct ccci_header and struct lhif_header are
  identical in the 6.6 tree and the merlin 4.14 tree; TX puts channel 22
  (CCCI_CCMNI1_TX), data[0] = ccmni idx, data[1] = len, reserved 0, then the
  bare IP packet.
- devapc vio word 8 bit 14 (mdspm "vio=8:00004000") is present from s=0 in
  every run since run 10, before the modem starts: pre-existing, unidentified.

Run-19 kit (stage_b): mdcldma v2 (fixed labels, UL_ERROR/UL_CFG/DL_DEBUG,
RX/TX GPD ring walk through a non-cacheable vmap with a sanity stop, EMI MPU
status read first, opt-in modem-side CLDMA read last: md=1 PDN 0x1021c000 +
misc +0x900, md=2 also AO 0x10015000; read only; addresses as h_llllllll so
the 9-digit mask keeps them);
datacheck.sh passes MDCLDMA_ARGS; mobile_mux.py EXTRA_AT (e.g. AT+CSCON=1,
deny list enforced) and prints +CSCON/+ELCE; netprobe.py (DNS to the operator
DNS, TCP SYN to a host with tcpdump, ping, IPv6 state, counters; needs
rf-consent). Splits: SYN seen at the far end or not (UL), MD-side CLDMA UL
pointer moving or not (did the modem push DL), EMI_MPUS zero or not.
IPv6: run-18 ifup type was 1 (v4 only) although IPV4V6 was requested, so no RA
is expected on this bearer.

## Run 19 (12.12.2026): data path works; productized in ../product

Run 19: EMI_MPUS 0, DNS replies from the operator DNS, TCP SYN-ACK from the VPS, ccmni0 rx 37
packets, RX ring 512 GPDs and RQCPR moving, CSCON 0->1->0 with the traffic. The SIM is a walled
garden (HTTP 302 to the operator filter page). The modem-side CLDMA view (md=1) read all 0: dropped.
Permanent setup: ../product/README.md (boot image with the modem tree, modem.timer/modem.service,
mobile-data.service, /run/mobile-data.status + modem-status, ModemManager plan). mobile_mux.py:
status file, DNS_ROUTE, exit 4 on PDN loss.

## Calls (run 20)

Milestone 1 (coordinator, manual): `ATD<num>;` on SIM2 DLCI 9 (`/run/mdmux-at`) rang the far side.
Kit: `mobile_mux.py` voice thread on DLCI 9 + `/run/mdmux-voice.sock`, pty moved to DLCI 6,
`mm-status-shim.py` Modem.Voice/Call for GNOME Calls 48 (details in `../product/README.md`,
"Calls"). Offline only: `stage_b/tests/mobile_mux_test.py` (fake CMUX modem: CLCC-driven MO/MT,
DTMF, emergency refusal on socket and pty, masking, deferred PDN restart) and
`product/tests/mm_shim_test.sh` (libmm-glib client doing the GNOME Calls sequence).
Open on the phone: on which DLCI RING/+CLIP/+ECPI/NO CARRIER arrive (all SIM2 DLCIs are tapped),
whether AT+CLCC answers on DLCI 9, whether CSFB drops the LTE PDN (+CGEV/+EIF ifdown; the restart
is deferred until the call ends), and whether incoming calls are rejected as busy while nobody
reads `/dev/ccci_aud` (reported on an MT6789 bring-up).

## Call audio (run 20, analysis; nothing run)

Stock path: the modem's speech codec talks PCM to the AFE "PCM 2" interface (PCM mode B, 32 BCK,
AFIFO; `PCM2_INTF_CON` 0x053c). Downlink: PCM_2_CAP -> ADDA_DL (earpiece/headset, `AFE_CONN3/4`) or
I2S3 (speaker amp, `AFE_CONN0/1`). Uplink: ADDA_UL (mics) -> PCM_2_PB_CH1/2 (`AFE_CONN17/18`). The
vendor audio HAL opens the hostless FE "Hostless_Speech" (no DMA) so DAPM powers that crossbar, and
sends `SPH_ON` to the modem over `/dev/ccci_aud` (CCCI_PCM_TX 5 / RX 4, user header).

Mainline (`/src/linux/sound/soc/mediatek/mt6768`, all built in, `=y`):
- present: the PCM 2 DAI with the same `hw_params` as vendor (diff: logging only), the
  "PCM 2" BE dai_link, the "Hostless Speech DAI" with routes ADDA_UL -> PCM_2_PB and
  PCM_2_CAP -> ADDA_DL, all crossbar kcontrols (`ADDA_DL_CH1 PCM_2_CAP_CH1 Switch`, ...);
- missing: the **FE dai_link for "Hostless Speech DAI"** in the machine driver (`mt6768-mt6358.c`
  has only Playback_1..3, Capture_1..4). Without it no PCM device exists to start the hostless
  stream, and the AUTODISABLE crossbar switches are only written while their DAPM path is powered,
  so `amixer` alone cannot connect PCM 2. The only other way to PCM 2 Capture is UL_MONO_1, which
  has no FE either. Speaker routes (PCM_2_CAP -> I2S3) are missing from the hostless routes too.
- patches for the kernel owner (not compiled, not applied; I may not rebuild the kernel):
  `patches/0001-ASoC-mt6768-mt6358-add-Hostless_Speech-FE.patch` (one SND_SOC_DAILINK_DEFS + one
  dynamic FE link after Capture_4, so existing PCM device numbers stay; the new one is device 7)
  and `patches/0002-ASoC-mt6768-hostless-speech-to-I2S3-speaker.patch` (vendor I2S3 routes, for
  speakerphone: the earpiece is still acoustically unproven, `hw_port/audio/NOTES.md`). Risk: the
  speaker amp on I2S3 may not accept 16 kHz; the earpiece path (ADDA) does.
- caveat for the hostless PCM (mainline, same in mt8186): the AFE platform `.pointer`
  (`mtk_afe_pcm_pointer`) indexes `afe->memif[cpu_dai->id]`, and the hostless DAI id lies beyond
  `MT6768_MEMIF_NUM` (array of MEMIF_NUM entries): any hw-pointer update on that PCM reads past
  the array. Use it only as open, hw_params, sw_params (stop_threshold = boundary), prepare,
  prefill while PREPARED, START, and close; never status/avail/poll/writei while RUNNING (no
  aplay). Cleaner: a `.pointer` guard (`id >= memif_size` -> 0) in the same kernel change.
- workaround without a kernel change: an out-of-tree module that sets the `AFE_CONN` bits and
  `PCM2_INTF_CON` through the AFE regmap while a normal stream keeps ADDA/I2S3 clocked. Possible,
  fragile (DAPM owns those registers), not written.

Modem side (`stage_b/mdspeech.py`): message format from two public MT6789 bring-ups
(`sysretq0/advan-x1-mainline` docs/modem-full-bringup.md, from that phone's
`audio.primary.mediatek.so`; `patrickjquinn/Marathon-Shell` q25_speech.c, GPL-2.0, read for
reference, not copied): mailbox = 16-byte header `ffffffff, id<<16|p16, 5, p32`; payload = header
`0, len, 5, id<<16|len` + `a2a2, type, size` + data. SPH_ON 0x2F20 (type 25, 128-byte sph_info:
application 0, sample-rate enum 0/1/2 = 8/16/32 kHz, parameters invalid = modem defaults), SPH_OFF
0x2F21, acks = id|0x8000; notifications 0xAFA0/0xAF78/0xAF75/0xAF90/0xAF70 are acked with
id&0x7FFF, 0xAF70 at most every 10 s (acked at once it floods the modem until it faults).
Our ECCCI port has the same `ccci_aud` port (port_cfg.c: CCCI_PCM_TX/RX, PORT_F_USER_HEADER), so
writes carry the user header. **Not verified for this modem (MT6768, MOLY gen93)**: sph_info layout
and the notification ids; this phone's own `audio.primary.mt6768.so` (super, vendor) should be
extracted read-only and checked before any write.

Minimal path to hear and talk:
1. `mdspeech.py listen 120` during an incoming and an outgoing call: read-only; shows what the
   modem sends (speech version, alive, EPOF, network codec) and whether ids match.
2. If incoming calls are rejected as busy: `mdspeech.py serve` (acks only; writes; crash risk).
3. Kernel with patch 0001 (+0002): `Hostless_Speech` device 7 exists; open it at 16 kHz
   (playback prefilled with silence, `stop_threshold` = boundary, start; capture start) with the
   UCM earpiece or speaker setting plus the crossbar switches on; then `MDSPEECH_SPH=1 mdspeech.py
   on 16 60` during an active call; SPH_OFF after. q25 opens the hostless PCM before SPH_ON.
4. Then automate: a small daemon following the voice socket (`/run/mdmux-voice.sock` events) that
   does 3 when a call becomes active and undoes it at the end.

## Call audio, run 21 (kit; built, nothing run on the phone)

- Kernel: `product/build_kernel_sph.sh` copies /src/linux and /src/out/linux-srv to
  /src/agents/modem/k (the originals are not touched), applies patches 0001-0003 (0003 = guard in
  `mtk_afe_pcm_pointer`: DAI ids beyond the memif array return 0) and builds Image.gz with the
  copies mounted at the original paths, so only the 3 patched files recompiled (no warnings).
  Same .config, same release `7.4.0-rc5-next-20261203mt6768-srv1+`, same module signing key:
  /lib/modules and /usr/local/lib/modem/<release> stay valid. `product/build_boot_sph.sh`:
  `out/boot-hw-perm-modem-sph.img` = boot-hw-perm-modem.img with only the kernel replaced
  (ramdisk, dtb bd75eb2e.., cmdline, offsets checked identical).
- New PCM device: hw:<card>,7 "Hostless_Speech" (FE after Capture_4; devices 0-6 unchanged).
- `stage_b/mdsphpcm.c`: holds that PCM running (open, hw_params S16_LE 2 ch, sw_params with
  start/stop threshold = boundary, prepare, prefill while PREPARED, START both, then nothing).
- `stage_b/mdspeech.py calls` (mdspeech.service): acks ccci_aud like the stock HAL; on +CLCC
  active/held/dialing/alerting: amixer route (values saved), mdsphpcm, SPH_ON; at the end SPH_OFF,
  stop, restore. MODE=listen (default) / serve / on; RATE=16; OUT=auto (default: only the 6 speech
  crossbar switches PCM_2_PB<-ADDA_UL, ADDA_DL<-PCM_2_CAP, I2S3<-PCM_2_CAP) / speaker / earpiece
  (forced: also amplifier, muxes and microphones).
- Speech message format: still the MT6789 one; `ccci_extract.py --audio` copies this phone's HAL
  (lib/hw and lib64/hw audio.primary.mt6768.so, speech libs, audio_param XML; about 9.5 MB) for
  the check before MODE=serve/on (serve acks are modem writes too).
- callaudiod (read in its source, cad-pulse.c; NOT checked on the phone whether it is installed):
  it needs a card with Speaker and Earpiece/Handset/Headphones ports. Without a "Voice Call" UCM
  verb (ours has only HiFi) it switches the PipeWire sink PORT: on a call the best port other than
  Speaker (our Headphones, priority 200, no jack detection, would beat Earpiece 100), back to the
  best port at the end, Speaker when the speaker button is pressed. Those UCM device sequences set
  amplifier/mux switches only, not the PCM_2 crossbar, so OUT=auto works with them: callaudiod
  picks the output, mdspeech feeds it. If the earpiece/headphones choice is unwanted, OUT=speaker
  or a UCM priority change (Earpiece above Headphones) are the options. Phone check:
  `dpkg -l callaudiod; pactl list cards | grep -A3 -i "ports:"`.
- I2S3 and ADDA are shared with PipeWire's DL1/UL1 (48 kHz); with RATE=48 both agree. Check: /proc/asound/card0/pcm0p/sub0/hw_params and pcm7p/sub0/hw_params during a call.

## Speech message format, confirmed from this phone's HAL (run 21)

Source: audio_hal/audio_files/vendor/lib64/hw/audio.primary.mt6768.so (disassembly; class
SpeechDriverNormal + SpeechMessengerNormal on /dev/ccci_aud, payload parameters via
SpeechExtMemCCCI on /dev/ccci_raw_audio shared memory).
- Framing (speechMessageToCcciMessage): mailbox = FFFFFFFF, id<<16|p16, 5, p32; payload = 0,
  size+6, 5, id<<16|(size+6), A2A2, type, size, data (size < 3435). Same as the MT6789 projects.
- SPH_ON (SpeechOnByApplication): parseSpeechParam, configSpeechInfo, then
  sendPayload(0x2F20, type 0x19, sph_info, 128), then the speech threads. SPH_OFF
  (SpeechOffByApplication): sendMailbox(0x2F21, 0, 0).
- Rate (AudioALSASpeechPhoneCallController::open): a debug rate set by setParam if any, else
  48000 for every non-Bluetooth output (8000/16000 only for BT SCO narrow/wide band); enum
  8/16/32/48 kHz = 0/1/2/3 (sph_sample_rate_value_to_enum). mdspeech default RATE=48 now, so
  the speech FE runs at the same 48 kHz as PipeWire's DL1/UL1 on the shared ADDA/I2S3 BEs (the
  earlier 16-vs-48 kHz clash concern mostly goes away).
- sph_info_t fields: see mdspeech.py docstring. Byte 5 = 0 (no parameters) is a path the HAL
  itself takes; byte 84 = number of smart PAs (1 here) is always set, now sent too.
- Sync types (getSyncType jump tables): modem control messages needing an AP ack (0x91):
  0xAFA0 alive, 0xAF78 EPOF, 0xAF90 network codec info (acked inside one branch, condition not
  traced), acked with mailbox(id & 0x7FFF, 0, 0). 0xAFB5 is 0x91 too, but the control handler
  ignores it: logged only. Notifications without ack (0x90): 0xAF70, 0xAF75, 0xAFE4.
  **Correction:** the MT6789-derived set acked 0xAF70 and 0xAF75 too; 0x2F70/0x2F75 are not
  valid AP ids on this HAL, so mdspeech no longer sends them.
- Not done by mdspeech (stock does): speech parameters (enhancement/gain tables) written to the
  ccci_raw_audio shared memory before SPH_ON; the modem then uses its defaults. Volume/gain
  therefore unknown until heard.

## Run 21 phone results so far, and the serve/on plan

- RAM boot of Image-sph.gz: card 1 = mt6768-sound (card 0 Loopback), "01-07: Hostless_Speech",
  no oops. mdsphpcm 1 7 16000/48000 RUNNING with the crossbar on; EINVAL at hw_params on
  pcmC1D7p when no route is on (DPCM finds no BE). mdspeech.py does route() before it starts
  mdsphpcm, and finds the card by name in /proc/asound/cards (-> 1).
- callaudiod not installed. Decision: keep it off for the first serve/on calls (output = the
  PipeWire default, the loudspeaker). With callaudiod as is, a call would move the sink to
  Headphones (priority 200 > Earpiece 100, no jack detection), i.e. silence. Install it only
  after the earpiece was heard, together with a UCM change putting Headphones below Earpiece.
  Mute: PipeWire/callaudiod mute only the PipeWire capture stream; the speech uplink goes
  ADDA_UL -> PCM 2 in hardware, so mute needs mdspeech (crossbar off or the modem's uplink
  mute message), not done yet.

## Incoming calls and USSD (run 21, offline; source: MTK fusion RIL sources on GitHub,
## vendor_mediatek_ims radio_stack/fusion/mtk-ril, an MT6785 tree: NOT verified against this
## phone's libmtk-ril.so, which is not on the Mac yet: `ccci_extract.py --ril`, then strings)

- Phone report: an incoming call to the SIM produced no RING/+CRING/+CLIP/+ECPI on any SIM2 DLCI;
  CREG/CGREG/CEREG 0,1 (LTE, CEMODE 1), CIREG 0 (no IMS); outgoing works (CSFB).
- Stock call setup (RmcCallControlCommonRequestHandler constructor): AT+CMOD=0, ATS0=0,
  AT+CCWA=1, AT+CMUT=0, AT+ECPI=4294967295, **AT+EAIC=2**, AT+EVOCD=1, AT+ECCP=1, AT+EECCFC=1.
  +EAIC: <call_id>,<number>,<type>,<call_mode>,<seq_no>[,...] is the modem asking the AP to
  approve an incoming call; RtcCallController::approveIncoming answers AT+EAIC=0,<id>,<seq>
  (1 = disapprove), CS calls always approved. mobile_mux now does the same (not EVOCD/ECCP/EECCFC:
  HD-voice URCs, VT, and AP-side ECC control are not needed). Whether the modem without
  AT+EAIC=2 drops the call silently is not known: if the phone still sees nothing with EAIC=2,
  the call is not reaching the modem (call forwarding, or MT CSFB/SGs paging on LTE).
- USSD stock: AT+CSCS="UCS2" at boot, AT+ECUSD=2,1,"<UCS2 hex>",72,"en"|"" to send,
  AT+ECUSD=2,2 to cancel, +CUSD: <m>,"<hex>",<dcs> back (8-bit dcs -> GSM 8-bit, otherwise UCS2,
  dcs 0x11 -> skip 2 bytes of language). mobile_mux tries the 27.007 AT+CUSD first (CSCS GSM) and
  falls back to that. CSCS is changed on the voice DLCI only (whether CSCS is per DLCI on this
  modem is not known; it is set back to GSM after each ECUSD session).
- Reading of the source: AT+EAIC=2 switches the approval gate ON; without it the modem should not
  wait for anyone, so its absence is probably not why incoming calls were silent. mobile_mux also
  polls AT+CLCC every 5 s when idle, so a ringing call would have been listed even with all URCs
  lost. EAIC=2 is kept for stock parity and as a probe: a +EAIC proves the call reached the modem.
  Risk: no disable form is known; while mobile-data restarts (modem still up) nobody approves.
