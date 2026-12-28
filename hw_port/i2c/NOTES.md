# I2C controller of the MT6768 (Redmi Note 9, merlin): notes of the `i2c` agent, 2026-12-12

Offline work; the phone runs are the coordinator's (`hw_port/TEST_LOG.md`, `test_runs/`). State:
- **Proven on the phone, on i2c4 only** (first build of the module): the NACK is reported, the root
  cause is CONTROL bit 7 (section 2.3), real transfers work through FIFO and DMA, both sensors bind and
  stream through the driver.
- **Open**: one 2 s timeout in a bus scan while the camera rails are on (section 2.5), and the state
  the controller is left in after `legacy=1` or `ack_irq=1` (section 2.4).
- **Second build (this one), not yet run on the phone**: a record of every transfer, a recovery
  routine with selectable stages, the test for buses 2, 3, 4 with experiments for the open points.
  It builds without warnings and the script was run against mock tools; nothing more is claimed.

Vendor sources: `/k/kernel/drivers/i2c/busses/i2c-mtk.c` ("c:N" below), `i2c-mtk.h` ("h:N"),
`/k/kernel/arch/arm64/boot/dts/mediatek/mt6768.dts` ("dts:N"). Copies of the first two and of the
mainline driver are in `ref/`. There is no `drivers/misc/mediatek/i2c` in this vendor tree.

## 1. What is delivered

| File | What |
|---|---|
| `driver/i2c-mt6768.c`, `driver/Kbuild` | the out-of-tree driver, compatible `merlin,mt6768-i2c`, driver and adapter name `i2c-mt6768` |
| `out/i2c-mt6768.ko`, `out/build.log` | built for `7.4.0-rc5-next-20261203mt6768-srv1+`, 0 warnings with `W=1` |
| `dts/merlin-i2c-vnd.dtso` | overlay fragment, one `#ifdef MOVE_I2C<n>` block per bus |
| `out/i2c-vnd-{i2c4,mch,all}.dtbo` | the overlay in three variants |
| `out/mt6768-…-connsys-lpreset-hw-i2c-{i2c4,mch,all}.dtb` | the combined tree (`…-lpreset-hw.dtb` of `hw_port/build_hw_dtb.sh`) with the overlay applied: what to RAM-boot |
| `out/dtb-*.diff` | decompiled merged tree against the base (per moved multi-channel bus: compatible, `reg`, one new property) |
| `scripts/build.sh`, `scripts/build_dtbo.sh` | how the above is built (Mac, Docker) |
| `scripts/phone/i2c_vnd_test.sh` | the test for the phone |
| `scripts/mock/` | mock tools the test script was run against here (`README.txt` there) |
| `test_runs/` | output of the phone runs (written by the coordinator) |
| `ref/` | vendor and mainline sources, decompiled device trees used |

## 2. Root cause of the missing NACK

### 2.1 What the device tree selects

All nine buses have `compatible = "mediatek,mt6768-i2c"`, which selects `mt6768_compat` in
`i2c-mt65xx.c` (line 407): register layout v2, `mt8183_i2c_quirks` (no zero-length messages),
`auto_restart`, `aux_len_reg`, `timing_adjust`, `dma_sync`, `ltiming_adjust`, no `apdma_sync`, 36-bit DMA.

The vendor side is `i2c_common` in the stock device tree (running tree, and dts:1798-1809):
`ver = 2`, `dma_support = 3`, `set_ltiming = 1`, `set_dt_div = 1`, `cnt_constraint = 1`,
`ext_time_config = 0x1801`, **`control_irq_sel = 1`**, no `dma_ver` (so 0).

### 2.2 The register layout is right

Mainline v2 against the vendor's `I2C_REGS_OFFSET_V2` (h:253-303), for every register mainline uses:

| Register | mainline v2 | vendor V2 | |
|---|---|---|---|
| DATA_PORT, SLAVE_ADDR, INTR_MASK, INTR_STAT, CONTROL, TRANSFER_LEN, TRANSAC_LEN, DELAY_LEN, TIMING, START, EXT_CONF, LTIMING | 0x00 … 0x2c | same (h:254-265) | equal |
| HS / IO_CONFIG / FIFO_ADDR_CLR | 0x30 / 0x34 / 0x38 | same (h:270, 271, 266) | equal |
| TRANSFER_LEN_AUX / CLOCK_DIV / SOFTRESET | 0x44 / 0x48 / 0x50 | same (h:272, 273, 267) | equal |
| DEBUGSTAT / DEBUGCTRL / FIFO_STAT / FIFO_THRESH | 0xe4 / 0xe8 / 0xf4 / 0xf8 | same (h:275-278) | equal |
| SDA_TIMING 0x3c, SCL_MIS_COMP_POINT 0x90 | written by mainline | not in the vendor list | mainline only |
| MULTI_DMA | 0x8c (never written for this compatible) | 0xf8c (h:297) | differs, unused |
| DCM_EN | 0xf88 (not written, `dcm = 0`) | not in v2 (h:301) | unused |
| MCU_INTR 0x40, HW_TIMEOUT 0x4c, ERROR 0x84 | not known to mainline | h:282, 274, 290 | vendor only |

The flags fit as well: 36-bit DMA = `dma_support 3` (c:1743), `dma_sync` = the CONTROL bits the vendor
sets for DMA (c:869-873), no `apdma_sync` = `dma_ver 0` (c:986-991). So "wrong layout" or "wrong v1/v2"
is ruled out on paper. The interrupt status bits are the same too (h:54-58).

### 2.3 What differs: how a transfer is driven

For one short message on a plain bus:

| | vendor on MT6768 | i2c-mt65xx | ref |
|---|---|---|---|
| CONTROL | 0x00a8: ACKERR_DET_EN, CLK_EXT_EN, **IRQ_SEL (bit 7)** | 0x032c: ACKERR_DET_EN, CLK_EXT_EN, DMA_EN, DMAACK_EN, ASYNC_MODE | c:864-881 |
| INTR_MASK | 0x0129: COMP, ARB_LOST, TIMEOUT, BUS_ERR. **ACK error bits masked** | 0x001f: COMP, ACKERR, HS_NACKERR, ARB_LOST, RS | c:937-942, c:951 |
| ACK error found by | reading INTR_STAT in the completion interrupt | a separate ACK error interrupt | c:1523, c:1116 |
| data path | FIFO up to 8 bytes, DMA above | always DMA | c:798-800 |
| START | 0x0001 | 0x4001 (bit 14, "RS_MUL_TRIG") | c:1068 |
| MCU_INTR | 1 before every START | never written | c:1056-1058 |
| ISR | masks all, reads, clears all, wakes on anything | wakes only on COMP or RS | c:1508-1527 |
| INTR_MASK after | all masked | `~0x1f`: bits 5-15 left enabled while the clock is gated | mainline line 1216 |

**Proven on the phone (i2c4, first build, `i2c_vnd_test.sh -b 4 -L -K`, TEST_LOG.md):** the cause is
the first row. With the defaults a read from the absent address 0x2a fails with ENXIO in about 10 ms
(`raw=0003`: ACKERR and COMP in the one completion interrupt). One knob at a time:

| Knob changed | Absent read | |
|---|---|---|
| `irq_sel=0` (CONTROL bit 7 off) | **NACK lost** | alone enough to bring the fault back |
| `irq_sel=0 ack_irq=1` | NACK lost | unmasking the ACK interrupts does not help without bit 7 |
| all differences together (= i2c-mt65xx) | NACK lost | |
| `fifo_max=0` (always DMA), `rs_trig=1` (START bit 14), `mcu_intr=0`, `hw_timeout=0` | NACK seen, reference good | none of them is the cause |
| `timeout_en=1` | NACK seen | says nothing: the timing in use (`htiming 0419`) has bit 0 set already |

So `mt6768_compat` of i2c-mt65xx lacks what the vendor calls `control_irq_sel` ("only for MT6768",
h:354-357, dts:1808): without CONTROL bit 7 this controller does not show the ACK error at all. With
`legacy=1` the absent read returned `0x00 0x00 0x00 0x00`: zeros of the bounce buffer
(`i2c_get_dma_safe_msg_buf`, `kzalloc`), the controller stored nothing. The fix for i2c-mt65xx itself
would be bit 7 in CONTROL plus reading the ACK bits at completion; not written, not tested.

### 2.4 What a failed transfer leaves behind

Measured on i2c4 with the first build:

| Case | Line of the failed transfer | Next transfer |
|---|---|---|
| NACK, defaults | `raw=0003 start=0002 dbg=0000` | works (60 of 60 in step 4) |
| NACK with `ack_irq=1` | `raw=0003 start=0003 dbg=0300` | timed out: `irqs=0 start=0003` |
| `legacy=1`: NACK unseen, then the reference | timed out (the old fault) | after the switch back to the vendor sequence it timed out again and did not recover until the module was reloaded |

Reading: START bit 0 (TRANSAC_START) still set after a transfer means the transaction did not end,
and a new START then waits for the whole 2 s. The vendor's own rules did not cover these two cases in
the first build: after a NACK that the channel completed it does nothing (c:1156-1160), and after a
timeout it writes RESUME_ARBIT only if the channel START showed that bit (c:1104-1107). Why the
module reload helped is **not understood**: probe runs the same reset as the mode switch did. The
candidates are the interrupt having been switched off by the kernel after unhandled interrupts
(the handler returns IRQ_NONE outside a transfer; a reload requests the interrupt anew) and a
channel state that only the reset of i2c-mt65xx clears. The second build prints what is needed to
tell (section 3.2, and `irqstate` in the script).

The i2c2 fault of TEST_LOG.md (built-in driver; the ultrawide probe "read chip ID 0x0000", then
every write to the main sensor timed out until reboot) reads to me as the same thing: 0x0000 is the
zeroed bounce buffer, so the sensor did not answer (TEST_LOG.md says it lacked its clock pin at that
moment; that it was powered and unclocked is my reading, not a measurement), the old code lost the
NACK, and the channel stayed busy, as on i2c4 with `legacy=1` where it lasted until the module was
reloaded. If so, the module ends it at the source: the NACK is seen and START reads 0x0002 after it.
The other explanation, a sensor without clock that holds SDA or SCL low, cannot be ended by any
driver (the sensor must lose power or get its clock). Not separated yet; step 4 of the test on bus 2
reads the ultrawide ID and then the main sensor's in every loop, and prints the level of both lines
when the second read fails.

### 2.5 The 2 s timeout in the bus scan (open)

Seen only while the front camera streams (rails on); with the rails off the same commands give no
timeout. Line of the transfer that hangs:
`a=22 … irqs=0 raw=0000 stat=0000 late=0080 start=0003 fifo=0001 dbg=022e ret=-110`: no interrupt,
START never cleared, nothing received, and INTR_STAT bit 7 latched, which the vendor calls IBI
(h:51) and keeps out of its interrupt mask (c:937-942), so the vendor driver would wait 2 s here too.

What the runs rule out:
- a chip at 0x22: `r1@0x22` alone and `i2cdetect 0x22 0x22` three times gave a plain NACK;
- a count of consecutive NACKs: after the reset 44 and 37 NACKs in a row passed;
- a count since the last reset: the hang came after different totals in the same boot.

What fits all eight observations (three full scans at 0x22, `0x20-0x2f` at 0x22, `0x08-0x21` none
followed by `0x23-0x2f` hanging at its first address 0x23, two more full scans at 0x22): **the transfer
that follows a read probe of 0x21 (or of 0x20 and 0x21) hangs, whatever its own address.** That is a
hypothesis from eight runs, not a finding; nothing in the stock tree, `stock-i2c.txt`, the vendor
cam_cal list, the vendor lens drivers (DW9800W, CN3927, DW9714V: 0x0c) or the flashlight driver
(LED191, GPIO) sits at 0x20-0x23 on i2c4. A powered sensor that reacts to that address pattern and
then holds SDA is a candidate (bit 7 = "something else drives the bus"), so is the controller itself.

The same eight runs also fit "the second transfer after a probe of 0x20 hangs", and the effect may
depend on the transfers following each other within microseconds (all hangs were inside one
`i2cdetect` process; the one `i2ctransfer r1@0x22` had no probe before it).

How the second build separates all that (`i2c_vnd_test.sh -b 4 -X` with the rails on, section 5):
- X1 short scans, transfers back to back: `0x20-0x22` (hung on the phone), `0x21-0x22` (hangs only
  if 0x21 alone is the trigger), `0x20-0x21` (did not hang), then `0x22-0x23` (the phone's
  `0x23-0x2f` after `0x08-0x21`); for each the address that timed out and the records;
- X2 every address read once, a process each, each followed by a read of the absent address: which
  read fails itself, and which makes the next one fail, when some milliseconds lie in between;
- while any of them waits, the level of SCL (GPIO105) and SDA (GPIO106) twice: a line at 0 = a chip
  holds the bus; both at 1 = the controller is stuck by itself. Pin numbers: stock tree
  `scl-gpio-id = <0x69>`, `sda-gpio-id = <0x6a>`, vendor `mt6768-pinfunc.h:580,588`; read through
  `/sys/kernel/debug/pinctrl/*/pins` (`pinctrl-paris.c:677-688`: mode, direction, output,
  **input**, …);
- X3 the scan without its last address, the pins right after, then the next transfer from a new
  process; X4 the same after 1 s of rest (does it pass by itself); X5 a real chip as the next transfer;
- X6 the scan with `ibi=1`: bit 7 as an interrupt; `irq_us` in the record says how long after START
  it comes (an address byte takes about 25 µs), and whether the transfer then fails at once instead
  of after 2 s;
- X7 the scan with `recover=7`: whether the vendor's recovery alone is enough afterwards;
- every record carries `pre=`: INTR_STAT, START, DEBUGSTAT, FIFO_STAT of the channel before the first
  write of the transfer, i.e. what the probe before it left behind.
If no scan hangs in X1 the later steps run on `0x20-0x22` all the same and say so. Every X line says
whether the `-H` command is still running, because the hang needs the rails.

DEBUGSTAT (`dbg=022e`, `0300`) is not decoded: the vendor only prints it, and the public MediaTek
data sheets found describe an older block (master state in bits 3:0) without bits 8 and 9.

## 3. The driver

A copy of i2c-mt65xx reduced to the MT6768. The timing code (`mtk_i2c_set_speed` and below) is the
mainline one, unchanged but for returning an error when no timing is found: real chips answer with
it on this phone, and changing it would blur the NACK test. New is the transfer path
(`mtk_i2c_xfer_one`), written after the vendor's `mt_i2c_do_transfer` (c:781-1187). Every register and
bit carries its vendor line as a comment in the source; the table:

| What | Value | Vendor line |
|---|---|---|
| IRQ_SEL in CONTROL | bit 7 | h:123, c:879-880, dts:1808 |
| ACKERR_DET_EN, CLK_EXT_EN | CONTROL bits 5, 3 | h:119-121, c:867-868 |
| DMA_EN, DMAACK_EN, ASYNC_MODE (DMA transfers only) | CONTROL bits 2, 8, 9 | h:118-125, c:869-873 |
| DIR_CHANGE, RS (write-then-read) | CONTROL bits 4, 1 | c:877-878 |
| INTR_MASK | COMP, ARB_LOST (bits 0, 3) + TIMEOUT, BUS_ERR (bits 5, 8); not ACKERR, HS_NACKERR | h:50-58, c:937-942 |
| INTR_STAT cleared with | 0x01ff | h:59-62, c:944 |
| ACK error detection | bits 1, 2 of INTR_STAT read at completion | c:1523, c:1116 |
| FIFO clear | 0x1, with multi-channel 0x5; 0x5 after any error | h:77-78, c:945-949, c:1122-1124 |
| FIFO for up to 8 bytes | DATA_PORT written before START, read after | c:798-800, c:1047-1054, c:1173-1183 |
| MCU_INTR | 0x40 = 1 before START | h:127, h:282, c:1056-1058 |
| HW_TIMEOUT | 0x4c = 2 ms in SCL low periods | h:133-135, h:274, c:836-850 |
| DELAY_LEN | 0x000a | h:79, c:899 |
| START | 0x0001 | h:63, c:1068 |
| RESUME_ARBIT | bit 1 of START: read on the channel, written to the shadow | h:64, c:1081, c:1104-1107, c:1163-1170 |
| reset (`mtk_i2c_init_hw_vnd`) | shadow: INTR_MASK 0, INTR_STAT clear, SOFTRESET 1, IO_CONFIG, TIMING, LTIMING, HS; DMA RST = 1, 5 µs, EN must be 0 | c:386-421 |
| channel registers written per transfer | HW_TIMEOUT, CLOCK_DIV, CONTROL, EXT_CONF, DELAY_LEN, IO_CONFIG, TIMING, LTIMING, HS, SLAVE_ADDR | c:847-936 |
| DMA | CON 1 = RX, 0 = TX and write-then-read; MEM_ADDR, MEM_ADDR2 (0x54/0x58), LEN, EN = 1; warm reset first if EN is still set | h:92-97, h:147-165, c:978-1045 |
| channel offset | registers at base + `merlin,ch-offset`, shadow at base + 0, DMA at +0 | c:75-81, c:181-192, dts:1892-1893, 1914-1915, 1936-1937 (`ch_offset_default`, `ch_offset_ccu`), no `ch_offset_dma_default` in the stock tree |
| STOP between messages, write-then-read combined | | c:1218-1229, c:1242-1321 |
| message length limit 4096 | adapter quirk | h:108, c:1250 |

### 3.1 Errors

A NACK returns `-ENXIO` (the vendor returns `-EREMOTEIO`; `-ENXIO` is what the I2C core documents),
ARB_LOST `-EAGAIN`, the SCL timeout and no interrupt in 2 s `-ETIMEDOUT`, anything else `-EIO`.

### 3.2 Recovery after a failed transfer

What the vendor does, and the module with it (stage bits of the `recover` parameter in brackets):

| Situation | Vendor | Lines |
|---|---|---|
| no interrupt within 2 s | FIFO_ADDR_CLR = 0x5 on a multi-channel bus, else 0x1 [1]; `mt_i2c_init_hw()` through the shadow set [2]; RESUME_ARBIT to the shadow START **if** the channel START showed that bit [4]; returns | c:1092-1097, c:1103, c:1104-1107 |
| error interrupt, the channel completed the transaction itself (NACK) | FIFO_ADDR_CLR = 0x5; nothing more | c:1122-1124, c:1156-1160 |
| other error interrupt (`(irq_stat & mask) > 1`: ARB_LOST, TIMEOUT, BUS_ERR) | FIFO_ADDR_CLR = 0x5; `mt_i2c_init_hw()` [2]; RESUME_ARBIT without a condition [4] | c:1122-1124, c:1163-1168 |
| `mt_i2c_init_hw()` | shadow: INTR_MASK 0, INTR_STAT cleared, SOFTRESET 1, IO_CONFIG, TIMING, LTIMING, HS; DMA warm reset | c:386-421 |

Added by me (no vendor line; each can be switched off through `recover`), because section 2.4 shows
the vendor rules leave START bit 0 set in cases the vendor never gets into:
- [8] RESUME_ARBIT after every reset of a multi-channel bus, also when the channel START did not
  show the bit;
- [0x10] if START bit 0 of the channel is still set after that: channel START = 0, channel
  SOFTRESET = 1 (the reset of i2c-mt65xx, which did bring this bus back after its own timeouts),
  RESUME_ARBIT again;
- [0x20] before every transfer START is read; bit 0 still set after up to 200 µs = run the recovery
  first instead of waiting 2 s behind a dead transaction;
- [0x40] after a failed transfer that was not reset anyway: wait up to 200 µs for START bit 0 to
  clear (the STOP may still be on the wire), then run the recovery;
- on the switch from `legacy=1` back: the recovery instead of the bare reset.

Default `recover=0x7f` (all); `recover=7` is the vendor alone. No register is written by this in the
default path of a good transfer or a NACK (START reads 0x0002 after a NACK). What did change against
the build proven on the phone: every transfer reads four registers before its first write and four
after the wait for the record, whatever `trace` says, and a NACK reads START once more (stage 0x40). START after a good transfer was
never logged by the first build; if it showed bit 0 for a moment, stage 0x20 would wait up to 200 µs
and then reset. **A `recover before` or `recover busy` line during steps 2-4 of the test means my
stages misfire**: step 6 fails on it, and `recover=7` takes them out without a rebuild. Every recovery logs one line:
`recover <why> ran=<stages run>/<enabled> ch start,stat,dbg A > B > C shadow A > B > C` with START,
INTR_STAT, DEBUGSTAT of the channel and of the shadow set before (A), after the vendor stages (B) and
after mine (C), and ` STILL BUSY` if START bit 0 survived everything. `why` is `timeout`, `error`,
`busy` (stage 0x40), `before` (0x20) or `mode`. **Untested**: which stages are needed, and whether
writing RESUME_ARBIT without the bit shown has a side effect; the script's `-L`, `-K` and X7 runs
answer both.

What recovery cannot do: free a line that a chip holds low. There is no bus recovery by clock
pulses (it would need the pins as GPIOs in the device tree); if the pin levels show such a case it is
the next thing to add.

Where the module deliberately differs from the vendor:
- **Timing** is mainline's (TIMING, LTIMING, EXT_CONF, CLOCK_DIV, plus SDA_TIMING 0x3c and
  SCL_MIS_COMP_POINT 0x90, which the vendor never writes). Measured working on this phone.
- **TIMEOUT_EN is not set.** The vendor ORs 0x0001 into TIMING (h:86, c:407, c:924). In the layout of
  that register it is the lowest bit of the step count (h:65), so I do not believe the name; knob
  `timeout_en=1` does it the vendor's way. With the timing in use at 400 kHz (`htiming 0419`) the bit
  is set anyway, so the knob changes nothing there, and a missing TIMEOUT interrupt during a hang
  does not show that SCL was high.
- **Above 400 kHz is not supported**: the bus speed is cut to 400 kHz with a warning. The vendor changes
  CONTROL there and sends a master code through a second FIFO (c:864-876, c:912-919); nothing of that
  could be tried. It matters only for i2c5 (stock 3.4 MHz), disabled in our device tree.
- **ARB_LOST is an error** (`-EAGAIN`, the core retries once). The vendor unmasks it but then treats
  the transfer as done (c:1116).
- The ISR clears the bits it read (the vendor clears all nine, c:1524); the caller reads INTR_STAT
  once more after the wait and uses both, so an ACK error bit that is latched a moment after the
  completion interrupt is still seen.
- The ISR touches no register outside a transfer (flag `xfer_on`), and the transfer path masks the
  block and calls `synchronize_irq()` before the clock is gated: a register read on the gated block
  hangs the SoC.
- A DMA transfer that failed ends with a DMA warm reset: its buffers are freed right after.
- Messages of one transfer are separated by STOP except write-then-read. That is the vendor's
  behaviour; i2c-mt65xx chains them with repeated STARTs through START bits 14/15, which the vendor
  never uses on this controller.

Not done, and why:
- MULTI_DMA (0xf8c) and ROLLBACK (0xf98) are not touched. The vendor sets MULTI_DMA to "shadow register
  mode" after a resume through a call into its own TF-A (c:1967-1981); mainline TF-A has no such call.
  The mode is evidently on after boot (channel 1 works). **After a system suspend it may be lost** and
  i2c2/3/4 would stop working: untested.
- The channel of the camera co-processor (`ch_offset_ccu = 0x200`) is not used.

Module parameters (all writable in `/sys/module/i2c_mt6768/parameters/`; they act from the next
transfer on, for every bus of the module):

| Parameter | Default | Meaning |
|---|---|---|
| `legacy` | 0 | 1 = the unchanged i2c-mt65xx transfer, ISR and init code on the channel registers (as with `reg` + 0x100 today). Test control only |
| `irq_sel` | 1 | CONTROL bit 7 |
| `ack_irq` | 0 | 1 = ACK error bits unmasked, as i2c-mt65xx |
| `fifo_max` | 8 | longest message through the FIFO; 0 = always DMA, as i2c-mt65xx |
| `rs_trig` | 0 | 1 = START bit 14, as i2c-mt65xx |
| `mcu_intr` | 1 | write MCU_INTR |
| `hw_timeout` | 1 | program HW_TIMEOUT, unmask TIMEOUT and BUS_ERR |
| `timeout_en` | 0 | OR 1 into TIMING |
| `ibi` | 0 | 1 = INTR_STAT bit 7 (IBI) unmasked; the vendor leaves it masked (c:937-942) |
| `recover` | 0x7f | stages of the recovery, section 3.2; 7 = the vendor's |
| `trace` | 1 | kernel log: 0 nothing; 1 failures other than NACK (rate limited) and recoveries; 2 the same without the limit plus, per failure, the up to 16 transfers before it (`ring …` lines); 3 also every NACK; 4 every transfer |

The default is quiet: a NACK logs nothing, so `i2cdetect` logs nothing unless a transfer times out.

Every transfer is recorded whatever `trace` says: the last 128 per bus are in
`/sys/kernel/debug/i2c/i2c-<n>/xfer_ring` (first line: transfers, recoveries, interrupts that came
outside a transfer). One record, the same text as the log line:

`fifo a=22 w=0 r=1 ctl=00a8/00a8 mask=0129 irqs=0 raw=0000,0000,0000,0000 stat=0000 late=0080 start=0003 fifo=0001 dbg=022e err=0000 ret=-110 pre=0000/0002/0000/0001 us=2004000 irq_us=0 t=22964000 #131`

= mode (fifo, dma, legacy), address, bytes written/read, CONTROL written/read back, INTR_MASK, number
of interrupts, INTR_STAT read by the first four, their OR, INTR_STAT read after the wait, START,
FIFO_STAT, DEBUGSTAT, ERROR, result; `pre=` INTR_STAT/START/DEBUGSTAT/FIFO_STAT of the channel before
the first write of this transfer; `us` START to wake-up, `irq_us` START to the first interrupt, `t`
time of START in µs since boot, `#` number of the transfer. (Values up to `ret` are the measured 0x22
line; the rest is made up to show the format.) The vendor keeps a similar record (c:238, c:266).

## 4. Device tree

The kernel has no `CONFIG_OF_OVERLAY`; the fragment is applied on the Mac with `fdtoverlay`, on top of
`mainline_boot/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw.dtb` (the combined tree
of `hw_port/build_hw_dtb.sh`, read only; i2c2, i2c3, i2c4 are enabled there with `reg` + 0x100 for
the built-in driver). A bus moves by its compatible; a moved bus has no adapter until
`insmod i2c-mt6768.ko`.

```
&i2c4 {
	compatible = "merlin,mt6768-i2c";
	reg = <0 0x11011000 0 0x1000>,		/* stock base again */
	      <0 0x11000400 0 0x180>;
	merlin,ch-offset = <0x100>;		/* stock ch_offset_default */
};
```

The same for i2c2 (`0x11009000`, DMA `0x11000180 0x180`) and i2c3 (`0x1100f000`, DMA `0x11000300
0x100`): the `reg` values of the stock tree (`stock_running.dtb`), `ch_offset_default = <0x100>` there.

| Variant | Buses moved | Use |
|---|---|---|
| `…-hw-i2c-i2c4.dtb` | i2c4 | front, depth, macro cameras through the module; i2c2 and i2c3 stay with the built-in driver |
| `…-hw-i2c-mch.dtb` | i2c2, i2c3, i2c4 | the three multi-channel buses: all cameras and NFC. The tree for the gate |
| `…-hw-i2c-all.dtb` | i2c0, 1, 2, 3, 4, 7 | only once the module is loaded early, see below |
| `…-camera-i2c-i2c4.dtb` | i2c4, on the camera-only tree | the tree of the first phone runs (TEST_LOG.md), rebuilt unchanged |

`out/dtb-*.diff` shows the merged trees differ from the base in exactly these lines (per bus:
compatible, `reg`, the new property).

Moving i2c0 and i2c7 delays their chips until the module is loaded: `backlight@36` (the display stays
dark; the panel has a device link to it), `charger@55`, `typec@60`. The USB controller waits for the
Type-C chip, so **the USB rescue link is down until the module is loaded**. Do not boot the `all`
variant unless the module is loaded from the initramfs or the WiFi path is known good. For permanent
use the driver should be built into the combined kernel (section 8).

With a moved bus the module must be loaded before the drivers of its chips (cameras, `nxp-nci_i2c`
is built in and simply probes when the adapter appears). To adopt a bus permanently its overlay
needs the three lines above instead of the `+0x100` `reg`; I did not edit those files.

## 5. Test on the phone

1. RAM boot with `hw_port/i2c/out/mt6768-xiaomi-merlin-nt36672a-ktd3137-connsys-lpreset-hw-i2c-mch.dtb`.
2. Copy `out/i2c-mt6768.ko` and `scripts/phone/i2c_vnd_test.sh` to the phone, e.g. `/root/i2c/`.
3. `insmod /root/i2c/i2c-mt6768.ko`, then `dmesg | grep i2c-mt6768`. Expected, for each of
   `11009000.i2c` (i2c-2), `1100f000.i2c` (i2c-3), `11011000.i2c` (i2c-4):
   `i2c-mt6768 11011000.i2c: i2c-4: channel offset 0x100, 400000 Hz from … Hz, htiming … scl timeout …`.
   Fail: no line (wrong device tree), or `no timing for …`.
4. Load the camera modules in the order that worked (TEST_LOG.md). Pass: all five sensors bind (each
   driver checks its chip ID in probe), `nxp-nci_i2c` binds.
5. Bus 4, front camera streaming:
   `sh /root/i2c/i2c_vnd_test.sh -b 4 -X -L -K -H '/root/cam/cam_test.sh front 1 900 none'`
   The `-H` command must run for the whole test (about 1 minute with all three options; `-X` runs
   first because it needs the rails most, and every part prints whether the command still runs).
   Once more without `-H` after the stream has ended (rails off): `sh … -b 4 -X` (step 2 fails
   then if the EEPROM is unpowered; the X part is what counts).
6. Bus 2, main camera streaming (the reference is the S5KGM1 ID, readable only while it is powered):
   `sh /root/i2c/i2c_vnd_test.sh -b 2 -X -L -K -H '<capture from the main camera, 60 s or more>'`.
   The second chip is the ultrawide sensor at 0x2d: step 4 reads its ID each loop and then the
   reference at once; unpowered it must give a NACK, powered `0x48 0x7b`, and in both cases the
   reference must work. To repeat the fault of TEST_LOG.md (ultrawide powered without clock), bring
   the phone into that state first and run `sh … -b 2 -n 3`.
7. Bus 3: `sh /root/i2c/i2c_vnd_test.sh -b 3 -X -L -K`. The reference is the chip check of
   `hw_port/nfc_ir_fp` (`/root/nfc_ir_fp/bin/nfc_chipcheck -b 3 -a 0x28 -e 159 -f 17 -i 9`, exit
   code 0 = CORE_RESET answered with `40 00 01 00`); set `REF_CMD` if it lives elsewhere. The script
   unbinds `nxp-nci_i2c` from `3-0028` for the run and binds it again at the end.

**The parameters of the module act on every bus it drives.** While `-L`, `-K` and two steps of `-X`
run, i2c2, i2c3 and i2c4 all use the changed setting (`legacy=1`, `irq_sel=0`, …): run one bus at a
time and keep the other two idle meanwhile (no other camera, NFC not polling). The script sets the
defaults again at its end, also when it is interrupted, and counts only the log lines of its own bus.

The reference on bus 4 is the front EEPROM at 0x51, whose first 8 bytes were measured as
`01 07 14 04 1d 0f 2d 18`. The script reads them as `w2@0x51 0x00 0x00 r8`: the vendor reads this
EEPROM (0xA2 >> 1) with a 16-bit offset (`cam_cal/src/mt6768/cam_cal_list.c:89`,
`cam_cal/src/common/v2/eeprom_i2c_common_driver.c:71,82`) and takes the module maker from offset
0x0001 (`…/ov13b10_mipi_raw/ov13b10_mipiraw_Sensor.c:1418-1424`), which fits the measured 0x07.

**0x52 on bus 4 is explained**: it is the EEPROM of the depth camera module. The vendor's list gives
the OV2180 the EEPROM address 0xA4 = 0x52 (`cam_cal/src/mt6768/cam_cal_list.c:94-95`, India variants
105-106); the EEPROM driver takes its address from that list, not from the device tree
(`cam_cal/src/common/v2/eeprom_driver.c:75,110`), which is why the stock tree has nodes only for 0x50
and 0x51. The OV2180 is the sensor at 0x10 that mainline binds as ov2680: the vendor driver takes
chip ID + 2 = 0x2682 as its sensor ID (`…/ov2180_mipi_raw/ov2180_mipi_raw_Sensor.c:1009-1010`, ID
0x2682 at line 45), i.e. chip ID 0x2680, and reads the module maker from this EEPROM (0xA4, offset
0x0001, lines 966-973; accepted value 0x07, in the `ov2180_sunny` variant 0x01). 0x50 is the macro
module's (GC02M1_MACRO, 0xA0, list lines 96-97). 0x52 is in the allowed list now. Read command with
expected content: `i2ctransfer -f -y 4 w2@0x52 0x00 0x01 r1` gives `0x07` (or `0x01`); the script
prints it for 0x50, 0x51, 0x52 as INFO lines.

A pass (steps 1-6; times will differ):

```
PASS: 1 bus 4 is driven by i2c-mt6768
PASS: 2 reference 0x51 on bus 4: 0x01 0x07 0x14 0x04 0x1d 0x0f 0x2d 0x18 (10 ms)
PASS: 2 the same through DMA (fifo_max=0): 0x01 0x07 0x14 0x04 0x1d 0x0f 0x2d 0x18 (10 ms)
PASS: 2 long read of 32 bytes begins with the same bytes (11 ms)
PASS: 3 read from absent 0x2a fails: No such device or address (10 ms)
PASS: 4 20 x (absent read, absent write, absent 16-byte read, each followed by the reference)
PASS: 5 i2cdetect -r 4 (… ms): answering: 10 36 50 51 52 ; allowed: 10 18 36 37 50 51 52; the reference works right after
PASS: 6 no transfer timed out, no recovery was needed
INFO: EEPROM 0x52 byte 0x0001 (module maker) = 0x07, one of the two values the vendor sensor drivers accept (0x07, 0x01)
steps 1-6: RESULT: PASS; the lines below are controls and do not change it
INFO: L control: legacy=1, read from absent 0x2a 'succeeds': 0x00 0x00 0x00 0x00 (the old fault, as expected)
INFO: L back to the vendor sequence: reference ok at the first attempt: …
INFO: K irq_sel=0: NACK LOST (returned 0x00); reference ok at the first attempt
INFO: K ack_irq=1: NACK seen (rc=1, … ms); reference ok at the first attempt
…
RESULT: PASS
```

On bus 2 step 4 reads `…, read from second chip 0x2d (n x its ID, m x NACK, 0 x other), …`; on bus 3
the reference lines carry the last line of the chip check.

The verdict and the exit code are those of steps 1-6. For the gate, a bus passes with `RESULT: PASS`
and, after `-L` and `-K`, no `WARN` line: `WARN` means the reference did not work at the first attempt
after a control (the line says at which attempt), and the `recover` lines printed under it show
which stage brought it back.

What will still fail on bus 4 with the rails on, until section 2.5 is settled: step 6 (`1 transfers
timed out, 1 recoveries`), now followed by the transfers before the timeout, the recovery line and,
in step 5, the pin levels during the hang. Step 5 itself passes if the reference works after the scan.

A fail of the old kind (what i2c-mt65xx gives) looks like:

```
FAIL: 3 read from absent 0x2a: rc=0 '0x00 0x00 0x00 0x00' (2 ms); must fail with 'No such device or address' within 500 ms
FAIL: 4 failed-then-real transfer: … bad steps in 20 loops
FAIL: 5 i2cdetect -r 4 rc=0 (… ms): unexpected addresses: 08 09 0a …
RESULT: FAIL (3)
```

Plain buses: boot the `all` variant only under the condition of section 4; `sh i2c_vnd_test.sh -b 1`
(reference: STK3337 at 0x47, register 0x3e = `0x5f`, mainline `stk3310.c:49,65`; allowed: 0c 47).

### Chips per bus (to judge `i2cdetect`)

7-bit addresses. Sources: `stock-i2c.txt`, the stock device tree, camera_port/NOTES.md section 1 for
the cameras (the stock `camera_*` nodes carry placeholders and 8-bit write addresses).

| Bus | Controller | Chips | Known ID |
|---|---|---|---|
| 0 | 0x11007000, plain | stock: `lm3697@36`, `ktd@37`, `lcd_bias@3e`, `cap_touch@5d`. Mainline binds a KTD3137 at **0x36** | KTD3137 reg 0x00 = 0x18 or 0x12 (mainline `ktd3137.c`). Stock has the two backlight chips as alternatives at 0x36/0x37: which one is fitted and at which address is known only from the mainline driver binding. `cap_touch@5d` is a placeholder (the touch panel is `NVT-ts-spi` in `stock-spi.txt`) |
| 1 | 0x11008000, plain | mainline tree: `magnetometer@c` AK09918, `light-sensor@47` STK3337. **Not in stock-i2c.txt** (stock has no chip on i2c1; its sensors sit behind the sensor hub). Not checked against stock | AK09918 reg 0x00, 0x01 = 0x48 0x0c; STK3337 reg 0x3e = 0x5f |
| 2 | 0x11009000, multi-channel | 0x10 S5KGM1 (rear main), 0x2d S5K4H7 (ultrawide), 0x50 and 0x51 EEPROMs, 0x0c AF coil, 0x60 `mtk-usb` | S5KGM1 0x0000 = 0x08 0xd1 (powered only while streaming or probing): the reference; S5K4H7 0x0000 = 0x48 0x7b: the second chip. Both read on the phone with the built-in driver (TEST_LOG.md) |
| 3 | 0x1100f000, multi-channel | 0x28 NFC (`nq-nci`), 0x08 `nfc` placeholder | CORE_RESET (`20 00 01 00`) answered with `40 00 01 00`, then the notification `60 00 0a 02 00 20 04 05 00 a4 01 10 36` (coordinator, with the built-in driver); read through `nfc_chipcheck`, which also raises the enable pin |
| 4 | 0x11011000, multi-channel | 0x36 OV13B10 (front), 0x10 depth sensor (vendor: OV2180), 0x37 GC02M1 (macro), EEPROMs 0x51 front, 0x50 macro, 0x52 depth, 0x18 AF placeholder | OV13B10 0x300a-c = 0x560d42, depth 0x300a-b = 0x2680, GC02M1 0xf0-f1 = 0x02e0, EEPROM 0x51 first 8 bytes `01 07 14 04 1d 0f 2d 18`, byte 0x0001 of each EEPROM 0x07 or 0x01 |
| 5 | 0x11016000, plain | 0x34 `subpmic_pmu`; stock 3.4 MHz push-pull. Disabled in our tree | none known |
| 6 | 0x1100d000, plain | none | |
| 7 | 0x11004000, plain | 0x55 SMB1351 charger, 0x60 WUSB3801 Type-C, 0x34 speaker amplifier, 0x21 FUSB303 (alternative Type-C chip) | none with a value I can give: WUSB3801 reg 0x01 is its ID register, value not in the mainline driver; the script takes two equal reads |
| 8 | 0x11005000, plain | none in the stock tree | |

## 6. Verified and assumed

Verified on the phone by the coordinator (first build, i2c4): NACK detection, the root cause
(section 2.3), FIFO, DMA and mixed transfers against known EEPROM content, 60 NACK-then-transfer
pairs, both sensors bound and streaming through the module.

Verified here (by reading or by running):
- the compat data and both register layouts, as in section 2 (files in `ref/`);
- every vendor line quoted (read in `ref/i2c-mtk.c`, `ref/i2c-mtk.h`, and under
  `/k/kernel/drivers/misc/mediatek/{cam_cal,imgsensor}` for the EEPROM addresses);
- `control_irq_sel = 1`, `ver = 2`, no `dma_ver`, `ch_offset_default = 0x100`, the `reg` values and
  the SCL/SDA GPIO numbers of i2c2/3/4 in the tree of the running stock system (`stock_running.dtb`);
- no chip at 0x20-0x23 on i2c4 in `stock-i2c.txt`, the stock tree, the cam_cal list, the vendor lens
  and flashlight drivers; the stock `dmesg.txt` has no I2C error line;
- the second build compiles with `W=1` without a warning, vermagic matches the server kernel;
  checkpatch: 0 errors, 0 warnings;
- the merged device trees differ from the combined tree only in the intended lines (`out/dtb-*.diff`);
- the script against mock `i2ctransfer`/`i2cdetect`/`dmesg` in dash and bash: good bus (exit 0, also
  with timeout lines of another bus in the log); three hang models (the transfer after a probe of
  0x21; the second transfer after 0x20; the first one but only inside one process), each told
  apart by the X1/X2 lines, step 6 FAIL with the records, pins printed during the hang; the old
  controller behaviour (three FAIL lines); buses 2 and 3 with their reference kinds; a run killed in
  the middle of X6 leaves the defaults.

Not verified (the second build has not run on the phone):
- everything in section 3.2 marked as mine, and which stages are needed;
- that the record and the debugfs file behave on the phone as in the mock (format, timing fields);
- that `/sys/kernel/debug/pinctrl/*/pins` shows the input level of a pin that is in I2C mode (the
  code reads the GPIO data-in register; `input-enable` is set for these pins in our tree);
- the hypothesis of section 2.5 and both explanations in section 2.4;
- that `ibi=1` raises an interrupt at all;
- buses 2 and 3 with this module: not run yet. They use the same code path as i2c4 (channel offset
  0x100), with their own DMA ranges from the stock tree;
- the idle power state of the EEPROMs (hence `-H`), the i2c0 and i2c1 chip list where it rests on the
  mainline device tree only.

Web search (`gsearch`, zone `i2c`): `I2C_CONTROL_IRQ_SEL` / `control_irq_sel`, `I2C_IBI`, and the
DEBUGSTAT layout returned nothing usable for this controller (one hit on a data sheet of an older
block, page not loaded); no captcha. No outside source was used.

## 7. Live checks needed (all read-only)

1. After any timeout or `WARN`: `dmesg | grep -i "nobody cared\|Disabling IRQ"` and
   `grep -i i2c /proc/interrupts` (the script prints both). A disabled interrupt explains a bus that
   stays dead until the module is reloaded or the phone rebooted.
2. `head -1 /sys/kernel/debug/i2c/i2c-4/xfer_ring`: transfers, recoveries, stray interrupts.
3. `grep "^pin 10[56] " /sys/kernel/debug/pinctrl/*/pins` at rest with the rails on: the fourth digit
   after `105: ` / `106: ` must be 1 (lines high). If it is not readable the pin part of `-X` says so.
4. In the i2c2 fault state of TEST_LOG.md (ultrawide powered, no clock, built-in driver or module):
   `grep "^pin 10[34] " /sys/kernel/debug/pinctrl/*/pins` (SCL2 = GPIO103, SDA2 = GPIO104). A 0 there
   settles section 2.4 for that case without any driver.
5. `grep -E "i2c_sel|infra_i2c_ap|infra_ap_dma" /sys/kernel/debug/clk/clk_summary` – the source clock,
   to check the timing line the module prints at probe.

## 8. Kernel configuration

- For the module and the test: nothing. `CONFIG_I2C_CHARDEV=y`, `CONFIG_MODULE_UNLOAD=y` are set.
- For permanent use on i2c0 and i2c7 the driver must be there before the display and USB probe:
  either load it from the initramfs, or build it in. It is a single file and can go into the
  combined kernel as `drivers/i2c/busses/i2c-mt6768.c` with a new `CONFIG_I2C_MT6768` (it does not
  clash with `CONFIG_I2C_MT65XX=y`: other driver name, other compatible).
- `CONFIG_DYNAMIC_DEBUG` and `CONFIG_OF_OVERLAY` are off and not needed.

## 9. Only the user can do

Nothing for i2c4 and i2c1. When i2c0 is moved: look whether the display lights up after the module
is loaded.

## 10. Open risks

- The scan timeout with the rails on (section 2.5) is not explained; step 6 fails on bus 4 in that
  state until it is. If a chip holds a line, the cure is in the power sequence of the cameras or in a
  bus recovery by clock pulses, not in the transfer code.
- The recovery stages of mine are untested (section 3.2). If one of them does harm, `recover=7`
  gives the vendor's behaviour back without a rebuild.
- A bus whose interrupt the kernel has disabled stays dead; the module only counts such interrupts
  so far. If the count is not zero the interrupt should be kept disabled outside transfers.
- First transfer on a moved bus happens at `insmod` (child probes). The worst case seen so far with
  this controller is a 2 s timeout per transfer, not a hang; the dangerous access (registers with
  the clock gated) is guarded.
- System suspend with a multi-channel bus (MULTI_DMA), speeds above 400 kHz, the CCU channel: not
  supported, see section 3.
- Drivers that need a repeated START between two writes or two reads in one transfer get a STOP
  instead (as on stock Android).
