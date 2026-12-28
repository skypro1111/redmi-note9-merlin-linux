// SPDX-License-Identifier: GPL-2.0-only
/*
 * I2C controller of the MediaTek MT6768, out-of-tree, for the Redmi Note 9
 * (merlin) on mainline Linux.
 *
 * A copy of drivers/i2c/busses/i2c-mt65xx.c (Copyright (c) 2014 MediaTek Inc.,
 * Xudong Chen) of 7.4-rc5-next, reduced to the MT6768 and changed to drive the
 * controller the way the vendor kernel of this phone does
 * (drivers/i2c/busses/i2c-mtk.c and i2c-mtk.h there; "c:N" and "h:N" below are
 * line numbers in those two files):
 *
 *  - ACK errors. The vendor sets CONTROL bit 7 (IRQ_SEL, "only for MT6768",
 *    h:354-357, c:879-880), keeps the two ACK error bits out of INTR_MASK
 *    (c:941-942) and reads them from INTR_STAT when the transfer completes
 *    (c:1116-1135). i2c-mt65xx does neither and reports no NACK on this SoC.
 *  - Transfers of up to 8 bytes go through the FIFO, longer ones through DMA
 *    (c:798-800, c:1047-1054, c:1173-1183). i2c-mt65xx always uses DMA.
 *  - Multi-channel controllers (i2c2, i2c3, i2c4: stock ch_offset_default =
 *    0x100). Reset and bus recovery are done on the shadow register set at
 *    offset 0 (c:386-421), the transfer is programmed on the channel at
 *    "merlin,ch-offset" (c:75-81). FIFO clear with the multi-channel bit
 *    (c:945-947, c:1122-1124), RESUME_ARBIT on the shadow START after a reset
 *    (c:1104-1107, c:1163-1170).
 *  - MCU_INTR (c:1056-1058), the SCL low timeout (c:836-850, c:939-940),
 *    DELAY_LEN 0xa (h:79, c:899).
 *  - A STOP between the messages of one transfer, except write-then-read to
 *    one address, which is one transaction with a repeated START
 *    (c:1218-1229, c:1242-1321).
 *
 * The bus timing is still computed by the mainline code: real chips answer
 * with it on this phone.
 *
 * "legacy=1" (module parameter, writable at run time) switches to the
 * unchanged i2c-mt65xx transfer code on the same registers. It is the control
 * for the tests in ../scripts/phone/i2c_vnd_test.sh, not a mode to use.
 *
 * Not from the vendor: the record of the last transfers
 * (/sys/kernel/debug/i2c/i2c-N/xfer_ring), and in mtk_i2c_recover() the stages
 * marked "ours" (see the "recover" parameter).
 */

#include <linux/clk.h>
#include <linux/completion.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/scatterlist.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/units.h>

/* INTR_STAT and INTR_MASK bits, h:50-62 */
#define I2C_BUS_ERR			(1 << 8)
#define I2C_IBI				(1 << 7)
#define I2C_DMAERR			(1 << 6)
#define I2C_TIMEOUT			(1 << 5)
#define I2C_RS_TRANSFER			(1 << 4)
#define I2C_ARB_LOST			(1 << 3)
#define I2C_HS_NACKERR			(1 << 2)
#define I2C_ACKERR			(1 << 1)
#define I2C_TRANSAC_COMP		(1 << 0)
#define I2C_INTR_ALL			0x01ff
#define I2C_ACK_ERRS			(I2C_HS_NACKERR | I2C_ACKERR)

/* START bits: bit 0 and 1 h:63-64, bits 14 and 15 only in i2c-mt65xx */
#define I2C_TRANSAC_START		(1 << 0)
#define I2C_RESUME_ARBIT		(1 << 1)
#define I2C_RS_MUL_CNFG			(1 << 15)
#define I2C_RS_MUL_TRIG			(1 << 14)

#define I2C_DCM_DISABLE			0x0000
#define I2C_IO_CONFIG_OPEN_DRAIN	0x0003	/* h:71 */
#define I2C_IO_CONFIG_PUSH_PULL		0x0000	/* h:72 */
#define I2C_SOFT_RST			0x0001	/* h:76 */
#define I2C_HANDSHAKE_RST		0x0020
#define I2C_FIFO_ADDR_CLR		0x0001	/* h:77 */
#define I2C_FIFO_ADDR_CLR_MCH		0x0004	/* h:78 */
#define I2C_DELAY_LEN			0x0002	/* i2c-mt65xx */
#define I2C_DELAY_LEN_VND		0x000a	/* h:79 "not use 0x02" */
#define I2C_TIMEOUT_EN			0x0001	/* h:86, OR-ed into TIMING at c:407, c:924 */
#define I2C_MCU_INTR_EN			0x0001	/* h:127 */
#define I2C_ST_START_CON		0x8001
#define I2C_FS_START_CON		0x1800
#define I2C_TIME_CLR_VALUE		0x0000
#define I2C_TIME_DEFAULT_VALUE		0x0003
#define I2C_WRRD_TRANAC_VALUE		0x0002	/* c:966 */
#define I2C_RD_TRANAC_VALUE		0x0001	/* c:973 */
#define I2C_SCL_MIS_COMP_VALUE		0x0000
#define I2C_CHN_CLR_FLAG		0x0000
#define I2C_RELIABILITY		0x0010
#define I2C_DMAACK_ENABLE		0x0008

#define I2C_DMA_CON_TX			0x0000	/* h:92 */
#define I2C_DMA_CON_RX			0x0001	/* h:93 */
#define I2C_DMA_ASYNC_MODE		0x0004
#define I2C_DMA_SKIP_CONFIG		0x0010
#define I2C_DMA_DIR_CHANGE		0x0200
#define I2C_DMA_START_EN		0x0001	/* h:94 */
#define I2C_DMA_INT_FLAG_NONE		0x0000	/* h:95 */
#define I2C_DMA_CLR_FLAG		0x0000	/* h:96 */
#define I2C_DMA_WARM_RST		0x0001	/* h:97 */
#define I2C_DMA_HARD_RST		0x0002
#define I2C_DMA_HANDSHAKE_RST		0x0004

#define MAX_SAMPLE_CNT_DIV		8
#define MAX_STEP_CNT_DIV		64
#define MAX_CLOCK_DIV_8BITS		256
#define MAX_CLOCK_DIV_5BITS		32
#define MAX_HS_STEP_CNT_DIV		8
#define I2C_STANDARD_MODE_BUFFER	(1000 / 3)
#define I2C_FAST_MODE_BUFFER		(300 / 3)
#define I2C_FAST_MODE_PLUS_BUFFER	(20 / 3)

/* CONTROL bits, h:117-125 */
#define I2C_CONTROL_RS                  (0x1 << 1)
#define I2C_CONTROL_DMA_EN              (0x1 << 2)
#define I2C_CONTROL_CLK_EXT_EN          (0x1 << 3)
#define I2C_CONTROL_DIR_CHANGE          (0x1 << 4)
#define I2C_CONTROL_ACKERR_DET_EN       (0x1 << 5)
#define I2C_CONTROL_TRANSFER_LEN_CHANGE (0x1 << 6)
#define I2C_CONTROL_IRQ_SEL             (0x1 << 7)
#define I2C_CONTROL_DMAACK_EN           (0x1 << 8)
#define I2C_CONTROL_ASYNC_MODE          (0x1 << 9)
#define I2C_CONTROL_WRAPPER             (0x1 << 0)

#define I2C_FIFO_SIZE			8	/* c:798 */
#define I2C_MAX_MSG_LEN			4096	/* h:108, c:1250 */
#define I2C_MAX_SCL_LOW_TIME		2	/* ms, h:133 */
#define I2C_LSAMPLE_MSK			0x1c0	/* h:134 */
#define I2C_LSTEP_MSK			0x3f	/* h:135 */
#define I2C_IRQ_STORM			8

#define I2C_RING_NUM			128	/* transfers kept for xfer_ring */
#define I2C_RING_DUMP			16	/* of them logged with a failure */

/* Stages of mtk_i2c_recover(), the bits of the "recover" parameter */
#define I2C_RCV_FIFO			BIT(0)	/* c:1092-1097, c:1122-1124 */
#define I2C_RCV_INIT			BIT(1)	/* c:1103, c:1164 */
#define I2C_RCV_KICK			BIT(2)	/* c:1104-1107, c:1165-1168 */
#define I2C_RCV_KICK_ALWAYS		BIT(3)	/* ours */
#define I2C_RCV_CHAN			BIT(4)	/* ours, the reset of i2c-mt65xx */
#define I2C_RCV_PRE			BIT(5)	/* ours */
#define I2C_RCV_POST			BIT(6)	/* ours */
#define I2C_RCV_VENDOR			(I2C_RCV_FIFO | I2C_RCV_INIT | I2C_RCV_KICK)
#define I2C_RCV_ALL			0x7f

#define I2C_DRV_NAME		"i2c-mt6768"

/**
 * enum i2c_mt65xx_clks - Clocks enumeration for MT65XX I2C
 *
 * @I2C_MT65XX_CLK_MAIN: main clock for i2c bus
 * @I2C_MT65XX_CLK_DMA:  DMA clock for i2c via DMA
 * @I2C_MT65XX_CLK_PMIC: PMIC clock for i2c from PMIC
 * @I2C_MT65XX_CLK_ARB:  Arbitrator clock for i2c
 * @I2C_MT65XX_CLK_MAX:  Number of supported clocks
 */
enum i2c_mt65xx_clks {
	I2C_MT65XX_CLK_MAIN = 0,
	I2C_MT65XX_CLK_DMA,
	I2C_MT65XX_CLK_PMIC,
	I2C_MT65XX_CLK_ARB,
	I2C_MT65XX_CLK_MAX
};

static const char * const i2c_mt65xx_clk_ids[I2C_MT65XX_CLK_MAX] = {
	"main", "dma", "pmic", "arb"
};

/* DMA registers, h:147-165 */
enum DMA_REGS_OFFSET {
	OFFSET_INT_FLAG = 0x0,
	OFFSET_INT_EN = 0x04,
	OFFSET_EN = 0x08,
	OFFSET_RST = 0x0c,
	OFFSET_CON = 0x18,
	OFFSET_TX_MEM_ADDR = 0x1c,
	OFFSET_RX_MEM_ADDR = 0x20,
	OFFSET_TX_LEN = 0x24,
	OFFSET_RX_LEN = 0x28,
	OFFSET_TX_4G_MODE = 0x54,	/* TX_MEM_ADDR2, h:161 */
	OFFSET_RX_4G_MODE = 0x58,	/* RX_MEM_ADDR2, h:162 */
};

enum mtk_trans_op {
	I2C_MASTER_WR = 1,
	I2C_MASTER_RD,
	I2C_MASTER_WRRD,
};

enum I2C_REGS_OFFSET {
	OFFSET_DATA_PORT,
	OFFSET_SLAVE_ADDR,
	OFFSET_INTR_MASK,
	OFFSET_INTR_STAT,
	OFFSET_CONTROL,
	OFFSET_TRANSFER_LEN,
	OFFSET_TRANSAC_LEN,
	OFFSET_DELAY_LEN,
	OFFSET_TIMING,
	OFFSET_START,
	OFFSET_EXT_CONF,
	OFFSET_FIFO_STAT,
	OFFSET_FIFO_THRESH,
	OFFSET_FIFO_ADDR_CLR,
	OFFSET_IO_CONFIG,
	OFFSET_HS,
	OFFSET_SOFTRESET,
	OFFSET_DCM_EN,
	OFFSET_MULTI_DMA,
	OFFSET_DEBUGSTAT,
	OFFSET_DEBUGCTRL,
	OFFSET_TRANSFER_LEN_AUX,
	OFFSET_CLOCK_DIV,
	OFFSET_LTIMING,
	OFFSET_SCL_MIS_COMP_POINT,
	OFFSET_SDA_TIMING,
	OFFSET_MCU_INTR,
	OFFSET_HW_TIMEOUT,
	OFFSET_ERROR,
	/*
	 * Not on this controller. Named only in branches of the copied
	 * i2c-mt65xx code that mt6768_compat never takes.
	 */
	OFFSET_PATH_DIR,
	OFFSET_SCL_HIGH_LOW_RATIO,
	OFFSET_HS_SCL_HIGH_LOW_RATIO,
	OFFSET_STA_STO_AC_TIMING,
	OFFSET_HS_STA_STO_AC_TIMING,
};

/*
 * The "v2" layout of i2c-mt65xx. It is the vendor's I2C_REGS_OFFSET_V2
 * (h:253-303, selected by "ver = 2" of i2c_common in the stock device tree)
 * for every register both name. Not in the vendor list: SDA_TIMING 0x3c and
 * SCL_MIS_COMP_POINT 0x90 (written by the mainline timing code, which works
 * here). MULTI_DMA and DCM_EN are not touched by this driver.
 */
static const u16 mt_i2c_regs_v2[] = {
	[OFFSET_DATA_PORT] = 0x0,		/* h:254 */
	[OFFSET_SLAVE_ADDR] = 0x4,		/* h:255 */
	[OFFSET_INTR_MASK] = 0x8,		/* h:256 */
	[OFFSET_INTR_STAT] = 0xc,		/* h:257 */
	[OFFSET_CONTROL] = 0x10,		/* h:258 */
	[OFFSET_TRANSFER_LEN] = 0x14,		/* h:259 */
	[OFFSET_TRANSAC_LEN] = 0x18,		/* h:260 */
	[OFFSET_DELAY_LEN] = 0x1c,		/* h:261 */
	[OFFSET_TIMING] = 0x20,			/* h:262 */
	[OFFSET_START] = 0x24,			/* h:263 */
	[OFFSET_EXT_CONF] = 0x28,		/* h:264 */
	[OFFSET_LTIMING] = 0x2c,		/* h:265 */
	[OFFSET_HS] = 0x30,			/* h:270 */
	[OFFSET_IO_CONFIG] = 0x34,		/* h:271 */
	[OFFSET_FIFO_ADDR_CLR] = 0x38,		/* h:266 */
	[OFFSET_SDA_TIMING] = 0x3c,		/* i2c-mt65xx only */
	[OFFSET_MCU_INTR] = 0x40,		/* h:282 */
	[OFFSET_TRANSFER_LEN_AUX] = 0x44,	/* h:272 */
	[OFFSET_CLOCK_DIV] = 0x48,		/* h:273 */
	[OFFSET_HW_TIMEOUT] = 0x4c,		/* h:274 */
	[OFFSET_SOFTRESET] = 0x50,		/* h:267 */
	[OFFSET_ERROR] = 0x84,			/* h:290 */
	[OFFSET_MULTI_DMA] = 0x8c,		/* i2c-mt65xx; vendor: 0xf8c, h:297 */
	[OFFSET_SCL_MIS_COMP_POINT] = 0x90,	/* i2c-mt65xx only */
	[OFFSET_DEBUGSTAT] = 0xe4,		/* h:275 */
	[OFFSET_DEBUGCTRL] = 0xe8,		/* h:276 */
	[OFFSET_FIFO_STAT] = 0xf4,		/* h:277 */
	[OFFSET_FIFO_THRESH] = 0xf8,		/* h:278 */
	[OFFSET_DCM_EN] = 0xf88,
};

struct mtk_i2c_compatible {
	const struct i2c_adapter_quirks *quirks;
	const u16 *regs;
	unsigned char pmic_i2c: 1;
	unsigned char dcm: 1;
	unsigned char auto_restart: 1;
	unsigned char aux_len_reg: 1;
	unsigned char timing_adjust: 1;
	unsigned char dma_sync: 1;
	unsigned char ltiming_adjust: 1;
	unsigned char apdma_sync: 1;
	unsigned char max_dma_support;
};

struct mtk_i2c_ac_timing {
	u16 htiming;
	u16 ltiming;
	u16 hs;
	u16 ext;
	u16 inter_clk_div;
	u16 scl_hl_ratio;
	u16 hs_scl_hl_ratio;
	u16 sta_stop;
	u16 hs_sta_stop;
	u16 sda_timing;
};

/* The module parameters as they were when the transfer began */
struct mtk_i2c_knobs {
	bool legacy;
	bool irq_sel;
	bool ack_irq;
	bool rs_trig;
	bool hw_timeout;
	bool timeout_en;
	bool mcu_intr;
	bool ibi;
	unsigned int fifo_max;
	unsigned int trace;
	unsigned int recover;
};

/* One transfer as kept in the ring and printed by mtk_i2c_rec_fmt() */
struct mtk_i2c_rec {
	u64 t_us;		/* START written, microseconds since boot */
	u32 seq;
	u32 us;			/* START to the wake-up of the caller */
	u32 irq_us;		/* START to the first interrupt, 0 = none came */
	s16 ret;
	u16 addr, wlen, rlen;
	u16 ctl, ctl_rb, mask;
	u16 raw[4], stat, late, start, fifo, dbg, err;
	/* before anything was written for this transfer */
	u16 pre_stat, pre_start, pre_dbg, pre_fifo;
	u8 irqs;
	u8 how;			/* index into mtk_i2c_how[] */
};

struct mtk_i2c {
	struct i2c_adapter adap;	/* i2c host adapter */
	struct device *dev;
	struct completion msg_complete;
	struct i2c_timings timing_info;

	/* set in i2c probe */
	void __iomem *base;		/* i2c base addr: the shadow set */
	void __iomem *pdmabase;		/* dma base address*/
	u32 ch_offset;			/* channel of the AP, 0 on plain buses */
	int irq;
	struct clk_bulk_data clocks[I2C_MT65XX_CLK_MAX]; /* clocks for i2c */
	bool have_pmic;			/* can use i2c pins from PMIC */
	bool use_push_pull;		/* IO config push-pull mode */

	u16 irq_stat;			/* interrupt status */
	u16 irq_raw[4];			/* INTR_STAT as read by each interrupt */
	u8 irq_cnt;
	u16 done_mask;			/* bits that end the transaction */
	bool xfer_on;			/* clocks on: the ISR may touch registers */
	u8 hw_mode;			/* who initialised the block: 1 vendor way, 2 legacy */
	struct mtk_i2c_knobs k;
	ktime_t t_start;		/* START written */
	ktime_t t_irq;			/* first interrupt of the transfer */
	ktime_t t_wake;			/* the caller woke up */
	struct mtk_i2c_rec cur;		/* the transfer under way */
	struct mtk_i2c_rec ring[I2C_RING_NUM];
	spinlock_t ring_lock;		/* an entry of ring[] while it is written */
	u32 ring_seq;			/* transfers so far = number of the next one */
	u32 ring_dumped;		/* entries below this were logged already */
	u32 recov_cnt;			/* runs of mtk_i2c_recover() */
	u32 irq_stray;			/* interrupts outside a transfer, not handled */
	unsigned int clk_src_div;
	unsigned int clk_src_hz;	/* source clock after the internal divider */
	u16 scl_timeout;		/* HW_TIMEOUT value, 0 = none */
	unsigned int speed_hz;		/* The speed in transfer */
	enum mtk_trans_op op;
	u16 timing_reg;
	u16 high_speed_reg;
	u16 ltiming_reg;
	unsigned char auto_restart;
	bool ignore_restart_irq;
	struct mtk_i2c_ac_timing ac_timing;
	const struct mtk_i2c_compatible *dev_comp;
};

/*
 * Module parameters, all writable under /sys/module/i2c_mt6768/parameters/.
 * The defaults are what the vendor kernel does on the MT6768. The others exist
 * to find out, on the phone, which difference to i2c-mt65xx loses the NACK.
 */
static bool legacy;
module_param(legacy, bool, 0644);
MODULE_PARM_DESC(legacy, "use the unchanged i2c-mt65xx transfer code (test control)");

static bool irq_sel = true;
module_param(irq_sel, bool, 0644);
MODULE_PARM_DESC(irq_sel, "set CONTROL bit 7 (IRQ_SEL), as the vendor does on MT6768");

static bool ack_irq;
module_param(ack_irq, bool, 0644);
MODULE_PARM_DESC(ack_irq, "unmask the ACK error interrupts (i2c-mt65xx does, the vendor does not)");

static unsigned int fifo_max = I2C_FIFO_SIZE;
module_param(fifo_max, uint, 0644);
MODULE_PARM_DESC(fifo_max, "longest message sent through the FIFO, 0..8; 0 = always DMA");

static bool rs_trig;
module_param(rs_trig, bool, 0644);
MODULE_PARM_DESC(rs_trig, "set START bit 14 as i2c-mt65xx does (the vendor writes 0x1)");

static bool hw_timeout = true;
module_param(hw_timeout, bool, 0644);
MODULE_PARM_DESC(hw_timeout, "program the SCL low timeout and unmask TIMEOUT and BUS_ERR");

static bool timeout_en;
module_param(timeout_en, bool, 0644);
MODULE_PARM_DESC(timeout_en, "OR 0x1 into TIMING as the vendor does (it is also the step count LSB)");

static bool mcu_intr = true;
module_param(mcu_intr, bool, 0644);
MODULE_PARM_DESC(mcu_intr, "write MCU_INTR before START, as the vendor does");

static bool ibi;
module_param(ibi, bool, 0644);
MODULE_PARM_DESC(ibi, "unmask INTR_STAT bit 7 (IBI); the vendor leaves it masked");

static unsigned int recover = I2C_RCV_ALL;
module_param(recover, uint, 0644);
MODULE_PARM_DESC(recover, "recovery stages: 1 FIFO clear, 2 shadow reset, 4 RESUME_ARBIT as the vendor (7 = vendor), 8 RESUME_ARBIT after every reset, 0x10 channel reset if START stays set, 0x20 check START before a transfer, 0x40 and after a failed one");

static unsigned int trace = 1;
module_param(trace, uint, 0644);
MODULE_PARM_DESC(trace, "kernel log: 0 nothing, 1 failures other than NACK (rate limited) and recoveries, 2 the same unlimited plus the transfers before each failure, 3 also every NACK, 4 every transfer");

/**
 * struct i2c_spec_values:
 * @min_low_ns: min LOW period of the SCL clock
 * @min_su_sta_ns: min set-up time for a repeated START condition
 * @max_hd_dat_ns: max data hold time
 * @min_su_dat_ns: min data set-up time
 */
struct i2c_spec_values {
	unsigned int min_low_ns;
	unsigned int min_su_sta_ns;
	unsigned int max_hd_dat_ns;
	unsigned int min_su_dat_ns;
};

static const struct i2c_spec_values standard_mode_spec = {
	.min_low_ns = 4700 + I2C_STANDARD_MODE_BUFFER,
	.min_su_sta_ns = 4700 + I2C_STANDARD_MODE_BUFFER,
	.max_hd_dat_ns = 3450 - I2C_STANDARD_MODE_BUFFER,
	.min_su_dat_ns = 250 + I2C_STANDARD_MODE_BUFFER,
};

static const struct i2c_spec_values fast_mode_spec = {
	.min_low_ns = 1300 + I2C_FAST_MODE_BUFFER,
	.min_su_sta_ns = 600 + I2C_FAST_MODE_BUFFER,
	.max_hd_dat_ns = 900 - I2C_FAST_MODE_BUFFER,
	.min_su_dat_ns = 100 + I2C_FAST_MODE_BUFFER,
};

static const struct i2c_spec_values fast_mode_plus_spec = {
	.min_low_ns = 500 + I2C_FAST_MODE_PLUS_BUFFER,
	.min_su_sta_ns = 260 + I2C_FAST_MODE_PLUS_BUFFER,
	.max_hd_dat_ns = 400 - I2C_FAST_MODE_PLUS_BUFFER,
	.min_su_dat_ns = 50 + I2C_FAST_MODE_PLUS_BUFFER,
};

/*
 * No zero-length messages (as mt8183_i2c_quirks of i2c-mt65xx, which the
 * mainline MT6768 entry uses); at most 4096 bytes in one message (h:108,
 * c:1250).
 */
static const struct i2c_adapter_quirks mt6768_i2c_quirks = {
	.flags = I2C_AQ_NO_ZERO_LEN,
	.max_read_len = I2C_MAX_MSG_LEN,
	.max_write_len = I2C_MAX_MSG_LEN,
};

/* mt6768_compat of i2c-mt65xx, unchanged but for the quirks */
static const struct mtk_i2c_compatible mt6768_compat = {
	.quirks = &mt6768_i2c_quirks,
	.regs = mt_i2c_regs_v2,
	.pmic_i2c = 0,
	.dcm = 0,
	.auto_restart = 1,
	.aux_len_reg = 1,
	.timing_adjust = 1,
	.dma_sync = 1,
	.ltiming_adjust = 1,
	.apdma_sync = 0,
	.max_dma_support = 36,
};

static const struct of_device_id mtk_i2c_of_match[] = {
	{ .compatible = "merlin,mt6768-i2c", .data = &mt6768_compat },
	{}
};
MODULE_DEVICE_TABLE(of, mtk_i2c_of_match);

/* Channel registers: where a transfer is programmed (i2c_readw/i2c_writew, c:75-77) */
static u16 mtk_i2c_readw(struct mtk_i2c *i2c, enum I2C_REGS_OFFSET reg)
{
	return readw(i2c->base + i2c->ch_offset + i2c->dev_comp->regs[reg]);
}

static void mtk_i2c_writew(struct mtk_i2c *i2c, u16 val,
			   enum I2C_REGS_OFFSET reg)
{
	writew(val, i2c->base + i2c->ch_offset + i2c->dev_comp->regs[reg]);
}

/*
 * Shadow registers at offset 0 (i2c_readw_shadow/i2c_writew_shadow, c:79-81).
 * On a plain bus they are the channel registers.
 */
static u16 mtk_i2c_readw_shadow(struct mtk_i2c *i2c, enum I2C_REGS_OFFSET reg)
{
	return readw(i2c->base + i2c->dev_comp->regs[reg]);
}

static void mtk_i2c_writew_shadow(struct mtk_i2c *i2c, u16 val,
				  enum I2C_REGS_OFFSET reg)
{
	writew(val, i2c->base + i2c->dev_comp->regs[reg]);
}

static u16 mtk_i2c_io_config(struct mtk_i2c *i2c)
{
	return i2c->use_push_pull ? I2C_IO_CONFIG_PUSH_PULL :
				    I2C_IO_CONFIG_OPEN_DRAIN;
}

/*
 * Reset the controller the vendor way: mt_i2c_init_hw(), c:386-421. Everything
 * goes to the shadow set; the channel registers are written again by every
 * transfer.
 */
static void mtk_i2c_init_hw_vnd(struct mtk_i2c *i2c)
{
	u16 stat;

	mtk_i2c_writew_shadow(i2c, 0, OFFSET_INTR_MASK);
	stat = mtk_i2c_readw_shadow(i2c, OFFSET_INTR_STAT);
	mtk_i2c_writew_shadow(i2c, stat, OFFSET_INTR_STAT);

	mtk_i2c_writew_shadow(i2c, I2C_SOFT_RST, OFFSET_SOFTRESET);
	mtk_i2c_writew_shadow(i2c, mtk_i2c_io_config(i2c), OFFSET_IO_CONFIG);
	mtk_i2c_writew_shadow(i2c, i2c->ac_timing.htiming |
			      (i2c->k.timeout_en ? I2C_TIMEOUT_EN : 0),
			      OFFSET_TIMING);
	mtk_i2c_writew_shadow(i2c, i2c->ac_timing.ltiming, OFFSET_LTIMING);
	mtk_i2c_writew_shadow(i2c, i2c->ac_timing.hs, OFFSET_HS);

	/* DMA warm reset, EN must read 0 after it */
	writel(I2C_DMA_WARM_RST, i2c->pdmabase + OFFSET_RST);
	udelay(5);
	if (readl(i2c->pdmabase + OFFSET_EN))
		dev_warn(i2c->dev, "DMA still enabled after a warm reset\n");

	i2c->hw_mode = 1;
}

/* mtk_i2c_init_hw() of i2c-mt65xx, unchanged; it works on the channel set */
static void mtk_i2c_init_hw_legacy(struct mtk_i2c *i2c)
{
	u16 control_reg;
	u16 intr_stat_reg;
	u16 ext_conf_val;

	mtk_i2c_writew(i2c, I2C_CHN_CLR_FLAG, OFFSET_START);
	intr_stat_reg = mtk_i2c_readw(i2c, OFFSET_INTR_STAT);
	mtk_i2c_writew(i2c, intr_stat_reg, OFFSET_INTR_STAT);

	if (i2c->dev_comp->apdma_sync) {
		writel(I2C_DMA_WARM_RST, i2c->pdmabase + OFFSET_RST);
		udelay(10);
		writel(I2C_DMA_CLR_FLAG, i2c->pdmabase + OFFSET_RST);
		udelay(10);
		writel(I2C_DMA_HANDSHAKE_RST | I2C_DMA_HARD_RST,
		       i2c->pdmabase + OFFSET_RST);
		mtk_i2c_writew(i2c, I2C_HANDSHAKE_RST | I2C_SOFT_RST,
			       OFFSET_SOFTRESET);
		udelay(10);
		writel(I2C_DMA_CLR_FLAG, i2c->pdmabase + OFFSET_RST);
		mtk_i2c_writew(i2c, I2C_CHN_CLR_FLAG, OFFSET_SOFTRESET);
	} else {
		writel(I2C_DMA_HARD_RST, i2c->pdmabase + OFFSET_RST);
		udelay(50);
		writel(I2C_DMA_CLR_FLAG, i2c->pdmabase + OFFSET_RST);
		mtk_i2c_writew(i2c, I2C_SOFT_RST, OFFSET_SOFTRESET);
	}

	/* Set ioconfig */
	if (i2c->use_push_pull)
		mtk_i2c_writew(i2c, I2C_IO_CONFIG_PUSH_PULL, OFFSET_IO_CONFIG);
	else
		mtk_i2c_writew(i2c, I2C_IO_CONFIG_OPEN_DRAIN, OFFSET_IO_CONFIG);

	if (i2c->dev_comp->dcm)
		mtk_i2c_writew(i2c, I2C_DCM_DISABLE, OFFSET_DCM_EN);

	mtk_i2c_writew(i2c, i2c->timing_reg, OFFSET_TIMING);
	mtk_i2c_writew(i2c, i2c->high_speed_reg, OFFSET_HS);
	if (i2c->dev_comp->ltiming_adjust)
		mtk_i2c_writew(i2c, i2c->ltiming_reg, OFFSET_LTIMING);

	if (i2c->speed_hz <= I2C_MAX_STANDARD_MODE_FREQ)
		ext_conf_val = I2C_ST_START_CON;
	else
		ext_conf_val = I2C_FS_START_CON;

	if (i2c->dev_comp->timing_adjust) {
		ext_conf_val = i2c->ac_timing.ext;
		mtk_i2c_writew(i2c, i2c->ac_timing.inter_clk_div,
			       OFFSET_CLOCK_DIV);
		mtk_i2c_writew(i2c, I2C_SCL_MIS_COMP_VALUE,
			       OFFSET_SCL_MIS_COMP_POINT);
		mtk_i2c_writew(i2c, i2c->ac_timing.sda_timing,
			       OFFSET_SDA_TIMING);

		if (i2c->dev_comp->ltiming_adjust) {
			mtk_i2c_writew(i2c, i2c->ac_timing.htiming,
				       OFFSET_TIMING);
			mtk_i2c_writew(i2c, i2c->ac_timing.hs, OFFSET_HS);
			mtk_i2c_writew(i2c, i2c->ac_timing.ltiming,
				       OFFSET_LTIMING);
		} else {
			mtk_i2c_writew(i2c, i2c->ac_timing.scl_hl_ratio,
				       OFFSET_SCL_HIGH_LOW_RATIO);
			mtk_i2c_writew(i2c, i2c->ac_timing.hs_scl_hl_ratio,
				       OFFSET_HS_SCL_HIGH_LOW_RATIO);
			mtk_i2c_writew(i2c, i2c->ac_timing.sta_stop,
				       OFFSET_STA_STO_AC_TIMING);
			mtk_i2c_writew(i2c, i2c->ac_timing.hs_sta_stop,
				       OFFSET_HS_STA_STO_AC_TIMING);
		}
	}
	mtk_i2c_writew(i2c, ext_conf_val, OFFSET_EXT_CONF);

	/* If use i2c pin from PMIC mt6397 side, need set PATH_DIR first */
	if (i2c->have_pmic)
		mtk_i2c_writew(i2c, I2C_CONTROL_WRAPPER, OFFSET_PATH_DIR);

	control_reg = I2C_CONTROL_ACKERR_DET_EN |
		      I2C_CONTROL_CLK_EXT_EN | I2C_CONTROL_DMA_EN;
	if (i2c->dev_comp->dma_sync)
		control_reg |= I2C_CONTROL_DMAACK_EN | I2C_CONTROL_ASYNC_MODE;

	mtk_i2c_writew(i2c, control_reg, OFFSET_CONTROL);
	mtk_i2c_writew(i2c, I2C_DELAY_LEN, OFFSET_DELAY_LEN);

	i2c->hw_mode = 2;
}

static const struct i2c_spec_values *mtk_i2c_get_spec(unsigned int speed)
{
	if (speed <= I2C_MAX_STANDARD_MODE_FREQ)
		return &standard_mode_spec;
	else if (speed <= I2C_MAX_FAST_MODE_FREQ)
		return &fast_mode_spec;
	else
		return &fast_mode_plus_spec;
}

static int mtk_i2c_max_step_cnt(unsigned int target_speed)
{
	if (target_speed > I2C_MAX_FAST_MODE_PLUS_FREQ)
		return MAX_HS_STEP_CNT_DIV;
	else
		return MAX_STEP_CNT_DIV;
}

static int mtk_i2c_get_clk_div_restri(struct mtk_i2c *i2c,
				      unsigned int sample_cnt)
{
	int clk_div_restri = 0;

	if (i2c->dev_comp->ltiming_adjust == 0)
		return 0;

	if (sample_cnt == 1) {
		if (i2c->ac_timing.inter_clk_div == 0)
			clk_div_restri = 0;
		else
			clk_div_restri = 1;
	} else {
		if (i2c->ac_timing.inter_clk_div == 0)
			clk_div_restri = -1;
		else if (i2c->ac_timing.inter_clk_div == 1)
			clk_div_restri = 0;
		else
			clk_div_restri = 1;
	}

	return clk_div_restri;
}

/*
 * Check and Calculate i2c ac-timing
 *
 * Hardware design:
 * sample_ns = (HZ_PER_GHZ * (sample_cnt + 1)) / clk_src
 * xxx_cnt_div =  spec->min_xxx_ns / sample_ns
 *
 * Sample_ns is rounded down for xxx_cnt_div would be greater
 * than the smallest spec.
 * The sda_timing is chosen as the middle value between
 * the largest and smallest.
 */
static int mtk_i2c_check_ac_timing(struct mtk_i2c *i2c,
				   unsigned int clk_src,
				   unsigned int check_speed,
				   unsigned int step_cnt,
				   unsigned int sample_cnt)
{
	const struct i2c_spec_values *spec;
	unsigned int su_sta_cnt, low_cnt, high_cnt, max_step_cnt;
	unsigned int sda_max, sda_min, max_sta_cnt = 0x3f;
	unsigned int clk_ns, sample_ns;

	if (!i2c->dev_comp->timing_adjust)
		return 0;

	if (i2c->dev_comp->ltiming_adjust)
		max_sta_cnt = 0x100;

	spec = mtk_i2c_get_spec(check_speed);

	sample_ns = div_u64(1ULL * HZ_PER_GHZ * (sample_cnt + 1), clk_src);
	if (i2c->dev_comp->ltiming_adjust)
		clk_ns = HZ_PER_GHZ / clk_src;
	else
		clk_ns = sample_ns / 2;

	su_sta_cnt = DIV_ROUND_UP(spec->min_su_sta_ns +
				  i2c->timing_info.scl_int_delay_ns, clk_ns);
	if (su_sta_cnt > max_sta_cnt)
		return -1;

	low_cnt = DIV_ROUND_UP(spec->min_low_ns, sample_ns);
	max_step_cnt = mtk_i2c_max_step_cnt(check_speed);
	if ((2 * step_cnt) > low_cnt && low_cnt < max_step_cnt) {
		if (low_cnt > step_cnt) {
			high_cnt = 2 * step_cnt - low_cnt;
		} else {
			high_cnt = step_cnt;
			low_cnt = step_cnt;
		}
	} else {
		return -2;
	}

	sda_max = spec->max_hd_dat_ns / sample_ns;
	if (sda_max > low_cnt)
		sda_max = 0;

	sda_min = DIV_ROUND_UP(spec->min_su_dat_ns, sample_ns);
	if (sda_min < low_cnt)
		sda_min = 0;

	if (sda_min > sda_max)
		return -3;

	if (check_speed > I2C_MAX_FAST_MODE_PLUS_FREQ) {
		if (i2c->dev_comp->ltiming_adjust) {
			i2c->ac_timing.hs = I2C_TIME_DEFAULT_VALUE |
				(sample_cnt << 12) | (high_cnt << 8);
			i2c->ac_timing.ltiming &= ~GENMASK(15, 9);
			i2c->ac_timing.ltiming |= (sample_cnt << 12) |
				(low_cnt << 9);
			i2c->ac_timing.ext &= ~GENMASK(7, 1);
			i2c->ac_timing.ext |= (su_sta_cnt << 1) | (1 << 0);
		} else {
			i2c->ac_timing.hs_scl_hl_ratio = (1 << 12) |
				(high_cnt << 6) | low_cnt;
			i2c->ac_timing.hs_sta_stop = (su_sta_cnt << 8) |
				su_sta_cnt;
		}
		i2c->ac_timing.sda_timing &= ~GENMASK(11, 6);
		i2c->ac_timing.sda_timing |= (1 << 12) |
			((sda_max + sda_min) / 2) << 6;
	} else {
		if (i2c->dev_comp->ltiming_adjust) {
			i2c->ac_timing.htiming = (sample_cnt << 8) | (high_cnt);
			i2c->ac_timing.ltiming = (sample_cnt << 6) | (low_cnt);
			i2c->ac_timing.ext = (su_sta_cnt << 8) | (1 << 0);
		} else {
			i2c->ac_timing.scl_hl_ratio = (1 << 12) |
				(high_cnt << 6) | low_cnt;
			i2c->ac_timing.sta_stop = (su_sta_cnt << 8) |
				su_sta_cnt;
		}

		i2c->ac_timing.sda_timing = (1 << 12) |
			(sda_max + sda_min) / 2;
	}

	return 0;
}

/*
 * Calculate i2c port speed
 *
 * Hardware design:
 * i2c_bus_freq = parent_clk / (clock_div * 2 * sample_cnt * step_cnt)
 * clock_div: fixed in hardware, but may be various in different SoCs
 *
 * The calculation want to pick the highest bus frequency that is still
 * less than or equal to i2c->speed_hz. The calculation try to get
 * sample_cnt and step_cn
 */
static int mtk_i2c_calculate_speed(struct mtk_i2c *i2c, unsigned int clk_src,
				   unsigned int target_speed,
				   unsigned int *timing_step_cnt,
				   unsigned int *timing_sample_cnt)
{
	unsigned int step_cnt;
	unsigned int sample_cnt;
	unsigned int max_step_cnt;
	unsigned int base_sample_cnt = MAX_SAMPLE_CNT_DIV;
	unsigned int base_step_cnt;
	unsigned int opt_div;
	unsigned int best_mul;
	unsigned int cnt_mul;
	int ret = -EINVAL;
	int clk_div_restri = 0;

	if (target_speed > I2C_MAX_HIGH_SPEED_MODE_FREQ)
		target_speed = I2C_MAX_HIGH_SPEED_MODE_FREQ;

	max_step_cnt = mtk_i2c_max_step_cnt(target_speed);
	base_step_cnt = max_step_cnt;
	/* Find the best combination */
	opt_div = DIV_ROUND_UP(clk_src >> 1, target_speed);
	best_mul = MAX_SAMPLE_CNT_DIV * max_step_cnt;

	/* Search for the best pair (sample_cnt, step_cnt) with
	 * 0 < sample_cnt < MAX_SAMPLE_CNT_DIV
	 * 0 < step_cnt < max_step_cnt
	 * sample_cnt * step_cnt >= opt_div
	 * optimizing for sample_cnt * step_cnt being minimal
	 */
	for (sample_cnt = 1; sample_cnt <= MAX_SAMPLE_CNT_DIV; sample_cnt++) {
		clk_div_restri = mtk_i2c_get_clk_div_restri(i2c, sample_cnt);
		step_cnt = DIV_ROUND_UP(opt_div + clk_div_restri, sample_cnt);
		cnt_mul = step_cnt * sample_cnt;
		if (step_cnt > max_step_cnt)
			continue;

		if (cnt_mul < best_mul) {
			ret = mtk_i2c_check_ac_timing(i2c, clk_src,
				target_speed, step_cnt - 1, sample_cnt - 1);
			if (ret)
				continue;

			best_mul = cnt_mul;
			base_sample_cnt = sample_cnt;
			base_step_cnt = step_cnt;
			if (best_mul == (opt_div + clk_div_restri))
				break;
		}
	}

	if (ret)
		return -EINVAL;

	sample_cnt = base_sample_cnt;
	step_cnt = base_step_cnt;

	if ((clk_src / (2 * (sample_cnt * step_cnt - clk_div_restri))) >
		target_speed) {
		/* In this case, hardware can't support such
		 * low i2c_bus_freq
		 */
		dev_dbg(i2c->dev, "Unsupported speed (%uhz)\n",	target_speed);
		return -EINVAL;
	}

	*timing_step_cnt = step_cnt - 1;
	*timing_sample_cnt = sample_cnt - 1;

	return 0;
}

/* i2c-mt65xx, but it says whether a timing was found and with which clock */
static int mtk_i2c_set_speed(struct mtk_i2c *i2c, unsigned int parent_clk)
{
	unsigned int clk_src;
	unsigned int step_cnt;
	unsigned int sample_cnt;
	unsigned int l_step_cnt;
	unsigned int l_sample_cnt;
	unsigned int target_speed;
	unsigned int clk_div;
	unsigned int max_clk_div;
	int ret;

	target_speed = i2c->speed_hz;
	parent_clk /= i2c->clk_src_div;

	if (i2c->dev_comp->timing_adjust && i2c->dev_comp->ltiming_adjust)
		max_clk_div = MAX_CLOCK_DIV_5BITS;
	else if (i2c->dev_comp->timing_adjust)
		max_clk_div = MAX_CLOCK_DIV_8BITS;
	else
		max_clk_div = 1;

	for (clk_div = 1; clk_div <= max_clk_div; clk_div++) {
		clk_src = parent_clk / clk_div;
		i2c->ac_timing.inter_clk_div = clk_div - 1;

		if (target_speed > I2C_MAX_FAST_MODE_PLUS_FREQ) {
			/* Set master code speed register */
			ret = mtk_i2c_calculate_speed(i2c, clk_src,
						      I2C_MAX_FAST_MODE_FREQ,
						      &l_step_cnt,
						      &l_sample_cnt);
			if (ret < 0)
				continue;

			i2c->timing_reg = (l_sample_cnt << 8) | l_step_cnt;

			/* Set the high speed mode register */
			ret = mtk_i2c_calculate_speed(i2c, clk_src,
						      target_speed, &step_cnt,
						      &sample_cnt);
			if (ret < 0)
				continue;

			i2c->high_speed_reg = I2C_TIME_DEFAULT_VALUE |
					(sample_cnt << 12) | (step_cnt << 8);

			if (i2c->dev_comp->ltiming_adjust)
				i2c->ltiming_reg =
					(l_sample_cnt << 6) | l_step_cnt |
					(sample_cnt << 12) | (step_cnt << 9);
		} else {
			ret = mtk_i2c_calculate_speed(i2c, clk_src,
						      target_speed, &l_step_cnt,
						      &l_sample_cnt);
			if (ret < 0)
				continue;

			i2c->timing_reg = (l_sample_cnt << 8) | l_step_cnt;

			/* Disable the high speed transaction */
			i2c->high_speed_reg = I2C_TIME_CLR_VALUE;

			if (i2c->dev_comp->ltiming_adjust)
				i2c->ltiming_reg =
					(l_sample_cnt << 6) | l_step_cnt;
		}

		i2c->clk_src_hz = clk_src;
		return 0;
	}

	return -EINVAL;
}

/*
 * The record of a transfer. Every transfer goes into a ring that is read from
 * /sys/kernel/debug/i2c/i2c-N/xfer_ring; the "trace" parameter decides what
 * also goes to the kernel log (CONFIG_DYNAMIC_DEBUG is off in this kernel, so
 * dev_dbg would print nothing). The vendor keeps such a record too
 * (record_i2c_info(), c:238, dumped at c:266).
 *
 * "ctl" is CONTROL as written and as read back, "raw" INTR_STAT as read by
 * each interrupt, "stat" their sum, "late" INTR_STAT as read by the caller
 * after the wait, "start", "fifo", "dbg", "err" START, FIFO_STAT, DEBUGSTAT
 * and ERROR at that time (before any recovery). "pre" is INTR_STAT / START /
 * DEBUGSTAT / FIFO_STAT of the channel before the first write of the transfer:
 * what the transfer before left behind. "us" is the time from the write of
 * START to the wake-up, "irq_us" to the first interrupt, "t" the time of START
 * in microseconds since boot, "#" the number of the transfer on this bus.
 */
enum { I2C_HOW_FIFO, I2C_HOW_DMA, I2C_HOW_LEGACY };
static const char * const mtk_i2c_how[] = { "fifo", "dma", "legacy" };

#define I2C_REC_LINE			256

static void mtk_i2c_rec_fmt(char *buf, const struct mtk_i2c_rec *r)
{
	scnprintf(buf, I2C_REC_LINE,
		  "%s a=%02x w=%u r=%u ctl=%04x/%04x mask=%04x irqs=%u raw=%04x,%04x,%04x,%04x stat=%04x late=%04x start=%04x fifo=%04x dbg=%04x err=%04x ret=%d pre=%04x/%04x/%04x/%04x us=%u irq_us=%u t=%llu #%u",
		  mtk_i2c_how[r->how], r->addr, r->wlen, r->rlen, r->ctl,
		  r->ctl_rb, r->mask, r->irqs, r->raw[0], r->raw[1], r->raw[2],
		  r->raw[3], r->stat, r->late, r->start, r->fifo, r->dbg, r->err,
		  r->ret, r->pre_stat, r->pre_start, r->pre_dbg, r->pre_fifo,
		  r->us, r->irq_us, r->t_us, r->seq);
}

/* At the entry of a transfer, before any register is written for it */
static void mtk_i2c_rec_begin(struct mtk_i2c *i2c, struct i2c_msg *msg,
			      struct i2c_msg *rd, u8 how)
{
	struct mtk_i2c_rec *r = &i2c->cur;

	memset(r, 0, sizeof(*r));
	r->how = how;
	r->addr = msg->addr;
	if (rd) {
		r->wlen = msg->len;
		r->rlen = rd->len;
	} else if (msg->flags & I2C_M_RD) {
		r->rlen = msg->len;
	} else {
		r->wlen = msg->len;
	}

	r->pre_stat = mtk_i2c_readw(i2c, OFFSET_INTR_STAT);
	r->pre_start = mtk_i2c_readw(i2c, OFFSET_START);
	r->pre_dbg = mtk_i2c_readw(i2c, OFFSET_DEBUGSTAT);
	r->pre_fifo = mtk_i2c_readw(i2c, OFFSET_FIFO_STAT);

	/* overwritten when START is written; a transfer may fail before */
	i2c->t_start = ktime_get();
	i2c->t_wake = i2c->t_start;
}

/*
 * After the wait, before any recovery and with the clocks on: complete the
 * record, put it into the ring and log what "trace" asks for.
 */
static void mtk_i2c_rec_end(struct mtk_i2c *i2c, u16 control, u16 mask,
			    u16 late, u16 start_reg, int ret)
{
	static DEFINE_RATELIMIT_STATE(rs, 5 * HZ, 10);
	const unsigned int lvl = i2c->k.trace;
	const bool fail = ret && ret != -ENXIO;
	struct mtk_i2c_rec *r = &i2c->cur;
	char line[I2C_REC_LINE];
	unsigned long flags;
	u32 first, n;

	r->t_us = ktime_to_us(i2c->t_start);
	r->us = ktime_us_delta(i2c->t_wake, i2c->t_start);
	r->irqs = i2c->irq_cnt;
	if (r->irqs)
		r->irq_us = ktime_us_delta(i2c->t_irq, i2c->t_start);
	r->ret = ret;
	r->ctl = control;
	r->ctl_rb = mtk_i2c_readw(i2c, OFFSET_CONTROL);
	r->mask = mask;
	memcpy(r->raw, i2c->irq_raw, sizeof(r->raw));
	r->stat = i2c->irq_stat;
	r->late = late;
	r->start = start_reg;
	r->fifo = mtk_i2c_readw(i2c, OFFSET_FIFO_STAT);
	r->dbg = mtk_i2c_readw(i2c, OFFSET_DEBUGSTAT);
	r->err = mtk_i2c_readw(i2c, OFFSET_ERROR);
	r->seq = i2c->ring_seq;

	spin_lock_irqsave(&i2c->ring_lock, flags);
	i2c->ring[r->seq % I2C_RING_NUM] = *r;
	i2c->ring_seq++;
	spin_unlock_irqrestore(&i2c->ring_lock, flags);

	if (!lvl || (!ret && lvl < 4) || (ret == -ENXIO && lvl < 3))
		return;
	if (lvl == 1 && !__ratelimit(&rs))
		return;

	mtk_i2c_rec_fmt(line, r);
	dev_info(i2c->dev, "%s\n", line);

	if (!fail || lvl < 2)
		return;

	/*
	 * What led to the failure: the transfers before it that were not
	 * logged yet, oldest first. This thread is the only writer of the
	 * ring (the adapter is locked), so it may read it without the lock.
	 */
	first = r->seq > I2C_RING_DUMP ? r->seq - I2C_RING_DUMP : 0;
	first = max(first, i2c->ring_dumped);
	for (n = first; n < r->seq; n++) {
		const struct mtk_i2c_rec *o = &i2c->ring[n % I2C_RING_NUM];

		if (lvl >= 4 || (o->ret == -ENXIO && lvl >= 3) ||
		    (o->ret && o->ret != -ENXIO))
			continue;	/* it has its own line already */
		mtk_i2c_rec_fmt(line, o);
		dev_info(i2c->dev, "ring %s\n", line);
	}
	i2c->ring_dumped = r->seq + 1;
}

static int mtk_i2c_ring_show(struct seq_file *s, void *unused)
{
	struct mtk_i2c *i2c = s->private;
	char line[I2C_REC_LINE];
	struct mtk_i2c_rec r;
	unsigned long flags;
	u32 end, n;

	end = READ_ONCE(i2c->ring_seq);
	seq_printf(s, "# %s: %u transfers, %u recoveries, %u stray interrupts; trace=%u recover=0x%x\n",
		   dev_name(i2c->dev), end, READ_ONCE(i2c->recov_cnt),
		   READ_ONCE(i2c->irq_stray), READ_ONCE(trace),
		   READ_ONCE(recover));

	for (n = end > I2C_RING_NUM ? end - I2C_RING_NUM : 0; n < end; n++) {
		spin_lock_irqsave(&i2c->ring_lock, flags);
		r = i2c->ring[n % I2C_RING_NUM];
		spin_unlock_irqrestore(&i2c->ring_lock, flags);
		if (r.seq != n)
			continue;	/* overwritten meanwhile */
		mtk_i2c_rec_fmt(line, &r);
		seq_printf(s, "%s\n", line);
	}

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(mtk_i2c_ring);

/*
 * START of the channel, after waiting up to 200 us for bit 0 to clear: the
 * interrupt can come while the STOP is still on the wire.
 */
static u16 mtk_i2c_start_settled(struct mtk_i2c *i2c)
{
	unsigned int i;
	u16 start_reg;

	for (i = 0; i < 20; i++) {
		start_reg = mtk_i2c_readw(i2c, OFFSET_START);
		if (!(start_reg & I2C_TRANSAC_START))
			break;
		udelay(10);
	}

	return start_reg;
}

/* START, INTR_STAT and DEBUGSTAT of the channel and of the shadow set */
static void mtk_i2c_peek(struct mtk_i2c *i2c, u16 *v)
{
	v[0] = mtk_i2c_readw(i2c, OFFSET_START);
	v[1] = mtk_i2c_readw(i2c, OFFSET_INTR_STAT);
	v[2] = mtk_i2c_readw(i2c, OFFSET_DEBUGSTAT);
	v[3] = mtk_i2c_readw_shadow(i2c, OFFSET_START);
	v[4] = mtk_i2c_readw_shadow(i2c, OFFSET_INTR_STAT);
	v[5] = mtk_i2c_readw_shadow(i2c, OFFSET_DEBUGSTAT);
}

/*
 * Bring the controller back after a transfer that did not end by itself.
 *
 * What the vendor does at this point (the stages of "recover" in brackets):
 *  - no interrupt within the timeout, c:1078-1115: FIFO_ADDR_CLR with the
 *    multi-channel bit [1], c:1092-1097; mt_i2c_init_hw() on the shadow set
 *    [2], c:1103; RESUME_ARBIT to the shadow START if the channel START
 *    showed that bit [4], c:1104-1107;
 *  - an error interrupt, c:1116-1172: FIFO_ADDR_CLR = 0x5 [1], c:1122-1124;
 *    nothing more if the channel completed the transaction itself (c:1156-1160:
 *    the NACK case); else mt_i2c_init_hw() [2] and RESUME_ARBIT without a
 *    condition [4], c:1163-1168.
 * @vnd_kick says whether the vendor would write RESUME_ARBIT here.
 *
 * Ours, because the phone showed the above not to be enough once a transaction
 * hangs with START bit 0 still set (after legacy=1, after ack_irq=1):
 *  - [8] RESUME_ARBIT after every reset of a multi-channel bus;
 *  - [0x10] if START bit 0 of the channel survives all that: clear the channel
 *    START and reset the channel the way mtk_i2c_init_hw() of i2c-mt65xx does
 *    (it recovered this bus after its own timeouts), and RESUME_ARBIT again.
 *
 * Always one line in the log (trace >= 1): the three registers of the channel
 * and of the shadow set before, after the vendor stages and after ours, and
 * which stages ran / which are enabled.
 */
static void mtk_i2c_recover(struct mtk_i2c *i2c, const char *why, bool vnd_kick)
{
	static DEFINE_RATELIMIT_STATE(rs, 5 * HZ, 10);
	const unsigned int st = i2c->k.recover;
	const bool mch = i2c->ch_offset != 0;
	unsigned int ran = 0;
	u16 a[6], b[6], c[6];

	mtk_i2c_peek(i2c, a);

	if (st & I2C_RCV_FIFO) {
		mtk_i2c_writew(i2c, mch ? I2C_FIFO_ADDR_CLR_MCH |
			       I2C_FIFO_ADDR_CLR : I2C_FIFO_ADDR_CLR,
			       OFFSET_FIFO_ADDR_CLR);
		ran |= I2C_RCV_FIFO;
	}
	if (st & I2C_RCV_INIT) {
		mtk_i2c_init_hw_vnd(i2c);
		ran |= I2C_RCV_INIT;
	}
	if (mch && (st & I2C_RCV_KICK) && vnd_kick) {
		mtk_i2c_writew_shadow(i2c, I2C_RESUME_ARBIT, OFFSET_START);
		ran |= I2C_RCV_KICK;
	} else if (mch && (st & I2C_RCV_KICK_ALWAYS)) {
		mtk_i2c_writew_shadow(i2c, I2C_RESUME_ARBIT, OFFSET_START);
		ran |= I2C_RCV_KICK_ALWAYS;
	}

	mtk_i2c_peek(i2c, b);
	memcpy(c, b, sizeof(c));

	if (mch && (st & I2C_RCV_CHAN) && (b[0] & I2C_TRANSAC_START)) {
		mtk_i2c_writew(i2c, I2C_CHN_CLR_FLAG, OFFSET_START);
		mtk_i2c_writew(i2c, I2C_SOFT_RST, OFFSET_SOFTRESET);
		mtk_i2c_writew_shadow(i2c, I2C_RESUME_ARBIT, OFFSET_START);
		ran |= I2C_RCV_CHAN;
		mtk_i2c_peek(i2c, c);
	}

	i2c->recov_cnt++;

	if (!i2c->k.trace || (i2c->k.trace == 1 && !__ratelimit(&rs)))
		return;

	dev_info(i2c->dev,
		 "recover %s ran=%02x/%02x ch start,stat,dbg %04x,%04x,%04x > %04x,%04x,%04x > %04x,%04x,%04x shadow %04x,%04x,%04x > %04x,%04x,%04x > %04x,%04x,%04x%s\n",
		 why, ran, st, a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1],
		 c[2], a[3], a[4], a[5], b[3], b[4], b[5], c[3], c[4], c[5],
		 (c[0] & I2C_TRANSAC_START) ? " STILL BUSY" : "");
}

/*
 * mtk_i2c_do_transfer() of i2c-mt65xx. Added: the interrupt record and the
 * log line (register reads only). Removed: the dev_dbg register dump.
 */
static int mtk_i2c_do_transfer_legacy(struct mtk_i2c *i2c, struct i2c_msg *msgs,
				      int num, int left_num)
{
	u16 addr_reg;
	u16 start_reg;
	u16 control_reg;
	u16 restart_flag = 0;
	u16 dma_sync = 0;
	u32 reg_4g_mode;
	u32 reg_dma_reset;
	u8 *dma_rd_buf = NULL;
	u8 *dma_wr_buf = NULL;
	dma_addr_t rpaddr = 0;
	dma_addr_t wpaddr = 0;
	int ret;

	i2c->irq_stat = 0;
	i2c->irq_cnt = 0;
	memset(i2c->irq_raw, 0, sizeof(i2c->irq_raw));

	/* Not in i2c-mt65xx: the record. It only reads registers. */
	mtk_i2c_rec_begin(i2c, msgs, i2c->op == I2C_MASTER_WRRD ? msgs + 1 : NULL,
			  I2C_HOW_LEGACY);

	if (i2c->auto_restart)
		restart_flag = I2C_RS_TRANSFER;

	reinit_completion(&i2c->msg_complete);

	if (i2c->dev_comp->apdma_sync &&
	    i2c->op != I2C_MASTER_WRRD && num > 1) {
		mtk_i2c_writew(i2c, 0x00, OFFSET_DEBUGCTRL);
		writel(I2C_DMA_HANDSHAKE_RST | I2C_DMA_WARM_RST,
		       i2c->pdmabase + OFFSET_RST);

		ret = readw_poll_timeout(i2c->pdmabase + OFFSET_RST,
					 reg_dma_reset,
					 !(reg_dma_reset & I2C_DMA_WARM_RST),
					 0, 100);
		if (ret) {
			dev_err(i2c->dev, "DMA warm reset timeout\n");
			return -ETIMEDOUT;
		}

		writel(I2C_DMA_CLR_FLAG, i2c->pdmabase + OFFSET_RST);
		mtk_i2c_writew(i2c, I2C_HANDSHAKE_RST, OFFSET_SOFTRESET);
		mtk_i2c_writew(i2c, I2C_CHN_CLR_FLAG, OFFSET_SOFTRESET);
		mtk_i2c_writew(i2c, I2C_RELIABILITY | I2C_DMAACK_ENABLE,
			       OFFSET_DEBUGCTRL);
	}

	control_reg = mtk_i2c_readw(i2c, OFFSET_CONTROL) &
			~(I2C_CONTROL_DIR_CHANGE | I2C_CONTROL_RS);
	if ((i2c->speed_hz > I2C_MAX_FAST_MODE_PLUS_FREQ) || (left_num >= 1))
		control_reg |= I2C_CONTROL_RS;

	if (i2c->op == I2C_MASTER_WRRD)
		control_reg |= I2C_CONTROL_DIR_CHANGE | I2C_CONTROL_RS;

	mtk_i2c_writew(i2c, control_reg, OFFSET_CONTROL);

	addr_reg = i2c_8bit_addr_from_msg(msgs);
	mtk_i2c_writew(i2c, addr_reg, OFFSET_SLAVE_ADDR);

	/* Clear interrupt status */
	mtk_i2c_writew(i2c, restart_flag | I2C_HS_NACKERR | I2C_ACKERR |
			    I2C_ARB_LOST | I2C_TRANSAC_COMP, OFFSET_INTR_STAT);

	mtk_i2c_writew(i2c, I2C_FIFO_ADDR_CLR, OFFSET_FIFO_ADDR_CLR);

	/* Enable interrupt */
	mtk_i2c_writew(i2c, restart_flag | I2C_HS_NACKERR | I2C_ACKERR |
			    I2C_ARB_LOST | I2C_TRANSAC_COMP, OFFSET_INTR_MASK);

	/* Set transfer and transaction len */
	if (i2c->op == I2C_MASTER_WRRD) {
		if (i2c->dev_comp->aux_len_reg) {
			mtk_i2c_writew(i2c, msgs->len, OFFSET_TRANSFER_LEN);
			mtk_i2c_writew(i2c, (msgs + 1)->len,
					    OFFSET_TRANSFER_LEN_AUX);
		} else {
			mtk_i2c_writew(i2c, msgs->len | ((msgs + 1)->len) << 8,
					    OFFSET_TRANSFER_LEN);
		}
		mtk_i2c_writew(i2c, I2C_WRRD_TRANAC_VALUE, OFFSET_TRANSAC_LEN);
	} else {
		mtk_i2c_writew(i2c, msgs->len, OFFSET_TRANSFER_LEN);
		mtk_i2c_writew(i2c, num, OFFSET_TRANSAC_LEN);
	}

	if (i2c->dev_comp->apdma_sync) {
		dma_sync = I2C_DMA_SKIP_CONFIG | I2C_DMA_ASYNC_MODE;
		if (i2c->op == I2C_MASTER_WRRD)
			dma_sync |= I2C_DMA_DIR_CHANGE;
	}

	/* Prepare buffer data to start transfer */
	if (i2c->op == I2C_MASTER_RD) {
		writel(I2C_DMA_INT_FLAG_NONE, i2c->pdmabase + OFFSET_INT_FLAG);
		writel(I2C_DMA_CON_RX | dma_sync, i2c->pdmabase + OFFSET_CON);

		dma_rd_buf = i2c_get_dma_safe_msg_buf(msgs, 1);
		if (!dma_rd_buf)
			return -ENOMEM;

		rpaddr = dma_map_single(i2c->dev, dma_rd_buf,
					msgs->len, DMA_FROM_DEVICE);
		if (dma_mapping_error(i2c->dev, rpaddr)) {
			i2c_put_dma_safe_msg_buf(dma_rd_buf, msgs, false);

			return -ENOMEM;
		}

		if (i2c->dev_comp->max_dma_support > 32) {
			reg_4g_mode = upper_32_bits(rpaddr);
			writel(reg_4g_mode, i2c->pdmabase + OFFSET_RX_4G_MODE);
		}

		writel((u32)rpaddr, i2c->pdmabase + OFFSET_RX_MEM_ADDR);
		writel(msgs->len, i2c->pdmabase + OFFSET_RX_LEN);
	} else if (i2c->op == I2C_MASTER_WR) {
		writel(I2C_DMA_INT_FLAG_NONE, i2c->pdmabase + OFFSET_INT_FLAG);
		writel(I2C_DMA_CON_TX | dma_sync, i2c->pdmabase + OFFSET_CON);

		dma_wr_buf = i2c_get_dma_safe_msg_buf(msgs, 1);
		if (!dma_wr_buf)
			return -ENOMEM;

		wpaddr = dma_map_single(i2c->dev, dma_wr_buf,
					msgs->len, DMA_TO_DEVICE);
		if (dma_mapping_error(i2c->dev, wpaddr)) {
			i2c_put_dma_safe_msg_buf(dma_wr_buf, msgs, false);

			return -ENOMEM;
		}

		if (i2c->dev_comp->max_dma_support > 32) {
			reg_4g_mode = upper_32_bits(wpaddr);
			writel(reg_4g_mode, i2c->pdmabase + OFFSET_TX_4G_MODE);
		}

		writel((u32)wpaddr, i2c->pdmabase + OFFSET_TX_MEM_ADDR);
		writel(msgs->len, i2c->pdmabase + OFFSET_TX_LEN);
	} else {
		writel(I2C_DMA_CLR_FLAG, i2c->pdmabase + OFFSET_INT_FLAG);
		writel(I2C_DMA_CLR_FLAG | dma_sync, i2c->pdmabase + OFFSET_CON);

		dma_wr_buf = i2c_get_dma_safe_msg_buf(msgs, 1);
		if (!dma_wr_buf)
			return -ENOMEM;

		wpaddr = dma_map_single(i2c->dev, dma_wr_buf,
					msgs->len, DMA_TO_DEVICE);
		if (dma_mapping_error(i2c->dev, wpaddr)) {
			i2c_put_dma_safe_msg_buf(dma_wr_buf, msgs, false);

			return -ENOMEM;
		}

		dma_rd_buf = i2c_get_dma_safe_msg_buf((msgs + 1), 1);
		if (!dma_rd_buf) {
			dma_unmap_single(i2c->dev, wpaddr,
					 msgs->len, DMA_TO_DEVICE);

			i2c_put_dma_safe_msg_buf(dma_wr_buf, msgs, false);

			return -ENOMEM;
		}

		rpaddr = dma_map_single(i2c->dev, dma_rd_buf,
					(msgs + 1)->len,
					DMA_FROM_DEVICE);
		if (dma_mapping_error(i2c->dev, rpaddr)) {
			dma_unmap_single(i2c->dev, wpaddr,
					 msgs->len, DMA_TO_DEVICE);

			i2c_put_dma_safe_msg_buf(dma_wr_buf, msgs, false);
			i2c_put_dma_safe_msg_buf(dma_rd_buf, (msgs + 1), false);

			return -ENOMEM;
		}

		if (i2c->dev_comp->max_dma_support > 32) {
			reg_4g_mode = upper_32_bits(wpaddr);
			writel(reg_4g_mode, i2c->pdmabase + OFFSET_TX_4G_MODE);

			reg_4g_mode = upper_32_bits(rpaddr);
			writel(reg_4g_mode, i2c->pdmabase + OFFSET_RX_4G_MODE);
		}

		writel((u32)wpaddr, i2c->pdmabase + OFFSET_TX_MEM_ADDR);
		writel((u32)rpaddr, i2c->pdmabase + OFFSET_RX_MEM_ADDR);
		writel(msgs->len, i2c->pdmabase + OFFSET_TX_LEN);
		writel((msgs + 1)->len, i2c->pdmabase + OFFSET_RX_LEN);
	}

	writel(I2C_DMA_START_EN, i2c->pdmabase + OFFSET_EN);

	if (!i2c->auto_restart) {
		start_reg = I2C_TRANSAC_START;
	} else {
		start_reg = I2C_TRANSAC_START | I2C_RS_MUL_TRIG;
		if (left_num >= 1)
			start_reg |= I2C_RS_MUL_CNFG;
	}
	i2c->t_start = ktime_get();
	mtk_i2c_writew(i2c, start_reg, OFFSET_START);

	ret = wait_for_completion_timeout(&i2c->msg_complete,
					  i2c->adap.timeout);
	i2c->t_wake = ktime_get();

	/* Clear interrupt mask */
	mtk_i2c_writew(i2c, ~(restart_flag | I2C_HS_NACKERR | I2C_ACKERR |
			    I2C_ARB_LOST | I2C_TRANSAC_COMP), OFFSET_INTR_MASK);

	/* Not in i2c-mt65xx: the record. It only reads registers. */
	mtk_i2c_rec_end(i2c, control_reg,
			restart_flag | I2C_HS_NACKERR | I2C_ACKERR |
			I2C_ARB_LOST | I2C_TRANSAC_COMP,
			mtk_i2c_readw(i2c, OFFSET_INTR_STAT),
			mtk_i2c_readw(i2c, OFFSET_START),
			!ret ? -ETIMEDOUT :
			(i2c->irq_stat & (I2C_HS_NACKERR | I2C_ACKERR)) ? -ENXIO : 0);

	if (i2c->op == I2C_MASTER_WR) {
		dma_unmap_single(i2c->dev, wpaddr,
				 msgs->len, DMA_TO_DEVICE);

		i2c_put_dma_safe_msg_buf(dma_wr_buf, msgs, true);
	} else if (i2c->op == I2C_MASTER_RD) {
		dma_unmap_single(i2c->dev, rpaddr,
				 msgs->len, DMA_FROM_DEVICE);

		i2c_put_dma_safe_msg_buf(dma_rd_buf, msgs, true);
	} else {
		dma_unmap_single(i2c->dev, wpaddr, msgs->len,
				 DMA_TO_DEVICE);
		dma_unmap_single(i2c->dev, rpaddr, (msgs + 1)->len,
				 DMA_FROM_DEVICE);

		i2c_put_dma_safe_msg_buf(dma_wr_buf, msgs, true);
		i2c_put_dma_safe_msg_buf(dma_rd_buf, (msgs + 1), true);
	}

	if (ret == 0) {
		dev_dbg(i2c->dev, "addr: %x, transfer timeout\n", msgs->addr);
		mtk_i2c_init_hw_legacy(i2c);
		return -ETIMEDOUT;
	}

	if (i2c->irq_stat & (I2C_HS_NACKERR | I2C_ACKERR)) {
		dev_dbg(i2c->dev, "addr: %x, transfer ACK error\n", msgs->addr);
		mtk_i2c_init_hw_legacy(i2c);
		return -ENXIO;
	}

	return 0;
}

/* mtk_i2c_transfer() of i2c-mt65xx without its clock and regulator handling */
static int mtk_i2c_transfer_legacy(struct mtk_i2c *i2c, struct i2c_msg msgs[],
				   int num)
{
	int ret;
	int left_num = num;
	bool write_then_read_en = false;

	i2c->auto_restart = i2c->dev_comp->auto_restart;

	/* checking if we can skip restart and optimize using WRRD mode */
	if (num == 2) {
		if (!(msgs[0].flags & I2C_M_RD) && (msgs[1].flags & I2C_M_RD) &&
		    msgs[0].addr == msgs[1].addr) {
			i2c->auto_restart = 0;
			write_then_read_en = true;
		}
	}

	if (i2c->auto_restart && num >= 2 &&
		i2c->speed_hz > I2C_MAX_FAST_MODE_PLUS_FREQ)
		/* ignore the first restart irq after the master code,
		 * otherwise the first transfer will be discarded.
		 */
		i2c->ignore_restart_irq = true;
	else
		i2c->ignore_restart_irq = false;

	while (left_num--) {
		if (!msgs->buf) {
			dev_dbg(i2c->dev, "data buffer is NULL.\n");
			return -EINVAL;
		}

		if (msgs->flags & I2C_M_RD)
			i2c->op = I2C_MASTER_RD;
		else
			i2c->op = I2C_MASTER_WR;

		if (write_then_read_en) {
			/* combined two messages into one transaction */
			i2c->op = I2C_MASTER_WRRD;
			left_num--;
		}

		/* always use DMA mode. */
		ret = mtk_i2c_do_transfer_legacy(i2c, msgs, num, left_num);
		if (ret < 0)
			return ret;

		if (i2c->op == I2C_MASTER_WRRD)
			msgs += 2;
		else
			msgs++;
	}
	/* the return value is number of executed messages */
	return num;
}

static int mtk_i2c_stat_to_errno(u16 stat)
{
	if (stat & I2C_ACK_ERRS)
		return -ENXIO;
	if (stat & I2C_ARB_LOST)
		return -EAGAIN;
	if (stat & I2C_TIMEOUT)
		return -ETIMEDOUT;
	return -EIO;
}

/*
 * One transaction the vendor way (mt_i2c_do_transfer(), c:781-1187): @msg
 * alone, or @msg written and @rd read after a repeated START.
 */
static int mtk_i2c_xfer_one(struct mtk_i2c *i2c, struct i2c_msg *msg,
			    struct i2c_msg *rd)
{
	const struct mtk_i2c_knobs *k = &i2c->k;
	const bool mch = i2c->ch_offset != 0;
	struct i2c_msg *wmsg = NULL, *rmsg = NULL;
	u8 *wbuf = NULL, *rbuf = NULL;
	dma_addr_t wpaddr = 0, rpaddr = 0;
	u16 control, int_mask, stat, late, start_reg;
	u16 end_ok = I2C_TRANSAC_COMP;
	unsigned long left;
	unsigned int i;
	bool use_dma, recovered = false;
	int ret = 0;

	if (rd) {
		wmsg = msg;
		rmsg = rd;
		i2c->op = I2C_MASTER_WRRD;
	} else if (msg->flags & I2C_M_RD) {
		rmsg = msg;
		i2c->op = I2C_MASTER_RD;
	} else {
		wmsg = msg;
		i2c->op = I2C_MASTER_WR;
	}

	/* FIFO up to 8 bytes, DMA above: c:798-800 */
	use_dma = (wmsg && wmsg->len > k->fifo_max) ||
		  (rmsg && rmsg->len > k->fifo_max);

	/* What the transfer before left behind, read before any write below */
	mtk_i2c_rec_begin(i2c, msg, rd, use_dma ? I2C_HOW_DMA : I2C_HOW_FIFO);

	/*
	 * Ours: START bit 0 still set means that the transaction before never
	 * ended; a new START would wait behind it for the whole timeout.
	 */
	if ((k->recover & I2C_RCV_PRE) &&
	    (i2c->cur.pre_start & I2C_TRANSAC_START) &&
	    (mtk_i2c_start_settled(i2c) & I2C_TRANSAC_START))
		mtk_i2c_recover(i2c, "before", true);

	if (use_dma && wmsg) {
		wbuf = i2c_get_dma_safe_msg_buf(wmsg, 1);
		if (!wbuf)
			return -ENOMEM;

		wpaddr = dma_map_single(i2c->dev, wbuf, wmsg->len,
					DMA_TO_DEVICE);
		if (dma_mapping_error(i2c->dev, wpaddr)) {
			i2c_put_dma_safe_msg_buf(wbuf, wmsg, false);
			return -ENOMEM;
		}
	}

	if (use_dma && rmsg) {
		rbuf = i2c_get_dma_safe_msg_buf(rmsg, 1);
		if (!rbuf) {
			ret = -ENOMEM;
			goto out_dma;
		}

		rpaddr = dma_map_single(i2c->dev, rbuf, rmsg->len,
					DMA_FROM_DEVICE);
		if (dma_mapping_error(i2c->dev, rpaddr)) {
			i2c_put_dma_safe_msg_buf(rbuf, rmsg, false);
			rbuf = NULL;
			ret = -ENOMEM;
			goto out_dma;
		}
	}

	i2c->irq_stat = 0;
	i2c->irq_cnt = 0;
	memset(i2c->irq_raw, 0, sizeof(i2c->irq_raw));
	reinit_completion(&i2c->msg_complete);

	/*
	 * The channel has its own copy of every register, and a reset through
	 * the shadow set may clear it: write all of them, as c:836-936 does.
	 */
	if (k->hw_timeout)
		mtk_i2c_writew(i2c, i2c->scl_timeout, OFFSET_HW_TIMEOUT); /* c:847 */
	mtk_i2c_writew(i2c, i2c->ac_timing.inter_clk_div, OFFSET_CLOCK_DIV); /* c:856 */

	control = I2C_CONTROL_ACKERR_DET_EN | I2C_CONTROL_CLK_EXT_EN; /* c:867 */
	if (use_dma)							/* c:869 */
		control |= I2C_CONTROL_DMA_EN | I2C_CONTROL_DMAACK_EN |
			   I2C_CONTROL_ASYNC_MODE;
	if (i2c->op == I2C_MASTER_WRRD)					/* c:877 */
		control |= I2C_CONTROL_DIR_CHANGE | I2C_CONTROL_RS;
	if (k->irq_sel)							/* c:879 */
		control |= I2C_CONTROL_IRQ_SEL;
	mtk_i2c_writew(i2c, control, OFFSET_CONTROL);

	mtk_i2c_writew(i2c, i2c->ac_timing.ext, OFFSET_EXT_CONF);	/* c:884 */
	mtk_i2c_writew(i2c, I2C_DELAY_LEN_VND, OFFSET_DELAY_LEN);	/* c:899 */
	mtk_i2c_writew(i2c, mtk_i2c_io_config(i2c), OFFSET_IO_CONFIG);	/* c:910 */
	mtk_i2c_writew(i2c, i2c->ac_timing.htiming |			/* c:924 */
		       (k->timeout_en ? I2C_TIMEOUT_EN : 0), OFFSET_TIMING);
	mtk_i2c_writew(i2c, i2c->ac_timing.ltiming, OFFSET_LTIMING);	/* c:927 */
	mtk_i2c_writew(i2c, i2c->ac_timing.hs, OFFSET_HS);		/* c:928 */
	/* the two below are written by the i2c-mt65xx timing code only */
	mtk_i2c_writew(i2c, I2C_SCL_MIS_COMP_VALUE, OFFSET_SCL_MIS_COMP_POINT);
	mtk_i2c_writew(i2c, i2c->ac_timing.sda_timing, OFFSET_SDA_TIMING);

	mtk_i2c_writew(i2c, i2c_8bit_addr_from_msg(msg), OFFSET_SLAVE_ADDR); /* c:933 */

	int_mask = I2C_TRANSAC_COMP | I2C_ARB_LOST;			/* c:937 */
	if (k->hw_timeout)
		int_mask |= I2C_BUS_ERR | I2C_TIMEOUT;			/* c:940 */
	if (k->rs_trig) {
		/* i2c-mt65xx takes this bit as the end as well */
		int_mask |= I2C_RS_TRANSFER;
		end_ok |= I2C_RS_TRANSFER;
	}
	if (k->ibi)			/* not in the vendor's mask: c:937-942 */
		int_mask |= I2C_IBI;
	i2c->done_mask = int_mask;
	if (k->ack_irq)			/* the vendor leaves them out: c:941 */
		int_mask |= I2C_ACK_ERRS;

	mtk_i2c_writew(i2c, I2C_INTR_ALL, OFFSET_INTR_STAT);		/* c:944 */
	mtk_i2c_writew(i2c, mch ? I2C_FIFO_ADDR_CLR_MCH | I2C_FIFO_ADDR_CLR :
		       I2C_FIFO_ADDR_CLR, OFFSET_FIFO_ADDR_CLR);	/* c:945 */
	mtk_i2c_writew(i2c, int_mask, OFFSET_INTR_MASK);		/* c:951 */

	/* c:954-974 */
	if (i2c->op == I2C_MASTER_WRRD) {
		mtk_i2c_writew(i2c, wmsg->len, OFFSET_TRANSFER_LEN);
		mtk_i2c_writew(i2c, rmsg->len, OFFSET_TRANSFER_LEN_AUX);
		mtk_i2c_writew(i2c, I2C_WRRD_TRANAC_VALUE, OFFSET_TRANSAC_LEN);
	} else {
		mtk_i2c_writew(i2c, msg->len, OFFSET_TRANSFER_LEN);
		mtk_i2c_writew(i2c, I2C_RD_TRANAC_VALUE, OFFSET_TRANSAC_LEN);
	}

	if (use_dma) {
		/* c:978-981: a DMA left running by an earlier transfer */
		if (readl(i2c->pdmabase + OFFSET_EN)) {
			writel(I2C_DMA_WARM_RST, i2c->pdmabase + OFFSET_RST);
			udelay(5);
		}

		/* c:983-1041 with dma_ver 0 (no dma_ver in the stock i2c_common) */
		writel(I2C_DMA_INT_FLAG_NONE, i2c->pdmabase + OFFSET_INT_FLAG);
		if (i2c->op == I2C_MASTER_RD)
			writel(I2C_DMA_CON_RX, i2c->pdmabase + OFFSET_CON);
		else if (i2c->op == I2C_MASTER_WR)
			writel(I2C_DMA_CON_TX, i2c->pdmabase + OFFSET_CON);
		else
			writel(I2C_DMA_CLR_FLAG, i2c->pdmabase + OFFSET_CON);

		if (wmsg) {
			writel(upper_32_bits(wpaddr),
			       i2c->pdmabase + OFFSET_TX_4G_MODE);
			writel(lower_32_bits(wpaddr),
			       i2c->pdmabase + OFFSET_TX_MEM_ADDR);
			writel(wmsg->len, i2c->pdmabase + OFFSET_TX_LEN);
		}
		if (rmsg) {
			writel(upper_32_bits(rpaddr),
			       i2c->pdmabase + OFFSET_RX_4G_MODE);
			writel(lower_32_bits(rpaddr),
			       i2c->pdmabase + OFFSET_RX_MEM_ADDR);
			writel(rmsg->len, i2c->pdmabase + OFFSET_RX_LEN);
		}

		writel(I2C_DMA_START_EN, i2c->pdmabase + OFFSET_EN);	/* c:1045 */
	} else if (wmsg) {
		/* c:1047-1054 */
		for (i = 0; i < wmsg->len; i++)
			mtk_i2c_writew(i2c, wmsg->buf[i], OFFSET_DATA_PORT);
	}

	if (k->mcu_intr)
		mtk_i2c_writew(i2c, I2C_MCU_INTR_EN, OFFSET_MCU_INTR);	/* c:1058 */

	start_reg = I2C_TRANSAC_START;					/* c:1068 */
	if (k->rs_trig)
		start_reg |= I2C_RS_MUL_TRIG;
	i2c->t_start = ktime_get();
	mtk_i2c_writew(i2c, start_reg, OFFSET_START);

	left = wait_for_completion_timeout(&i2c->msg_complete,
					   i2c->adap.timeout);
	i2c->t_wake = ktime_get();

	/* No interrupt from here on (the ISR masked already if it saw the end) */
	mtk_i2c_writew(i2c, 0, OFFSET_INTR_MASK);
	synchronize_irq(i2c->irq);

	/*
	 * The ACK error bits are no interrupt sources (c:941). The ISR read
	 * them with the completion (c:1523, c:1116); take as well what was
	 * latched after that.
	 */
	late = mtk_i2c_readw(i2c, OFFSET_INTR_STAT);
	stat = i2c->irq_stat | late;
	start_reg = mtk_i2c_readw(i2c, OFFSET_START);

	if (!left) {
		/* No interrupt in 2 s: c:1078-1115 */
		ret = (stat & I2C_ACK_ERRS) ? -ENXIO : -ETIMEDOUT;
		mtk_i2c_rec_end(i2c, control, int_mask, late, start_reg, ret);

		mtk_i2c_recover(i2c, "timeout", start_reg & I2C_RESUME_ARBIT);
		recovered = true;
	} else if ((stat & (I2C_ACK_ERRS | I2C_TIMEOUT | I2C_BUS_ERR | I2C_IBI |
			    I2C_ARB_LOST)) || !(stat & end_ok)) {
		/* Ended with an error: c:1116-1172 */
		ret = mtk_i2c_stat_to_errno(stat);
		mtk_i2c_rec_end(i2c, control, int_mask, late, start_reg, ret);

		/* bit 2 clears the FIFO of the channel, bit 0 the plain one */
		mtk_i2c_writew(i2c, I2C_FIFO_ADDR_CLR_MCH | I2C_FIFO_ADDR_CLR,
			       OFFSET_FIFO_ADDR_CLR);			/* c:1123 */

		if ((stat & I2C_TRANSAC_COMP) && mch && !(stat & I2C_BUS_ERR)) {
			/* c:1156: the channel ended the transaction itself */
		} else if ((stat & int_mask) > 1 || !(stat & end_ok)) {	/* c:1163 */
			mtk_i2c_recover(i2c, "error", true);
			recovered = true;
		}
	} else {
		/* c:1173-1183 */
		if (!use_dma && rmsg)
			for (i = 0; i < rmsg->len; i++)
				rmsg->buf[i] = mtk_i2c_readw(i2c,
							     OFFSET_DATA_PORT);
		mtk_i2c_rec_end(i2c, control, int_mask, late, start_reg, 0);
	}

	/*
	 * Ours: a failed transfer must leave the controller idle. The vendor
	 * has no check here; the phone showed START bit 0 left set after a NACK
	 * with ack_irq=1, and the next transfer then waited for 2 s. Give the
	 * controller the time of a STOP, then reset it.
	 */
	if (ret && !recovered && (k->recover & I2C_RCV_POST) &&
	    (mtk_i2c_start_settled(i2c) & I2C_TRANSAC_START))
		mtk_i2c_recover(i2c, "busy", true);

	mtk_i2c_writew(i2c, I2C_INTR_ALL, OFFSET_INTR_STAT);

	/* The buffers go away below: the DMA must not keep their address */
	if (use_dma && ret) {
		writel(I2C_DMA_WARM_RST, i2c->pdmabase + OFFSET_RST);
		udelay(5);
	}

out_dma:
	if (rbuf) {
		dma_unmap_single(i2c->dev, rpaddr, rmsg->len, DMA_FROM_DEVICE);
		i2c_put_dma_safe_msg_buf(rbuf, rmsg, !ret);
	}
	if (wbuf) {
		dma_unmap_single(i2c->dev, wpaddr, wmsg->len, DMA_TO_DEVICE);
		i2c_put_dma_safe_msg_buf(wbuf, wmsg, !ret);
	}

	return ret;
}

/*
 * As __mt_i2c_transfer() (c:1242-1321): every message is its own transaction
 * with a STOP, except a write followed by a read from the same address
 * (mt_i2c_should_combine(), c:1218-1229).
 */
static int mtk_i2c_transfer_vnd(struct mtk_i2c *i2c, struct i2c_msg msgs[],
				int num)
{
	int i = 0;
	int ret;

	while (i < num) {
		struct i2c_msg *msg = &msgs[i];
		struct i2c_msg *rd = NULL;

		if (!msg->buf || !msg->len)
			return -EINVAL;

		if (i + 1 < num && !(msg->flags & I2C_M_RD) &&
		    (msgs[i + 1].flags & I2C_M_RD) &&
		    msgs[i + 1].addr == msg->addr) {
			rd = &msgs[i + 1];
			if (!rd->buf || !rd->len)
				return -EINVAL;
		}

		ret = mtk_i2c_xfer_one(i2c, msg, rd);
		if (ret < 0)
			return ret;

		i += rd ? 2 : 1;
	}

	return num;
}

static void mtk_i2c_read_knobs(struct mtk_i2c *i2c)
{
	struct mtk_i2c_knobs *k = &i2c->k;

	k->legacy = READ_ONCE(legacy);
	k->irq_sel = READ_ONCE(irq_sel);
	k->ack_irq = READ_ONCE(ack_irq);
	k->rs_trig = READ_ONCE(rs_trig);
	k->hw_timeout = READ_ONCE(hw_timeout) && i2c->scl_timeout;
	k->timeout_en = READ_ONCE(timeout_en);
	k->mcu_intr = READ_ONCE(mcu_intr);
	k->ibi = READ_ONCE(ibi);
	k->recover = READ_ONCE(recover);
	k->fifo_max = min_t(unsigned int, READ_ONCE(fifo_max), I2C_FIFO_SIZE);
	k->trace = READ_ONCE(trace);
}

/* Reset in the way of the selected mode and leave the channel silent */
static void mtk_i2c_init_hw(struct mtk_i2c *i2c)
{
	if (i2c->k.legacy)
		mtk_i2c_init_hw_legacy(i2c);
	else
		mtk_i2c_init_hw_vnd(i2c);

	mtk_i2c_writew(i2c, 0, OFFSET_INTR_MASK);
	mtk_i2c_writew(i2c, I2C_INTR_ALL, OFFSET_INTR_STAT);
}

static int mtk_i2c_transfer(struct i2c_adapter *adap,
			    struct i2c_msg msgs[], int num)
{
	int ret;
	struct mtk_i2c *i2c = i2c_get_adapdata(adap);

	if (i2c->adap.bus_regulator) {
		ret = regulator_enable(i2c->adap.bus_regulator);
		if (ret)
			return ret;
	}

	ret = clk_bulk_enable(I2C_MT65XX_CLK_MAX, i2c->clocks);
	if (ret)
		goto err_regulator;

	mtk_i2c_read_knobs(i2c);
	WRITE_ONCE(i2c->xfer_on, true);

	if (i2c->k.legacy && i2c->hw_mode != 2) {
		mtk_i2c_init_hw(i2c);
	} else if (!i2c->k.legacy && i2c->hw_mode != 1) {
		/*
		 * Back from the i2c-mt65xx code, which may have left a
		 * transaction hanging: the full recovery, not only the reset.
		 */
		mtk_i2c_recover(i2c, "mode", true);
		mtk_i2c_writew(i2c, 0, OFFSET_INTR_MASK);
		mtk_i2c_writew(i2c, I2C_INTR_ALL, OFFSET_INTR_STAT);
		i2c->hw_mode = 1;
	}

	if (i2c->k.legacy)
		ret = mtk_i2c_transfer_legacy(i2c, msgs, num);
	else
		ret = mtk_i2c_transfer_vnd(i2c, msgs, num);

	/*
	 * The bus clock is gated below, and a register access without it hangs
	 * the SoC: silence the block and let a running handler finish first.
	 */
	mtk_i2c_writew(i2c, 0, OFFSET_INTR_MASK);
	synchronize_irq(i2c->irq);
	WRITE_ONCE(i2c->xfer_on, false);

	clk_bulk_disable(I2C_MT65XX_CLK_MAX, i2c->clocks);
err_regulator:
	if (i2c->adap.bus_regulator)
		regulator_disable(i2c->adap.bus_regulator);

	return ret;
}

/* mtk_i2c_irq() of i2c-mt65xx, plus the record for the log */
static irqreturn_t mtk_i2c_irq_legacy(struct mtk_i2c *i2c)
{
	u16 restart_flag = i2c->auto_restart ? I2C_RS_TRANSFER : 0;
	u16 intr_stat;

	intr_stat = mtk_i2c_readw(i2c, OFFSET_INTR_STAT);
	mtk_i2c_writew(i2c, intr_stat, OFFSET_INTR_STAT);

	if (!i2c->irq_cnt)
		i2c->t_irq = ktime_get();
	if (i2c->irq_cnt < ARRAY_SIZE(i2c->irq_raw))
		i2c->irq_raw[i2c->irq_cnt] = intr_stat;
	if (i2c->irq_cnt < U8_MAX)
		i2c->irq_cnt++;

	/*
	 * when occurs ack error, i2c controller generate two interrupts
	 * first is the ack error interrupt, then the complete interrupt
	 * i2c->irq_stat need keep the two interrupt value.
	 */
	i2c->irq_stat |= intr_stat;

	if (i2c->ignore_restart_irq && (i2c->irq_stat & restart_flag)) {
		i2c->ignore_restart_irq = false;
		i2c->irq_stat = 0;
		mtk_i2c_writew(i2c, I2C_RS_MUL_CNFG | I2C_RS_MUL_TRIG |
				    I2C_TRANSAC_START, OFFSET_START);
	} else {
		if (i2c->irq_stat & (I2C_TRANSAC_COMP | restart_flag))
			complete(&i2c->msg_complete);
	}

	return IRQ_HANDLED;
}

static irqreturn_t mtk_i2c_irq(int irqno, void *dev_id)
{
	struct mtk_i2c *i2c = dev_id;
	u16 stat;

	/*
	 * Outside a transfer the clock is gated: do not touch the registers.
	 * Counted, because the kernel switches an interrupt off for good after
	 * 100000 of these ("nobody cared"), and every transfer times out then.
	 */
	if (!READ_ONCE(i2c->xfer_on)) {
		i2c->irq_stray++;
		return IRQ_NONE;
	}

	if (i2c->k.legacy)
		return mtk_i2c_irq_legacy(i2c);

	stat = mtk_i2c_readw(i2c, OFFSET_INTR_STAT);
	i2c->irq_stat |= stat;

	if (!i2c->irq_cnt)
		i2c->t_irq = ktime_get();
	if (i2c->irq_cnt < ARRAY_SIZE(i2c->irq_raw))
		i2c->irq_raw[i2c->irq_cnt] = stat;
	if (i2c->irq_cnt < U8_MAX)
		i2c->irq_cnt++;

	/*
	 * Clear what was read (the vendor clears all nine bits, c:1524; a bit
	 * that is latched after this read stays for the caller, which reads
	 * INTR_STAT once more after the wait).
	 */
	mtk_i2c_writew(i2c, stat, OFFSET_INTR_STAT);

	if ((i2c->irq_stat & i2c->done_mask) || i2c->irq_cnt >= I2C_IRQ_STORM) {
		/*
		 * The end of the transaction, as mt_i2c_irq() (c:1521-1527):
		 * mask everything and wake the caller.
		 */
		mtk_i2c_writew(i2c, 0, OFFSET_INTR_MASK);
		complete(&i2c->msg_complete);
	}
	/* else ack_irq=1: the ACK error came first, the completion follows */

	return IRQ_HANDLED;
}

static u32 mtk_i2c_functionality(struct i2c_adapter *adap)
{
	if (i2c_check_quirks(adap, I2C_AQ_NO_ZERO_LEN))
		return I2C_FUNC_I2C |
			(I2C_FUNC_SMBUS_EMUL & ~I2C_FUNC_SMBUS_QUICK);
	else
		return I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL;
}

static const struct i2c_algorithm mtk_i2c_algorithm = {
	.xfer = mtk_i2c_transfer,
	.functionality = mtk_i2c_functionality,
};

static int mtk_i2c_parse_dt(struct device_node *np, struct mtk_i2c *i2c)
{
	int ret;

	ret = of_property_read_u32(np, "clock-frequency", &i2c->speed_hz);
	if (ret < 0)
		i2c->speed_hz = I2C_MAX_STANDARD_MODE_FREQ;

	/*
	 * Above 400 kHz the vendor changes CONTROL (c:864-876) and, for high
	 * speed, sends a master code through a second FIFO (c:912-919). None
	 * of that could be tried, so it is not here.
	 */
	if (i2c->speed_hz > I2C_MAX_FAST_MODE_FREQ) {
		dev_warn(i2c->dev, "%u Hz is not supported, using %u Hz\n",
			 i2c->speed_hz, I2C_MAX_FAST_MODE_FREQ);
		i2c->speed_hz = I2C_MAX_FAST_MODE_FREQ;
	}

	ret = of_property_read_u32(np, "clock-div", &i2c->clk_src_div);
	if (ret < 0)
		return ret;

	if (i2c->clk_src_div == 0)
		return -EINVAL;

	/* The stock ch_offset_default: 0x100 on i2c2, i2c3 and i2c4 */
	ret = of_property_read_u32(np, "merlin,ch-offset", &i2c->ch_offset);
	if (ret < 0)
		i2c->ch_offset = 0;

	i2c->have_pmic = of_property_read_bool(np, "mediatek,have-pmic");
	i2c->use_push_pull =
		of_property_read_bool(np, "mediatek,use-push-pull");

	i2c_parse_fw_timings(i2c->dev, &i2c->timing_info, true);

	return 0;
}

static int mtk_i2c_probe(struct platform_device *pdev)
{
	int ret = 0;
	struct mtk_i2c *i2c;
	struct resource *res;
	int i, speed_clk;
	u32 tv1, tv2;

	i2c = devm_kzalloc_obj(&pdev->dev, *i2c);
	if (!i2c)
		return -ENOMEM;

	i2c->base = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(i2c->base))
		return PTR_ERR(i2c->base);

	i2c->pdmabase = devm_platform_get_and_ioremap_resource(pdev, 1, NULL);
	if (IS_ERR(i2c->pdmabase))
		return PTR_ERR(i2c->pdmabase);

	i2c->irq = platform_get_irq(pdev, 0);
	if (i2c->irq < 0)
		return i2c->irq;

	init_completion(&i2c->msg_complete);
	spin_lock_init(&i2c->ring_lock);

	i2c->dev_comp = of_device_get_match_data(&pdev->dev);
	i2c->adap.dev.of_node = pdev->dev.of_node;
	i2c->dev = &pdev->dev;
	i2c->adap.dev.parent = &pdev->dev;
	i2c->adap.owner = THIS_MODULE;
	i2c->adap.algo = &mtk_i2c_algorithm;
	i2c->adap.quirks = i2c->dev_comp->quirks;
	i2c->adap.timeout = 2 * HZ;
	i2c->adap.retries = 1;
	if (of_property_present(pdev->dev.of_node, "vbus-supply")) {
		i2c->adap.bus_regulator = devm_regulator_get_optional(&pdev->dev, "vbus");
		if (IS_ERR(i2c->adap.bus_regulator)) {
			if (PTR_ERR(i2c->adap.bus_regulator) == -ENODEV)
				i2c->adap.bus_regulator = NULL;
			else
				return PTR_ERR(i2c->adap.bus_regulator);
		}
	}

	ret = mtk_i2c_parse_dt(pdev->dev.of_node, i2c);
	if (ret)
		return -EINVAL;

	if (i2c->have_pmic && !i2c->dev_comp->pmic_i2c)
		return -EINVAL;

	/* One register set is 0x100 long (the stock channels are 0x100 apart) */
	if (resource_size(res) < i2c->ch_offset + 0x100) {
		dev_err(&pdev->dev, "reg is too short for channel offset 0x%x\n",
			i2c->ch_offset);
		return -EINVAL;
	}

	/* Fill in clk-bulk IDs */
	for (i = 0; i < I2C_MT65XX_CLK_MAX; i++)
		i2c->clocks[i].id = i2c_mt65xx_clk_ids[i];

	/* Get clocks one by one, some may be optional */
	i2c->clocks[I2C_MT65XX_CLK_MAIN].clk = devm_clk_get(&pdev->dev, "main");
	if (IS_ERR(i2c->clocks[I2C_MT65XX_CLK_MAIN].clk)) {
		dev_err(&pdev->dev, "cannot get main clock\n");
		return PTR_ERR(i2c->clocks[I2C_MT65XX_CLK_MAIN].clk);
	}

	i2c->clocks[I2C_MT65XX_CLK_DMA].clk = devm_clk_get(&pdev->dev, "dma");
	if (IS_ERR(i2c->clocks[I2C_MT65XX_CLK_DMA].clk)) {
		dev_err(&pdev->dev, "cannot get dma clock\n");
		return PTR_ERR(i2c->clocks[I2C_MT65XX_CLK_DMA].clk);
	}

	i2c->clocks[I2C_MT65XX_CLK_ARB].clk = devm_clk_get_optional(&pdev->dev, "arb");
	if (IS_ERR(i2c->clocks[I2C_MT65XX_CLK_ARB].clk))
		return PTR_ERR(i2c->clocks[I2C_MT65XX_CLK_ARB].clk);

	i2c->clocks[I2C_MT65XX_CLK_PMIC].clk = devm_clk_get_optional(&pdev->dev, "pmic");
	if (IS_ERR(i2c->clocks[I2C_MT65XX_CLK_PMIC].clk)) {
		dev_err(&pdev->dev, "cannot get pmic clock\n");
		return PTR_ERR(i2c->clocks[I2C_MT65XX_CLK_PMIC].clk);
	}

	if (i2c->have_pmic) {
		if (!i2c->clocks[I2C_MT65XX_CLK_PMIC].clk) {
			dev_err(&pdev->dev, "cannot get pmic clock\n");
			return -ENODEV;
		}
		speed_clk = I2C_MT65XX_CLK_PMIC;
	} else {
		speed_clk = I2C_MT65XX_CLK_MAIN;
	}

	strscpy(i2c->adap.name, I2C_DRV_NAME, sizeof(i2c->adap.name));

	ret = mtk_i2c_set_speed(i2c, clk_get_rate(i2c->clocks[speed_clk].clk));
	if (ret) {
		dev_err(&pdev->dev, "no timing for %u Hz from a %lu Hz clock\n",
			i2c->speed_hz,
			clk_get_rate(i2c->clocks[speed_clk].clk));
		return ret;
	}

	/*
	 * SCL low timeout of 2 ms in units of the low period, c:836-850. The
	 * vendor's clock there is the one behind the internal divider.
	 */
	tv1 = i2c->clk_src_hz / 1000 * I2C_MAX_SCL_LOW_TIME;
	tv2 = ((i2c->ac_timing.ltiming & I2C_LSTEP_MSK) + 1) *
	      (((i2c->ac_timing.ltiming & I2C_LSAMPLE_MSK) >> 6) + 1);
	i2c->scl_timeout = min_t(u32, DIV_ROUND_UP(tv1, tv2), U16_MAX);

	if (i2c->dev_comp->max_dma_support > 32) {
		ret = dma_set_mask(&pdev->dev,
				DMA_BIT_MASK(i2c->dev_comp->max_dma_support));
		if (ret) {
			dev_err(&pdev->dev, "dma_set_mask return error.\n");
			return ret;
		}
	}

	ret = clk_bulk_prepare_enable(I2C_MT65XX_CLK_MAX, i2c->clocks);
	if (ret) {
		dev_err(&pdev->dev, "clock enable failed!\n");
		return ret;
	}
	mtk_i2c_read_knobs(i2c);
	mtk_i2c_init_hw(i2c);
	clk_bulk_disable(I2C_MT65XX_CLK_MAX, i2c->clocks);

	ret = devm_request_irq(&pdev->dev, i2c->irq, mtk_i2c_irq,
			       IRQF_NO_SUSPEND | IRQF_TRIGGER_NONE,
			       dev_name(&pdev->dev), i2c);
	if (ret < 0) {
		dev_err(&pdev->dev,
			"Request I2C IRQ %d fail\n", i2c->irq);
		goto err_bulk_unprepare;
	}

	i2c_set_adapdata(&i2c->adap, i2c);
	ret = i2c_add_adapter(&i2c->adap);
	if (ret)
		goto err_bulk_unprepare;

	/* removed with the directory of the adapter in i2c_del_adapter() */
	debugfs_create_file("xfer_ring", 0400, i2c->adap.debugfs, i2c,
			    &mtk_i2c_ring_fops);

	platform_set_drvdata(pdev, i2c);

	dev_info(&pdev->dev,
		 "i2c-%d: channel offset 0x%x, %u Hz from %u Hz, htiming %04x ltiming %04x ext %04x div %u sda %04x, scl timeout %u\n",
		 i2c->adap.nr, i2c->ch_offset, i2c->speed_hz, i2c->clk_src_hz,
		 i2c->ac_timing.htiming, i2c->ac_timing.ltiming,
		 i2c->ac_timing.ext, i2c->ac_timing.inter_clk_div,
		 i2c->ac_timing.sda_timing, i2c->scl_timeout);

	return 0;

err_bulk_unprepare:
	clk_bulk_unprepare(I2C_MT65XX_CLK_MAX, i2c->clocks);

	return ret;
}

static void mtk_i2c_remove(struct platform_device *pdev)
{
	struct mtk_i2c *i2c = platform_get_drvdata(pdev);

	i2c_del_adapter(&i2c->adap);

	clk_bulk_unprepare(I2C_MT65XX_CLK_MAX, i2c->clocks);
}

static int mtk_i2c_suspend_noirq(struct device *dev)
{
	struct mtk_i2c *i2c = dev_get_drvdata(dev);

	i2c_mark_adapter_suspended(&i2c->adap);
	clk_bulk_unprepare(I2C_MT65XX_CLK_MAX, i2c->clocks);

	return 0;
}

static int mtk_i2c_resume_noirq(struct device *dev)
{
	int ret;
	struct mtk_i2c *i2c = dev_get_drvdata(dev);

	ret = clk_bulk_prepare_enable(I2C_MT65XX_CLK_MAX, i2c->clocks);
	if (ret) {
		dev_err(dev, "clock enable failed!\n");
		return ret;
	}

	/*
	 * Not done here: the vendor sets MULTI_DMA (0xf8c) to shadow register
	 * mode through its own TF-A after a resume (c:1967-1981). Mainline TF-A
	 * has no such call; system suspend with a multi-channel bus is untested.
	 */
	mtk_i2c_read_knobs(i2c);
	mtk_i2c_init_hw(i2c);

	clk_bulk_disable(I2C_MT65XX_CLK_MAX, i2c->clocks);

	i2c_mark_adapter_resumed(&i2c->adap);

	return 0;
}

static const struct dev_pm_ops mtk_i2c_pm = {
	NOIRQ_SYSTEM_SLEEP_PM_OPS(mtk_i2c_suspend_noirq,
				  mtk_i2c_resume_noirq)
};

static struct platform_driver mtk_i2c_driver = {
	.probe = mtk_i2c_probe,
	.remove = mtk_i2c_remove,
	.driver = {
		.name = I2C_DRV_NAME,
		.pm = pm_sleep_ptr(&mtk_i2c_pm),
		.of_match_table = mtk_i2c_of_match,
	},
};

module_platform_driver(mtk_i2c_driver);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("MediaTek MT6768 I2C bus driver (merlin, vendor register sequence)");
MODULE_AUTHOR("Xudong Chen <xudong.chen@mediatek.com>");
