# Cellular modem (md1) on mainline Linux: scoping

Agent: `modem` (offline). Nothing was run on the phone. No driver was written.
This file is a plan and a list of facts with their sources.

Path shorthand used below:

- `V/` = vendor kernel, `/k/kernel/` in volume `merlin_kernel_src`
- `E/` = `V/drivers/misc/mediatek/eccci/`
- `TFA/` = `/src/boot/tfa/plat/mediatek/mt6768/` in volume `mt6768_radio_src` (the TF-A source the boot chain was built from)
- `M/` = mainline kernel source, `/src/linux/`
- `LOG` = `hw_port/modem/ref/stock_lk_modem_load.log` (stock LK boot log, cut from the `expdb` backup, 210 lines, no identifiers in it)
- `LK65` = open MediaTek LK source for MT6765, https://github.com/moto-penangf/lk-mt6765 (same loader code as our stock LK, see 1.2)

## 0. Bottom line

- Nothing found so far forbids it, but the odds are poor: my first-pass estimate is about 1 in 10 for network registration and 1 in 16 for mobile data (section 6). It is also the largest item in the whole port: about 6,000 to 8,000 lines of new kernel code and 2,000 to 3,000 lines of user space for "data works", written against a closed firmware that gives almost no feedback when it is unhappy.
- Three things the stock boot loader did are now done by nobody: loading the modem image into RAM, pointing the modem's address space at that RAM, and setting memory protection. The first two can be done from the kernel. The third cannot be done at all with the current TF-A. Whether that matters depends on one hardware rule nobody here has measured: can a bus master reach DRAM that no EMI MPU region covers? One read (LC1) and one experiment (X1) answer it. If the answer is no, the modem needs two more region pools in TF-A, the same kind of code TF-A already has for WiFi, and a new `tee1`. Agents may not flash that; it becomes a user decision.
- The modem cannot be brought to "ready" without a working NV file service. The file service is therefore not a late stage; it is stage C, directly after the first handshake.
- The modem has no storage of its own. Every persistent byte goes through a file service on the Linux side. If that service is only ever given a copy, the real NV partitions cannot change. This is the basis of the NV plan in section 5.
- First likely blocker: stage B, the modem does not answer after release from reset, and we have only two status registers and a watchdog interrupt to tell why.
- Status on 2026-12-12: the read-only pre-check ran on the phone. The MPU read does not decide the memory question (experiment X1 does, kit in `x1/`, section 8d). The remap registers are unlocked. The modem power domain is on after every boot with no firmware in it; that is explained and is not a blocker (section 8b). Stage A1 (domain off, remap written and read back, nothing loaded, no lock) is built and tested offline, kit in `stage_a/`, section 8c. Stage B and later need the user's consent and are not built.
- Voice calls are not part of this plan. They need a separate audio and IMS project. The targets are data and SMS.

## 1. Stock architecture

### 1.1 What the modem is

| Fact | Value | Source |
|---|---|---|
| Firmware | `MOLY.LR12A.R3.MP.V98.P114`, platform `MT6768_S00`, built 2022/03/09 | check header at the end of `md1rom` inside `md1img.img` (parsed offline from `device_backups/redmi/mainline_prep_20261211/partitions/md1img.img`); same string in `getprop.txt` `gsm.version.baseband` |
| Generation | 93 (`MD_GENERATION 6293`) | `E/mt6768/ccci_config.h:18` |
| Control transport | CCIF (mailbox plus ring buffers in shared memory) | `E/inc/ccci_hif.h:37-39` (`MD1_NORMAL_HIF = CCIF_HIF_ID`) |
| Network data transport | CLDMA (DMA queues) | `E/inc/ccci_hif.h:38` (`MD1_NET_HIF = CLDMA_HIF_ID`) |
| Memory the modem needs | `mem_size` 0x7E00000 (126 MiB); DSP at offset 0x7000000, size 0xE00000 | check header v6, struct in `V/drivers/misc/mediatek/ccci_util/ccci_util_lib_main.h:286` |
| Sub-images in `md1img` | `md1rom` (0x1596B64 bytes), `md1dsp` (0x69811C), `md1drdi` (0x16E6A0), plus debug and filter blobs that are not loaded into modem RAM | parsed offline; header magic 0x58881688 |
| RIL type | fusion RIL (`c6m_1rild`), `GEN93_USER` | `getprop.txt`: `ro.vendor.mtk_ril_mode`, `ro.vendor.md_apps.load_gencfg` |

Vendor code size (lines): `eccci` 48,146; `ccci_util` 7,120; `ccmni` 2,275; `conn_md` 1,718. Around 60,000 lines in total, tied to about ten vendor frameworks (SPM, clock buffer, PMIC, EMI, SCP IPI, wakelocks, charger, thermal, auxadc, boot-mode).

### 1.2 Who loads the modem: LK, not the kernel

The stock kernel never reads `md1img`. `E/modem_sys1.c:422-499` (`md_cd_start`) prints "modem image ready, bypass load" and goes straight to power-on. Everything before that is done by LK's "load_modem_image v2.0" code. The log of the stock boot (`LOG`) shows it step by step:

1. Reserve memory: `md_mem_usage` 0xAE000000, 256 MiB; `ccci_tag_mem` 0x9FFF0000, 64 KiB; non-cacheable shared memory 0x78000000, 16 MiB; cacheable shared memory (CCB) 0x76000000, 12 MiB. The same four regions are in the stock device tree (`info/stock_running.dtb`, `reserved-memory`).
2. Read `md1img` from eMMC, check the headers. Signature check is off on this unlocked phone: `img_auth_required = 0` three times (`LOG` lines 16, 66, 83).
3. Copy `md1rom` to 0xAE000000, `md1dsp` to 0xB5000000, `md1drdi` to 0xAF596880 (`LOG` lines 19, 70, 87).
4. Program the modem address remap, then lock it. The modem sees its RAM at address 0 and the shared memory at 0x40000000. Registers and values:

   | Register | Address | Stock value | Meaning |
   |---|---|---|---|
   | MD1_BANK0_MAP0..3 | 0x10001300, 304, 308, 30C | 0x00B100AF, 0x00B500B3, 0x00B900B7, 0x00BD00BB | 8 slots of 32 MiB, modem address 0x00000000 upward. Slot value = (physical address >> 24) \| 1, 10 bits, two slots per register |
   | MD1_BANK4_MAP0..3 | 0x10001320, 324, 328, 32C | 0x007B0079, 0x007F007D, 0x00830081, 0x00770085 | 8 slots, modem address 0x40000000 upward. Slot 0 = 0x78000000 (shared memory), slot 7 = 0x76000000 (CCB) |
   | MD_HW_REMAP_LOCK | 0x10001F80 | bit 16 set after programming | write-once lock for MD1 |

   Addresses: disassembly of the stock `lk.img` (Thumb-2 `movw`/`movt` pairs at file offsets 0x1C2BC to 0x1C39A for BANK0 and 0x1D0A0 to 0x1D1AA for BANK4; lock register built at 0x1D1B8 and 0x1D1BE, `r4 = 0x10001F80`, lock bit `orr #0x10000` at 0x1D1F8). Names and field layout: `LK65` `lk/platform/mt6765/ccci_lk_load_img_plat.c:89-109, 111-312`. Values: `LOG`. All three sources agree.
5. Set EMI MPU regions 13 to 24 and 30 for the modem image, DSP, padding, CCB and shared memory (`LOG`, "LK emi_mpu_set_protection" lines; the same regions appear in `info/emi_mpu_config.txt`).
6. Write a tag block to 0x9FFF0000 and the property `ccci,modem_info_v2` into the device tree, so the kernel knows what was loaded where (`V/drivers/misc/mediatek/ccci_util/ccci_util_lib_fo.c:1325-1340`).
7. Add device tree nodes the modem firmware asks about later: `md_attr_node` with `mediatek,md_drdi_rf_set_idx = 2` (selects the RF calibration variant), `radio_md_cfg`, VMODEM setting (`LK65` `lk/dev/md_com/lk_load_md_wrapper.c:105-135`; value 2 read from the stock DTB).
8. Ask ATF to lock the remap. This fails even on stock: "MD_HW_REMAP_LOCKED fail: 0xFFFFFFFF" in `LOG`. So stock ran without that ATF lock.

### 1.3 What the vendor kernel does to start the modem

`E/mt6768/md_sys1_platform.c:1142-1201` (`md_cd_power_on`), then `:1208-1222` (`md_cd_let_md_go`):

1. Clear bits 8 and 9 in topckgen register 0 (modem 26M and 32K clock gates).
2. `md1_pmic_setting_on()`: restores the VMODEM voltage selection only (`V/drivers/misc/mediatek/pmic/mt6358/v1/pmic.c:30-48`).
3. Clock buffer out of flight mode, enable power domain `scp-sys-md1-main`, tell the power budget manager.
4. Open the bus path from AP to modem registers (`md1_pre_access_md_reg`, line 972).
5. Write 0x21 into the low byte of `INFRA_AO_MD_SRCCLKENA` (infracfg_ao + 0xF0C, `E/mt6768/cldma_reg.h:42`).
6. `md1_pll_init` (lines 1023-1091): program the modem PLLs through the modem's own register space (0x20140000, 0x20150000; `E/mt6768/modem_reg_base.h:40,42`).
7. Disable the modem watchdog: write 0x55000030 to 0x200F0100 (`modem_reg_base.h:37`).
8. Release: write 1 to `MD_BOOT_VECTOR_EN`, 0x20000024 (`modem_reg_base.h:27`).

Around the start it also holds Vcore at the highest level (`E/ccci_modem.c:1252-1265`, `md_cd_vcore_config`, `md_sys1_platform.c:1097`).

The kernel does not set the remap and does not set EMI MPU on this platform: `/*#define ENABLE_EMI_PROTECTION*/` in `E/mt6768/ccci_config.h:54`, and there is no remap code under `E/mt6768/`.

### 1.4 Shared memory and transports

- Non-cacheable shared memory (16 MiB at 0x78000000 on stock) is cut into fixed areas by the table `md1_6293_noncacheable_fat`, `E/ccci_modem.c:126-151`: debug areas (first 12 KiB), runtime data (4 KiB at offset 58 KiB), SCP link (32 KiB at 64 KiB), CCB control (4 KiB at 96 KiB), netd, USB, audio (52 KiB at 108 KiB), the CCIF ring buffers ("CCISM_MCU", 721 KiB at 160 KiB) and the exception ring buffers ("CCISM_MCU_EXP", 121 KiB at 881 KiB). Everything fits in the first 1 MiB; the areas after that have size 0 in the table and get their size from LK tags on stock.
- CCIF: two small register blocks, AP side 0x10209000 and modem side 0x1020A000 (stock DTB, node `mdcldma@10014000`), with 512 bytes of SRAM each. Registers: CON 0x00, BUSY 0x04, START 0x08, TCHNUM 0x0C, RCHNUM 0x10, ACK 0x14, CHDATA 0x100 (`E/mt6768/ccif_hif_platform.h:36-56`). Messages travel in ring buffers in shared memory (`E/hif/ccci_ringbuf.c`, 409 lines); a CCIF channel write only says "queue N has data". Driver: `E/hif/ccci_hif_ccif.c`, 1,642 lines.
- CLDMA: register block 0x10014000 and 0x1021B000, interrupt SPI 180. Used only for the network interfaces. Driver: `E/hif/ccci_hif_cldma.c`, 3,385 lines.
- Interrupts (stock DTB): SPI 180 (CLDMA), 164 and 165 (CCIF), 75 (modem watchdog).
- Clocks (stock DTB and `md_sys1_platform.c:52-61`): `scp-sys-md1-main`, `infra-cldma-bclk`, `infra-ccif-ap`, `infra-ccif-md`, and the same pair for ccif1 and ccif2.

### 1.5 Channels and ports

Every message has a 16-byte header with a channel number (`E/inc/ccci_core.h:315-377`). The ones that matter:

| Channel (RX/TX) | Port on stock | Who uses it | Source |
|---|---|---|---|
| 0/1 CONTROL | kernel `ccci_ctrl` | handshake, exception, watchdog messages | `E/port/port_cfg.c:270` |
| 2/3 SYSTEM | kernel `ccci_sys` | small notifications both ways | `port_cfg.c:268` |
| 10/11 UART2 | `/dev/ttyC0` | AT commands, queue 5 | `port_cfg.c:135`, `:46` |
| 14/15 FS | `/dev/ccci_fs` | NV file service, queue 4 | `port_cfg.c:138`, `:45` |
| 32/33 RPC | kernel `ccci_rpc_k` and `/dev/ccci_rpc` | modem asks the AP for GPIO, ADC, EINT, device tree values | `port_cfg.c:186,189` |
| 67/68 STATUS | kernel `ccci_poll` | keep-alive poll | `port_cfg.c:272` |
| 20... CCMNI | `ccmni0..20` | IP packets, on CLDMA | `port_cfg.c:59` |
| PCM | `/dev/ccci_aud` | speech control for calls | `port_cfg.c:129` |

Other ports exist (modem logger, IMS, IPC, shared-memory ports for DHL logging, UDC). None is needed to reach "ready".

### 1.6 Handshake

`E/fsm/ccci_fsm.c:318-464` (`fsm_routine_start`):

1. AP powers the modem on and releases it. Modem state BOOT_WAITING_FOR_HS1.
2. Modem sends `MD_INIT_START_BOOT` with the check ID on the control channel. This is handshake 1 (decoded at `ccci_fsm.c:914-919`). It carries a list of features the modem asks about.
3. AP answers with "runtime data": for each feature either a value or "not supported" (`E/ccci_modem.c:1419` `config_ap_side_feature`, `:1774` `ccci_md_prepare_runtime_data`, sent at `ccci_fsm.c:408`, `E/modem_sys1.c:894`). The feature IDs are in `E/inc/ccci_modem.h:142-180`. For generation 93 four of them are marked "must support": CCIF shared memory, the SCP link memory (two entries) and the modem-to-connsys shared memory.
4. Modem now reads its NV through the FS channel. The state machine notes FS traffic and extends the timeout while it runs (`ccci_fsm.c:429`, events at `:726-731`).
5. Modem sends the second `MD_INIT_START_BOOT` (handshake 2). State READY.

Timeout for the whole boot: 30 s (`E/fsm/ccci_fsm_internal.h:163`).

### 1.7 RPC: what the modem asks the kernel

`E/port/port_rpc.h:21-22` and the 0x4001 to 0x4013 block: GPIO, ADC and EINT lookups, device tree queries (0x400E; this is how the modem learns `md_drdi_rf_set_idx`), SAR table index, AP system properties, card type, and eFuse blowing (0x4011).

- eFuse blowing is compiled out in this kernel: handler under `#ifdef CONFIG_MTK_OTP` (`E/port/port_rpc.c:1083-1105`), and `CONFIG_MTK_OTP` is not set in `merlin_defconfig`.
- The two "secure" operations (0x2001 secure algorithm, 0x2002 get SECRO) have no handler in this kernel at all. So on stock the kernel serves no cryptographic service to the modem.

### 1.8 User-space daemons on stock

| Daemon | Job | Source available? |
|---|---|---|
| `ccci_mdinit` | watches the monitor port, tells the kernel to start or restart the modem, sets properties, starts the other services | closed |
| `ccci_fsd` | NV file service on `/dev/ccci_fs`: the modem sends OPEN, READ, WRITE, SEEK and so on for paths on its virtual drives; the daemon executes them on `/mnt/vendor/nvdata`, `nvcfg`, `protect_f`, `protect_s` (directory names as the Zinwa project in section 3 prepares them for the same daemons; not checked on this phone) | closed. Only two headers of a 2012 version are public (33 operation codes, 0x1001 to 0x1021): https://github.com/andr3jx/MTK6577/blob/master/mediatek/source/external/ccci_fsd/ccci_fsd.h |
| `ccci_rpcd` | user-space part of RPC on newer generations | closed; on our kernel almost all RPC is in the kernel (1.7) |
| `gsm0710muxd` | splits the one AT channel into many | closed; fusion RIL may not use it |
| `mtkfusionrild` and libraries | Android RIL: all AT logic | closed |
| `nvram_daemon`, `nvram-hidl` | AP-side NV (WiFi, BT calibration), restore from the `nvram` partition | closed |
| `volte_imsm_93`, `volte_md_status`, `wfca` | IMS (VoLTE, WiFi calling) | closed |
| modem logger | modem debug log to storage | closed |

What `getprop.txt` proves: `ccci_mdinit` running, `ccci3_mdinit` stopped, `volte_imsm_93` running, `nvram_daemon` stopped. It does not list fsd, rpcd, muxd or rild under any name. That capture came from the crDroid 14 build (`ro.build.version.release 14`), so either the names differ or `ccci_mdinit` runs the file service itself, as it does on the newer platform in section 3. Not resolved. See LC7.

### 1.9 conn_md, SWTP, modem ADC

- `conn_md` (`V/drivers/misc/mediatek/conn_md/`, 1,335 lines in the C files) is a message router inside the kernel between the modem and the connectivity chip. Users register by ID (`conn_md.c:105`), messages are queued and delivered by a kernel thread (`conn_md.c:288`, init at `:548`). The modem side registers two of its tasks through the CCCI IPC port (`E/port/port_ipc.c:467-469`); the connectivity side registers from `wmt_idc.c` (in our WiFi port: `/src/port/connectivity/common/common_main/linux/wmt_idc.c:32`). The traffic is coexistence information: the modem tells WiFi and BT which LTE band and timing it uses so they can avoid each other. Bring-up does not need it. Without it there is no coordination, so 2.4 GHz WiFi and BT may get worse while LTE transmits on a neighbouring band (band 7, 40, 41). It can be added after stage G: the router plus the IPC port is about 1,200 lines.
- SWTP (`E/port/swtp_merlin.c`, 371 lines): reads a GPIO that shows whether an RF test cable is plugged in and tells the modem to change transmit power. Not needed; the modem keeps its default power table.
- Modem ADC and thermal: the modem reads an AP ADC channel number through RPC (stock DTB `md_auxadc`, io-channel 2). A constant answer.

## 2. What changed with U-Boot and mainline TF-A

Boot chain now: BROM, stock preloader, mainline TF-A (in `tee1`), U-Boot (in `lk`), mainline kernel.

| Stock step | Who did it | Now | Consequence |
|---|---|---|---|
| Load `md1rom`, `md1dsp`, `md1drdi` into RAM | LK | nobody | our driver must do it (stage A) |
| Authenticate the image | LK, and skipped on this phone (`img_auth_required = 0`) | nobody | nothing lost. We load only the unmodified stock image, from a backup file |
| Reserve the memory | LK, device tree | nobody; the running DTB reserves only ATF and the WiFi pool | device tree change needed (section 7) |
| Remap registers and lock | LK | nobody | kernel can write them: infracfg_ao is open to the non-secure AP (`TFA/drivers/devapc/devapc.h:120`). Whether they are still unlocked: LC2 |
| EMI MPU regions 13 to 24, 30 | LK | nobody | cannot be set: the MPU registers are read-only for the kernel (`devapc.h:196`, `S_RW_NS_R`) and the TF-A call accepts only regions 26 and 29 (`TFA/drivers/emi_mpu/emi_mpu.c:57-60, 149-157`) |
| EMI MPU region 31 ("AP region", whole DRAM, modem forbidden) | stock kernel (`V/drivers/misc/mediatek/emi/submodule/mpu_v1.c:422-432, 491`; enabled for MT6768 in `emi/mt6768/mt_emi.h:34-35`; permissions in `emi/mt6768/mpu_platform.c:45-52`, domain 1 = FORBIDDEN) | nobody | on stock the modem is locked out of all DRAM by region 31 and let in by the lower-numbered regions 13 to 24. Now neither exists. If uncovered DRAM is open to all masters, the modem simply works without regions, and the price is that a faulty modem can write into Linux memory (stage A limits that with the remap). If uncovered DRAM is closed to non-AP masters, the modem cannot fetch its first instruction. See the note below |
| Tag memory, `ccci,modem_info_v2` | LK | nobody | not needed. Our driver knows its own layout |
| `md_attr_node` and friends | LK | nobody | driver answers the RPC queries from constants taken from the stock DTB |
| Device access rights for the modem bus master | stock ATF | mainline TF-A sets a table (`TFA/drivers/devapc/devapc.c:256-266`) | looks right: modem (domain 1) may use PMIC wrapper (`devapc.h:134`), its sleep controller (`:136`), CCIF modem side (`:169`), AUXADC (`:233`), GPIO (`:124`); it is forbidden on eMMC (`:266`, `:292`) and on the crypto engine (`:131`) |
| SPM firmware | stock ATF with SSPM | TF-A loads the stock PCM itself; SSPM is held in reset (`TFA/bl31_plat_setup.c:102-126`) | the modem's requests for 26M clock, VRF18, DDR and infra are masked in the power table TF-A uses (`TFA/drivers/spm/mt_spm_vcorefs.c:36-93`, all `md_*_mask_b = 0`). Harmless while the AP never sleeps; unknown effect on the modem's own sleep. Open risk for stages F and G |
| SCP (sensor hub) | running | not running | the modem is told an SCP link memory exists ("must support", 1.6). It should not need a live SCP. Unverified |

Note on the EMI MPU default. Evidence that uncovered DRAM is open: an unused region reads as start = end = 0 with permission word 0, and 0 means "no protection" for every domain (stock dump `info/emi_mpu_config.txt`, regions 2 to 4; live log `mainline_boot/logs/05_run2_wifi_scan_ok.full_dmesg.txt:7578,7614` shows regions 26 and 29 as all zero under mainline before the WiFi port set them); and stock needs an explicit region 31 to keep the modem out. Evidence that it is closed: the upstream mt6768-mainline TF-A carries an EL3 handler written only to open two regions for the connectivity chip (`TFA/drivers/emi_mpu/emi_mpu.c:56-60`; the tree is the unmodified upstream commit, `git status` clean), and the WiFi port's comment says the connectivity MCU "can only reach a DRAM range that an EMI MPU region opens for it" (`/src/port/shim/port_emimpu.c:5-6`). Somebody thought it necessary. But no log on disk shows a WiFi start without the regions (`mainline_boot/logs/04_radio_run1.dmesg.txt` is empty; every later run sets them), so neither side is measured. Experiment X1 measures it.

Domain numbers, for reading the dumps: TF-A assigns the modem to EMI domain 1, the connectivity chip to 2, SCP to 3, GPU to 6 (`TFA/drivers/devapc/devapc.c:145-150`); the stock regions also use domain 7 for modem hardware. In the device access table the six columns are AP, modem, SSPM, connectivity, SCP, SPM (`devapc.c:155-161`).

SMC calls the vendor modem code makes, and what mainline TF-A does with them (`TFA/plat_sip_calls.c:27-58`: only EMI MPU, Vcore and SPM argument calls are handled, everything else returns "unknown"):

| Call | Where | Purpose | Now |
|---|---|---|---|
| `MTK_SIP_KERNEL_CCCI_GET_INFO` | `E/mt6768/md_sys1_platform.h:219-220` | register dump for debugging | unknown SMC; not needed |
| `MTK_SIP_KERNEL_CCCI_CONTROL` | `E/fsm/ccci_fsm.c:308` | only for generation 97 and later | not compiled for us |
| SPM `AP_MDSRC_REQ` | `V/drivers/misc/mediatek/base/power/spm/mt6768/mtk_spm_utils.c:85`, called from `md_sys1_platform.c:376-379` | keep the modem clock source on while the AP reads modem registers | TF-A's SPM argument handler knows only the firmware index (`TFA/drivers/spm/mt_spm_vcorefs.c:540`); not served. We keep the modem awake another way or accept failed debug reads |
| EMI MPU set | `V/drivers/misc/mediatek/emi/submodule/mpu_v1.c:212` | region 31 | denied for every region except 26 and 29 |
| "MD_HW_REMAP_LOCKED" | LK | lock remap in ATF | failed on stock too |

So the vendor modem path depends on the secure world for nothing essential. The stock TEE being gone does not block the modem by itself.

## 3. Existing open work

Searches were done with gsearch, zone `modem`. One query returned `captcha` and was not retried; the others worked.

| What | Link | Use for us |
|---|---|---|
| Zinwa Q25 Linux (MT6789, modem generation 97, Linux 7.3). Vendor 5.10 `eccci`, `ccci_util`, `ccmni`, `conn_md`, clock buffer and SCP code ported as out-of-tree modules (about 2 MB of eccci source). LTE data and SMS over IMS work; voice does not. | https://github.com/wolf109909/zinwa-q25-linux (read: `docs/telephony.md`, `docs/kernel.md`, `packages/modemmanager-q25/README.md`, `rootfs/usr/lib/q25/q25-android-setup`, the systemd units, `rootfs/etc/fstab`) | The only working example found of a MediaTek internal modem on a near-mainline kernel. Three lessons: (1) it keeps stock LK, so the loader problem of our section 2 does not exist there; (2) it still runs the closed `ccci_mdinit` and `ccci_rpcd` from the read-only `super` partition inside a small Android-like root, with a property shim; (3) its fstab mounts the real `nvdata`, `nvcfg`, `protect1`, `protect2`, `persist` read-write for those daemons. Point 3 is exactly what our rules forbid. |
| Same repo: ModemManager 1.24.2 plugin `mtk-ccci` | `packages/modemmanager-q25/` | Directly reusable idea for stages F and G: AT on one port, data bearer with `+EAPNACT`, interface chosen from the `+EIF` report, attach APN must be set before registration, cold start is `CFUN=0` and the plugin moves it to `CFUN=4` (SIM on, RF off). Written for generation 97 firmware; the AT dialect of our generation 93 firmware must be checked command by command. |
| MediaTek LK source with the complete modem loader (MT6765) | https://github.com/moto-penangf/lk-mt6765 : `lk/platform/common/md/ccci_ld_md_core.c`, `ccci_ld_md_ass.c`, `ccci_ld_md_padding.c`, `ccci_ld_md_sec.c`, `ccci_ld_md_tag_dt.c`, `lk/platform/mt6765/ccci_lk_load_img_plat.c`, `lk/platform/mt6765/dummy_ap.c` | Reference for stage A (image placement, remap, MPU table) and stage B: `dummy_ap.c` is a self-contained 710-line program that powers and releases the modem from LK with no kernel, including PLL init and bus protection. |
| Same loader for MT6797 | https://github.com/dguidipc/gemini-lk | second reference, same code |
| Old `ccci_fsd` headers | https://github.com/andr3jx/MTK6577/tree/master/mediatek/source/external/ccci_fsd | operation codes and error codes of the FS protocol. Headers only, no daemon source, and 10 years older than our firmware |
| Mainline `t7xx` driver (MediaTek 5G M.2 modem over PCIe), 10,035 lines | `M/drivers/net/wwan/t7xx/` | Same protocol family written to mainline standards: handshake with feature query (`t7xx_modem_ops.c`), state machine (`t7xx_state_monitor.c`), port proxy, CLDMA queues (`t7xx_hif_cldma.c`, 1,365 lines), WWAN AT port and network device. Not usable as it is (PCIe, generation 98, different CLDMA register layout), but the best model for structure and for the stage G network path. |
| MT6768 mainline notes for the sister phone (Redmi 9) | https://github.com/hataketsu/mt6768-mainline-notes | confirms the memory map LK hands over (256 MiB "ccci" block at 0xAE000000) and states the modem is "not done" |
| `mt6768-mainline` organisation (our TF-A and U-Boot source) | https://github.com/mt6768-mainline | repositories: u-boot, linux, arm-trusted-firmware, connsys, alsa-ucm-conf. No modem repository |
| Gemini PDA hardware table | https://github.com/bsg100/gemini-linux/blob/main/hardware.md | lists the modem as "not upstreamed, defer" |

Found nothing for:

- an open replacement for `ccci_fsd` or `ccci_mdinit` for generation 93 (queries: `"ccci_mdinit" source "ccci_fsd" open source replacement OR reimplementation linux`; `"ccci_fsd" source code github "FS_CCCI_OP_CMPT_READ" OR "FS_CCCI_OP_GETFILESIZE"`, which returned only the MT6577 headers);
- oFono or upstream ModemManager support for CCCI modems (queries: `ofono OR ModemManager MediaTek CCCI "ttyC0" plugin mainline phone`; `ofono mtkmodem driver ubuntu touch MediaTek rild socket "mtk.c" plugin`; both empty);
- any phone with a MediaTek internal modem working on postmarketOS mainline (`mt6735 OR mt6765 OR mt6797 mainline linux modem "ccci" postmarketOS wiki working calls`: empty; `mainline linux MediaTek internal modem CCCI driver port`: nothing relevant);
- a second public source for the MT6768 remap register addresses (the captcha hit this query; the addresses were then confirmed from the stock `lk.img` instead).

## 4. Two ways to build it

| | A. Own small driver | B. Port the vendor stack |
|---|---|---|
| Kernel code | 6,000 to 8,000 new lines, wire formats copied from vendor source (GPL-2.0) | about 60,000 lines forward-ported from 4.14 to 7.4, plus stubs for ten vendor frameworks |
| User space | own file service and a thin start script; ModemManager with a plugin | stock `ccci_mdinit` (and whatever it starts) in an Android-like root |
| Needs `super` with stock vendor files | no | yes. There is no backup of `super`, and whether it is intact on the phone is unknown (LC7) |
| NV isolation | we wrote the only program that touches NV files; it can be confined exactly | a closed daemon touches NV; it can be given copies by mount tricks, but we cannot read what else it does |
| Main unknown | FS protocol details for this firmware | volume of porting work; hidden dependencies of the closed daemons |

Recommendation: A. Reasons: the NV rule is far easier to prove with our own file service; `super` may not exist; and the stock loader path is gone anyway, so even B needs new code for stage A. If LC7 shows the stock daemons are still on the phone, use them as study objects (strings and disassembly of the file service to get the operation table), not as running parts.

## 5. Keeping the modem away from the real NV partitions

Partitions concerned (from `info/partitions.txt`): `nvcfg` p11, `nvdata` p12, `persist` p13, `protect1` p15, `protect2` p16, `proinfo` p19, `nvram` p22.

Independent barriers, each sufficient against a different failure:

1. The modem has no path to storage. It has no flash of its own, and its bus master is forbidden on both eMMC controller entries in the TF-A access table (`TFA/drivers/devapc/devapc.h:266` `PERISYS_MSDC0` and `:292` `NORTH_MSDC0`, column d1 = FORBID). Everything it stores goes through channel 14/15 to a Linux process.
2. The kernel driver never opens a block device. The modem image comes from files in `/lib/firmware`, cut offline from the backup `md1img.img` (md5 in `MD5SUMS` of the same backup). The FS channel is passed to user space untouched.
3. The file service works on a directory tree, not on partitions. Source: the backup set `mainline_prep_20261211` (the newest, with `MD5SUMS`, and the same set the modem image is taken from, so firmware and NV belong together). Preparation, done once by the orchestrator on the Mac or on the phone: loop-mount copies of the four images read-only, copy the files out to `/var/lib/modem-nv/{nvdata,nvcfg,protect_f,protect_s}`, keep a pristine tarball and checksum list next to it. The service resolves every modem path inside that directory and rejects `..`. A drive letter or path it does not know is logged and served from an empty writable directory of its own; the Zinwa setup prepares more than four places for the same daemons (`data/vendor/mdlpm`, `ccci_cfg`, `data/vendor_de/md`), so more drives than four are likely.
4. The file service runs as its own unprivileged user under systemd with `ProtectSystem=strict`, `ReadWritePaths=/var/lib/modem-nv`, `DevicePolicy=closed`, `DeviceAllow=/dev/<fs port> rw`. It cannot open `/dev/mmcblk0p*` even if it tried.
5. The real partitions are never mounted, not even read-only (no fstab entry, no automount), and are set read-only at block level at boot: a udev rule or early unit running `blockdev --setro` on the seven partitions by label. This stops accidental writes by any process including root. Root can undo it on purpose, so it is a seat belt, not a lock.
6. Dangerous operations are refused in code: FS operations OTP_WRITE and OTP_LOCK (0x101D, 0x1020 in the public header) return "unsupported"; RPC eFuse blowing (0x4011) is not implemented, as in the stock kernel. The FS operation RESTORE (0x1021) is refused and recorded. Any restore request, and any sign that the modem rebuilt NV files from defaults (mass rewrite of the calibration directory), is a tripwire: it sets a flag file that blocks stage F until a person has looked.
7. After every modem session the tree is compared with the pristine copy and the changed files are listed. A read-only hash of the real partitions before the first session and after the last proves they did not change.

What a copy does not protect against:

- The modem may reject or reset its NV if something does not match (for example a file our service fails to serve). It then runs with default calibration and an empty or default IMEI. Transmitting in that state is the real risk, and it is why stage F has a hard gate: the IMEI the modem reports must match the user's record, and the file service log must show the calibration files were read without error.
- The copy drifts from the real partitions over time (the modem writes network state back). We never sync back. If the phone is ever returned to Android, Android sees the old, untouched NV. That is the intended result.
- Not verified: that the four images are plain ext4 with unencrypted file names. The rules forbid opening them here. First step of stage C is `file -s` on each copy.

Optional stronger lock, user decision only: eMMC power-on write protection for the NV address ranges. It lasts until the next power cycle and cannot be undone by software before that. It works on write-protect groups, which may be larger than the partitions, so neighbours must be checked first. Not needed for the plan.

## 6. Staged plan

Sizes are for path A. "Proof" is what must be observed on the phone before the stage counts as done.

Consent marks:

- **[MODEM ON]** the modem firmware runs. RF is expected to stay off, because nothing sends it a "radio on" command, and the newer firmware in section 3 starts in `CFUN=0`. This is not proven for our firmware. The user must agree before the first such stage, and the SIM stays out.
- **[TRANSMITS]** deliberate RF transmission. Separate, explicit consent.

### Stage A. Memory, remap, images. No modem firmware runs.

Stage A is split, because the first half is built and needs nobody's consent, and the second half only makes sense together with stage B.

**A1. Built, kit in `stage_a/` (section 8c).** No consent needed.

- Device tree overlay with the two `no-map` reservations (192 MiB of RAM).
- Module `mdstagea.ko`: switches the MD1 power domain off (it is on after every boot, section 8b), programs the eight remap registers to the stock values, reads them back, stops. The modem stays off, isolated and in reset. Nothing is loaded. The lock bit is not set, so a reboot puts everything back.
- Proof: `STAGE_A VERDICT: OK`, `STAGE_A STATE: domain=off remap=stock lock=clear`; after a reboot the pre-check shows the values of 2026-12-12 again.
- Risk: low. It may show that WiFi depends on the modem domain (not expected; the script reports a drop; USB is the way back in, a reboot restores it).

**A2. Not built. Belongs to the preparation of stage B.**

- Module part that loads `md1rom`, `md1dsp`, `md1drdi` with `request_firmware`, parses the check header, places them as LK did, clears the rest, builds the shared-memory layout table. Offline script that cuts the three files from the backup `md1img.img`. About 600 lines of kernel code, 100 lines of script.
- Remap values for a modem that runs: not the stock ones unless the MPU protects Linux. The stock values hand the modem 256 MiB at 0xAE000000 to 0xBDFFFFFF and 0x76000000 to 0x87FFFFFF, far more than the two reserved blocks; on stock the EMI MPU (regions 13 to 24, 30, 31) kept the modem inside its blocks. Without those regions the rule is: point all 8 slots of BANK0 into the reserved modem block and all 8 slots of BANK4 into the reserved shared block (unused slots repeat a used one). Then no modem address in those two windows reaches Linux memory. BANK1 (0x10001310 to 0x1000131C) is not programmed by stock and reads 0 (pre-check).
- The lock bit: set only at the start of stage B, never in A1.
- Proof for A2: checksum of the reserved memory equals checksum of the three files at the expected offsets. The modem power domain is still off.

### Stage B. Power-on, CCIF, handshake 1. **[MODEM ON]**

- Work: port of the power sequence in 1.3 (compare with `dummy_ap.c` in `LK65`); CCIF interrupt handling and ring buffers; control channel; state machine up to handshake 1; runtime data reply; watchdog interrupt; a "stop" that powers the domain off and is called on every error; a small exception decoder so that a modem assert gives file and line.
- Size: about 3,000 lines (power 350, CCIF and ring buffer 1,200, control port, state machine and runtime data 900, exception decode 300, debug 250).
- Unknowns: clock and power details nobody sets now (26M clock buffer for the modem, Vcore level, bus protection bits); what the modem does when the SCP link is declared but SCP is dead; whether the mainline MD1 power domain (`M/drivers/pmdomain/mediatek/mt6768-pm-domains.h:35-51`) is complete.
- All of the registers below are read by the module itself, with the power domain and clocks held, never with devmem from a shell: the modem register space (0x2000xxxx) and the CCIF blocks are gated, and a gated read hangs this SoC.
- Proof, in order: MD1 domain shows on; the boot status registers at 0x1020E300 and 0x1020E304 (`E/mt6768/modem_reg_base.h:123-125`) change after release; no watchdog interrupt within 30 s; a message with the handshake-1 ID arrives on channel 0; after our reply the modem sends FS requests on channel 14 (they will go unanswered at this stage, and that is the expected end of stage B).
- This is the most likely place to get stuck. If the modem never sends handshake 1, the only evidence is those two registers, the watchdog, the 512 bytes of CCIF SRAM, and the EMI MPU violation status (the vendor decodes master, region, domain and address from `EMI_MPUS` and `EMI_MPUT`, `V/drivers/misc/mediatek/emi/submodule/mpu_v1.c:110-121`; the AP may read that block under mainline TF-A, `TFA/drivers/devapc/devapc.h:186`, and the pre-check kit has an opt-in pass for it). Budget many attempts.

### Stage C. NV file service on the copy, handshake 2. **[MODEM ON]**

- Work: character device for the FS channel (or a generic "raw port" device reused for AT later); the user-space file service of section 5; start with a tracing version that logs every request and answers the known operations.
- Size: 250 lines kernel, 1,000 to 1,500 lines user space.
- Unknowns: the exact request layout and the operation set of this firmware. Public information is the 2012 header; the vendor kernel only passes the bytes through. If the stock daemon binary is available (LC7), disassembling it removes this unknown.
- Proof: state READY (handshake 2 received); file service log shows the calibration and IMEI files opened and read with success; list of files the modem wrote into the copy; hashes of the real partitions unchanged.

### Stage D. AT channel and RPC. **[MODEM ON]**

- Work: tty for channel 10/11; kernel RPC answers (GPIO, ADC, EINT, device tree queries) from a constant table built from the stock DTB; system-message and status-poll ports.
- Size: about 1,000 lines (tty 300, RPC 500, the rest 200). RPC may be needed already for stage C; then it moves forward.
- Proof: `AT` answers `OK`; `AT+CGMR` returns `MOLY.LR12A.R3.MP.V98.P114`; `AT+CFUN?` shows RF off. The IMEI query is run by a script that prints only "match" or "mismatch" against the user's record; the number itself is not logged.
- An allow-list on the AT port is part of this stage: until stage F is approved, commands that switch RF on (`+CFUN=1`, `+EFUN` with a non-zero value, `+COPS`, dial) are refused by our own tool.

### Stage E. SIM detection. **[MODEM ON]**, SIM inserted for the first time

- Work: pin modes for the SIM lines and the hot-plug pins (GPIO46/47, modem EINT function, already referenced in the running DTB), VSIM regulators left to the modem, hot-plug answers in RPC.
- Size: 100 to 300 lines plus device tree.
- Unknowns: whether the preloader already set the SIM pin modes (LC5); whether Linux switches VSIM1/VSIM2 off behind the modem's back (LC4).
- Before the SIM goes in: power the modem off and on again (cold start), repeat stage D's `AT+CFUN?`, and see RF off again. One reading is not enough to call it the firmware's start state.
- Proof: `AT+CFUN=4` then `AT+CPIN?` answers `READY` or `SIM PIN`. The SIM is read; nothing is transmitted in mode 4 (assumed from standard behaviour, not measured).

### Stage F. Registration. **[TRANSMITS]**

- Gate before starting: user consent; IMEI match from stage D; calibration files read (stage C log); user confirms the SIM and the operator.
- Work: `AT+EFUN=1` or `AT+CFUN=1`, attach APN. Whatever the RF path needs from the AP side: clock buffer, RF LDOs (VRF12, VRF18, VFE28), SPM masks.
- Size: 0 to 500 lines. The size is small; the uncertainty is not. If the modem finds no network there is no public tool to say why; the modem's own log system is a large closed subsystem.
- Proof: `+CREG` or `+CEREG` state 1; operator name; signal report.

### Stage G. Data. **[TRANSMITS]**

- Work: CLDMA queues (vendor 3,385 lines; mainline `t7xx_hif_cldma.c` shows it can be 1,400); network device (vendor `ccmni` 2,275 lines; a plain netdev is about 500); bearer setup over AT; ModemManager plugin adapted from section 3.
- Size: 2,500 to 3,000 lines kernel, 500 to 1,000 lines user space.
- Proof: IP address on the interface, ping, a download of some hundred megabytes without a modem exception.

### Stage H. SMS, then voice

- SMS in PDU mode over the AT port: no extra kernel code once F works. Small.
- Voice: needs the speech control port, the modem PCM path in the audio driver, and for VoLTE the IMS stack, all closed on stock. The Zinwa project has data and SMS but no voice. Treat as a separate project with low odds.

### My estimate of the odds (judgement, not measurement)

These assume LC1, X1 and LC2 come out well. A 90 %. B 55 %. C 65 % once B works. D 85 %. E 70 %. F 50 %. G 65 %. Voice under 15 %. Multiplied through: about 10 % for registration (stage F) and about 6 % for mobile data (stage G), one chance in sixteen. The stages are not independent; a working stage B removes much of the doubt about the rest, so revise after B. Even so, the honest first-pass answer is that data is more likely to fail than to work.

### What would make it infeasible under the current rules

- LC1 shows an MPU region that covers the usable DRAM and denies the modem, or X1 shows that uncovered DRAM is closed to non-AP masters. Either way the modem needs MPU regions that only EL3 can set, and the current TF-A refuses all but regions 26 and 29. The fix is the same kind of change upstream already made for WiFi: two more pools in `TFA/drivers/emi_mpu/emi_mpu.c` with modem permissions. It is small, but it means a new TF-A in `tee1`, which agents may not flash. With the user's decision to allow it, this is a delay, not the end.
- LC2 shows the remap already locked with wrong values, or not writable from the kernel. Same remedy, same prohibition (or U-Boot, which is `lk`).
- The firmware asserts during boot on a service only the stock secure world or SSPM gave, and it cannot be stubbed.
- The NV files are bound to something our side cannot provide, so the modem always falls back to default IMEI and calibration. Then stages A to E still work, but stage F must not be run.

## 7. Kernel and device tree needs (for the orchestrator; I changed nothing)

Config. Stages A to F need no new kernel option if the driver is an out-of-tree module using a misc device and a tty. Checked in `/src/out/linux-srv/.config`: `MTK_SCPSYS_PM_DOMAINS`, `MTK_PMIC_WRAP`, `REGULATOR_MT6358`, `DEVMEM` are set. Not set and optional:

- `CONFIG_WWAN=m` if the AT port and network device should use the WWAN framework (nicer for ModemManager). Not required.
- `CONFIG_PPP`, `CONFIG_N_GSM`: not needed.
- CMA (32 MiB) plays no part; the modem memory is a fixed reservation.

Device tree changes, to be made in `mainline_boot` by the orchestrator:

1. `reserved-memory`, `no-map`, two blocks, 192 MiB in total:
   - modem block, 128 MiB, 0xAE000000 to 0xB5FFFFFF (four 32 MiB remap slots; covers `mem_size` 0x7E00000 including the DSP at 0xB5000000);
   - shared block, 64 MiB, 0x76000000 to 0x79FFFFFF (two remap slots: CCB 12 MiB at 0x76000000, shared memory 16 MiB at 0x78000000).

   Whole slots are reserved so that every remap slot points at reserved memory. The stock addresses keep `LOG` usable as a reference; any 32 MiB-aligned address would work, and the shared block could shrink to one slot if CCB is dropped (it is only used for modem logging).
2. A modem node: `reg` 0x10014000, 0x1021B000, 0x10209000, 0x1020A000; interrupts SPI 180, 164, 165, 75; clocks `CLK_INFRA_CCIF_AP`, `CLK_INFRA_CCIF_MD`, `CLK_INFRA_CLDMA_BCLK`; power domain MD1 (`mt6768.dtsi:1519`); resets for CCIF and CLDMA from infracfg; syscon handles to infracfg_ao and topckgen. All of these exist in mainline (`M/drivers/clk/mediatek/clk-mt6768-infracfg.c`).
3. Regulators: in the running DTB `vmodem`, `vsram_others`, `vcore`, `vxo22` are always-on; `vrf12`, `vrf18`, `vfe28`, `vsim1`, `vsim2` are not. Linux switches off unused regulators after boot, and the modem expects to own these five. Either mark the three RF rails always-on and keep Linux from managing the two SIM rails, or boot with `regulator_ignore_unused` while testing. Decide after LC4.

## 8. Live checks needed (read-only), and one experiment

LC1 and LC2 are packaged as a kit in `hw_port/modem/precheck/` (LC3 and LC6 are folded into it):

- `out/mdprecheck.ko`: module built against `/src/out/linux-srv` (`build.sh`, evidence in `out/build.log`), signed with that build tree's module key; `out/mdprecheck.unsigned.ko` is the same without the signature. Either way it is an out-of-tree module like the WiFi and camera ones. At load it reads and prints, then fails with `ENODEV` on purpose, so it never stays loaded. It issues only the TF-A read call (operation 2) and reads two always-clocked blocks, infracfg_ao and SPM. It contains no register write. The reasons each read is safe are in the header of `mdprecheck.c`.
- `precheck.sh`: run as root on the phone next to the `.ko`: `sudo ./precheck.sh`. It checks the module against `uname -r`, loads it once, copies only this run's `mdprecheck:` lines out of dmesg into `mdprecheck-<tag>.txt`, and prints a verdict table (value now, stock value, meaning) that is also saved as `mdprecheck-<tag>.txt.verdict.txt`. `./precheck.sh --parse <file>` repeats the verdict from a saved file anywhere.
- `--with-emi-vio` adds a second, opt-in load that reads the EMI MPU violation status in CEN_EMI (0x10219000). Access is allowed for the AP (`TFA/drivers/devapc/devapc.h:186`) and the vendor kernel reads it with no clock handling, but nothing has read that block under the mainline boot chain yet. Leave it off for the first run.
- Tested offline only (`tests/run_tests.sh`, log in `tests/out/test.log`): the module's decode against the 13 regions in the stock LK log; the script against 13 generated result files (14 cases) including refused, truncated and lost-line cases; the collection path with stand-ins for `insmod` and `dmesg`. The module has not run on the phone.
- X1 is not in the kit.

The two entries below describe what the kit reads.

LC1. EMI MPU state under the mainline boot chain. Through TF-A, which is safe against bus hangs: SMC 0xC200050B (`MTK_SIP_EMIDBG_CONTROL`, function 0x50B, `/src/boot/tfa/plat/mediatek/include/mtk_sip_def.h:18`), `a1 = 2` (read), `a2 = 0, 1, 2` (start, end, permissions), `a3 = region 0..31`, `a4 = group 0..1` (`TFA/drivers/emi_mpu/emi_mpu.c:111-134, 209-235`). The WiFi port already has this exact read helper (`port_emimpu_read` in `/src/port/shim/port_emimpu.c:48`); a loop over 32 regions and 2 groups printing to dmesg is ten lines. Wanted: start, end and both permission words for all 32 regions. The stock dump for comparison is `info/emi_mpu_config.txt` (it stops at region 24). What to look for: any region that covers the two planned blocks, and its permission for domain 1 (modem, bits 5:3 of permission word 0) and domain 7 (modem hardware, bits 23:21); 0 = open, 5 = forbidden.

LC2. Remap registers, plus `INFRA_AO_MD_SRCCLKENA` (0x10001F0C, step 5 in 1.3) as the last address. All in infracfg_ao, which is always clocked and used by the kernel as a syscon:

```
for a in 0x10001300 0x10001304 0x10001308 0x1000130C 0x10001310 0x10001314 0x10001318 0x1000131C \
         0x10001320 0x10001324 0x10001328 0x1000132C 0x10001F80 0x10001F0C; do
  printf '%s ' $a; busybox devmem $a 32; done
```

Wanted: lock bit 16 of 0x10001F80 clear; the reset values of BANK0, BANK1, BANK4.

LC3. Modem power state:

```
grep -i -A3 'md' /sys/kernel/debug/pm_genpd/pm_genpd_summary
```

LC4. Regulators the modem owns:

```
grep -E 'vmodem|vsram_others|vcore|vxo22|vrf12|vrf18|vfe28|vsim1|vsim2' /sys/kernel/debug/regulator/regulator_summary
cat /proc/cmdline | tr ' ' '\n' | grep -E 'ignore_unused'
```

There is no stock reference for these: `info/regulator_summary.txt` in the backup holds only an error message (debugfs was not mounted when it was taken).

LC5. Pin modes, saved to a file for comparison with the stock table:

```
cat /sys/kernel/debug/pinctrl/*/pinmux-pins > /root/pinmux-mainline.txt
```

LC6. Free memory at the planned addresses:

```
grep -E 'reserved|System RAM' /proc/iomem
```

Wanted: 0x76000000 to 0x79FFFFFF and 0xAE000000 to 0xB5FFFFFF are plain System RAM today, with nothing reserved inside.

LC7. Is the Android `super` partition still there, and does it hold the stock vendor files:

```
ls -l /dev/disk/by-partlabel/super
dd if=/dev/disk/by-partlabel/super bs=4096 skip=3 count=16 2>/dev/null | strings | grep -E '^(system|vendor|product|odm)'
```

Reading only. If `vendor` is listed, a later read-only loop mount of that slice and `ls vendor/bin | grep -E 'ccci|fsd|rpcd|muxd|ril'` tells which daemons exist.

LC8. Hashes of the real NV partitions before stage B and after each session, to prove they are untouched (prints hashes only):

```
for p in nvcfg nvdata persist protect1 protect2 proinfo nvram; do sha256sum /dev/disk/by-partlabel/$p; done
```

### 8a. Decision table for the pre-check

`precheck.sh` prints the row that applies. Verdicts fail closed: missing or refused data is never a GO, and LC1 alone never gives a GO for memory protection.

| Row | Outcome | Next step | Consent needed |
|---|---|---|---|
| D1 | Data incomplete: TF-A refuses the read call, fewer than 32 regions, lines lost, or a register missing | Nothing is decided. Fix the collection and run again. If TF-A answers -1 to function 0x50B, the TF-A on the phone is not the one in `/src/boot/tfa`; report that | none |
| D2 | LC1 BLOCKED: an existing region restricts a planned block for the AP, the modem (domain 1) or modem hardware (domain 7) | First try other addresses offline: `MD_BLOCK=0x...:0x08000000 SH_BLOCK=0x...:0x04000000 ./precheck.sh --parse <file>`. Any 32 MiB-aligned free RAM will do. If a block can be placed clear of all regions, continue with D3. If the region covers all DRAM, TF-A must open lower-numbered regions for the modem: new `tee1` | new `tee1`: **user** |
| D3 | LC1 not blocked (the expected case: LK's regions 13 to 24 and 30 and the kernel's region 31 are absent and nothing else touches the blocks) | The read cannot tell whether uncovered DRAM is reachable by the modem. Run experiment X1. X1 open: stage A. X1 closed: TF-A needs two more pools (one region per block, AP, domain 1 and domain 7 open), next to the two it has for WiFi: new `tee1`. To tell "the MPU denied it" from "WiFi failed for another reason", run `precheck.sh --with-emi-vio` once before X1 (baseline) and once right after: a newly latched violation for domain 2 is the MPU speaking | X1: none from the user, but it can drop WiFi, so the orchestrator schedules it. New `tee1`: **user** |
| D4 | LC2 GO: remap lock bit clear and modem power domain off | Stage A1 may program the remap (`stage_a/stagea.sh remap`). No modem firmware runs. That the registers accept the write is proven there, not here | none |
| D5 | Remap lock bit set | Stop and report. If the values equal the stock mapping, the plan can only use the stock addresses and cannot alias unused slots. Otherwise nothing the kernel does helps; whatever locks it runs earlier in boot | boot chain change: **user** |
| D6 | Modem power domain on, `MD1_PWR_CON` = 0x0000000d, remap lock clear. **This is the measured state (run of 2026-12-12) and the normal one after every boot of our chain** (section 8b) | Not a blocker. No firmware runs in it and stock LK programs the remap in exactly this state. Stage A1 begins with the power-down: `stage_a/stagea.sh check`, then `poweroff`, then `remap` (or `all`). The pre-check now prints LC2 GO for this case | none |
| D6x | Modem power domain on in any other state (`MD1_PWR_CON` not 0x0000000d) | Stop and report: something has touched the domain since boot. `mdstagea` refuses to write in this case | none yet |
| D7 | A planned block is not plain System RAM, or has reserved entries inside | Choose other addresses and repeat the what-if of D2 | none |

Stage A1 (power-down, remap write, read-back; section 8c) may run as soon as D4 or D6 holds: it starts no firmware and does not depend on X1. X1 (section 8d) decides something else: whether stage B can start under the present TF-A ("open") or needs a new `tee1` first ("closed"). The consents of section 6 apply unchanged: stage B starts modem firmware (**user consent**), stage F transmits (**separate user consent**).

### 8b. Why the modem domain is on (row D6), what state the modem is in, and how to switch it off

Measured on 2026-12-12 (`precheck/test_runs/mdprecheck-1797032393p6467.txt`): `PWR_STATUS` and `PWR_STATUS_2ND` bit 0 = 1, `MD1_PWR_CON` = 0x0000000d (reset released, not isolated, both power switches on, clock not gated, SRAM powered), `MD_EXTRA_PWR_CON` bit 0 = 0, bus protection bits 3, 4, 7 and bit 6 of the second register all 0, remap all 0, lock 0, `MD_SRCCLKENA` = 0x01006311.

**Who leaves it on.**

- It is on before Linux does anything. The kernel says so in every boot log we have: `mtk-power-controller ... power-domain@0: A default off power domain has been ON` at 0.12 s (`mainline_boot/logs/01_first_boot_plain_dtb.dmesg.txt:3586`, same line in nine later logs; printed by `M/drivers/pmdomain/mediatek/mtk-pm-domains.c:988-998`; domain 0 is MD1, `include/dt-bindings/power/mediatek,mt6768-power-controller.h:6`). Verified.
- Linux does not switch it off. MD1 carries `MTK_SCPD_KEEP_DEFAULT_OFF`: the driver registers it as off (`mtk-pm-domains.c:1006-1007`), skips it when it powers the other domains at probe (`:1459-1460`) and skips it in its cleanup path as well (`:1093-1101`). So genpd shows `md1 off-0` while the hardware is on, and `pd_ignore_unused` is not the reason. Verified by reading the code.
- U-Boot does not touch it: its driver has the MD1 table entry (`/src/boot/u-boot/drivers/power/domain/mt6768-power-domain.c:61-69`) but powers a domain only when a device asks, and its device tree has consumers for MM and MFG only (`arch/arm/dts/mt6768.dtsi:1685, 2000`). TF-A does not touch it: `MD1_PWR_CON` is only defined (`TFA/drivers/spm/spm.h:151`), never written. Verified by search.
- The stock preloader, which we still run, does not switch it on either, as far as its code shows: no instruction in `preloader_boot0_v13.bin` forms the address 0x10006320 (searched as a literal, as a `movw`/`movt` pair and as base + 0x320). The only power-domain routine in it is for the display domain (literal 0x1000630C at file offset 0x2d4e4). So the domain is on from reset, or the boot ROM switches it on. Assumed: a negative search, not a proof.
- On stock, LK switched it off in every boot that went on to a kernel, and the vendor kernel switched it on again when it started the modem. `md_power_down` at offset 0x16308 of this phone's `lk.img` (`ref/lk_md_power_down.dis`): it checks an eFuse bit ("md1 effused"), calls the power-domain routine at 0x15fec with "down" (`ref/lk_md1_mtcmos.dis`), gates the modem clock (topckgen 0x10000000 |= 0x300), clears the low byte of `MD_SRCCLKENA` and prints it. The stock log has that print, `[ccci-off]src clk ena = 0x1006300`, in all three boots that end in "jump to linux kernel": power-off charging (LK boot mode 8), normal (mode 0) and recovery (mode 2); extract in `ref/stock_lk_md_power.log`, lines 62201, 70290, 85444. The three boots without it (lines 57086, 59493, 82940) stayed in LK's fastboot mode and never started a kernel. The vendor kernel's power-on begins with reset low (`V/drivers/clk/mediatek/clk-mt6768-pg.c:1000`, called from `E/mt6768/md_sys1_platform.c:1166`). Verified in the disassembly and the log.
- Our chain has U-Boot in place of LK and no modem driver. Nothing runs either of those two paths. The value 0x01006311 fits: LK would have left the low byte at 0x00, the vendor kernel at 0x21 (`md_sys1_platform.c:1180-1183`); 0x11 is what nobody has written.

**What the modem is doing in this state.** Nothing that executes firmware. Reasons, in order of weight:

1. There is no firmware. Nothing has loaded an image into RAM, and the remap registers are 0, so the modem has no AP memory behind its address space at all. Verified (pre-check).
2. The vendor start sequence shows the core waits after reset release. `md_cd_power_on` ends with the domain in exactly this state (`clk-mt6768-pg.c:998-1032` leaves `MD1_PWR_CON` = 0xd), and then still sets the clock request, runs the PLL setup (`md_sys1_platform.c:1023-1091`) and disables the modem watchdog. Only `md_cd_let_md_go` (`:1208-1222`) starts the core, by writing 1 to the boot slave enable register in the modem's own block (`MD_BOOT_VECTOR_EN` 0x20000024, `E/mt6768/modem_reg_base.h:27`). Nobody writes that register in our chain. Implied by the vendor sequence, not measured; do not try to read that register (the block is behind the domain; a read of a gated block hangs this SoC).
3. The modem PLLs were never set up, the 26 MHz clock buffer and the RF supplies were never requested for it.

One thing in this state is not known: the modem's own watchdog. The vendor disables it right after power-on (`md_sys1_platform.c:1198`, key 0x55000030 to 0x200F0100), which suggests it is armed after reset. If it fires, it resets the modem's own logic and raises the modem watchdog interrupt (SPI 75), which no Linux driver has requested, so the AP ignores it. Assumed.

**Cost and risk of leaving it for months.**

- It cannot transmit: no firmware, no RF setup.
- It cannot touch AP memory: the core does not run and the remap is empty.
- Power: the modem logic and its SRAM are powered and not clock-gated at the SPM level, and the PMIC rails for it stay on (the preloader sets VMODEM; string `latch VMODEM %d uV` in the preloader). My estimate is a few mW up to a few tens of mW of leakage and idle clocking. Not measured; live check LC9 below gives the number.
- It keeps a clock request asserted (`MD_SRCCLKENA` low byte 0x11), which on stock would block deep sleep. A server that never suspends does not care.
- Stock never stays in this state for more than the few seconds between reset and LK or the kernel acting, so there is no field evidence either way for months. I know of no damage mechanism. Switching it off is what stock does whenever the modem is not used, costs nothing, and removes the unknown watchdog.

**The correct power-down, if we simply want it off.** Three sources agree on the core; step numbers are those of `stage_a/mdstagea_seq.h`:

| Step | Write | Stock LK of this phone (`lk.img` offsets) | Vendor kernel (`clk-mt6768-pg.c`) |
|---|---|---|---|
| P1 | 0x100012A0 = 0x80, wait bit 7 of 0x10001228 | 0x16002-0x1601a | 899-904 |
| P2 | 0x100012A0 = 0x18, wait bits 3,4 of 0x10001228 | 0x1601c-0x16038 | 908-913 |
| P3 | 0x100012A8 = 0x40, wait bit 6 of 0x10001258 | 0x1603a-0x16052 | 917-922 |
| P4 | `MD_EXTRA_PWR_CON` 0x10006398 bit 0 = 1 | 0x16064-0x16082 | 965-966 |
| P5 | `MD1_PWR_CON` 0x10006320: clock disable (bit 4) = 1 | 0x16084-0x1608a | 968-969 |
| P6 | isolation (bit 1) = 1 | 0x1608c-0x16092 | 971-972 |
| P7 | `MD_SRAM_ISO_CON` 0x10006394 bit 0 = 0 | 0x16094-0x1609a | 974-975 |
| P8 | SRAM power-down (bit 8) = 1 | 0x1609c-0x160a2 | 977 |
| P9 | power on (bit 2) = 0 | 0x160a4-0x160aa | 981 |
| P10 | power on 2nd (bit 3) = 0 | 0x160ac-0x160b2 | 983 |
| P11 | wait bit 0 of 0x10006180 and 0x10006184 = 0 | 0x160b4-0x160be | 986-993 |
| P12 | reset (bit 0) = 0 | not done on this phone | not done |

- P12 comes from MT6765 LK (`spm_md_mtcmos.c:91`) and from mainline (`scpsys_ctl_pwrseq_off`). Stock here leaves the reset bit at 1 on a powered-off domain. I add it so that "held in reset" is literally true; the vendor power-on clears the bit first anyway (`clk-mt6768-pg.c:1000`).
- Mainline's own sequence for this domain (`mt6768-pm-domains.h:35-51` with `scpsys_power_off_internal`) has the same bus protection and the 0x398 bit, but knows nothing of `MD_SRAM_ISO_CON` (0x394). That is why the kit follows stock and does not call the mainline driver.
- Stock waits for every acknowledge without a timeout, and the stock log shows it getting through in every boot to a kernel, from the same starting state (LK is the first thing to touch the domain). The kit waits 100 ms per step, and if a bus protection acknowledge does not come it releases what it set and stops.
- The rest of the vendor power-off (`md_sys1_platform.c:1224-1270`) is not in the kit: clearing the low byte of `MD_SRCCLKENA` (`:1242-1244`), gating the modem clock in topckgen (`:1256-1258`, bits 8 and 9 of 0x10000000) and the PMIC call (`:1253`, which is empty on this PMIC: `V/drivers/misc/mediatek/pmic/mt6358/v1/pmic.c:50-53`). The first two matter for suspend and for the clock tree, not for the question of stage A, and I have not checked what else under mainline shares that topckgen register. They can be added once the domain is seen to go off cleanly.

**Does D6 block stage A?** No. Stock LK wrote the remap registers with the domain in this very state: in each boot the remap and lock lines come 4 to 5 ms before the power-down line (`ref/stock_lk_md_power.log`, for example 2697 ms and 2702 ms in the charging boot), and in the fastboot boots the remap is written and the domain is never switched off. The kit does it the other way round, domain off first and remap second, because then the remap is written under a modem that provably cannot react. The end state is the one the stock kernel inherited from LK (domain off, remap programmed), minus the lock, the images and the MPU regions.

### 8c. Stage A1 kit (`stage_a/`): built, not yet run on the phone

Files: `mdstagea.c` and `mdstagea_seq.h` (module; all register access and the list of allowed writes are in the header), `build.sh` (result `out/mdstagea.ko`, signed, vermagic `7.4.0-rc5-next-20261203mt6768-srv1+`; `out/build.log`), `stagea.sh` (phone script), `mdresv.dtso` and `build_dtb.sh` (result `out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-mdresv.dtb`, `out/dtb.log`), `tests/`.

To copy to the phone: `stage_a/out/mdstagea.ko` and `stage_a/stagea.sh` into one directory; for X1 also `x1/x1.sh`, `precheck/out/mdprecheck.ko` and the new `precheck/precheck.sh` (the copy on the phone is the one from before 2026-12-12 and still calls the D6 state BLOCKED; the module `mdprecheck.ko` is unchanged).

**Device tree.** Two nodes under `/reserved-memory`, both `no-map`: `modem@ae000000` (0xAE000000 + 0x08000000) and `modem-shared@76000000` (0x76000000 + 0x04000000). `out/dtb.log` shows that the only difference to the base tree is these two nodes, and that neither overlaps a fixed reservation of the base tree or any non-RAM range of the phone's memory map of 2026-12-12 (which includes what U-Boot adds at boot). Expected on the phone after booting it:

```
dmesg:        OF: reserved mem: 0x00000000ae000000..0x00000000b5ffffff (131072 KiB) nomap non-reusable modem@ae000000
              OF: reserved mem: 0x0000000076000000..0x0000000079ffffff (65536 KiB) nomap non-reusable modem-shared@76000000
/proc/iomem:  76000000-79ffffff : reserved
              ae000000-b5ffffff : reserved
```

`MemTotal` drops by 192 MiB. The WiFi blocks should stay at 0xBE000000 and 0xBF000000 (they are placed by the kernel, top down, and that space stays free); check the two `wifiport: EMI MPU region` lines. The module does not need the reservation: A1 loads nothing into memory. The tree can be tried in the same RAM boot or later.

**Module.** `stagea.sh check | poweroff | remap | all | undo`. Like `mdprecheck` it works in init and then fails with "No such device" on purpose. It first reads 24 registers and compares them with the state of 2026-12-12; any difference and it writes nothing (`REFUSED`). It never writes more than this:

| Mode | Register | Value | Why a reboot undoes it |
|---|---|---|---|
| poweroff | 0x100012A0 `TOPAXI_PROTECTEN_SET` | 0x80, then 0x18 | infracfg_ao is reset with the SoC: the remap lock in the same block goes from 1 back to 0 across a watchdog reset in the stock log (`ref/stock_lk_md_power.log`: lock set at line 57096, `[RGU] STA: 0x40000000` = software watchdog reset at 57237, `before hw remap lock: MD1[0]` in that next boot at 59502). The kernel sets and clears other bits of this register all the time |
| poweroff | 0x100012A8 `TOPAXI_PROTECTEN_1_SET` | 0x40 | same block |
| poweroff | 0x10006398 `MD_EXTRA_PWR_CON` | bit 0 set | SPM is reset with the SoC: assumed, and measured by the kit itself (below). The domain was found on after a boot that followed stock boots in which LK had switched it off |
| poweroff | 0x10006320 `MD1_PWR_CON` | 0x1d, 0x1f, 0x11f, 0x11b, 0x113, 0x112 | same |
| poweroff | 0x10006394 `MD_SRAM_ISO_CON` | bit 0 cleared | same |
| remap | 0x10001300 to 0x1000130C | 0x00B100AF, 0x00B500B3, 0x00B900B7, 0x00BD00BB | infracfg_ao, as above; also `undo` |
| remap | 0x10001320 to 0x1000132C | 0x007B0079, 0x007F007D, 0x00830081, 0x00770085 | same |
| undo | the same eight | 0 | - |
| on a missing acknowledge | 0x100012A4, 0x100012AC (clear) | the bits just set | - |

Nineteen writes for `all`; the full list with order is printed by the script and is fixed by the test (`tests/out/fix_all.verdict.txt`). Not written, ever: the lock 0x10001F80, `MD_SRCCLKENA`, `POWERON_CONFIG_EN` (read only; TF-A sets it, `TFA/drivers/spm/spm.c:510`), topckgen, the PMIC, anything in the modem's own block, any EMI MPU call. The check in `sa_wr()` refuses a write that would set the power-on, power-on-2nd or reset bit, also on the phone.

The stock remap values are right for this step (they show that the registers take writes with the lock clear) and wrong for a modem that runs without MPU regions; see A2 in section 6.

Expected output, in this order:

```
stagea.sh check     STAGE_A VERDICT: OK mode=check writes=0
                    STAGE_A STATE: domain=on remap=zero lock=clear
stagea.sh poweroff  STAGE_A VERDICT: OK mode=poweroff writes=11
                    STAGE_A STATE: domain=off remap=zero lock=clear
                    STAGE_A WIFI: before=up after=up
stagea.sh remap     STAGE_A VERDICT: OK mode=remap writes=8
                    STAGE_A STATE: domain=off remap=stock lock=clear
after a reboot      precheck.sh shows the REG lines of 2026-12-12 again (MD1_PWR_CON 0x0000000d, remap 0, lock 0)
```

How to run it, so that each result means one thing:

- Not in the same boot as X1. If WiFi fails, it must be clear which of the two did it.
- `STAGE_A WIFI` is only `operstate` of `wlan0` six seconds after the writes. Confirm with real traffic over WiFi (a ping from the Mac) before and after `poweroff`.
- "A reboot undoes it" is proven for the remap and the lock only for a software watchdog reset (stock log). Our reboot is a watchdog timeout, and for the SPM registers there is no log evidence at all. So the run after the reboot is part of the test, not a formality.
- Try the `-mdresv` tree by RAM boot first. The overlap check used the memory map of the boot in which the pre-check ran; a RAM boot may place the ramdisk elsewhere. Wanted in `dmesg` of that boot: the two `OF: reserved mem` lines and no `overlaps` or `failed to reserve` line.
- The bus protection bits written (3, 4, 7 of the first register, 6 of the second) are MD1's alone in the mainline tables (`M/include/linux/soc/mediatek/infracfg.h:443-469`). In the vendor table the DRAM-PHY entry also lists bits 3 and 4 (`clk-mt6768-pg.c:292`); nothing switches that domain at run time.

Other endings: `REFUSED, nothing written (reason)`: the state is not the measured one. `FAILED at step P1..P3`: a bus protection acknowledge did not come within 100 ms; the bits were released again, state unchanged. `FAILED at step P5..P12`: the domain is part of the way down; it is isolated or still fully on, both harmless; reboot. `STAGE_A WIFI: before=up after=down DROPPED`: WiFi needs something in the modem domain; reboot, report, and stage A must then find out what. If the last check after a reboot does not show the old values, the state is still safe (domain off is the stock state for charging and recovery; `undo` clears the remap), but report it: then "reversible by reboot" is wrong for that register.

Evidence that is not "it compiles" (`tests/run_tests.sh`, 47 checks, all pass): the sequence runs against a register model that starts from the measured values and has its own rule check for every write; 34 cases (golden write list, every guard, each missing acknowledge with its rollback, stuck status, ignored writes, a status bit of `MD1_PWR_CON` changing between two reads, 20,000 random start states with no forbidden write); the phone script is tested on the model's output (11 files) and through its live path with stand-ins (2). What the model cannot show is that the real hardware acknowledges; for that the evidence is the stock LK log.

**Where stage B begins, and what it needs.** Everything from here on makes modem firmware run and needs the user's consent first. None of it is built, and the stage A module contains no code for any of it:

1. The user's consent ([MODEM ON]); SIM out.
2. The result of X1. Open: go on. Closed: a TF-A with two more regions (new `tee1`, user).
3. A2: the three images cut from the backup `md1img.img` and loaded into the reserved block; remap values that keep the modem inside the two blocks; then the lock bit.
4. The shared-memory layout and the runtime data the modem expects (sections 1.4 and 1.6).
5. Power-on: clock setting, PMIC voltage, domain on, `MD_SRCCLKENA`, PLL setup, modem watchdog off (`md_sys1_platform.c:1142-1201`), and the regulators and clock buffer nobody provides today.
6. CCIF driver, control channel, handshake 1, a stop path that powers the domain off on every error.
7. The write that starts the core: 1 to 0x20000024 (`md_cd_let_md_go`).
8. For stage C: the file service on the NV copy (section 5). The real NV partitions are never opened.

### 8d. X1 kit (`x1/`): built, not yet run on the phone

Question: does the EMI MPU let a master other than the AP reach DRAM that no region covers? Method: one WiFi start without regions 26 and 29. The regions cannot be removed once set, so it must be the first WiFi start of a boot.

Arming, from the Mac, with the orchestrator's own script; nothing is written to storage and the next boot is normal by itself, because the switch lives only in that boot's kernel command line:

```
way 1   KERNEL=out/srv/Image.gz DTB=<the usual tree> ./boot_emmc.sh wifiport_shim.emimpu=0
        on the phone:  x1.sh --with-emi-vio
way 2   KERNEL=... DTB=... ./boot_emmc.sh systemd.mask=connsys.service
        on the phone:  x1.sh --start --with-emi-vio
```

Way 1 uses the normal start: `connsys-up` loads `wifiport_shim` with `modprobe`, and `modprobe` takes `module.option=value` from the kernel command line (kmod 34.2 of Debian 13 has that parser and the `/run/modprobe.d` path; checked in the build image, not on the phone). With `emimpu=0` the shim skips the TF-A call and reports success (`/src/port/shim/port_emimpu.c:94-97`). Way 2 is the fallback if the option does not arrive: WiFi is not started at boot, and `x1.sh --start` puts the option into `/run/modprobe.d` (tmpfs) and runs the unchanged `/usr/local/sbin/connsys-up`.

`x1.sh` needs `mdprecheck.ko` and `precheck.sh` next to it (or `--dir`). It checks that the experiment really ran (`/sys/module/wifiport_shim/parameters/emimpu` = N, regions 26 and 29 read back as unset), looks at WiFi (service state, `wlan0`, number of networks in a scan, link) and, with `--with-emi-vio`, at the MPU violation status. It writes no network names or addresses into its files. Last line, fixed:

```
open     X1 VERDICT: OPEN (WiFi runs with regions 26 and 29 unset, no violation recorded: DRAM that no region covers is reachable by the connectivity chip)
closed   X1 VERDICT: CLOSED (WiFi did not start and the MPU recorded a violation by domain 2, the connectivity chip: uncovered DRAM is closed to other masters)
```

and in the table above it, for "open": `wifiport_shim emimpu parameter  N`, `regions read back as unset  26:yes 29:yes`, `WiFi start (connsys)  active`, `wlan0  present, up`. Other endings: `CLOSED-UNCONFIRMED` (WiFi failed, violation status not read: run `x1.sh --with-emi-vio` again in the same boot, the status stays until reset), `UNCLEAR` (WiFi failed with no violation, or runs with one: keep `dmesg`, report), `INVALID` (not armed, or the regions are set: nothing learned, boot again).

What it changes while it runs: in that boot, regions 26 and 29 stay unset. If the answer is "closed", the connectivity chip faults or never starts and WiFi is down until the next boot; the service unit `connsys.service` shows failed. Nothing else: no file outside `/run` and the result files, no register write (the pre-check module only reads). `--with-emi-vio` reads the EMI controller block (0x10219000), which Linux has not read on this phone before; TF-A reads and writes the same block at every EMI MPU call, so it is clocked. That read is the one new thing; without the flag the kit cannot confirm "closed".

Limits, plainly: the "closed" output is a prediction; no such run exists, and I do not know that the MPU records a violation for an access that no region covers. "Open" is the strong result, and it rests on one fact from the log of a good start: the AP copies the chip's RAM code (`soc1_0_ram_mcu`, `ram_bt`, `ram_wifi`) into the block at 0xBE000000, which is region 26, and the chip maps that block into its own address space (`mainline_boot/logs/05_run2_wifi_scan_ok.full_dmesg.txt:7616-7618, 7678-7693`). A chip that cannot read that block has no code to run. The result is about domain 2; that domain 1 (modem) is treated the same is an inference from the MPU having one default for all domains. Tests: `x1/tests/run_tests.sh`, 19 cases, all pass (16 result files, 3 live-path runs with stand-ins).

### Experiment, not read-only

X1 is now a kit: section 8d. A second way to the same answer, if X1 comes out unclear: any GPU job under panfrost (the GPU is EMI domain 6) that renders without a fault, together with the LC1 dump that shows no region covering general DRAM.

### Live checks added on 2026-12-12 (read-only, for the orchestrator)

- LC9. Power cost of the modem domain. Before and after `stagea.sh poweroff`, with the charger state unchanged and the screen off: `for i in $(seq 60); do cat /sys/class/power_supply/mt6358-battery/current_now; sleep 5; done` and compare the averages. If the gauge noise is larger than the difference, say so; then the cost is below what we can see.
- LC10. `MD_SRAM_ISO_CON` and `POWERON_CONFIG_EN` were not in the pre-check. `stagea.sh check` prints both (expected: bit 0 of each set). If `POWERON_CONFIG_EN` bit 0 is clear the module refuses; report the value.
- LC11. Whether the RF supplies are off today: `grep -i -E "vrf|vfe|vmodem|vsram" /sys/kernel/debug/regulator/regulator_summary`. Information for stage B only.

## 9. What only the user can decide or do

1. Consent to stage B and later: the modem firmware runs. RF is expected off, not proven off.
2. Separate consent to stage F and later: the phone transmits on the mobile network.
3. Accept the remaining NV risk: the real partitions are protected by the barriers in section 5, but a modem that dislikes its copy may run with default calibration or identity. The gate in stage F is the protection; the user should confirm it is enough.
4. Provide a SIM for stage E: an active one, ideally a spare with no PIN, and say which operator. Keep it out of the phone until then.
5. Confirm the IMEI check in stage D: the reference is the user's own record (`device_backups/redmi/imei_nv/imei_numbers.txt` exists; I did not open it). The comparison script prints only match or mismatch.
6. Decide whether TF-A may be rebuilt and flashed if LC1, X1 or LC2 come out badly. The change would be two more EMI MPU pools next to the two that exist for WiFi. Today the rules say agents do not flash `tee1`.
7. The stock modem daemons. There is no copy on the Mac: the folder the recovery scripts used (`~/redmi_crdroid/fw_imgs`) is gone, and `super` was never backed up. Two ways to get one: back up `super` if LC7 shows it is intact, or download the public stock fastboot package for this model and firmware (`getprop` names it; no personal data involved). With `vendor/bin/ccci_fsd` or `ccci_mdinit` in hand, the FS protocol can be read from the binary offline, which removes the main unknown of stage C.
8. Decide on the optional eMMC power-on write protection (section 5).

## 10. Backups that exist

Listed by name only. I did not open any file that holds IMEI or calibration data.

- `device_backups/redmi/imei_nv/`: `imei_numbers.txt`, images of `nvcfg`, `nvdata`, `nvram`, `persist`, `persistbak`, `proinfo`, `protect1`, `protect2`.
- `device_backups/redmi/partition_dump_20260624/`: `boot`, `dtbo`, `lk`, `lk2`, `md1img`, `misc`, `nvcfg`, `nvdata`, `nvram`, `para`, `persist`, `persistbak`, both preloaders, `proinfo`, `protect1`, `protect2`, `scp1/2`, `spmfw`, `sspm_1/2`, `tee1/2`, `vbmeta*`.
- `device_backups/redmi/mainline_prep_20261211/partitions/`: 47 images with `MD5SUMS`, including `md1img.img` (128 MiB), `md_udc.img`, `nvcfg`, `nvdata`, `nvram`, `protect1`, `protect2`, `persist`, `proinfo`, `expdb`, `lk`, `tee1`.
- `device_backups/redmi/mainline_prep_20261211/nvdata_aprdeb/aprdeb/`: `BT_Addr`, `GPS`, `WIFI`, `WIFI_CUSTOM` (AP-side calibration files, already used by the radio port).
- `device_backups/redmi/mainline_prep_20261211/info/`: stock DTB, EMI MPU dump, getprop, regulator summary, dmesg captures.

Gap: there is no backup of `super`, so no copy of the stock modem daemons or RIL libraries. `userdata` was erased earlier.

So NV exists in three independent copies made at different times. That is enough to build the working copy and to restore the partitions by hand if the worst happened.

## 11. Verified and assumed

Verified from source, images or logs (references above):

- Stock LK loads the modem; the stock kernel does not. Load addresses, remap values and MPU regions from the stock boot log.
- Remap register addresses, from the stock `lk.img` disassembly and the MT6765 LK source.
- Transport split for generation 93: CCIF for control, CLDMA for network.
- Handshake order, and that FS traffic lies between handshake 1 and 2.
- The stock kernel sets neither MPU nor remap for the modem, but does set region 31.
- Mainline TF-A: which SMCs it serves, the EMI MPU restriction, the device access table, SSPM in reset.
- Mainline kernel: MD1 power domain, CCIF and CLDMA clocks and resets exist; no modem node, no reserved memory, WWAN off.
- Check header of our `md1rom` and the list of sub-images.
- Measured on the phone on 2026-12-12 (pre-check): 32 of 32 MPU regions readable, only regions 8, 26, 29 set; both planned blocks plain RAM; remap all 0 and unlocked; modem power domain on with `MD1_PWR_CON` 0x0000000d.
- The modem domain is on at 0.12 s of every mainline boot (kernel warning in ten logs); Linux, U-Boot and TF-A do not write `MD1_PWR_CON`; stock LK has the power-down and ran it in every boot that went on to a kernel (disassembly and `expdb` log); the power-down steps agree between stock LK and the vendor kernel (section 8b).
- The remap lock is cleared by a watchdog reset (stock log, section 8c).
- `mdstagea` writes only the registers in the table of section 8c, in every case the register model can produce (tests).

Assumed, not verified:

- With no region covering it, the EMI MPU lets the modem reach DRAM. Indirect evidence both ways (section 2 note), no measurement. LC1 and X1 settle it. Also assumed from the stock layout, not from a datasheet: where regions overlap, the lower number wins.
- The modem domain is on from reset or the boot ROM (the preloader code has no write to it; negative search).
- With the domain on and nothing written to the boot slave enable, the modem core executes nothing (implied by the vendor start sequence, section 8b). The modem's own watchdog may fire in that state; nothing on the AP listens.
- The real hardware acknowledges the bus protection and drops `PWR_STATUS` within 100 ms from the measured state (stock LK does the same steps with endless waits and gets through; not measured under our chain).
- SPM registers return to their reset values on a watchdog reset (the kit measures it: pre-check after the reboot).
- WiFi does not depend on the modem domain (`stagea.sh` reports a drop).
- A closed EMI MPU records a violation for an access that no region covers (the "closed" output of X1 is a prediction).
- The modem starts with RF off and stays so until told otherwise (seen on generation 97 in the Zinwa documentation; not seen for generation 93).
- The modem does not need a live SCP, SSPM or TEE to reach "ready".
- The FS protocol of this firmware is a superset of the 2012 public header.
- The modem itself switches the RF and SIM rails through its PMIC channel, as the vendor kernel never does it (`pmic.c:30-48` only touches VMODEM).
- The preloader has already set the pin modes for the RF control and SIM pins.
- `nvram` and `proinfo` are not read by the modem directly (they are used by the Android NV daemon). They are left alone in any case.
- NV images are plain ext4 with readable file names.

## 12. Open risks, in order of weight

0. The EMI MPU default (X1). If uncovered DRAM is closed to the modem, nothing else in this plan can start without a new TF-A.
1. Stage B gives no usable feedback if the modem does not answer. Could cost many sessions with no progress.
2. The FS protocol must be rebuilt from an old header and observation. A wrong answer may make the modem reset its NV copy, which looks like success until the IMEI check.
3. No memory protection between modem and Linux. The remap rule of A2 (section 6) narrows it; BANK1 reads 0 (pre-check); any direct access path is unchecked.
4. Power and clock services for RF (stage F) are split between SPM firmware, PMIC and a clock buffer driver that mainline does not have. Failure shows only as "no service".
5. The stock daemons and RIL are not at hand (no `super` backup, firmware folder gone), so there is nothing to compare our behaviour with until the user supplies a stock package or LC7 finds them on the phone.
6. Legal and network risk of transmitting with wrong calibration or identity. Covered by the stage F gate and by user consent, not by technology.

## 13. Plan after the user's decision of 2026-12-12

Relayed by the orchestrator: the user agrees that the modem firmware runs and may register and transmit, with a SIM inserted; first a new TF-A (`tee1`) that confines the modem to its own memory; flashing `tee1` still needs the user's separate yes, which the orchestrator asks for. Unchanged: NV is served from a copy, the NV partitions are never written, files with IMEI values are not opened. I work offline and only build; everything on the phone is the orchestrator's.

Facts since section 8: X1 came out OPEN (`x1/test_runs/`: WiFi ran with regions 26 and 29 unset, `EMI_MPUS` 0). So DRAM that no region covers is reachable by other bus masters, and without new regions a running modem could reach whatever its remap points at. Stage A1 ran (`stage_a/test_runs/`: 19 writes, domain off, remap stock, lock clear; `POWERON_CONFIG_EN` 0x3, `MD_SRAM_ISO_CON` 0x1 before) and a reboot put the registers back. WiFi was down before and after that run, so "MD1 off does not hurt WiFi" is still not measured.

Target: registration, SMS and data through ModemManager under Phosh. Voice needs the audio path to the modem and is not in this plan.

| Stage | What | Needs | Difficulty | Biggest unknowns | Offline now |
|---|---|---|---|---|---|
| A2 | TF-A: static EMI MPU regions. Two "allow" regions (modem block 0xAE000000-0xB5FFFFFF, shared block 0x76000000-0x79FFFFFF: AP, modem, modem hardware) and three "deny" regions over the rest of DRAM (modem and modem hardware forbidden, everybody else as today). WiFi call for 26/29 unchanged | the user's yes for `tee1`; a way back that was tried (BROM) | low for the code (about 120 lines), medium for the risk: it can only be tested by flashing | whether a region that ends at the top of DRAM behaves; the finer stock regions (read-only ROM) are left out | all of it: patch, image, host test, flash and recovery plan |
| B1 | Kernel: vendor CCCI as out-of-tree modules (`ccci_util`, `eccci` with CCIF and CLDMA, ports, `ccmni`) from the Samsung 6.6 tree or the phone's 4.14 tree; device tree nodes; image loader (A2 of section 6: `md1rom`, `md1dsp`, `md1drdi` from a read-only copy of `md1img`), remap with the lock, the boot-argument block that LK used to hand over | A2 on the phone; clocks, regulators, the 26 MHz buffer for the modem | high: 55,000 lines of vendor code against a 7.4 kernel, plus everything LK did | whether the 6.6 tree still carries generation 93; how many vendor services it leans on (clock buffer, PMIC, SCP, EMI, AEE); the LK-to-kernel tag format | survey and first compile (running now, in `ccci/`) |
| B2 | First start: power-on, handshake 1 | B1; SIM out for the first attempts | high; the most likely place to get stuck (section 6, stage B) | modem never answers and gives little evidence | nothing beyond code |
| C | NV file service on a copy, and the `md_init` role | B2; a copy of the NV file trees made by the orchestrator (I do not open them) | medium if the vendor `ccci_fsd` runs in a bionic container, medium to high for an own one | whether the vendor binaries run without Android properties and SELinux; the file service protocol exists only in the binary and the 2012 header | reading the kernel side, a design; no code yet |
| D | ModemManager: AT ports and `ccmni` | C; a kernel with `CONFIG_WWAN` (off today), or a pty bridge | medium | the vendor AT ports are character devices, not ttys, so ModemManager cannot open them as they are; data needs MediaTek's own AT commands for the `ccmni` interface, which no ModemManager plugin speaks | a design; no code yet |

Notes on the plan:

- Section 4 recommended an own small driver; the orchestrator now asks for the vendor stack. The survey of the 6.6 tree decides: if generation 93 is still in it and the dependency list is short, the vendor stack is the faster way to a ModemManager-shaped result; if not, the own driver of section 4 stays the fallback for B.
- Kernel config needs so far: `CONFIG_WWAN=y` (for stage D; `CONFIG_N_GSM` not needed). `CONFIG_TUN` and `CONFIG_UNIX98_PTYS` are on. More will come from the survey.
- Order on the phone: A2 flash and its checks; then B1 without starting anything (load images, read back, regions seen); then B2 with the SIM out; C; SIM in and D.
- Honest odds, unchanged from section 6: registration about 1 in 10 before this decision; the user's consent to transmit and a confining TF-A remove the two rule-shaped blockers, not the technical ones. With the vendor stack building cleanly I would put registration at 1 in 4, data and SMS through ModemManager at 1 in 6.
