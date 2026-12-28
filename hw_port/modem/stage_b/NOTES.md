# Stage B (start the modem to handshake 1) and stage C (NV file service)

Prerequisites: stage A done (`../stage_a`: no-map blocks in the DT), the new TF-A with the three
modem regions flashed and checked (`../tfa/FLASH_PLAN.md`, another agent). The CCCI port audit is
`../ccci/NOTES.md`.

## Files
| file | what |
|---|---|
| `mdldr_plan.h` | every loader decision, host-testable: container walk, check header v6, placement, tag block, remap values. Sources per line in the header |
| `mdldr.c` | kernel module, never stays loaded. `mode=check` read-only; `mode=off` domain off (no FSM needed); `mode=load` guards → domain off → zero block → copy md1rom/md1drdi/md1dsp → crc32 vs expected and vs source → tag block → confined remap. No code for the modem register block, PLL, boot slave, CCIF, CLDMA |
| `../ccci/src/compat/md1_pwr_seq.h` | the power domain sequence shared by mdldr and the CCCI modules |
| `mdccci.dtso`, `build_dtb.sh` | CCCI nodes on top of the stage A tree → `out/…-mdresv-mdccci.dtb`, checks in `out/dtb.log` |
| `mdctl.c` | `hold [--start [--ccb]]` keeps `/dev/ccci_monitor` open (closing it forces a stop), renames itself `ccci_mdinit` for the start call, writes `/run/mdctl.state`; `state` reads that file; start refuses without `/run/modem-consent` |
| `stageb.sh` | `check` / `start` / `stop` (header of the script has the details) |
| `mdfsd.c` | our ccci_fsd (stock v2.3 protocol from the decompile, 37 ops): `--trace` (log, never answer), `--serve` (answer from the copy), `--selftest` (114 replay checks) |
| `mdrpcd.c` | our ccci_rpcd: answers the user RPC ops on `/dev/ccci_rpc` (system properties, SAR, -2 for the rest) |
| `mdrails.c`, `mdrails.dtso` | stage D: rail/pin dump (read only) or `apply=1` stock RF LDO op mode; optional DT with the six modem rails `disabled` |
| `mdsmem.c` | read-only look at the shared memory (CCB ctrl, MDCCCI/MDSS debug heads, masked strings); never stays loaded |
| `mdspm.c` | run 8: stays loaded; one line per `period_ms` with SPM PCM r15/r13/r12, SPM masks and status, AP_MDSRC_REQ, SPM<->MD DVFS words, VMODEM vosel, CCIF AP+MD registers (only while their clocks are on), md_boot_status (only while MD1 is on). Optional one-shot SPM writes `mdsrc_at=T`, `mask_at=T`; rmmod restores them |
| `nvcopy.sh` | dd read-only of nvdata/nvcfg/protect1/protect2 to `/var/lib/modem/nv-copy`, unpack ext4 with debugfs (no mount), hashes and names only in a 0600 MANIFEST |
| `ccci_extract.py` | runs `gps_fm/scripts/vendor_extract.py` with a CCCI file selection (18 files + DT_NEEDED libs + rc files) |
| `build.sh` | builds and signs mdldr.ko, static mdctl/mdfsd, runs all host tests, assembles `out/deploy/` |

## Tests (all run by `./build.sh`, results in `out/build.log`)
| test | pass | fail looks like |
|---|---|---|
| `tests/pwr_test.c` (register model) | `RESULT pwr_test=PASS bad=0`, the 11 off writes equal stage A's P1-P12 | a line `WRONG` |
| `tests/ldr_test.c` on the md1img backup (md5 20bc36b2…) | PLAN dst 0x0ae000000 / 0x0af596880 / 0x0b5000000 (= stock LK log), CRC `5572f005 0a533a70 1e45c0d2 match`, TAGS 12 / 0x610, 4 REMAP `inside`, 14 NEG refused, `RESULT PASS` | `MISMATCH`, `OUTSIDE`, `ACCEPTED (bad)` |
| `mdfsd --selftest` | traversal, `..`, foreign drive, `/`, symlink-in-copy refused; hostile lengths rejected; `RESULT selftest=PASS` | `WRONG` |
| `tests/nvcopy_test.sh` (synthetic ext4 images) | no file name or content on the terminal, copy identical, dir 0700, non-ext4 → `fs=none`, second run refuses; `RESULT nvcopy_test=PASS` | `FAIL …` |
| `tests/stageb_test.sh` (fakes) | start w/o consent refused and loads nothing; with consent but failing checks: no load, no setro; stop uses `mdldr mode=off`; check loads only the read-only probes (mdldr mode=check, mdprecheck, mdrails without params); start after an oops (taint D) or with a holder running refused; T7 RAILS=apply without /run/modem-rf-consent refused for that reason before anything loads; T8 bad MDSRC_AT/SPMMASK_AT/SPM values and interventions with SPM=off refused, nothing loads | `FAIL Tn` |
| `build_dtb.sh` | `property check: ok`, root cells 2/2, sysirq 3 cells, `RESULT dtb=OK` | `MISSING`, `FAILED` |

## Phone commands, in order (orchestrator; the phone boots the `…-mdresv-mdccci.dtb`)
| # | command | hardware effect | starts modem / transmits |
|---|---|---|---|
| 0 | copy `out/deploy/` to `/root/modem/stage_b`, `sha256sum -c` against `out/deploy.sha256` | none | no |
| 1 | `./stageb.sh check` | reads SPM/infracfg_ao, EMI MPU via TF-A read SMC, md1img partition, DT, iomem | no |
| 2 | `python3 ccci_extract.py --list`, then `python3 ccci_extract.py` | reads `super` O_RDONLY, writes `/root/modem/` | no |
| 3 | `./nvcopy.sh` | `blockdev --setro` on 4 NV partitions, reads them, writes `/var/lib/modem/nv-copy` | no |
| 4 | orchestrator asks the user, then `touch /run/modem-consent` | none | — |
| 5 | `./stageb.sh start` (FSD_MODE=trace default) | setro on 6 NV partitions; writes modem block, tag block, remap (8 regs); loads 7 modules; then `mdctl start`: topckgen reg0, SRCCLKENA, MTCMOS on, PLL, boot slave → **modem firmware runs**. Ends at HS1 or stops itself | **yes, starts firmware**. Transmit: not expected before NV is served (no RF calibration), **cannot be excluded** |
| 6 | `./stageb.sh stop` | FSM stop, then domain off via mdldr | stops it |
| 7 | reboot before the next start | | |

`rm /run/modem-consent` after every session. `FSD_MODE=none ./stageb.sh start` leaves `/dev/ccci_fs` unread.

## Live checks (phone, by the orchestrator)
L1 `check`: all CHECK lines ok; mdldr `GUARD dt=ok nomap=ok remap=ok`, `STATE … MD1_PWR_CON=0x0000000d`
or `0x00000112`. L2 `start`: mdldr `CRC … match` ×3 and `RESULT result=ok`. L3 interrupt counts of
CCIF/CLDMA/MD_WDT are 0 right after insmod. L4 `RESULT start=hs1`, then `mdctl state` BOOTING; mdfsd
log shows the first OPEN paths (drive letters = stage C2 input). In trace mode the FSM's HS2 timeout
(30 s) then reports EXCEPTION: expected; run `stop`. L5 after `stop`: `STATE … 0x00000112`,
`/proc/meminfo` unchanged, WiFi still up.

## User-only checks
U1 consent to step 5. U2 a SIM may be inserted; with no NV served the modem should not register,
the user watches for a network/SMS from the operator anyway. U3 if the phone freezes: hold power 15 s.

## IMEI and the NV rule
`nvcopy.sh` never opens files: it copies whole partition images and unpacks them with debugfs, and
prints only partition names and hashes. `mdfsd --serve` (stage C3, not stage B) opens whatever file
the modem asks for in the copy, which includes the file holding the IMEI, and hands its bytes to the
modem without printing them. That is the purpose of the service, but it is a decision for the
orchestrator and the user. Stage B runs `--trace`, which opens nothing.

## Run 1 (phone, 2026-12-12 15:49 Kyiv; logs `test_runs/run1_20261212/`) and fixes
- **Oops** `md_cd_clear_all_queue+0x2c4 [ccci_cldma]`: pc 0x302c = `ldr x0,[x1]`, x1 = `txq[0].tr_ring` = NULL
  (ccci_hif_cldma.c:2384). Cause: `mdctl state` opened and closed `/dev/ccci_monitor` before the start;
  close → `force_md_stop` (ccci_fsm_monitor.c:44); the FSM begins GATED (ccci_fsm.c:1854), so the stop
  jumps to `success`, broadcasts GATED, and CLDMA clears rings that only `md_cd_late_init` creates (on the
  way to HS1). The ccci_fsm thread died, so the START queued after it never ran: the modem was never powered.
  - fix 1, `mdctl hold [--start]`: holds the monitor open for the whole session like ccci_mdinit; its exit
    (SIGTERM from `stageb.sh stop`) is the stop. `mdctl state` reads `/run/mdctl.state`, never the device.
  - fix 2, ccci_hif_cldma.c (`mainline port`): `md_cd_clear_all_queue`, `md_cldma_clear`, `cldma_stop`
    return at once while `cldma_state == NONE` (cldma_stop used to set PWROFF, which would also have made
    the next `late_init` skip the rings).
  - stageb.sh: refuses if the kernel already oopsed this boot (taint D) or a holder runs; after insmod
    requires the `ccci_fsm` thread; every second checks for an oops, a dead ccci_fsm or a dead holder and
    then stops at once (exit 4); stop waits for the FSM's own `RESULT off` only if ccci_fsm is alive.
- **auxadc** probe failed: mainline mt6577_auxadc implements only PROCESSED; ccci_auxadc now reads mV and
  derives the 12-bit code. Used at HS2 (runtime data) and RPC, not for HS1.
- Not needed for power-on/HS1 (no change): ccif `ccif_hw_reset_addr` (reset ver 2 only; ver 0 path is
  gen93's), `infra-ccif4/5-md` and `ccif-pericfg` (ccif4/5 nodes / gen97 only); mcd `sequencer_base`
  (gen98), `scp-sys-md1-main` (legacy clock entry, replaced by our MTCMOS hook), `spm_sleep_base`
  (srclken_o1, bypassed by power-flow-config, and gen95+ PLL); util `md_bank0_base` (debug dump),
  `udc_layout`, `md1_sib_info`, `nc_smem_info_ext_num`, `md1_bank4_cache_info`, `mtee_support`: none is
  written by the LK65 loader either (grep of the LK sources); vendor fallbacks apply (csmem from `ccb_info`).
- MD1_PWR_CON was 0x0000000d (on) at boot; `mdldr load` switched it off (0x112) before copying, as designed.

## Run 2 (2026-12-12 15:58 Kyiv; `test_runs/run2_20261212/`) and fixes
- Start accepted, then nothing from ccci for 28 s, RCU stall with CPU 7 not answering the NMI, watchdog
  reset. The line `fsm_routine_start [CCIF_CLK_REQUEST] res=` (CCCI_NORMAL_LOG, which does reach dmesg,
  run 1) never came, so the hang is in the first statement of the start: `arm_smccc_smc(0x82000505/
  0xC2000505, CCIF_CLK_REQUEST)` (ccci_fsm.c, before any power-on register access).
- Why it hangs (inferred from the TF-A source, not observed; no CCCI SMC ran and returned in runs 1-2,
  so nothing contradicts it): the project TF-A (`/src/boot/tfa` f4a1e29, `plat/mediatek/mt6768/plat_sip_calls.c`)
  has no 0x505 handler; the default case does `ERROR("unhandled SMC")` on the runtime console UART0
  (`bl31_plat_setup.c:67-69`, scope includes RUNTIME). `console_16550_core_putc` polls UARTLSR with no
  timeout. The kernel cmdline is `console=tty0`, so ttyS0 is unused and 8250_mtk runtime-suspends it,
  gating its bus and baud clocks (`8250_mtk.c:432-442`). EL3 then reads a clock-gated block or spins on
  LSR forever, with interrupts masked: no NMI answer, matching the log.
- Fix: every SMC in the CCCI tree (27 sites, all MTK_SIP_KERNEL_CCCI_CONTROL) goes through
  `ccci_compat_smc()` (compat/ccci_compat.h macro, compat/ccci_stubs.c): nothing is issued, the answer is
  SMC_UNK as the TF-A would give, one log line per (fid, sub id). `build.sh` checks the seven modules
  contain no smc/hvc instruction and no smccc import (`out/build.log`).
- Not fixed here (tfa/ is not ours): any other kernel SMC the TF-A does not handle hangs the same way.
  Suggest to the TF-A owner: no runtime console, or a timeout in the console putc.
- Power-on trace: `ccci step NN` (pr_info) at every stage, printed by `stageb.sh` each second ("last:")
  and at the end. 01-05 fsm start (01 CCIF_CLK_REQUEST, 03 vcore pre_start, 04 HS1 broadcast: CCIF start,
  CLDMA rings and start); 06-08 md_start (start_platform, check header, power_on); 10-17 power_on
  (pmic, topckgen reg0, srcclkena 0xf0c, srclken_o1, flight-mode SMC, MTCMOS on, dpsw, pre access);
  20-29 PLL (21 first read of the modem PLL block, 23 apmixedsys, 24-27 PLL waits); 30 MD WDT disable,
  31 done, 39 power_on returned; 40-44 let_md_go (41 boot slave = firmware runs, 42 post access, 43 boot
  status); 46 WDT irq; 49 md_start returned, waiting for HS1. The last step printed = the last one entered.
  Each step line is followed by msleep(5) (not 42-44, right after the boot slave enable); all sites run in
  the ccci_fsm kthread without a spinlock. `stageb.sh start` copies step/oops/stall lines to
  `runs/steps-<time>.log` with an fsync per line, so the trail survives a hang and watchdog reset.
  On an oops, RCU stall, hard lockup or dead ccci_fsm it prints RESULT first, saves `runs/dmesg-*.txt`,
  then stops; the mdldr power-off is read from the log with a 15 s deadline (a stalled kernel may
  never finish the module load).
- The hang was before any power-on register access, so the vendor-order comparison did not find it.
  The MTCMOS-on order is still from vendor 4.14 `clk-mt6768-pg.c` (not from LK): watch steps 04 (CCIF and
  CLDMA start), 15-17 (MTCMOS, pre access), 21 (first read inside the modem PLL block), 41-43.

## Run 3 (2026-12-12 16:24 Kyiv; `test_runs/run3_20261212/`): HS1
- Steps 01-49 all passed; release at 53.238 s, HS1 (control 0x5555FFFF) 45 ms later via CCIF SRAM,
  md_state 2 -> 3 (BOOT_WAITING_FOR_HS2), runtime data sent (AP 58 features, ret 0). md_boot_status
  0x54430007/0x53320000. No HS2 in the following 17 s; then `stop`: FSM power-off and mdldr ok, EMI MPU
  no violation afterwards (coordinator: EMI_MPUS 0).
- CCIF rxq1 got 12 packets, rxq4 (the FS port, DATA_FSD_Q=4) none, so mdfsd saw nothing. Queue 1 carries
  RPC (kernel `ccci_rpc_k` + user node `/dev/ccci_rpc`), kernel IPC ports and some char ports. The kernel
  routes RPC ops QUERY_AP_SYS_PROPERTY, SAR_TABLE_IDX_QUERY, AMMS_DRDI_CONTROL, SAVE_MD_CAPID to the user
  node (port_rpc.c:1684-1688); in stock `ccci_rpcd` answers them; in run 3 nobody read it. The packets
  themselves were not logged (debug level) and the script filtered ccci_dump.
- Added for run 4: `ccci_md_all ccci_rx_trace=1` logs one line per received packet (channel, length,
  first payload word = op id, matched port, open count; no payload); `ccci_debug_enable=1` (stageb
  `CCCI_DEBUG=1`) sends all CCCI logs to the kernel log; `stageb.sh` saves the whole CCCI debugfs dir
  (`runs/ccci-debugfs-*`), waits up to `WAIT_S` (60) for READY, starts `mdrpcd` when present.

## Stock ccci_mdinit / ccci_rpcd (disassembly of vendor_files_ccci, inferred, used for run 4)
- Order in stock (mdinit trigger_modem_to_run -> check_to_restart_md_v2):
  1. start ccci_fsd;
  2. CCB ctrl init (first boot only, result ignored);
  3. RELOAD_MD_TYPE 0x4319 (&12);
  4. SET_BOOT_DATA 0x4040432F {0x000F0000, 0, 0xFFFFFFFF, 0...};
  5. DO_START_MD 0x430D;
  6. wait on /dev/ccci_md1_sta for READY (10) or EXCEPTION (11).

  `mdctl hold --start` does 3-5. `--ccb` (stageb `CCB=1`) adds step 2. Expected kernel lines in run 4: "wm_idx[12][c:0x3f|s:0x3f]", "sbp=0x0,wmid[0x3f]".
- CCB ctrl init (libccci_util ccci_ccb_init_users), for users rel 0..2 (DHL, MDM, META) on /dev/ccci_ccb_ctrl:
  - GET_CCB_CONFIG_LENGTH (20 entries), GET_CCB_CONFIG for each entry, CCB_CTRL_INFO (gives ctrl_offset and the 4 KB length; the kernel then marks the user CCB_USER_OK);
  - mmap of the whole region, uncached;
  - one 64-byte slot per config entry at base + ctrl_offset*0x40: +0x14 dl_page, +0x18 dl_buff, +0x1c 0xEEFF0011, +0x34 ul_page, +0x38 ul_buff, +0x3c 0xEEFF0011, the rest 0.

  The kernel never checks any of this before HS2/READY. The estimated chance that it blocks HS2 is 20-30%. It is insurance: the region is not cleared by the kernel.
- ccci_rpcd protocol (mdrpcd.c implements it):
  - /dev/ccci_rpc, packets of up to 0xD94 bytes, 5 slots.
  - Request: a 16-byte ccci header, op_id, para_num <= 6, then {u32 len, data padded to 4} per argument.
  - Reply: op_id | 0xFFFF0000, channel 32 -> 33, the reserved word kept.
  - QUERY_AP_SYS_PROPERTY answers {ret}, {value\0}. A missing key answers {0}, {"\0"}.
  - SAR answers {0}, {0}. Other ops answer -2.
  - Keys seen in the firmware: ro.product.device (stock merlinx), ro.boot.hwlevel and ro.miui.customized.region (both answered as missing).

## Unverified
RF and SIM rails: the modem switches VSIM/VPA itself; the RF LDOs follow SRCLKEN1 only after the
stock op-mode setting (mdrails apply, stage D). Whether the preloader/LK already set it is unknown: the
mdrails dump in `check` shows it (hw1 / da_en of vfe28/vrf18/vrf12); HS1 detection via the debugfs `ccci_dump` shim (backup
signal: any `TRACE op=` in the mdfsd log); md_type=12 accepted by the ported FSM; vcore not held at max during boot (R6); remap slots 4-7/1-6
aliased (stock pointed them outside the blocks: modem code that uses them reads the wrong memory);
amms_pos 0; CCIF IRQs at probe with clocks off; the kernel's MTCMOS-on order (from vendor 4.14, not
from LK); mdfsd protocol from the decompile, replay-tested only (see "Stage C2"); the boot data words (from the mdinit disassembly); the stock SPM modem mask values (stock ATF/SSPM binary, not read; run 8 assumes 1 as in the mt8183/mt8192 TF-A); whether the SPM PCM firmware is running here (mdspm r15 shows it).

## Stage C plan
- C1 `nvcopy.sh` (ready). C2 `ccci_extract.py` → disassemble `vendor/bin/ccci_fsd` (32-bit) offline:
  reply layout per op, drive→directory map (strings), handle numbering, OTP handling; fix
  `mdfsd.c` (DONE after run 3: decompile-based rewrite, 114 replay checks; not yet seen live). Same for `ccci_mdinit`:
  the SET_BOOT_DATA words. C3 `FSD_MODE=serve` start, modem reads NV from the copy, HS2 → READY.
- Fallback if C2 fails: run the vendor `ccci_fsd` + `ccci_mdinit` in a minimal Android-linker
  container (bionic `linker`, `libc/libm/libdl/liblog/libcutils/libutils` from the phone's system
  image + `libccci_util.so`), bind-mount only `/dev/ccci_*` and the nv-copy at the paths the rc file
  expects; never the partitions. Not recommended: no path jail (Comsecuris 2017 traversal).

## Next: stages D-G
D RPC/SIM: `ccci_rpcd` duties in-kernel/RPC port, real GPIO value for SIM hot-plug, SBP/RAT boot data.
E AT channel: `ttyC0`/gsm0710muxd, `AT+CFUN`, SIM PIN, registration (`AT+CREG?`) — first time the
radio transmits deliberately. F data: ccmni0 + DHCP/PPP-less IP via `AT+CGACT`, ModemManager plugin.
G persistence: autostart after boot, watchdog/exception recovery, suspend.

## Stage D: modem rails, SIM hot-plug (prepared after run 3, not run yet)

What stock 4.14 does (merlin-r-oss sources, the stock DT; details in mdrails.c's header):
- The AP never switches VSIM1/VSIM2/VPA/VRF12/VRF18/VFE28 for the modem. Stock regulator ops refuse a disable while use_count is 0, so the late cleanup never touches them.
- VSIM1/VSIM2 are switched off once at boot. After that they belong to the modem: SW op mode only, switched by the modem itself, inferred to be over the pwrap modem channel.
- VPA: only the modem switches it (it has no LP/op block).
- VFE28/VRF18/VRF12 are HW-controlled by SRCLKEN1, the modem's clock request (PMIC_LP_INIT_SETTING): OP_EN bit2 = 1, OP_CFG bit2 = 0. Mainline never sets this. Without it the RF LDOs probably stay off (inferred).
- At every modem power-on, stock clears DCXO_CW23 (0x7be) bit0 (XO_BB_LPM_CEL). Our port does not.
- SIM hot-plug: GPIO46/47 in mode 1 = MD_INT2/MD_INT1, wired to the modem. The mainline DT already muxes them.
- SIM data pins (155-157, 172-174) and RF pins (52-78, 148/149, 167/168) are mode 1 from the preloader. No mainline driver claims them.

Kit:
- mdrails.ko, no params: READ ONLY. It dumps:
  - per rail: CON0 en, OP_EN/OP_CFG owner bits, and CON1 bit15 = the real output;
  - VPA, VMODEM vosel, TOP_CON, DCXO CW00/CW23;
  - the modes and levels of the SIM/RF pins;
  - SPM clock regs.
  It then refuses to load (-ENODEV). stageb.sh check runs it, and so does start after the wait.
- mdrails.ko apply=1 (stageb RAILS=apply, needs /run/modem-rf-consent): sets the stock RF LDO op mode (HW1) and clears CW23 bit0. It stays loaded; rmmod undoes the writes (stageb stop does the rmmod). It never writes VSIM/VPA, any voltage or TOP_CON. **RADIO-CAPABLE**: with a SIM, the modem can then register and transmit.
- mdrails.ko force_rf=1: fallback only, not stock. Sets RG_EN of the three RF LDOs. RADIO-CAPABLE.
- Optional DT out/…-mdccci-mdrails.dtb (build_dtb.sh): the six rails set to status="disabled", so the regulator core gets empty constraints and never switches them (no late cleanup, no voltage set). vxo22 max is 2.30 V, so the preloader trim (2.24 V) is kept. No consumer uses the six phandles (checked in dtb.log). Not needed for HS2, only for stage D.
- ccci_compat_gpio_get_value now reads the pad input register (DIN 0x10005200 + (pin/32)*0x10). Before, it always returned 0. Read only.

## Stage C2: mdfsd = stock ccci_fsd v2.3 (decompile; replay-tested, not seen live)
- Packet format: a 16-byte header {data0, len, ch|seq<<16, slot<5}, then op, argc <= 6, then {len, data padded to 4} per argument.
  - Only channel 14 is accepted. data0 bit31 means more fragments follow (5 reassembly slots of 0x40dc bytes).
  - Reply: op|0xFFFF0000, w0 = data0&0x7fffffff, w2 = request w2 + 1, the slot echoed. It is fragmented above 0xd80 bytes of payload.
- 37 ops, 0x1001..0x1025; error codes as stock (-9 ENOENT, -16 EACCES, -5 no handle, -10 bad handle, -6 no more files, -19 unknown drive).
- Drive map, as copy dirs under /var/lib/modem/nv-copy (the nvcopy.sh layout):
  - Z = nvdata/md, X = protect1/md, Y = protect2/md, V = nvdata/md_cmn, S = nvcfg;
  - W U T R Q are unmapped and answer -9. If the modem asserts on U or Q (its writable data drives), use `--map U=<dir in the copy>`.
- Deviations from stock and open points:
  - mdfsd opens /dev/ccci_fs at once (stock waits for HS1);
  - stock FS_Init creates the md dirs; mdfsd does not (a missing protect2/md answers -9 for drive Y);
  - a READ error answers count 0;
  - FINDNEXT skips . and ..;
  - XDELETE/COUNT/MOVE semantics come from the decompile.
- Every write from the modem lands in the copy only. Paths are opened with openat O_NOFOLLOW; .. and symlinks are refused. --root refuses /dev, /mnt/vendor, /vendor, /proc and /sys. The log holds op, path, return code and lengths only, never data.

## Run 4 (prepared): HS2 / READY attempt
Order on the phone (the dtb is unchanged: `…-mdresv-mdccci.dtb`), after a fresh boot:
| # | command | starts modem / transmits |
|---|---|---|
| 0 | copy `out/deploy/` to `/root/modem/stage_b`, `sha256sum -c` | no |
| 1 | `./stageb.sh check` (now also the mdrails dump: rail CON0/OP_EN/real output, SIM/RF pin modes) | no |
| 2 | `ls /var/lib/modem/nv-copy/{nvdata/md,nvdata/md_cmn,protect1/md,protect2/md,nvcfg} >/dev/null && echo ok` (names only, the copy from run 3 if it is still there; otherwise `./nvcopy.sh`) | no |
| 3 | user consent, `touch /run/modem-consent` | — |
| 4 | `FSD_MODE=serve CCCI_DEBUG=1 WAIT_S=60 ./stageb.sh start` (CCCI_DEBUG=1 is safe for NV: the only payload-reaching kernel dump is the FS port's 16-byte header/op dump; hex payload dumps exist only under CONFIG_MTK_SRIL_SUPPORT, not set) | **yes, starts firmware.** NV is served from the copy, so RF calibration is available. RAILS=dump does not put the RF LDOs under modem control, **but if the step-1 dump shows hw1=1 (and OP_CFG bit2=0) for vfe28/vrf18/vrf12, the preloader already did it and this step is as transmit-capable as RAILS=apply**. Take the SIM out for this run |
| 5 | `./stageb.sh stop`, `rm /run/modem-consent`, reboot | stops it |
| 4b | only if 4 ends at hs1 with mdfsd/mdrpcd answering: the same with `CCB=1` | yes, as 4 |

Logs to return: `runs/` (steps, mdctl, mdfsd, mdrpcd, ccci-debugfs, dmesg). Lines to look for:
- "wm_idx[12]", "sbp=0x0,wmid[0x3f]" (boot data taken);
- "ccci rx" (channel per packet);
- mdrpcd "op=0x400f key=…";
- mdfsd op/path lines;
- "md_state change from 3 to 4" or READY.

Stage D (only after READY, separate consent, **transmit-capable**): `touch /run/modem-rf-consent; RAILS=apply FSD_MODE=serve ./stageb.sh start` (stock RF LDO op mode plus CW23; `stop` undoes it). The DT variant `…-mdccci-mdrails.dtb` (the six rails `disabled`) is optional. Use it only if the dump shows the regulator core turned a rail off.

## Run 4 (2026-12-12 18:13 Kyiv; `test_runs/run4_20261212/`): HS1, the modem goes silent after the SIM EINT queries
- Boot data taken: "sbp=0x0,wmid[0x3f]", "c2k_flags 0x4", booting_start_id 0xf0000. sbp 0 is what stock sends (boot data word 1 = 0). The AP runtime data dump (ccci_dump) is complete: BOOT_INFO, the exception/CCIF/CCB smem areas, random seed, SBP, CLIB time, the md image start.
- The modem sent 12 RPC 0x4005 requests (MD1_SIM1..4_HOT_PLUG_EINT × {src-pin, interrupts, dedicated}), seq 0-11, at 58.013-58.017. All were answered by the kernel port ccci_rpc_k (txq1 seq 0-11). SIM3/4 answered -11 because no DT node exists, as on a dual-SIM stock. "port_rpc cfg error, need check:msg 0x4005 on ccci_rpc" is only the routing note; the reply went out.
- After that, no other packet came on any CCIF queue for 36 s: total isr cnt 13, rxq4 (FS) 0, mdrpcd 0 ops, mdfsd 0 ops.
- MD_BOOT_HS2_FAIL came at 94.4 s. md_boot_status0/1 = 0x54430007/0x53320000, the same as right after HS1 and the same as in run 3. So the modem stops before its first NVRAM (FS) access, whether or not the RPC requests are answered.
- Ruled out:
  - RPC routing: answered.
  - The boot data: taken.
  - EMI MPU: no violation.
  - CLDMA: every port in port_cfg uses MD1_NORMAL_HIF = CCIF. The CLDMA GPD addresses look like IOVAs (0x2a0d4xxx); this only matters for the exception path.
- Still open, ordered by how likely they block HS2:
  1. CCB ctrl region (0x78018000, MD view 0x40018000) is advertised to the modem (runtime feature CCB_SHARE_MEMORY) but never initialised. Stock mdinit always writes the headers before the start. The modem has CCB boot strings ("[Debug stage 3.1] CCB mode %d, sw %x, hw %x"). Run 5 makes `CCB=1` the default.
  2. The skipped TF-A SMCs:
     - sub 7 MD_FLIGHT_MODE_SET (the DCXO flight-mode clear; CW23 already reads 0);
     - sub 9 MD_DEBUG_DUMP (debug only);
     - sub 11 UPDATE_MD_SEC_SMEM ("TC10" secure smem; returned -1);
     - sub 15 CCIF_CLK_RELEASE (after the HS2 failure).
     Only sub 11 could matter. The modem image is from 2022 and does not need the TC10 path, but this is not proven.
  3. The RF interface pins are mode 0 (GPIO) on this boot, before and after the start: BSI 58-60/167/168, BPI 52-57/69-78, MIPI 61-68. Stock: mode 1. The RF LDOs are off (hw1 = 0). Stage D (pin mux plus RAILS=apply) is needed for RF, but probably not before the first FS access.
- mdrails bug: it read MD_SRCCLKENA at 0x10000f0c (topckgen). Fixed to 0x10001f0c. The power-on log shows the real value 0x1006321 (0x21 set).
- New for run 5: `mdsmem.ko`. It is read only: a hex dump of the CCB ctrl region and the MDCCCI/MDSS debug heads, plus the printable strings of the first 1 MB of both shared blocks, with runs of 6 or more digits masked. stageb runs it as `runs/mdsmem-pre-*` (before the start) and `runs/mdsmem-post-*` (after the wait). It shows what the modem itself wrote.

## Run 5 (2026-12-12 18:22 Kyiv; `test_runs/run5_20261212/`): CCB on, still HS1 only
- The CCB headers were written (slots 18/1/1, eeff0011 rows in `mdsmem-post`). The rest is the same as run 4:
  - 12 × RPC 0x4005, then silence;
  - md_boot_status 0x54430007/0x53320000 unchanged;
  - 0 FS ops.

  So CCB was not the blocker.
- The modem's own areas:
  - MDCCCI_DBG (0x78000000) holds only its header "CCCIEDBG" + 0x70000007 and a few words: +0x20 0x231b, +0x2c 0x40050006 (likely the last RPC op 0x4005 / 6 args); the rest is 0xff.
  - MDSS_DBG (0x78000800) is zero.
  - Strings in the first 1 MB: only the 12 RPC names (the RPC buffers).

  The modem writes no boot trace there while it runs normally. Its exception record (task, file, line) only appears after an assert.
- TF-A side: the stock 4.14 CCCI driver (rails/web/stock_mdsys1.c, stock_ccciplat.c) makes no SMC at all. Its power-on is clk_buf flight-mode off (= CW23 bit0 clear; reads 0 here), the VMODEM vosel kept, md sys clk on, srcclkena 0x21, pll init and the WDT off. Our port does the same. The skipped SMCs are therefore not stock behaviour:
  - sub 11 UPDATE_MD_SEC_SMEM is the newer TC10 path;
  - sub 7, sub 9 and sub 15 are debug and clock-buf calls that stock did through the kernel.

  No TF-A change is proposed.
- Stock LK (expdb log) does the same loader steps as mdldr:
  - md1rom at 0xae000000, dsp at 0xb5000000, drdi at 0xaf596880;
  - BANK0/BANK4 remaps;
  - EMI MPU regions 13-24/30;
  - MD_HW_REMAP_LOCKED fails in stock too (0xFFFFFFFF).
- Remaining AP-side difference from stock: the RF interface pins.
  - Stock DT gpio_init_default puts 52-55, 57, 59-72, 74-78, 167 and 168 in mode 1. On our boot they are mode 0.
  - The PMIC LP setting of the RF LDOs (hw1 = 0) also differs.
- Run 6 tools:
  - `ASSERT_AFTER=N` (mdctl `--assert-after N`): if the modem is still BOOTING N s after the start, it calls CCCI_IOC_FORCE_MD_ASSERT (CCIF AP_MD_SEQ_ERROR, the vendor user-trigger path). The modem then writes its exception record and the v3 EE dumper prints filename/line/offender. stageb waits 15 s on EXCEPTION and prints those lines.
  - `RAILS=pins` (mdrails `pins=1`): the stock mode 1 for those pins, via the GPIO_MODE SET/CLR registers; undone at rmmod. Needs /run/modem-rf-consent.
  - `RAILS=all` = pins + apply.

## Runs 6 and 7 (2026-12-12 18:30 / 18:37 Kyiv; `test_runs/run6_20261212/`, `run7_20261212/`): the modem stops taking CCIF interrupts
- Run 7 pin writes did happen: `run7.out` shows every one of the 26 pins "after … mode=1" and `mdrails: RESULT mode=none+pins`. The `CHECK rails` dump the coordinator saw is the pre-start read.
- CCIF registers at the HS2 timeout (debugfs `ccci_dump`, "Dump CCIF REG"):

  | run | AP_BUSY | MD_RCHNUM | MD_ACK |
  |---|---|---|---|
  | 4 | 0 | 0 | 0 |
  | 5 | 0x2 | 0x2 | 0 |
  | 6 | 0x200002 | 0x200002 | 0 |
  | 7 | 0x200002 | 0x200002 | 0 |

  Bit 1 is the last RPC reply; bit 21 is the force assert (AP_MD_SEQ_ERROR). The modem never took either. In run 4 it took all 12 replies and still went silent. So it stops serving its CCIF interrupt within milliseconds of the 12th SIM query.
- No MD watchdog bite: "last md wdt isr: 0.000000" (IRQ 275, SPI 75, the same line as stock `mdcldma` interrupt 4). Power-on disables the MD WDT as stock does. A modem spinning with its WDT armed would have bitten within 84 s, so the WDT is either not re-armed yet or the modem is in a sleep state that stops it.
- VMODEM RG vosel is 0x28 (0.75 V) before the start and 0x16 (0.6375 V) after it (runs 4-6). Only the modem writes it after power-on, over its own pwrap channel. So it ran code that lowers its core voltage, which fits a sleep entry. The run-8 timeline shows when it happens.
- The 0x4005 replies match the stock DT values (src-pin/interrupts/dedicated 1/0/0 and 2/1/0 = stock `md1_sim1/2_hot_plug_eint`; SIM3/4 -11, no stock node either). The stock reply encoding itself was never observed.
- New lead (SPM). The phone runs our TF-A (`mainline_boot/out/atfsign.img`), which loads the stock PCM firmware. The mainline `mtk-dvfsrc` probe calls SIP 0x506 INIT, which should kick it (`spm_go_to_vcorefs`; inferred from the code, not read on the phone until mdspm prints r15) with the power table of `TFA/plat/mediatek/mt6768/drivers/spm/mt_spm_vcorefs.c:36-93`. In that table every modem mask is 0:
  - `md_srcclkena_0_infra_mask_b`, `md_apsrc_req_0_infra_mask_b`, `md_vrf18_req_0_mask_b` (SPM_SRC_MASK b9/b14/b18);
  - `md_ddr_en_0_mask_b` (SPM_SRC2_MASK b0);
  - `md_mask_b`;
  - `ccif0_*_event_mask_b`.

  Other TF-A tables differ:
  - mt8183 `spm_suspend.c` sets md_mask_b, ccif0, srcclkena_0, apsrc_0 and ddr_en_0 to 1, but vrf18_0 to 0;
  - mt8192 `mt_spm_vcorefs.c` and `mt_spm_suspend.c` set vrf18_0 and ddr_en_0 to 1.

  The stock 4.14 kernel keeps only empty `pwrctrl_*` structs, which it fills from the secure side. A heuristic scan of stock `tee1.img` and `sspm_1.img` found nothing. It looked for 4-byte-aligned windows of 56 small bytes after a 16-byte header, and for word runs. The only hit was the devapc table. A table with another layout would be missed, so the stock values stay open. With 0, the SPM ignores the modem's clock, DDR and infra requests. A modem that went to sleep and asks for its sources again on the CCIF wake event would then wait for an ack that never comes. That matches: no interrupt taken, no WDT, low VMODEM. Stock's own table is in its ATF/SSPM binary, not in the 4.14 kernel, so the stock values are **not verified**. TF-A devapc gives the AP NO_SEC on `INFRA_AO_SLEEP_CONTROLLER`, so the AP can read and write these SPM registers.
- Stock also has `AP_MDSRC_REQ` (SPM+0x430: b0 request, b4 ack). The kernel sets it before reading modem registers (`mtk_spm_utils.c` via SMC; the mt6768 dump code writes 0x430 directly) and waits up to 10 ms for the ack.

## Run 8 (prepared): liveness timeline + SPM interventions
- `mdspm.ko` is loaded by `stageb.sh start` right after `smem_look pre`, before `mdctl --start`; `t` in its lines = ms since that load ≈ the start. It is read only by default (`SPM=sample`), and `SPM=off` skips it.
- What it proves:
  - the modem is alive if r13 (its live srcclkena/apsrc/ddr_en requests), md2s, MD-side CCIF tchnum or VMODEM change after the silence;
  - it is asleep and cannot wake if r13 drops its requests when VMODEM goes to 0x16 and AP rchnum stays pending;
  - r15 = 0 means the SPM firmware is not running at all (then the SPM masks do nothing, a TF-A item);
  - r12 bit 25 = MD1 WDT event.
- Interventions (consent for the modem start covers them; not transmit-related):
  - `MDSRC_AT=T`: AP_MDSRC_REQ b0, ack polled;
  - `SPMMASK_AT=T`: SPM_SRC_MASK b9, b14 and SPM_SRC2_MASK b0 (the modem's clock, infra and DDR requests);
  - `SPMCCIF_AT=T`: SPM_SRC_MASK b1 and b2 (CCIF0 MD and AP events as SPM wake sources; mt8183 has them at 1);
  - `SPMVRF18_AT=T`: b18, the modem's VRF18 (RF rail) request. It is separate and needs /run/modem-rf-consent, because mt8183 has it at 0 and it is RF-related.

  T is seconds after the load; 0 = before the modem start.
- stop rmmods mdspm first, before the holder is killed, so no sample reads CCIF while its clocks go off. This restores the saved SPM values. It saves `runs/mdspm-post-*` (after the wait) and `runs/mdspm-stop-*`, and prints the START/ACTION lines and every sample where a modem-side value changed.
- Nothing reads the modem-internal space (PC monitor 0x0D0D9000). That read can take an external abort while the modem is asleep, so it stays for a later run, only after an mdsrc ack is seen.
- Not covered: `md_mask_b` (SPM_AP_STANDBY_CON b20; mt8183 has it at 1). It concerns the SPM's own sleep decision, not the modem's requests. A null result from SPMMASK_AT/SPMCCIF_AT therefore does not rule out the SPM completely.
- How to read the timeline:
  - r13 modem requests high, with no rdy or ack: the SPM handshake;
  - md2s set while s2md stays static: the DVFS handshake;
  - VMODEM DA falls while r13 requests are still high: brown-out, not sleep;
  - everything static after the silence: the modem is asleep, or its wake path is broken;
  - the mdsrc ack: read it from the samples after the ACTION too, since stock waits 3 ms settle before its 10 ms poll.

## Run 8 (2026-12-12 19:00 Kyiv; `test_runs/run8_20261212/`): the modem is awake, not asleep; the SPM is not the blocker
- **Preflight (modem off):**
  - r15 = 0xa8e: the SPM firmware runs.
  - The masks were 0.
  - AP_MDSRC_REQ = 0x70: the acks b4-b6 are already high without a request, so an mdsrc ack proves nothing.
- **Start:** HS1 only, as before. All three interventions were applied (rmmod line). There is no change after them: AP_BUSY/MD_RCHNUM still show bit 21 (the assert) pending.
- **The last RPC reply WAS taken this time** (bit 1 clear). So the modem serves interrupts until just after the 12th SIM query, then stops.
- **r13 decoded with the TF-A bit list:**
  - Before the start the modem request bits were MD1_SRCCLKENA b2 and MD1_VRF18 b30 (lines idle).
  - After it, they are b2 + **MD1_APSRC_REQ b3 + MD_DDR_EN b12** + b30 + C2K_VRF18 b31, constant to the end.
  - The bits that toggle (b18, b25, b29) are AP/DRAM activity.
  - r7 has MD_APSRC_ACK (b16) set.

  So the modem holds its DRAM and clock requests and the SPM grants them. **It is awake, not in a sleep it cannot leave.** The SPM masks made no difference, and the low VMODEM is its own running setting.
- **The dmesg buffer wrapped** (CCCI debug output plus 10 samples/s). The kept timeline starts at s=363 (t = 37.9 s), so the ACTION lines and the first 37 s are lost. Fixed: stageb now writes every mdspm line to `runs/mdspm-live-*.log` as it is printed.
- **New lead: device access (devapc).** Our TF-A devapc slave table was compared with the stock ATF table (stock `tee1.img` offset 0x1d958, 151 rows; details in `../tfa/FLASH_PLAN.md` section 8). The only row that differs in the modem column is `INFRA_AO_AES_TOP_0` (0x10016000): stock MD = NO_SEC, ours = FORBID. A modem that touches its crypto block right after its SIM setup, gets no completion or an error, and never again takes an interrupt fits run 8 (awake, requests up, no IRQ, no WDT).
- **Run 9 tools:**
  - mdspm reads the devapc violation status (PD 0x10207000, NO_SEC for the AP, only while `infra_dapc` is ungated): `vio=` lists every nonzero VIO_STA word, and `aes22=` is bit 22 = AES_TOP_0. START prints VIO_MASK/STA/DBG0/DBG1.
  - It also prints `aesck` (infra_aes clock gate, infracfg_ao 0xc8 b16) and `md13` (r13 masked to the modem's own bits). The change detector keys on md13 instead of r13.
  - TF-A variant `../tfa/out/mdaes/tee1-mdmpu-mdaes.img` (one byte differs from tee1-mdmpu: the modem's right on AES_TOP_0, as stock). It is not flashed; it needs the user's yes.

## Runs 9 and 10 (2026-12-12; `test_runs/run10_20261212/`): AES fix works, the modem reads its NV, then asserts
- **Run 9** (old TF-A): `aes22` went from 0 to 1 right after the start. **Run 10** (`tee1-mdmpu-mdaes.img` flashed, user's yes): no violation, HS1 at 55.7, and 170 FS ops answered from the copy. Only one op failed, GETATTRIBUTES `Z:/FAT6E63FA35.log` -9 (not found). The last op was at 56.149 (CMPT_READ `ML2A_000`, rc 0). Then nothing on any channel for 8 s.
- **At 64.06 the modem raised its own exception.** It was "early exception detected", with no ASSERT_AFTER set. The rest of the sequence:
  - `CCIF_CLK_RELEASE` (SMC sub 15, -1) is only the FSM's log after it gives up the start command: a consequence, not a cause.
  - "MD found wrong sequence number" is spurious. It tests MDCCCI_DBG+0x34 != 0, and that word is 0xffffffff from before the start (`mdsmem-pre`: the whole region is 0xff; the vendor does not clear it, flag 0).
  - `cldma_stop_for_ee` → `cldma_dump_register` → `ccci_util_mem_dump` then oopsed. The compiler had merged the u32 reads into an 8-byte memcpy, which made an unaligned 64-bit load from Device memory (CLDMA AO 0x10014024): an alignment fault. The exception record was never read.
- **Fix** (`../ccci/src/ccci_util/ccci_private_log.c`): `ccci_util_mem_dump` and `ccci_util_cmpt_mem_dump` now read every word once, 32 bits wide (READ_ONCE on volatile u32; bytewise when the address is not 4-aligned), into a local buffer. objdump: no memcpy and no 64-bit loads from the source. These two helpers are the only paths that dump device memory. CCIF SRAM is copied with `ccif_read32`, smem is ioremap_wc (unaligned is fine), the MD register dump is still off (`md_reg_dump=0`), and L2SRAM is not mapped (one-cell `offset-epon-md1`). The CLDMA clock is on at that point (`cldma_plat_set_clk_cg: on=1`).
- stageb: the oops branch now also runs `smem_look post` (read only), so the modem's own record in MDSS_DBG is saved even if the AP side fails again.
- **Why it asserted: open until the record is read.** The FS answers look sane (lengths match, one missing log file, writes go to the copy). The strongest candidate is the RF bring-up after NV load: run 10 had `RAILS=dump`, so the RF LDOs keep hw1 = 0 and the RF pins are in mode 0.

## Run 11 (2026-12-12 ~19:50 Kyiv; `test_runs/run11_20261212/`): the record reads; the modem asserts in its secure PCCIF driver
- The EE path worked (no oops). The modem's exception record:
  - `ee_case 0x0`;
  - `mcu/common/driver/cl_hif/hif_secpccifdev/src/secpccif_dev.c` line 170;
  - assert para 0x0/0x1/0x0;
  - state EXCEPTION at t=30.

  There were no RF rails or pins (`RAILS=dump`), so RF is not the cause here.
- **Not a missing 0x505 handler.** The stock ATF has no 0x505 handler (all 151 SIP FIDs listed): CCIF_CLK_REQUEST/RELEASE were "unknown SMC" on stock too. What stock has, and we lack, is an EL3 responder on `AP_CCIF1` (0x1020b000, the "secure PCCIF"). That covers GIC INTID 198/199, Group 0. It answers the modem's AMMS requests (INIT, QUERY_DRDI_STATUS, MPU, STATIC_FREE, POS…) in channel SRAM. Details: `../tfa/FLASH_PLAN.md` section 9.
- **Changes for run 12.**
  - TF-A `../tfa/out/mdpccif/tee1-mdmpu-mdaes-pccif.img` (not flashed): responder, silent 0x505, silent default SIP case, no runtime UART console.
  - `ccci_compat_stubs`:
    - `tfa_smc`: forwards the driver's 0x505 calls, only if the SIP call count reads 0x500a;
    - `tfa_pccif`: arm/disarm; insmod with `=1` fails on any other TF-A;
    - `tfa_status`: responder state and the last 16 requests/replies.
  - `stageb.sh`:
    - `PCCIF=off|arm`. With arm, check requires `CHECK tfa build pccif`, the status is saved as `runs/pccif-post-*.log` and `runs/pccif-stop-*.log`, and stop disarms.
    - `mdspm` prints `pc=`/`pcd=` (AP_CCIF1 status and the first 4 SRAM words) while its clock is on.
  - mdprecheck v2: prints the TF-A build marker.
  - build.sh: the SMC check now allows exactly one `__arm_smccc_smc` import, in `ccci_compat_stubs`. All other CCCI modules still have 0. `RESULT smc_check=PASS`.
- **Open.**
  - That the modem really waits on PCCIF (one run on the current image with `pc=` would show `rch` bit 0 pending and `pcd` cmd 1).
  - What it asks after INIT. MPU/STATIC_FREE are only acknowledged, not performed.

## Run 12 (2026-12-12 20:39 Kyiv; `test_runs/run12_20261212/`): responder armed, the FIQ never came
- Run 11b on the old image had already confirmed the cause: `pc=0/0/1/0 pcd=00300101,1a400001,00000002,63156b44` for the whole run, i.e. RCHNUM bit 0 set with AMMS INIT (cmd 1, seq 1) pending.
- With v1 (`tee1-mdmpu-mdaes-pccif`, 7a839cd8) and `PCCIF=arm`:
  - status `armed=1 cfg=1 route_any=1 ccif1_clk=1 arms=1`, but `requests=0 irq0=0 empty=0 other_g0=0`;
  - the same `pc=`/`pcd=`;
  - the same assert at `secpccif_dev.c:170` (76.2 s);
  - 174 FS ops; disarmed at stop.

  So no Group 0 FIQ for 198 reached any CPU.
- **Cause:** our TF-A never sets `GICD_CTLR.EnableGrp0`. The props macro is empty, so `gicv3_distif_init` leaves Group 0 off; stock writes 0xb7. A Group 0 SPI can then never be forwarded (`../tfa/FLASH_PLAN.md` section 10).
- **Next: v2 (`tee1-mdmpu-mdaes-pccif2`, 580dd79f, not flashed).** It sets EnableGrp0 + E1NWF at init.
  - It serves the request by polling from the kernel (`PCCIF_POLL_MS`, default 2), so the answer no longer depends on the FIQ.
  - At arm it runs a FIQ self test (software pend, 1-of-N then fixed routing) and logs a GIC snapshot, to tell apart line / GIC routing / CPU interface.
- **Run-13 pass criteria for the responder:**
  - `served_by_poll>=1`;
  - `req[-0] cmd=1 … rep=00010000 00020103 … via=poll`;
  - `pc=` rch bit 0 clears;
  - no assert at `secpccif_dev.c:170` (the modem may then stop at its next request; the history shows which).
- Fallback without reflashing: `PCCIF=linux` (`mdpccif.ko`, AP_CCIF1 is NO_SEC for the AP), on any TF-A.
- After READY: `./at_test.sh` (default `/dev/ttyC0` = CCCI_UART2 on the AT queue). It sends only read-only queries, never identity commands, and masks runs of 9+ digits.

## Runs 13 and 14 (2026-12-12 ~21:00 Kyiv): FIQ works, READY, AT works, but "SIM not inserted"
- **Run 13** (pccif2, `PCCIF=arm`): `served_by_fiq=5` (AMMS cmd 1,2,3,3,4), HS2, READY. Then the modem asserted in `mml1_rf_error_check.c:156` (no RF rails yet).
- **Run 14** (`RAILS=all`, `PCCIF=arm`): READY and stable for more than 100 s.
  - AT works on `/dev/ttyC0`: ATI `MOLY.LR12A.R3.MP.V98.P114`, and `AT+CFUN=1` is accepted.
  - But: `+CPIN: SIM not inserted`, `ESIMS: 0`, CSQ 99,99, CREG 0,0.
- **What was checked offline for the SIM:**
  - **VSIM.** Stock never enables VSIM1/2 from the AP: `pmic_initial_setting.c:184-185` sets them to SW op mode, SW off, and no other AP code touches them (merlin 4.14 source, volume `merlin_kernel_src`). The modem switches VSIM itself through its PMIC-wrapper channel. Our kernel leaves pwrap as the preloader set it up (`pwrap_init` is skipped, no arbiter write).
    - So `en=0` in the mdrails dump is expected: it was taken *before* the modem started. Nothing so far shows what VSIM did during `CFUN=1`. That is what `mdsimwatch` is for.
    - The regulator core's unused-off cleanup runs once at boot, when VSIM is off anyway, so it cannot have switched off a VSIM the modem turned on later. The optional `mdrails.dtb` is not needed unless mdsimwatch shows VSIM going on and then off.
  - **Pins.** The SIM1 pins (172 SCLK, 173 SRST, 174 SIO), the SIM2 pins (157/156/155) and the hot-plug pins 47/46 are all in mode 1. This equals the stock dws table (`gpio_init_default`: hot-plug pins with pull-up, SIO pins with pull-up).
  - **Hot-plug RPC.** Our overlay carries `MD1-SIM1/2-HOT-PLUG-EINT` with the stock values (EINT 0/1, level-low, 10 ms debounce, src_pin 1/2, sockettype 0, dedicated 0) and the `gpio-usage-mapping` names. `IPC_RPC_GET_GPIO_VAL_OP` reads the real pad level. Neither run logged the RPC traffic, so it is unknown what the modem asked and got.
    - Run 14 read hp1 (pin 47) = 1 and hp2 (pin 46) = 1. With pull-up and a level-low polarity, a switch to ground on insertion would read 0. **1 on both slots could mean "no card" to the modem.** This needs the tray test below; the socket's switch type is unknown.
- **Run-15 kit:**
  - `mdsimwatch.ko` (`SIMWATCH=1`, default, read only) logs every change of VSIM1/2 (RG_EN, DA_EN real output, op mode, VOSEL, over-current status), the hot-plug levels and SIM pin activity (clock/IO toggling inside a 64-read burst). At stop it is saved as `runs/simwatch-*.log`.
  - `ccci_md_all` logs each kernel-handled GPIO/EINT/ADC/DTSI RPC as `ccci rpc: op=… name=… arg=… -> r0=… out1=…`.
  - `sim_test.py` runs CFUN=4 first (SIM on, radio off), then CFUN=1 only with RF consent, and shows the watcher lines after each step.
  - check prints the live hot-plug nodes.
- **Tray test (no modem needed, do it first).** `insmod mdsimwatch.ko period_ms=10` (read only), then pull the SIM tray, wait 5 s, reinsert it, then `rmmod mdsimwatch`. Read the hp1/hp2 changes in dmesg.
  - The tray also takes a microSD, but none is used (`lsblk`: no mmcblk1), so pulling it is safe.
  - hp drops to 0 with the card in: the switch is active-low and "1" really means no card, so the sockets read empty. Then suspect contact or tray seating.
  - hp is 1 with the card in and 0 without: the polarity is inverted against the level-low reply, which would explain `ESIMS 0`. The next kit then answers EINT polarity as high.
  - hp never changes: the pin is not the detect switch, or the socket has none.
- **mdsimwatch** also dumps the PMIC-wrapper arbiter and WACS enables at load (vendor `pwrap_hal.h` offsets). This shows whether the modem's PMIC channel is enabled at all; whether the modem needs it for VSIM is still unverified.
- **How to read run 15:** only positive signs count.
  - vsim `da=1`, or VOSEL changing (3=1.7 V, 4=1.8 V, 8=2.7 V, 11=3.0 V), during start→READY or after the CFUN=0→4 cycle: the modem does power the SIM. Then `s1 act=C`/`I` shows clock/IO activity. An `oc=1` points to a short.
  - No VSIM change at all is inconclusive: the modem may not have tried, it may lack PMIC access, or the sampling may have missed it. Then read the `ccci rpc` 0x4005/0x4006 lines (what it asked about hot-plug and what it got) together with the tray test.
  - `act=---` is inconclusive on its own: the pad input may not reflect pin activity in mode 1.
  - Per the MTK AT document, `AT+CFUN=0` turns off radio and SIM power, so `CFUN=0` then `4` forces a new SIM power-up (`sim_test.py` step 2).
- **Not examined:** item (d), SIM-related NV/SBP (multi-SIM config, SBP id). The sysprop queries the modem made in runs 13/14 (`ro.product.device`, `ro.boot.hwlevel`, `ro.miui.customized.region`) contain nothing SIM-related. It never asked for `mtk_sim_card_onoff`.

### ModemManager plan (not built yet; MM subsystem/tag/plugin facts are from memory, not checked against MM docs)
- **Ports.** The CCCI ports are character devices, not ttys (no termios). ModemManager only probes the tty, net, usbmisc, wwan and rpmsg subsystems, so it will not see `/dev/ttyC0` as it is. Two ways in:
  1. **Small kernel bridge (preferred).** Register `ttyC0` (AT, CCCI_UART2) and possibly `ttyC3`/`ttyC5` with the kernel WWAN framework: `wwan_create_port(..., WWAN_PORT_AT, ...)` forwarding to the CCCI port. This gives `/dev/wwan0at0` with a real parent device. MM picks up WWAN AT ports natively (as for MHI/t7xx), and udev can tag them `ID_MM_PORT_TYPE_AT_PRIMARY`. The ccmni netdevs are separate, so MM cannot pair them with the modem automatically (unverified whether `ID_MM_PHYSDEV_UID` on both can do it).
  2. **Quick test without code.** A `socat PTY,link=/dev/ttyMDM0,raw,echo=0 /dev/ttyC0` bridge plus a udev rule. ptys live under `/sys/devices/virtual`, which MM ignores by default, so this probably fails (unverified). It is only useful for minicom/chat-style tools.
- **Plugin.** The firmware answers standard 3GPP AT (CFUN/CPIN/CSQ/COPS/CREG/CEREG), so MM's **generic** plugin should handle control: registration, signal, SMS through `AT+CMGL`. MM's MTK plugin targets old MTK USB modems and the t7xx/MBIM path; neither matches CCCI AT (unverified).
- **Data.** MM's generic AT bearer is PPP over the AT port. That is not what this modem uses (ccmni0..N netdevs), so data needs a custom bearer script outside MM, or a small MM plugin. First version of the script:
  - `AT+CGDCONT=1,"IPV4V6","<apn>"`, `AT+CGACT=1,1`;
  - `AT+CGCONTRDP=1` for the IP address, gateway and DNS (standard 3GPP);
  - put the address on `ccmni0` and add the default route and resolv.conf.

  Which ccmni carries which cid is an MTK detail: rild uses vendor commands of the `AT+EGACT`/`+EGLD` family. Unverified; find it by experiment (watch the ccmni0..2 rx counters after CGACT).
- **Order.** SIM first (run 15). Then registration with CFUN=1 and RF consent. Then the bearer script by hand. Then the WWAN bridge plus MM for control, with the bearer script kept for data.

## Run 15 (2026-12-12): SIM found in slot 2, LTE registered; data bound but no RX
- **Result.** mdsimwatch showed the modem powering VSIM2 (en=1 da=1) and clock/IO on SIM2 only, so the card is in slot 2. `ttyC0` speaks for protocol 1 (SIM1) by default (`+ESUO: 4,4`).
  - `AT+ESUO=5` gives `+CPIN: READY` and `+ESIMS: 1`.
  - With `CFUN=1` the modem registered on LTE: `+COPS: 0,0,"25501",7`, CEREG 0,1, CSQ 9.
  - `CGACT=1,1` worked after `EDALLOW=1` and returned a 10.217.x.x address. The address on ccmni0/1 counted TX, but RX stayed 0.
- **Why there is no RX: hypothesis, not proven.**
  - **TX reaches the modem.** The CCCI dump shows `traffic(net): tx: [22]5 5, [26]5 5` (CCMNI1/2_TX over CLDMA, all completed) and `net Txq0: 10-10`. RX is 0 on every net channel. CLDMA *downlink* has never been seen working: all traffic so far was `hif=1` (CCIF). So a broken RX path is still possible.
  - **The modem did map ccmni0.** At 398.686 s it sent RPC 0x400D (`IPC_RPC_CCCI_LHIF_MAPPING`, `remap ccmni0 Tx to HW queue0`), during the PDN activation. So CGACT probably bound the PDN to net_if 0 (ccmni0).
  - **What is missing is likely the AP's "interface is up" acknowledgement.** A Volla Phone RIL↔modem trace (MTK gen 93 like ours: https://gitea.sysmocom.de/ubuntu-touch/volla-volte-hacks, dump/01-connect-and-mt-call/analysis.txt) shows the real sequence:
    1. `AT+EAPNACT=1,"internet","default",0` → `+CGEV: ME PDN ACT 0`, OK.
    2. `AT+EPDN=0,"ifst",20` → `+EPDN: 0,"new",1,401,0,1,"<ipv4>"`.
    3. The interface is configured.
    4. `AT+EPDN=0,"ifst",4` → `+EPDN: 0,"update",401,3,…`.
    5. `AT+CGCONTRDP=0` for DNS.

    For IMS, ifid 300 matches `+EIMSPDIS:…"ccmni0"`, so ccmni = ifid % 100. That gives ccmni1 for 401, not ccmni0, and does not fit the remap above (unverified). `mobile_data.py` uses whatever the modem reports.
  - **Newer firmware (gen 97, zinwa-q25-linux plugin) uses `+EIF` instead** (`AT+EIF=<id>,"ifst","up",3`). `mobile_data.py` handles both dialects.
  - `CGDATA="M-CCMNI"` is the old way; error 5389 says this firmware does not take it.
  - `libmtk-ril.so` (the real RIL) is still to be read: `ccci_extract.py --ril` then `strings`.
- **SIM slot.** `ESUO` (UART owner) is how MTK's own `gsm0710muxd` binds each AT channel to a SIM, so `AT+ESUO=5` at the start of each session is the intended mechanism, not a hack. Whether it persists across port reopen and modem restart is unverified; `mobile_data.py` sends it every time.
  - The simplest permanent fix is to **move the card to slot 1**. Then no ESUO is needed, and the Q25 ModemManager plugin (which sends none) works unchanged.
  - A true protocol swap (`ESIMMAP`) returned 65535 and is left alone: it resets the modem.
- **Run-16 kit:**
  - `mobile_data.py` / `mobile-data.sh up|down|status|test` (offline fake-modem test: `tests/mobile_data_test.py`, 21 checks; the fake modem follows the Volla trace and the Q25 plugin, so it shows self-consistency, not that LR12A behaves the same). With no binding it leaves the PDN up for inspection. Every line goes to `runs/mobiledata-*.log`, masked.
  - `datacheck.sh TAG` (read only): interrupts, net traffic counters, `ip -s link`, before and after a ping.
  - `ccci_extract.py --ril` copies `libmtk-ril.so` from `super` (read only) to `/root/modem/ril_files`. Environment: `APN`, `SLOT` (default 2), `IA=1` (attach APN), `METRIC` (700), `ROUTE`, `MODE=eapn|cgact`. `up` and `test` need `/run/modem-rf-consent`.
  - `ccci_md_all at_tty=1` (stageb `AT_TTY=1`) serves CCCI_UART2 as a real tty, `/sys/class/tty/ttyC0`, with the modem platform device as parent. The code is zinwa-q25-linux `port_tty.c`, adapted. Default 0 keeps the char node. `ccci_md_all` is never unloaded (no `module_exit`; `stageb.sh stop` does not rmmod it), so the tty's missing unregister path does not matter. Keep it out of the data test: one change at a time.
  - `mm/77-mm-mtk-ccci-merlin.rules` (draft udev tags).

### ModemManager route (updated)
- Kernel WWAN is off in our kernel (`# CONFIG_WWAN is not set`), so a WWAN AT port is out without a kernel rebuild. Instead `at_tty=1` gives a normal tty, which MM probes (as on Q25).
- MM's generic plugin would do PPP for data, which is wrong here. Use the zinwa-q25-linux `mtk-ccci` plugin (GPL; EAPNACT/EIF bearer, static /32 on `ccmniN`, MTU 1400, DNS via CGCONTRDP). It is pinned to MM 1.24.2; check the Debian 13 MM version (`ModemManager --version`) and rebuild the plugin against it.
  - It sends `+EFUN=1` / `+CFUN=1` and no ESUO, so either move the SIM to slot 1 or patch in `+ESUO=5` at port setup.
- NetworkManager: a gsm connection with the APN (and `gsm.initial-eps-bearer-*` if the network needs the attach APN). Until MM works, `mobile-data.sh` can be hooked into NM as a dispatcher script or run from a systemd unit after `stageb.sh start`.

## Run 16 (2026-12-12 ~21:40 Kyiv) and the run-17 kit: NetAgent lives on CMUX channels
- **Run 16.**
  - SIM off at CFUN 0 after boot; CFUN=4 then gives READY.
  - `EAPNACT` OK, then `+CGEV: ME PDN ACT 0` and `+EAPNINFO`.
  - `EPDN=0,"ifst",20` never answered; `EPDN=0,"addr"` gives the IPv4 address.
  - No `+EIF` / `+EPDN new` on ttyC0.
  - ccmni TX only. CLDMA_AP fired 9 interrupts, which equals the 9 TX completions (`Txq0 9-9`); no RX interrupt ever.
  - The RIL strings (`libmtk-ril.so`) contain both `+EPDN` and NetAgent `+EIF` / `AT+EIF`.
- **Where NetAgent talks (reverse engineering of the stock merlin V12.5.4 vendor; `libmtk-ril.so` is byte-identical in size, 4333608, to github SingkoLab/vendor_xiaomi_merlin):**
  - `libmtk-ril.so` `netagent_io_init()` (0x3d7620) opens `/dev/radio/pttynwcmd` and `/dev/radio/pttynwurc` through `atapi_init` / `atapi_urc_init`. Those are `gsm0710muxd` virtual ports.
  - `gsm0710muxd -s /dev/ttyC0 -f 512 -n 8 -m basic` (`init.rc`) puts ttyC0 into 27.010 basic mux with `AT+CMUX=0,0,5,512` (format at 0xd2d2, args 0, 0, global 5, frame size).
  - Its channel table `{dlci, 512, name}` (file offset 0xf794):
    - SIM1: cmd4 1, noti 2, cmd1 3, cmd2 4, cmd3 5, atci1 26, cmd7..10 61..58, cmd11 43.
    - SIM2: 2cmd4 6, 2noti 7, 2cmd1 8, 2cmd2 9, 2cmd3 10, atci2 27, 2cmd7..10 57..54, 2cmd11 42.
    - **nwcmd 45, nwurc 44.**
  - So on Android the SIM is chosen by the DLCI, and the modem sends NetAgent `+EIF` only to DLCI 44. That explains why plain ttyC0 never saw it. The netagent answers are `AT+EIF=<id>, "ifst", "up", <addr_type>` (the RIL keeps `"up"` / `"down"` as quoted strings) and `AT+EIF=<id>, "ipadd", <type>, "<addr>"`.
  - `ccci_raw_netd` is an SMEM region (the `DT_NETD_SHARE_MEMORY` runtime feature), not the NetAgent text channel; write −321 is expected there.
- **Kit:**
  - `mobile_mux.py probe|up`: a CMUX engine (FCS, SABM/UA, UIH, MSC, CLD) on ttyC0, DLCIs 8/7/9 for SIM2 (3/2/4 for SIM1) and 45/44. `up` stays in the foreground serving NetAgent, with a PTY for manual AT at `/run/mdmux-at`. On exit it deactivates the PDN and sends close-down.
  - `mobile_data.py up` now does CFUN=4 first.
  - `mdcldma.ko` (read only, one-shot) dumps the CLDMA AO/PDN registers (RX queue start/current address, RX mask/status); `datacheck.sh` includes it.
  - Offline: `tests/mobile_mux_test.py` (15 checks against a fake CMUX modem written from the same reverse engineering, so it shows self-consistency only).
- **Downlink: open.**
  - The RX queue is started (`SO_START_CMD` all queues) and the RX interrupts are unmasked in `cldma_start`. The "no md cldma misc in dts" warning only affects a debug dump.
  - Most likely the modem never forwards downlink because NetAgent never confirmed the interface up. Unverified; `mdcldma` before/after shows whether RQCPR0 moves or L2RISAR0 sets.
- **`mobile_mux.py up` order:**
  1. `EAPNACT`, then `EPDN=<cid>,"addr"`.
  2. `EPDN=<cid>,"ifst",20` sent *without waiting*, while every DLCI is served. The guess from run 16 is that the modem sends `+EIF` to NetAgent and holds this reply until NetAgent answers.
  3. On `+EIF` ifup: configure ccmni<id%100>, then `AT+EIF=<id>, "ifst", "up", <type>` and `"ipadd"` on DLCI 45.
  4. `EPDN ifst 4`, then `CGCONTRDP` for DNS.

  `+EIF` is accepted on any open DLCI.
- **CMUX safety.** Before `AT+CMUX` the tool checks that plain `AT` answers; if not, it sends close-down (CLD + DISC) and retries, like stock muxd. It waits for `+CMUX: READY` (stock scans for it). CLD is sent on every failure path and on SIGTERM/SIGINT/SIGHUP. If close-down fails, ttyC0 stays muxed until the modem restarts (`stageb.sh stop` + reboot).
- **Downlink notes.**
  - Our `mddriver` node has `mediatek,md-generation = <6293>`, so the gen 93 RX-mask fix-up in `cldma_write32_ao_misc` runs.
  - Run 16 (EAPNACT path) logged no 0x400D remap at all; run 15 (CGACT) did, and still had 0 RX.
  - `mdcldma` now also reads back L2RIMCR0/L2RIMSR0.
- **Unverified:**
  - the DLCI roles (one reading of the muxd table);
  - ccmni = id % 100;
  - the `+EIF` field order;
  - that `netdagent` (a separate HIDL daemon) is not involved: NetAgent lives in `libmtk-ril.so`;
  - that the public `libmtk-ril.so` equals stock (matched by size only).

## Run 17 (2026-12-12 ~22:02 Kyiv; `test_runs/run17_20261212/`) and the run-18 kit: NetAgent never registered
- **Run 17.**
  - CMUX works on the real modem: `AT+CMUX=0,0,5,512` → `+CMUX: READY`, DLCIs 0/8/7/9/45/44 open, MSC answered, `AT` on nwcmd → OK.
  - SIM2 READY, LTE registered, `EAPNACT` OK (`+CGEV: ME PDN ACT 0`, `+EAPNINFO`), `EPDN addr` gives the IPv4 address, `CGCONTRDP=0` gives DNS.
  - `AT+EPDN=0,"ifst",20` was **held** (no answer, but other commands on the same DLCI still answered). No `+EIF` on any DLCI. Every URC came on DLCI 8 (none on 7 or 44).
  - **Correction:** the teardown `AT+EAPNACT=0,0` did *not* fail. DLCI 8 got `ERROR`, then DLCI 9 `ERROR`, `+CGEV: ME PDN DEACT 0`, `OK`. The two ERRORs are the finals of the two held `ifst 20` commands (one from the script, one sent by hand on DLCI 9); the OK is EAPNACT's. The tool took the first final it saw.
  - The manual `AT+EIFCONFIG=1` went to DLCI 9, with the wrong value and after the PDN was up.
  - CLDMA (`mdcldma` before/up/after): RX q0 armed and idle the whole time. `SO_STATUS=1`, `RQSAR0 == RQCPR0` (0xfb538000, 4MSB 0), `L2RIMR0=0x18` (q0 unmasked), `L2RISAR0=0`, `SO_ERROR=0`. TX reached the HW (CLDMA_AP irq 8 = TX completions).
  - So the AP side is ready; the modem never sent downlink. The 0x400D LHIF remap was not seen in the datacheck dmesg tails (the filter does match the run-15 line; `dmesg_full.txt` is empty, so this is not conclusive).
  - After CLD (the modem acked it with `c1 01`), plain AT on ttyC0 stayed silent: the modem had to be restarted.
- **DPMAIF ruled out:** the stock running DT has 0 `dpmaif` nodes, only AP/MD CLDMA + CCIF. The vendor `.config` has `CONFIG_MTK_ECCCI_CLDMA=y`, `# CONFIG_MTK_ECCCI_CCIF is not set`. Vendor `ccci_hif_cldma.h` for gen ≥ 6293 has 4 TX / 1 RX queue, all net.
- **Reverse engineering (`libmtk-ril.so`, merlin copy):**
  - `NetAgentService::init()` (0x3b6140) runs `netagent_io_init` (opens pttynwcmd / pttynwurc), the event, reader and netlink loops, then unconditionally:
    - `syncCapabilityToModem` → `setCapabilityToModem` → `netagent_io_cmd_sync_capability_alloc` (cmd 0xc9) → `netagent_io_send` case 0xc9 (compare at 0x3dbb40 → 0x3dc824): `AT+EIFCONFIG=%d` with the constant **3**;
    - `syncNAPTRCapabilityToModem` → `AT+ENAPTRCONFIG=1`;
    - `syncSpiQueryToModem` → `AT+EIPSPI?`.
    
    All three go on pttynwcmd, at RIL start (before radio on).
  - The URC reader parses `+EIF: <id>, ifup|ifdown|mtu|ifchg|ho|ipchg|ipadd|ipdel, ...` (plus `+ENAPTR`, `+EWIFIMAC`, `+EIPPORT`, `+EIPSPI`).
  - On ifup: `configureNetworkInterface(UP)` → `confirmInterfaceState` → `AT+EIF=%d, "ifst", %s, %d` (`"up"`). `ipadd` is answered only to an ipadd URC (`confirmIpAddOrDel`).
  - Per call, `RmcDcCommonReqHandler::requestSetupDataCall` runs `activatePdn` (`AT+EAPNACT=1,"%s","%s",%d`, waits `+CGEV: ME PDN ACT`), then `updatePdnInformation(aid, 3, 0x10)`, which is `AT+EPDN=%d,"ifst",%d` with 0x10|4 = 20 and expects `+EPDN: ...,"new"|"update",...`. There is no AT in between, so our data sequence already matched stock.
  - Deactivation (`deactivateDataCall`) is `AT+EAPNACT=0,%d,%d`; our `=0,<cid>` also answers OK.
  - EDALLOW:
    - `RmcDcMsimReqHandler` sends `AT+EDALLOW=3` only if `ro.vendor.mtk_data_config != 1`. Merlin's vendor build.prop has `=1`, so it does not.
    - It sends `AT+EDALLOW=1` only on single-SIM builds.
    - Dual SIM syncs `AT+EDALLOW=2,<defaultDataSim+1>` (`requestSyncDataSettingsToMd`) and `AT+EDATASIM=%d` (preferred data modem).
  - `AT+EMBIND=...,"M-LHIF",...` exists but only in eMBMS.
- **Run-18 kit (`mobile_mux.py`, tests 25 checks):**
  - `NA_INIT` (default `stock`): `AT+EIFCONFIG=3`, `AT+ENAPTRCONFIG=1`, `AT+EIPSPI?` on DLCI 45 right after the channels open, in probe and up. Other values: `eif` (EIFCONFIG=3 only), `none`, or a `;` list.
  - `AT+EPDN ifst 20` now goes on its own DLCI (SIM2 cmd3 = 10; SIM1 5). If that DLCI does not open, a loud WARNING is printed and it falls back to the SIM command DLCI. At teardown, both finals are then reported.
  - A `+EIF:` URC arriving during an `AT+EIF=` command is kept as a URC and handled (it was swallowed as body before).
  - `EXTRA_DLCI=6,27,42,54,55,56,57` opens more SIM2 channels (log only). `ifst 4` is sent only after an OK. A final arriving later in the serving loop is handled. At teardown, the held final is drained and reported separately from EAPNACT's.
  - No unsolicited `"ipadd"` after `ifst up`.
  - `DALLOW=1` (default) / `msim` (`AT+EDALLOW=2,<SLOT>`) / `none`.
  - The CMUX session is **left open by default**. The next run sees no plain AT, sends SABM on DLCI 0 and reuses the session. `MUX_CLOSE=1` restores the old close-down and logs the raw bytes for 5 s, then 3 plain-AT tries. Plain-AT tools (mobile_data.py / sim_test.py) need a modem restart after a mux run.
- **Unverified:**
  - that EIFCONFIG=3 on DLCI 45 makes the modem send `+EIF` (hypothesis; the fake modem assumes it);
  - which channel `+EIF` arrives on (any DLCI is accepted);
  - checked: `atch_client` is local to `libmtk-ril.so` (0x3df098). It opens the tty raw (cfmakeraw, tcflush) and sends nothing; `atapi_urc_init` only sets buffer mode. So nothing is written when nwurc (44) opens;
  - the reuse SABM on a modem left in mux mode (not seen live).
