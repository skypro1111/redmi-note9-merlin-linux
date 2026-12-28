# TF-A with modem EMI MPU regions: review, flash plan, way back, checks

State 2026-12-12. Nothing here has been flashed. Writing `tee1` needs the user's own explicit
yes, asked by the orchestrator. Paths are relative to the project root
`P="$(pwd)"` (repository root).

| Image | md5 | What |
|---|---|---|
| `hw_port/modem/tfa/out/tee1-mdmpu.img` | `784848efcfe111ef8903b559743f0e97` | **the new image** (2,246,368 bytes) |
| `mainline_boot/out/atfsign.img` | `ca496c433f99c85b9aa3003563c5c473` | what is on the phone now; the way back |
| `device_backups/redmi/mainline_prep_20261211/partitions/tee1.img` | `c51408e6…` | stock; **not** a way back (stock ATF with U-Boot is untested) |

The earlier image `bb0505fb…` (same regions, hardware lock bit set) is superseded. Every run of
`build.sh` gives a new md5 even from the same source, because the container signature uses a
fresh random value (`out/build.log`, "same input packed twice"). Always take the md5 from `out/MD5SUMS`.

## 1. What the new image changes

One function, `mt6768_emi_mpu_init()`, is called once at the end of `bl31_platform_setup()`,
after `devapc_init()`. Its call site is the tail branch at 0x4ce07210 (`out/build.log`). It writes
12 registers in the EMI MPU block (0x10226000) and reads them back:

| Region | Range | SA / EA | APC group 0 (D0-D7) | APC group 1 (D8-D15) |
|---|---|---|---|---|
| 28 | 0x40000000-0x75ffffff | 0x0000 / 0x35ff | 0x00a00028: D1, D7 forbidden; rest open | 0 (all open) |
| 30 | 0x7a000000-0xadffffff | 0x3a00 / 0x6dff | same | 0 |
| 31 | 0xb6000000-0x13fffffff | 0x7600 / 0xffff | same | 0 |

The two holes are the kernel's reserved blocks in `hw_port/modem/stage_a/mdresv.dtso`: the modem
memory 0xae000000-0xb5ffffff and the AP-modem shared memory 0x76000000-0x79ffffff. No region
covers them, so they stay open to every domain, as all DRAM is today (X1 measured that). There is
no lock bit. A readback mismatch prints `ERROR` and the boot goes on. `NOTICE: EMI MPU: 3 of 3
modem regions set` appears on the UART only, so we cannot see it.

Nothing else in BL31 changed. `build_version_string` gains a `-dirty` suffix, and a rebuild of the
unchanged tree gives a `bl31.bin` byte-identical to the one in the image on the phone (`out/build.log`
section 1). So the patch is the only difference.

## 2. Review against stock (why the AP cannot lose its own memory)

- **Encoding.** 3 bits per domain, D0 in bits 2:0 (`V/drivers/misc/mediatek/emi/submodule/mpu_v1.h:47-60`).
  This matches the stock LK log: region 13 `apc0=8096db64` is printed as `4-4-5-5-5-5-5-4`
  (`hw_port/modem/ref/stock_lk_modem_load.log`). 0x00a00028 has 0 in D0 and 5 in D1 (bits 5:3) and
  D7 (bits 23:21). SA/EA are 64 KiB blocks counted from 0x40000000, as in the SiP handler and in
  the stock dump (`info/emi_mpu_config.txt`: unused regions read 0x40000000-0x4000ffff).
- **Top of DRAM.** Region 31 ends at 0x13fffffff (EA 0xffff).
  - The stock kernel's region 31 ended at `memblock_end_of_DRAM() - 1` (`mpu_v1.c:426-427`).
    LK's map of this 4 GiB phone ends at 0x140000000 (`dramc-rk0` at 0x13ffff000 + 0x1000,
    `ref/stock_lk_modem_load.log`), which gives the same EA.
  - This is derived, not read back: the stock dump stops at region 24.
- **D0 is 0 in all three regions.** Every other domain except D1 and D7 is 0 as well: GPU (D6),
  connectivity (D2), SCP (D3), SSPM (D8), SPM (D9). Without a region that is exactly what they have today.
- **Only a subset of what stock denied.** The stock kernel's region 31 covered all DRAM with lock and
  forbade D1, D2, D3, D5, D7, D10 and D12-D15 (`emi/mt6768/mpu_platform.c:45-52`, `mt_emi.h:34-40`).
  Android ran every AP-side master (display, camera, CLDMA network DMA into ordinary skbs) under that
  region. Our regions forbid only D1 and D7, and only outside the two holes. So no master that
  worked on stock can be cut off by this change.
- **Overlap rules.** The regions overlap region 8 (SSPM memory, AP forbidden, set by the preloader)
  and the WiFi pools 26 and 29. Region 8 and the WiFi pools forbid D1 and D7 themselves, and our
  regions give D0 "open". So whichever overlap rule the hardware uses (lower number wins, higher
  wins, least restrictive wins, most restrictive wins), the AP gets no less than today and the modem
  gets nothing there.
  - Stock rules out "most restrictive wins": the modem writes its RW data in region 17 (D1 open)
    inside regions 30 and 31 (D1 read-only and forbidden).
  - The host tests model three of the rules (`tests/out/run.log`).
  - Only under "higher wins" or "least restrictive" would region 30 open the SSPM memory (region 8)
    to the AP. That is a loosening, not a hang, and SSPM is held in reset anyway.
- **WiFi SiP call (26/29).** The EL3 handler skips regions that do not restrict the AP
  (`emi_mpu.c`, `emi_mpu_range_protected`), so it accepts the same pools as before. Test
  `wifi-pool-at-every-address`: the patched and unchanged handler answer identically for all 128
  addresses. The kernel side (`/src/port/shim/port_emimpu.c`) reads back only regions 26 and 29,
  so the new regions cannot confuse it.
- **Lock bit removed.** The previous agent's version set bit 31. Dropped, because:
  - it protects nothing more: the device APC gives the non-secure AP read-only access to the MPU
    and the modem none (`TFA/drivers/devapc/devapc.h:196`), and the SiP call writes only 26 and 29;
  - the upstream handler deliberately never writes it ("MT6768 uses a firmware software lock");
  - whether a hardware lock survives a watchdog reset is unknown. X1's "region 29 cleared after
    reboot" proves nothing about it, because the SiP handler never set the hardware bit.
- **Where this differs from stock for the modem itself.** Stock region 30 let D1 *read*
  0xb6000000-0xbdffffff (LK reserved 256 MiB for the modem). We forbid it, because the device tree
  reserves only 128 MiB and that range is Linux RAM. The stage B remap must therefore not point
  any slot there. Stock BANK0 slots 4-7 map 0xb6..0xbd, so either alias the unused slots into the
  hole or leave them off.
- **Residual: block 0x40000000-0x4000ffff.** Unused regions read SA = EA = 0 with permission 0. If
  the hardware counts unused regions and lower numbers win, they leave this one 64 KiB block open
  to the modem, exactly as on stock. It cannot be closed without knowing the matching rule.

## 3. Before flashing (preconditions)

1. The user's explicit yes for writing `tee1`.
2. BROM path ready: `~/mtkclient` present, sudo for it set up by the user (memory note: it has to
   be set up again), and `mainline_boot/rescue/preloader_raw.img` present. Strongly recommended: one
   BROM *read* of `tee1` before the flash. Writing through BROM has not been done on this setup;
   reading `lk` was. That read means powering the phone off and back on through BROM, so the
   orchestrator schedules it. Do it with phone off, Vol-Up + Vol-Down held, then plug in USB:
   ```
   cd ~/mtkclient && sudo python3 mtk.py r tee1 /tmp/tee1_now.img --preloader "$P/mainline_boot/rescue/preloader_raw.img"
   head -c 2246368 /tmp/tee1_now.img | md5    # want ca496c433f99c85b9aa3003563c5c473
   sudo python3 mtk.py reset
   ```
3. Phone booted in Debian, boot confirmed (`fw_printenv -n boot_try` prints 0). Battery above 50 %.
   USB cable to the Mac.
4. Baseline in the current boot, saved for comparison:
   - `sudo ./precheck.sh` (`hw_port/modem/precheck/out/mdprecheck.ko` + `precheck.sh`), and
     `sudo ./precheck.sh --with-emi-vio` (the violation status read was already done in X1);
   - a ping from the Mac over WiFi;
   - `eglinfo` on the GPU.
5. On the phone, the partition holds what we think:
   `head -c 2246368 /dev/disk/by-partlabel/tee1 | md5sum` must give `ca496c43…`.

## 4. Flash (`dd` from Debian with read-back, the method of `rescue/restore_stock_from_linux.sh`)

`dd` from Linux has written `boot` on this chain before. For `tee1` this is its first use. The proof
of the write is the md5 read back from the eMMC with the page cache dropped.

On the Mac, from `$P/mainline_boot`:

```
IMG=../hw_port/modem/tfa/out/tee1-mdmpu.img
want=$(md5 -q "$IMG"); size=$(stat -f %z "$IMG"); echo "$want $size"   # 784848ef… 2246368
got=$(cat "$IMG" | ./pssh "dd of=/dev/disk/by-partlabel/tee1 bs=1M conv=fsync 2>/dev/null; sync; echo 3 > /proc/sys/vm/drop_caches; head -c $size /dev/disk/by-partlabel/tee1 | md5sum | cut -c1-32")
[ "$want" = "$got" ] && echo "tee1 written and verified" || echo "MISMATCH ($got): do not reboot, write atfsign.img back the same way"
```

The rest of the 5 MiB partition is not touched (same image size as now).

**First reboot goes to U-Boot fastboot, not to Linux:** `./pssh reboot-fastboot`. Then, on the Mac,
`fastboot devices` within about a minute.

- The phone shows up: a BL31 handed over to U-Boot. Run `fastboot continue` and Debian starts.
  This does not prove that *our* BL31 ran. The preloader knows a `tee2` partition (strings `tee1`,
  `tee2`, "ATF load fail" in `rescue/preloader_raw.img`), and `tee2` still holds stock ATF
  (`c51408e6…`). A fallback to it after a load failure cannot be ruled out. Check 3 of section 6
  is the proof: regions 28/30/31 set can only come from the new image.
- It does not show up within 2 minutes: see 5c.

## 5. Way back

**a. Debian runs but something is wrong** (WiFi, GPU, odd readback). Use the same `dd` as in step 4
with `IMG=out/atfsign.img` (want `ca496c43…`), then `./pssh systemctl reboot`.

**b. U-Boot fastboot comes up but Linux does not.** Three unconfirmed starts also land there.
```
fastboot flash tee1 "$P/mainline_boot/out/atfsign.img"
fastboot reboot
```
U-Boot has `CONFIG_FASTBOOT_FLASH=y`, `FASTBOOT_FLASH_MMC_DEV=0` and writes by GPT name. Writing
`tee1` through U-Boot fastboot has never been tried, and a `userdata` write once failed there
(`rescue/restore_stock_fastboot.sh`). If it errors, go to c.

Per section 2 a Linux-only failure is not expected: U-Boot itself runs in D0 out of the same DRAM,
so an AP that is denied its memory would not reach fastboot either.

**c. Nothing comes up: BL31 hangs or faults, so there is no U-Boot and no fastboot.** BROM, writing
`tee1` only. Do **not** use `restore_stock_brom.sh`: it writes stock `lk`, `boot` and `dtbo`, which
removes U-Boot and its environment.

1. Power the phone off. A hung BL31 runs before U-Boot and Linux, which are what switch the PMIC
   long-press reset off. So holding Power 15-20 s may work, but whether the setting survives the
   previous reset is unknown. Whether the preloader's watchdog resets a hung BL31 is unknown too
   (TF-A neither feeds nor stops it; U-Boot has `CONFIG_WDT_MTK`). If the phone does not go off,
   disconnect and reconnect the battery.
2. Phone off, hold Vol-Up + Vol-Down, plug in USB (the screen stays black):
   ```
   cd ~/mtkclient
   sudo python3 mtk.py w tee1 "$P/mainline_boot/out/atfsign.img" --preloader "$P/mainline_boot/rescue/preloader_raw.img"
   sudo python3 mtk.py r tee1 /tmp/tee1_back.img --preloader "$P/mainline_boot/rescue/preloader_raw.img"
   head -c 2246368 /tmp/tee1_back.img | md5     # want ca496c433f99c85b9aa3003563c5c473
   sudo python3 mtk.py reset
   ```
   If the session sticks ("disconnect and reconnect"), unplug, hold Power 15-20 s (or reconnect the
   battery), and enter BROM again. If DRAM setup fails, the `--preloader` argument is missing.
3. The phone boots the old chain. EMI MPU regions are cleared by the reset (reasoned from X1 for
   unlocked regions; the new image sets no lock).

## 6. Checks on the phone after the flash

| # | Check | Pass | Fail |
|---|---|---|---|
| 1 | Reaches U-Boot fastboot after `reboot-fastboot`, then Debian after `fastboot continue`; `fw_printenv -n boot_try` gives 0 after 40 s | as stated | 5b / 5c |
| 2 | `head -c 2246368 /dev/disk/by-partlabel/tee1 \| md5sum` | `784848ef…` | wrong image on flash |
| 3 | `sudo ./precheck.sh`: the `mdprecheck: MPU` lines in the result file | see below | lines read 0: the code did not run or the writes did not stick (EL3 refuses nothing here); keep the file, report |
| 4 | Same file: r=8 unchanged (`sa=0x00003ff0 ea=0x00003ffb apc0=0x00b6db6d`), r=26 and r=29 as before (`0x7e00/0x7e3f`, `0x7f00/0x7f40`, `apc0=0x00b6da28`) | equal to the baseline | report |
| 5 | WiFi: `systemctl is-active connsys`; dmesg `wifiport: EMI MPU region 26 … open for AP and CONN` and the same for 29; a ping from the Mac | active, both lines, replies | "group 0/1 refused": the SiP check tripped on the new regions; go back (5a) and report the line |
| 6 | GPU (D6): `eglinfo` renders offscreen as in the baseline | same output | report |
| 7 | `sudo ./precheck.sh --with-emi-vio`: violation status | `EMI_MPUS` 0, as in the baseline | a violation with D0, D6 or D2: report at once, go back (5a) |
| 8 | Optional: cameras, Docker, a KVM guest | work as before | report |

Expected lines for check 3, exactly. `lock=1` would be a finding, because the image does not set
it. `dom=` is decoded by the module:

```
mdprecheck: MPU r=28 st=ok sa=0x00000000 ea=0x000035ff apc0=0x00a00028 apc1=0x00000000 start=0x040000000 end=0x075ffffff lock=0 dom=0-5-0-0-0-0-0-5-0-0-0-0-0-0-0-0
mdprecheck: MPU r=30 st=ok sa=0x00003a00 ea=0x00006dff apc0=0x00a00028 apc1=0x00000000 start=0x07a000000 end=0x0adffffff lock=0 dom=0-5-0-0-0-0-0-5-0-0-0-0-0-0-0-0
mdprecheck: MPU r=31 st=ok sa=0x00007600 ea=0x0000ffff apc0=0x00a00028 apc1=0x00000000 start=0x0b6000000 end=0x13fffffff lock=0 dom=0-5-0-0-0-0-0-5-0-0-0-0-0-0-0-0
```

The verdict table of `precheck.sh` predates these regions. A dry run on a result file with these
three lines (`--parse`) shows R28, R30 and R31 with the ranges above, "R31 … CATCH-ALL", both
planned blocks "UNCOVERED", and the LC1 verdict "UNDECIDED … X1". That verdict is expected here
and is not a failure. Read the region lines, not the verdict.

Reading the MPU with `devmem`, as a cross-check, is likely safe but has no precedent:

- for: the device APC allows a non-secure read of `INFRASYS_EMI_MPU` (`devapc.h:196`,
  `S_RW_NS_R`); the stock device tree gives `emi_mpu@10226000` and `emi@10219000` no clocks;
  TF-A reads the block on every WiFi call;
- against: the vendor kernel never reads the MPU block directly. It reads it only through SMC
  (`emi_mpu_smc_read`, `submodule/mpu_v1.c:256-271, 442`) and reads only the violation registers in
  CEN_EMI with `readl` (`:91-112, 472`). Nobody has read 0x10226000 from Linux.

The SMC read above gives the same numbers through a path proven on this phone, so `devmem` is
optional, only for when the SMC read misbehaves:
`for a in 0x10226170 0x10226270 0x10226370 0x10226470; do busybox devmem $a 32; done` (region 28).

**What cannot be verified before the modem runs:** that an access by D1 or D7 outside the holes is
actually refused. No other master can be put into D1 without changing TF-A again. The flash proves
that the system boots, that the registers hold the intended values, and that WiFi, GPU and the AP
are unharmed. During stage B the proof comes from the violation status:
- `precheck.sh --with-emi-vio` after each modem run should show `EMI_MPUS` 0;
- a latched violation with domain 1 or 7 means the modem reached outside its memory and the MPU
  refused it, which is the design working (and a remap or layout bug to fix).

That every modem bus master presents itself as D1 or D7 is assumed: TF-A puts `MASTER_MD1` in D1,
stock uses D7 for modem hardware, and nothing shown assigns D7 to anything else.

## 7. Gates for what comes after

- Do not start modem firmware until the boot device tree carries the two `no-map` reservations
  (`stage_a/mdresv.dtso`): `dmesg` shows both `OF: reserved mem` lines and `/proc/iomem` shows the
  two `reserved` ranges. Without them the holes are Linux RAM that the modem may write.
- The holes in TF-A and the device tree reservations must stay identical. Moving either means
  rebuilding this image.
- Stage B remap: only slots inside the two holes (section 2, "where this differs from stock").

## 8. Variant `out/mdaes/tee1-mdmpu-mdaes.img` (run 8 finding; prepared 2026-12-12 ~19:25 Kyiv, not flashed)

| Image | md5 | What |
|---|---|---|
| `out/mdaes/tee1-mdmpu-mdaes.img` | `0dc46cb1a3d64351f98a2c3d8cf54928` | EMI MPU regions (as `tee1-mdmpu.img`) **plus** modem access to `INFRA_AO_AES_TOP_0` |
| `out/tee1-mdmpu.img` | `784848ef…` | the way back to the image the phone runs since the stage-B runs (the `CHECK tfa r=28/30/31 ok` lines of runs 4-8 show it is in place) |

- **Why.** The devapc slave table of our TF-A was compared row by row with the stock ATF table: stock `tee1.img` file offset 0x1d958, 151 rows of 6 bytes, 894 of 906 bytes equal. Only one row differs in the modem column (domain 1): row 22, `INFRA_AO_AES_TOP_0` (0x10016000, stock DT `aes_top0`).
  - Stock: AP FORBID, MD NO_SEC.
  - Ours: FORBID for everyone.

  The modem stops serving every interrupt right after its SIM queries, while it keeps its DDR and clock requests up (run 8, r13 b3/b12). That fits a modem whose bus access to a forbidden slave never completes, or faults inside its own handler. The other differing rows are AP-only (SEJ, TRNG, DX_CC, EFUSE, SSPM, USB): not changed.
- **What changes.** One row of `plat/mediatek/mt6768/drivers/devapc/devapc.h` (`build_mdaes.sh`, `out/mdaes/mdaes.patch`). The AP keeps FORBID. The modem gets what stock gives it.
- **Test** (`out/mdaes/build.log`). The `bl31.bin` with both changes differs from the EMI-MPU-only build in exactly one byte (0xe8f1, 03 → 00). The new row reads `030003030303`, equal to the stock row. `RESULT mdaes_bin_test=PASS`. Nothing in `/src/boot` changed.
- **Flash, checks, way back.** Same as sections 3-6 with `IMG=../hw_port/modem/tfa/out/mdaes/tee1-mdmpu-mdaes.img`.
  - The partition should now read `784848ef…` (not `ca496c43…`) before the write.
  - Way back a.: `dd` `out/tee1-mdmpu.img`. Way back b./c. as written: `atfsign.img` also boots.
- **Before flashing, run 9 should confirm the violation.** `mdspm` now prints the devapc violation status. `aes22=1` after the silence, in a modem run on the current image, is the evidence. If it stays 0 and no other `vio=` word appears, this change is not the fix.

## 9. Variant `out/mdpccif/tee1-mdmpu-mdaes-pccif.img` (run 11 finding; prepared 2026-12-12 ~20:00 Kyiv, not flashed)

| Image | md5 | size | What |
|---|---|---|---|
| `out/mdpccif/tee1-mdmpu-mdaes-pccif.img` | `7a839cd8bc359ec980232ff82e60e6c4` | 2250464 | `tee1-mdmpu-mdaes` **plus** a secure PCCIF (AMMS) responder, a silent 0x505 handler, a silent default SIP case and no runtime UART console |
| `out/mdaes/tee1-mdmpu-mdaes.img` | `0dc46cb1a3d64351f98a2c3d8cf54928` | 2246368 | way back 1 (if section 8 was flashed) |
| `out/tee1-mdmpu.img` | `784848ef…` | 2246368 | way back 2 |

The md5 differs on every rebuild because the signature uses a random PSS salt. Use the md5 in `out/mdpccif/MD5SUMS` of the build that is actually flashed.

**Why.** In run 11 the modem asserted in `hif_secpccifdev/src/secpccif_dev.c:170`. The premise that a 0x505 CCCI_CONTROL handler is missing was checked against the stock ATF (`tee1.img`, bl31 at load base 0x4ce01000). **Stock has no 0x505 handler at all**: all 151 SIP function IDs were listed, and 0x505 is not among them. On stock the CCIF_CLK_REQUEST/RELEASE calls of the vendor driver get "unknown SMC" and -1.

What stock does have is a responder in EL3 for the modem's *secure PCCIF* (`AP_CCIF1`, 0x1020b000):
- GIC INTID 198 (SPI 166): Group 0, level, 1-of-N routing, polarity bit set in SYSIRQ `INT_POL_CTL0` (0x0c53a650). Handler 0x4ce13c08 reads RCHNUM (+0x10), acks bits 0/1 (+0x14), reads 4 words of channel SRAM (+0x100), and passes them to `handle_amms_request` (0x4ce13350). That writes a 4-word reply to the same SRAM and sets TCHNUM (+0x0c) = 0.
- INTID 199 (SPI 167): acks bits 2/3 only.

The modem sends its AMMS INIT there during boot. With no one answering, the `secpccif_dev` driver times out and asserts. This is the best explanation available, but it is **not yet confirmed on hardware** (see "before flashing").

**What changes** (`build_mdpccif.sh`, `pccif/`, `out/mdpccif/mdpccif.patch`, 4 files edited by anchored edits plus `drivers/pccif/`):
1. `mt6768_pccif_init()` at boot configures INTID 198/199 like stock (group 0, highest secure priority, level, polarity, routing 1-of-N with a fallback to the boot core). It leaves them **disabled**.
   - It runs after `mt_gic_init()` (distributor init resets SPIs to G1NS). PM only re-inits the redistributors (`plat_pm.c`), so the SPI config survives.
   - Still, both SPIs are read back as Group 0 at init, at ARM and before every enable. If either is not Group 0, ARM answers 2, `tfa_pccif=1` fails at insmod and nothing is enabled. A G1NS SPI would otherwise reach Linux as an unhandled level IRQ.
2. The responder is armed only on request: 0x505 sub 0x100 op 1 (ccci_compat_stubs `tfa_pccif=1`).
   - The FIQ handler answers AMMS requests with replies built from the stock disassembly (`pccif/amms_proto.h`):
     - INIT replies 0 with bytes 4..6 = 03 01 02;
     - QUERY_DRDI_STATUS replies 0 or 0xff;
     - MPU / STATIC_FREE reply 0 or 0xfe / 0xff;
     - QUERY_POS replies 0xff;
     - unknown commands get 0xfe.
   - **No side effects**: no EMI MPU change, no memory freed, no SPI 337. Only the INIT reply is known to be exact for what the modem needs; the others match stock's status codes.
   - Guards:
     - the CCIF1_AP clock gated (infra 0x94 bit 12) → disarm;
     - 64 empty interrupts in a row → disarm (storm);
     - any other Group 0 interrupt → disabled and counted.
   - Arming is a request: TF-A enables the SPIs at the first 0x505 call that finds the CCIF1_AP clock on. The CCCI driver turns it on in `ccif_set_clk_on` (step 04). In run 11 the next 0x505 calls were sub 9 (step 06) and sub 7 (step 14), both before `let_md_go` (step 40). So `tfa_pccif=1` needs `tfa_smc=1`, and the module refuses it otherwise.
   - Re-arming after a guard trip happens at the next 0x505 call, and a read of `tfa_status` is one too. Read the counters (`gated_trips`, `storm_trips`, `arms`) with that in mind. A 16-entry request/reply history and counters can be read through 0x505 sub 0x100 op 3/4 (`/sys/module/ccci_compat_stubs/parameters/tfa_status`).
3. 0x505 (non-secure callers only): sub 14/15 (CCIF_CLK_REQUEST/RELEASE) → 0. Every other sub → SMC_UNK with a1..a3 = 0, which is exactly what the kernel stub answers today.
4. **The default SIP case prints nothing** and returns SMC_UNK; it only counts (last unknown FID in the counters).
   - The runtime console scope is removed (`CONSOLE_FLAG_BOOT | CONSOLE_FLAG_CRASH`). Run 2's hang (an EL3 print on the clock-gated UART0) cannot recur from any SMC.
   - Crash output still goes to the UART.
5. `SIP_SVC_CALL_COUNT` (0x8200ff00) answers 0x500a instead of 9. This is the build marker: the kernel side issues no 0x505 unless it sees 0x500a. The common SiP code answers it before any platform handler, without printing, on every image.

**Host tests** (`out/mdpccif/build.log`, `RESULT mdpccif_host_tests=PASS`):

| Test | What it checks |
|---|---|
| 3a | 22 AMMS vectors from the stock disassembly: `RESULT amms_test=PASS` |
| 3b | the rebuilt p4 (mdaes) bl31 is byte-equal to the payload of `out/mdaes/tee1-mdmpu-mdaes.img`, so the base is exactly the section 8 image |
| 3c | the new image carries the p5 bl31; the rest of the tee partition data is identical |
| 3d | call graph: no print is reachable from the FIQ handler, the 0x505 handler, the unknown-SIP path or the init (panic/assert edges excepted); `mediatek_plat_sip_handler` calls no print directly |
| 3e | Group 0 IAR/EOIR used; console scope boot+crash; call count 9 vs 0x500a |
| 3f | `__BL31_END__` 0x4ce2b000 ≤ `BL31_LIMIT` 0x4ce4f000 |

Nothing in `/src/boot` changed (builds in `/src/agents/modem/tfa/p4`, `p5`).

**Before flashing (recommended, starts the modem): confirm the cause on the current image.**
`mdspm` now prints `pc=busy/tch/rch/ack pcd=w0,w1,w2,w3` for AP_CCIF1 while its clock is on.

What confirms it, on the current image (nothing answers):
- after the modem starts, `rch` shows bit 0 set and stays set;
- `pcd` word 0 low byte = 1 (AMMS INIT) with a sequence number in byte 1;
- the assert follows.

If `pc=` stays `gated` or `rch` stays 0, the PCCIF is not what the modem waits on and this image is not the fix.

**Flash, checks, way back.** Same as sections 3-6 with `IMG=../hw_port/modem/tfa/out/mdpccif/tee1-mdmpu-mdaes-pccif.img`:
- Size is 2250464 (4 KiB more than before; the partition is 5 MiB). The `dd`/`head -c $size` lines take the size from the image. The sentence "same image size as now" in section 4 does not hold for this image.
- A way-back `dd` of a 2246368-byte image leaves the last 4 KiB of this image behind it in the partition. That is harmless: the loader reads the lk partition header (`atf` part, its own length field) and the MTEE header payload length, not the partition size. This is reasoned from the header format, not tested; every earlier tee1 write also left the rest of the 5 MiB partition as it was. Leave the tail as it is; do not try to zero it. The way-back check is `head -c 2246368 | md5sum`.
- Before the write, the partition must read the md5 of the image that is on it now (`784848ef…` or `0dc46cb1…`, with `head -c 2246368`).
- Extra check after the reboot: `sudo ./stageb.sh check` prints `CHECK tfa build pccif (sip call count 0x500a)` (mdprecheck v2 reads the marker). The r=28/30/31 lines stay as in section 6.
- Way back a.: `dd` `out/mdaes/tee1-mdmpu-mdaes.img` (or `out/tee1-mdmpu.img`). b./c. as written.

**Risks.**
- New EL3 interrupt code. If the FIQ path faulted, it would take down the AP while the modem runs. Mitigations:
  - the SPIs stay disabled until `PCCIF=arm`;
  - the storm and clock guards;
  - no print anywhere on the path.
  
  Boot itself only adds GIC configuration of two disabled SPIs.
- GIC-600 with DS=0: the Group 0 settings can only be written from EL3. That is exactly what the init does, and it was not testable offline.
- Even with the responder, HS2/READY is not promised. Only INIT is known exact. The modem may next ask for MPU or STATIC_FREE work that stock actually performs (EMI MPU regions 3/4/5, freeing memory), and this image only acknowledges it. The history in `tfa_status` will show which commands came.

## 10. Variant `out/mdpccif2/tee1-mdmpu-mdaes-pccif2.img` (run 12 finding; prepared 2026-12-12 ~20:50 Kyiv, not flashed)

| Image | md5 | size | What |
|---|---|---|---|
| `out/mdpccif2/tee1-mdmpu-mdaes-pccif2.img` | `580dd79f5155643f91e1cbcde10d6543` | 2254560 | section 9 **plus** the GICD_CTLR.EnableGrp0 fix, a polled PCCIF service and FIQ diagnostics |
| `out/mdpccif/tee1-mdmpu-mdaes-pccif.img` | `7a839cd8bc359ec980232ff82e60e6c4` | 2250464 | flashed 2026-12-12 (run 12); way back 1 |
| `out/mdaes/tee1-mdmpu-mdaes.img` | `0dc46cb1…` | 2246368 | way back 2 |

**Why.** Run 12 on v1, armed (`armed=1 cfg=1 route_any=1 ccif1_clk=1 arms=1`):
- The modem's INIT sat in `AP_CCIF1` RCHNUM bit 0 (`pc=0/0/1/0 pcd=00300101,…`) for the whole run. The EL3 handler counted nothing (`irq0=0 empty=0 other_g0=0`). The modem asserted at `secpccif_dev.c:170` again.
- There was no CPU hang and no Linux "FIQ without a root handler" panic, so no Group 0 FIQ reached any CPU interface.

**Cause (found in the source after run 12): `GICD_CTLR.EnableGrp0` is never set by our TF-A.**
- `gicv3_distif_init()` clears EnableGrp0/Grp1S/Grp1NS. It then sets back only the groups that `gicv3_secure_spis_config_props()` finds in `interrupt_props`.
- The mt6768 props macro `PLAT_MTK_G1S_IRQ_PROPS(grp)` is empty (`platform_def.h:91`), so no Group 0 bit is ever set.
- Stock writes GICD_CTLR = 0xb7 in its distributor init (0x4ce14b80): EnableGrp0, Grp1NS, Grp1S, ARE_S, ARE_NS, E1NWF.

So our SPIs 198/199 were Group 0, enabled and (with the INIT pending) pending, but the distributor never forwarded any Group 0 interrupt. That fits run 12 exactly. It also means polarity is *not* ruled out by run 12: nothing could be delivered in either polarity.

Everything else matches stock:
- per-interrupt setup (`0x4ce14c20`: Group 0, priority 0, IROUTER 0x80000000, level, SYSIRQ polarity, enable);
- `gicv3_cpuif_enable` on every CPU at boot and on power-on;
- `clear_sec_pol_ctl_en()` (= stock's zeroing of 0x0c53a600..64c, plus GIC_ACAO bit 6);
- SCR_EL3.FIQ routing registered before any NS context is set up.

**What changes vs v1** (`build_mdpccif2.sh`, `pccif2/`, `out/mdpccif2/mdpccif2.patch`; `pccif/` is left as flashed):
- **The fix.** `mt6768_pccif_init()` sets GICD_CTLR EnableGrp0 + E1NWF (stock's bits) and waits for RWP. No other Group 0 interrupt exists, and 198/199 stay disabled until ARM, so this enables nothing by itself. `pccif_groups_ok()` (checked at init, at ARM and before every enable) now also requires EnableGrp0.
- **Storm latch.** A storm trip keeps the SPIs off until the next explicit ARM. The 2 ms POLL calls do not re-enable them; a gated-clock trip still re-arms when the clock is back.
- **Poll-only fallback.** If the GIC config is unusable, ARM answers 2 but still sets "wanted", so POLL works and the FIQ path stays off.
- **Line state.** Each served request records INTID 198's GIC state (enabled/pending/active/group) just before the ack (`line198:` in `tfa_status`). This shows whether the CCIF line reached the GIC even when the poll answers first.

New 0x505 sub 0x100 ops:

| Op | What it does |
|---|---|
| 5 POLL | Serves RCHNUM (ack, AMMS reply, TCHNUM 0) from the SMC path, with the same function and lock as the FIQ path. Refused unless the kernel armed it; nothing is read while the CCIF1_AP clock is gated. |
| 6 GICDIAG | GICD_CTLR, the calling CPU's ICC_IGRPEN0_EL1 / ICC_PMR_EL1 / SCR_EL3[3:0]. For 198/199: enabled, pending, active, group, mode, edge, SYSIRQ polarity, priority. Also IROUTER, AP_CCIF1 CON, ICC_HPPIR0_EL1, RCHNUM. |
| 7 SELFTEST | Software-pend INTID 198 (only when armed with the clock on) or clear it. |
| 8 ROUTE | 1-of-N (stock), or route both SPIs to the calling CPU. |
| 9 COUNTERS2 | polls, served by poll, served by FIQ. The history now records `via=fiq/poll`. |

The SIP call count is 0x500b (v1 0x500a). Everything else is as in v1: silent 0x505 and default SIP case, no runtime console, guards.

**Kernel side** (`ccci_compat_stubs`):
- `tfa_poll_ms=N`, v2 only. A kthread calls POLL every N ms while armed. This module holds the `infra-ccif1-ap` clock on (via the `mediatek,ccci_ccif` node) while it polls, so the poll never meets a gated block.
- At arm on v2 it runs the FIQ self test and logs every step to dmesg: GIC snapshot, software pend with 1-of-N routing, then routed to one CPU. It is skipped unless the snapshot shows `grp0_en=1 cpu_igrpen0=1 scr_el3_fiq=1`: a Group 0 interrupt with SCR_EL3.FIQ = 0 would reach Linux as an unhandled FIQ. The irq0 count it compares is op STATUS a2 >> 32 (fixed after the coordinator's review; COUNTERS a1 is INTID 199). **This is the first time the EL3 FIQ path runs on hardware, at insmod, before the modem starts.** A fixed routing chosen by the self test stays after disarm, until reboot or ROUTE 0.
- `tfa_status` adds `polls/served_by_poll/served_by_fiq` and a decoded `gic` line.
- `stageb.sh`:
  - `PCCIF_POLL_MS` (default 2; 0 = FIQ only as v1);
  - check requires `CHECK tfa build pccif2` when it is > 0;
  - mdprecheck v3 reports `pccif2`.

- **`PCCIF=linux` (fallback, any TF-A, no reflash):** `stage_b/mdpccif.ko` serves AP_CCIF1 from Linux. That block is NO_SEC for the AP in our devapc (`devapc.h:170`). The module holds the `infra-ccif1-ap` clock, polls RCHNUM every `PCCIF_POLL_MS`, and uses the same `amms_proto.h` reply builder. Its only writes are ACK, CHDATA and TCHNUM. `tfa_pccif` stays 0. Status: `/sys/module/mdpccif/parameters/status`, saved as `runs/pccif-linux-*.log`. Use it for AMMS reply experiments that need no EMI MPU work.

**Host tests** (`out/mdpccif2/build.log`, `RESULT mdpccif2_host_tests=PASS`):

| Test | Result |
|---|---|
| 3a amms vectors | PASS |
| 3b base = mdaes payload | PASS |
| 3c image carries the p6 bl31, tee identical | PASS |
| 3d no print reachable from the FIQ, 0x505, unknown-SIP or init paths (31 functions from the 0x505 handler now) | PASS |
| 3e console off, marker 9 → 0x500b | PASS |
| 3f `__BL31_END__` 0x4ce2c000 ≤ 0x4ce4f000 | PASS |
| **3g** `pccif2/hosttest/test_poll.c` | 31 checks PASS |
| **3i** GICD_CTLR fix | props macro empty in the base; v2 source and disassembly write #0x81 to GICD_CTLR — PASS |

3g compiles the real `mt_pccif.c` against stub headers with a fake MMIO and checks:
- POLL is refused before ARM and while gated (nothing read or written);
- it serves run 11b's INIT words `00300101 1a400001 00000002 63156b44` with ack bit 0, reply `00010000 00020103` and one TCHNUM 0 write;
- a second poll does nothing;
- init sets GICD_CTLR bits 0 and 7;
- a storm trip through the real FIQ handler is not undone by polls, only by ARM;
- the FIQ path serves a cmd 2 request;
- with EnableGrp0 cleared, ARM answers 2, the SPIs stay off and poll-only still serves;
- channel 2 is acked only;
- SELFTEST/ROUTE/GICDIAG pack the fields as the kernel decodes them;
- DISARM stops it.

**Flash, checks, way back.** Same as sections 3-6 and 9, with `IMG=../hw_port/modem/tfa/out/mdpccif2/tee1-mdmpu-mdaes-pccif2.img`:
- Size 2254560: 4 KiB more than v1.
- Before the write, the partition must read `7a839cd8…` with `head -c 2250464`. Use the md5 in `out/mdpccif2/MD5SUMS` of the build that is flashed (`580dd79f…`).
- After the reboot, `sudo ./stageb.sh check` prints `CHECK tfa build pccif2 (sip call count 0x500b)`.
- Way back: `dd` `out/mdpccif/tee1-mdmpu-mdaes-pccif.img` (or older). With v1 back, use `PCCIF_POLL_MS=0`, or the module refuses to arm.

**Risks.**
- The poll runs an SMC every 2 ms on whatever CPU the kthread is on, for the length of a run. That is cheap: microseconds, no print, short spinlock.
- The self test enables a real FIQ path at insmod, before the modem starts. If the EL3 handler were broken, this is where it would show, and that is the right place.
- ROUTE to one CPU: if that CPU is later powered down by cpuidle, the GIC wakes it; hotplug of that CPU is not expected during a run.
- The poll reads AP_CCIF1 with its clock held by this module, so it never meets a gated block.
- Still only INIT is known exact. MPU/STATIC_FREE are acknowledged, not performed.
