// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2020 BayLibre
 * Copyright (c) 2022 MediaTek Inc.
 *
 * Based on "[PATCH v8 4/5] media: platform: mediatek: isp: add mediatek ISP3.0
 * camsv" (BayLibre, 2025-01-22), ported to v7.4-rc5. The MT6768 (ISP 5.0-class
 * CAMSV) variant is added here: register offsets from the MT6768 downstream
 * camera_isp.c, programming sequence from MediaTek's AIoT v5.15
 * mtk_camsv50_hw.c (MT8183), register values checked against a dump of the
 * stock MT6768 system with a CAMSV capturing (stock_dumps/rear_s5kgm1,
 * 2026-12-11). The MT6768 variant is NOT TESTED ON HARDWARE.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/device.h>
#include <linux/interrupt.h>
#include <linux/iommu.h>
#include <linux/iopoll.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>

#include "mtk_camsv.h"
#include "mtk_camsv_hw.h"
#include "mtk_camsv_reg.h"


#define INT_ST_MASK_CAMSV (CAMSV_IRQ_PASS1_DON)

#define INT_ST_MASK_CAMSV_ERR \
	(CAMSV_IRQ_TG_ERR | CAMSV_IRQ_TG_GBERR | CAMSV_IRQ_IMGO_ERR)

#define MTK_CAMSV_AUTOSUSPEND_DELAY_MS 100

static const struct mtk_cam_hw_ops mtk_camsv30_ops;
static const struct mtk_cam_hw_ops mtk_camsv50_ops;

static const struct mtk_cam_conf camsv_conf = {
	.ops = &mtk_camsv30_ops,
	.tg_sen_mode = CAMSV_TG_SEN_MODE_DBL_DATA_BUS_EN,
	.module_en = CAMSV_MODULE_EN_DB_EN | CAMSV_MODULE_EN_TG_EN,
	.imgo_con = ((0x8  << CAMSV_IMGO_SV_CON_MAX_BURST_LEN_SHIFT) &
		CAMSV_IMGO_SV_CON_MAX_BURST_LEN_MASK) |
		((0x80 << CAMSV_IMGO_SV_CON_FIFO_SIZE_SHIFT) &
		CAMSV_IMGO_SV_CON_FIFO_SIZE_MASK),
	.imgo_con2 = ((0x2 << CAMSV_IMGO_SV_CON2_FIFO_PREP_PRI_THRL_SHIFT) &
		CAMSV_IMGO_SV_CON2_FIFO_PREP_PRI_THRL_MASK) |
		((0x2 << CAMSV_IMGO_SV_CON2_FIFO_PREP_PRI_THRH_SHIFT) |
		CAMSV_IMGO_SV_CON2_FIFO_PREP_PRI_THRH_MASK),
};

static u32 mtk_camsv_read(struct mtk_cam_dev *priv, u32 reg)
{
	return readl(priv->regs + reg);
}

static void mtk_camsv_write(struct mtk_cam_dev *priv, u32 reg, u32 value)
{
	writel(value, priv->regs + reg);
}

static void mtk_camsv_img0_write(struct mtk_cam_dev *priv, u32 reg, u32 value)
{
	writel(value, priv->regs_img0 + reg);
}

static u32 mtk_camsv_tg_read(struct mtk_cam_dev *priv, u32 reg)
{
	return readl(priv->regs_tg + reg);
}

static void mtk_camsv_tg_write(struct mtk_cam_dev *priv, u32 reg, u32 value)
{
	writel(value, priv->regs_tg + reg);
}

static void mtk_camsv30_update_buffers_add(struct mtk_cam_dev *cam_dev,
					   struct mtk_cam_dev_buffer *buf)
{
	mtk_camsv_img0_write(cam_dev, CAMSV_IMGO_SV_BASE_ADDR, buf->daddr);
}

static void mtk_camsv30_cmos_vf_hw_enable(struct mtk_cam_dev *cam_dev)
{
	unsigned int fbc_val;
	u32 clk_en = CAMSV_TG_DP_CLK_EN | CAMSV_DMA_DP_CLK_EN |
		     CAMSV_PAK_DP_CLK_EN;

	fbc_val = mtk_camsv_read(cam_dev, CAMSV_IMGO_FBC);
	fbc_val |= CAMSV_IMGO_FBC_EN;
	mtk_camsv_write(cam_dev, CAMSV_IMGO_FBC, fbc_val);

	mtk_camsv_write(cam_dev,  CAMSV_CLK_EN, clk_en);
	mtk_camsv_tg_write(cam_dev, CAMSV_TG_SEN_MODE,
			     mtk_camsv_tg_read(cam_dev, CAMSV_TG_SEN_MODE) |
			     CAMSV_TG_SEN_MODE_CMOS_EN);
	mtk_camsv_tg_write(cam_dev, CAMSV_TG_VF_CON,
			     mtk_camsv_tg_read(cam_dev, CAMSV_TG_VF_CON) |
			     CAMSV_TG_VF_CON_VFDATA_EN);
}

static void mtk_camsv30_cmos_vf_hw_disable(struct mtk_cam_dev *cam_dev)
{
	unsigned int fbc_val;

	mtk_camsv_tg_write(cam_dev, CAMSV_TG_SEN_MODE,
			     mtk_camsv_tg_read(cam_dev, CAMSV_TG_SEN_MODE) &
			     ~CAMSV_TG_SEN_MODE_CMOS_EN);
	mtk_camsv_tg_write(cam_dev, CAMSV_TG_VF_CON,
			     mtk_camsv_tg_read(cam_dev, CAMSV_TG_VF_CON) &
			     ~CAMSV_TG_VF_CON_VFDATA_EN);
	fbc_val = mtk_camsv_read(cam_dev, CAMSV_IMGO_FBC);
	fbc_val &= ~CAMSV_IMGO_FBC_EN;
	mtk_camsv_write(cam_dev, CAMSV_IMGO_FBC, fbc_val);
}

/*
 * Camsv module is able to handle underrruns using the FBC
 *
 *     - FBC_FB_NUM: the number of userspace buffers available (fifo depth)
 *     - RCNT_INC: user writes 1 when buffer is queued/unqueued
 *     - FBC_CNT: decreased at SOF indicating that the number of buffers filled
 *       by write-DMA decreases. Increased when write-dma done indicating that
 *       the number of buffers filled by write-DMA increases
 *     - RCNT: increased at the end of enqueue indicating that the software
 *       moves to the next buffer for reading
 *     - WCNT: increased to indicate that write-dma writes to the next buffer
 *     Drop condition: FBC_CNT == FBC_NUM
 */

static void mtk_camsv30_fbc_init(struct mtk_cam_dev *cam_dev,
				 unsigned int num_buffers)
{
	unsigned int fbc_val;

	if (pm_runtime_resume_and_get(cam_dev->dev) < 0) {
		dev_err(cam_dev->dev, "failed to get pm_runtime\n");
		return;
	}

	fbc_val = mtk_camsv_read(cam_dev, CAMSV_IMGO_FBC);
	fbc_val &= ~CAMSV_IMGO_FBC_FB_NUM;
	fbc_val |= CAMSV_IMGO_FBC_EN;
	fbc_val |= FIELD_PREP(CAMSV_IMGO_FBC_FB_NUM, num_buffers);
	mtk_camsv_write(cam_dev, CAMSV_IMGO_FBC, fbc_val);

	pm_runtime_mark_last_busy(cam_dev->dev);
	pm_runtime_put_autosuspend(cam_dev->dev);
}

static void mtk_camsv30_fbc_inc(struct mtk_cam_dev *cam_dev)
{
	unsigned int fbc_val;

	fbc_val = mtk_camsv_read(cam_dev, CAMSV_IMGO_FBC);
	fbc_val |= CAMSV_IMGO_FBC_RCNT_INC;
	mtk_camsv_write(cam_dev, CAMSV_IMGO_FBC, fbc_val);
	fbc_val &= ~CAMSV_IMGO_FBC_RCNT_INC;
	mtk_camsv_write(cam_dev, CAMSV_IMGO_FBC, fbc_val);
}

static void mtk_camsv30_setup(struct mtk_cam_dev *cam_dev, unsigned int count,
		     u32 w, u32 h, u32 bpl, u32 mbus_fmt)
{
	const struct mtk_cam_conf *conf = cam_dev->conf;
	const struct mtk_cam_format_info *fmtinfo;
	struct mtk_cam_dev_buffer *buf;
	unsigned long flags;
	unsigned int i;
	u32 tmp;

	for (i = 0; i < count; i++)
		mtk_camsv30_fbc_inc(cam_dev);

	fmtinfo = mtk_cam_format_info_by_code(mbus_fmt);

	mtk_camsv_tg_write(cam_dev, CAMSV_TG_SEN_MODE, conf->tg_sen_mode);

	mtk_camsv_tg_write(cam_dev, CAMSV_TG_SEN_GRAB_PXL,
			     (w * fmtinfo->w_factor) << 16U);

	mtk_camsv_tg_write(cam_dev, CAMSV_TG_SEN_GRAB_LIN, h << 16U);

	/* YUV_U2S_DIS: disable YUV sensor unsigned to signed */
	mtk_camsv_tg_write(cam_dev, CAMSV_TG_PATH_CFG, 0x1000U);

	/* Reset cam */
	mtk_camsv_write(cam_dev, CAMSV_SW_CTL, CAMSV_SW_RST);
	mtk_camsv_write(cam_dev, CAMSV_SW_CTL, 0x0U);
	mtk_camsv_write(cam_dev, CAMSV_SW_CTL, CAMSV_IMGO_RST_TRIG);

	readl_poll_timeout_atomic(cam_dev->regs + CAMSV_SW_CTL, tmp,
				  (tmp == (CAMSV_IMGO_RST_TRIG |
					   CAMSV_IMGO_RST_ST)), 10, 200);

	mtk_camsv_write(cam_dev, CAMSV_SW_CTL, 0x0U);

	mtk_camsv_write(cam_dev, CAMSV_INT_EN, INT_ST_MASK_CAMSV);

	mtk_camsv_write(cam_dev, CAMSV_MODULE_EN,
			  conf->module_en | fmtinfo->module_en_pak);
	mtk_camsv_write(cam_dev, CAMSV_FMT_SEL, fmtinfo->fmt_sel);
	mtk_camsv_write(cam_dev, CAMSV_PAK, fmtinfo->pak);

	mtk_camsv_img0_write(cam_dev, CAMSV_IMGO_SV_XSIZE, bpl - 1U);
	mtk_camsv_img0_write(cam_dev, CAMSV_IMGO_SV_YSIZE, h - 1U);

	mtk_camsv_img0_write(cam_dev, CAMSV_IMGO_SV_STRIDE,
			       fmtinfo->imgo_stride | bpl);

	mtk_camsv_img0_write(cam_dev, CAMSV_IMGO_SV_CON, conf->imgo_con);
	mtk_camsv_img0_write(cam_dev, CAMSV_IMGO_SV_CON2, conf->imgo_con2);

	/* Set buf addr */
	spin_lock_irqsave(&cam_dev->buf_list_lock, flags);
	buf = list_first_entry_or_null(&cam_dev->buf_list,
				       struct mtk_cam_dev_buffer,
				       list);
	if (buf)
		mtk_camsv30_update_buffers_add(cam_dev, buf);
	spin_unlock_irqrestore(&cam_dev->buf_list_lock, flags);

	/* CMOS_EN first */
	mtk_camsv_tg_write(cam_dev, CAMSV_TG_SEN_MODE,
			     mtk_camsv_tg_read(cam_dev, CAMSV_TG_SEN_MODE) |
			     CAMSV_TG_SEN_MODE_CMOS_EN);

	/* finally, CAMSV_MODULE_EN : IMGO_EN */
	mtk_camsv_write(cam_dev, CAMSV_MODULE_EN,
			  mtk_camsv_read(cam_dev, CAMSV_MODULE_EN) |
			  CAMSV_MODULE_EN_IMGO_EN);
}

static irqreturn_t mtk_camsv30_irq(int irq, void *data)
{
	struct mtk_cam_dev *cam_dev = (struct mtk_cam_dev *)data;
	struct mtk_cam_dev_buffer *processed_buf, *buf;
	unsigned int irq_status;

	irq_status = mtk_camsv_read(cam_dev, CAMSV_INT_STATUS);

	if (irq_status & INT_ST_MASK_CAMSV_ERR)
		dev_err(cam_dev->dev, "irq error 0x%lx\n",
			irq_status & INT_ST_MASK_CAMSV_ERR);

	/* De-queue frame */
	if (irq_status & CAMSV_IRQ_PASS1_DON) {
		spin_lock(&cam_dev->buf_list_lock);
		cam_dev->sequence++;

		processed_buf = list_first_entry_or_null(&cam_dev->buf_list,
							 struct mtk_cam_dev_buffer,
							 list);
		if (processed_buf)
			list_del(&processed_buf->list);

		buf = list_first_entry_or_null(&cam_dev->buf_list,
					       struct mtk_cam_dev_buffer,
					       list);

		spin_unlock(&cam_dev->buf_list_lock);

		if (processed_buf) {
			processed_buf->v4l2_buf.sequence = cam_dev->sequence;
			processed_buf->v4l2_buf.vb2_buf.timestamp =
			ktime_get_ns();
			vb2_buffer_done(&processed_buf->v4l2_buf.vb2_buf,
					VB2_BUF_STATE_DONE);
			mtk_camsv30_fbc_inc(cam_dev);
		}
		/*
		 * If there is no user buffer available, hardware will drop
		 * automatically frames until buf_queue is called.
		 */
		if (buf)
			mtk_camsv30_update_buffers_add(cam_dev, buf);
	}

	return IRQ_HANDLED;
}

/* -----------------------------------------------------------------------------
 * ISP 5.0-class CAMSV (MT6768)
 *
 * Differences with ISP 3.0 that matter here:
 *  - one register window, different offsets
 *  - the frame buffer control runs in "FBC mode 1": software enqueues one
 *    buffer address at a time in FBC_IMGO_ENQ_ADDR and pulses RCNT_INC, the
 *    hardware latches it at the next start of frame and drops frames while
 *    nothing is enqueued
 *  - frame completion is signalled by SW_PASS1_DON
 */

/*
 * Values of the CAMSV at 0x1a051000 on the stock system while it captured the
 * 8-bit PDAF stream of the rear sensor (620x736):
 *   MODULE_EN 0x40000015, FMT_SEL 0, INT_EN 0x001304b1, CLK_EN 0x00008005,
 *   PAK 0x20, FBC_IMGO_CTL1 0x00418000, SPECIAL_FUN_EN 0x61000000,
 *   IMGO XSIZE 0x26f, YSIZE 0x2df, STRIDE 0x01070270, CON 0x80000080,
 *   CON2 0x00040004, CON3 0x00020002, TG_SEN_MODE 0x00012003, VF_CON 1,
 *   GRAB_PXL 0x026c0000, GRAB_LIN 0x02e00000, PATH_CFG 0
 * with the seninf MUX in 4-pixel mode. The configuration below reproduces
 * that set; only the 10 and 12 bit PAK modes are not covered by the dump.
 * (The 2-pixel alternative, as used by the raw pipe and by MT8183 code, would
 * be TG_SEN_MODE 0x00010002, PAK 0x1x, STRIDE bus size 3.)
 */
static const struct mtk_cam_conf camsv50_mt6768_conf = {
	.tg_sen_mode = CAMSV50_TG_SEN_MODE_TIME_STP_EN |
		       CAMSV50_TG_SEN_MODE_DBL_DATA_BUS1 |
		       CAMSV_TG_SEN_MODE_DBL_DATA_BUS_EN,
	.module_en = CAMSV50_MODULE_EN_DB_EN | CAMSV50_MODULE_EN_TG_EN,
	.dma_special_fun = 0x61000000,
	.imgo_con = 0x80000080,		/* DMA FIFO depth and burst */
	.imgo_con2 = 0x00040004,	/* DMA priority */
	.imgo_con3 = 0x00020002,	/* DMA pre-priority */
	.single_reg = true,
	.clk_bulk_all = true,
	.pixel_mode = 4,
	.bpl_align = 8,
	.ops = &mtk_camsv50_ops,
};

#define INT_ST_MASK_CAMSV50	(CAMSV_IRQ_PASS1_DON | CAMSV_IRQ_SW_PASS1_DON)
/* ilog2(pixels per bus cycle), for PAK_DBL_MODE */
#define CAMSV50_DBL_MODE(conf)	(ilog2((conf)->pixel_mode))
/* IMGO bus size: 2 bytes per pixel on the bus */
#define CAMSV50_BUS_BYTES(conf)	(2U * (conf)->pixel_mode)
#define INT_ST_MASK_CAMSV50_ERR \
	(CAMSV_IRQ_TG_ERR | CAMSV_IRQ_TG_GBERR | CAMSV_IRQ_IMGO_ERR | \
	 CAMSV_IRQ_IMGO_OVERR)

/* Must be called with buf_list_lock held. */
static void mtk_camsv50_update_buffers_add(struct mtk_cam_dev *cam_dev,
					   struct mtk_cam_dev_buffer *buf)
{
	mtk_camsv_write(cam_dev, CAMSV50_FBC_IMGO_ENQ_ADDR, buf->daddr);
	mtk_camsv_write(cam_dev, CAMSV50_IMGO_FBC, CAMSV50_IMGO_FBC_RCNT_INC);
	cam_dev->hw_idle = false;
}

static void mtk_camsv50_cmos_vf_hw_enable(struct mtk_cam_dev *cam_dev)
{
	mtk_camsv_write(cam_dev, CAMSV50_CLK_EN,
			CAMSV_TG_DP_CLK_EN | CAMSV_DMA_DP_CLK_EN |
			CAMSV_PAK_DP_CLK_EN);
	mtk_camsv_write(cam_dev, CAMSV50_TG_VF_CON,
			mtk_camsv_read(cam_dev, CAMSV50_TG_VF_CON) |
			CAMSV_TG_VF_CON_VFDATA_EN);
}

static void mtk_camsv50_cmos_vf_hw_disable(struct mtk_cam_dev *cam_dev)
{
	mtk_camsv_write(cam_dev, CAMSV50_TG_SEN_MODE,
			mtk_camsv_read(cam_dev, CAMSV50_TG_SEN_MODE) &
			~CAMSV_TG_SEN_MODE_CMOS_EN);
	mtk_camsv_write(cam_dev, CAMSV50_TG_VF_CON,
			mtk_camsv_read(cam_dev, CAMSV50_TG_VF_CON) &
			~CAMSV_TG_VF_CON_VFDATA_EN);
	mtk_camsv_write(cam_dev, CAMSV50_INT_EN, 0);
}

/* The enqueue-mode FBC needs no ring size and no per-buffer bookkeeping. */
static void mtk_camsv50_fbc_init(struct mtk_cam_dev *cam_dev,
				 unsigned int num_buffers)
{
}

static void mtk_camsv50_fbc_inc(struct mtk_cam_dev *cam_dev)
{
}

static void mtk_camsv50_setup(struct mtk_cam_dev *cam_dev, unsigned int count,
			      u32 w, u32 h, u32 bpl, u32 mbus_fmt)
{
	const struct mtk_cam_conf *conf = cam_dev->conf;
	const struct mtk_cam_format_info *fmtinfo;
	struct mtk_cam_dev_buffer *buf;
	u32 module_en_pak, fmt_sel, pak, stride, bus_bytes;
	unsigned long flags;
	u32 tmp;

	fmtinfo = mtk_cam_format_info_by_code(mbus_fmt);

	if (fmtinfo->w_factor == 2) {
		/* YUV 4:2:2, two bus cycles per pixel, no PAK */
		/* Values of the MT8183 reference, not seen on MT6768 */
		module_en_pak = CAMSV50_MODULE_EN_PAK_SEL;
		fmt_sel = CAMSV_FMT_SEL_TG1_FMT_YUV422;
		pak = 0;
		bus_bytes = 2;
	} else {
		module_en_pak = CAMSV50_MODULE_EN_PAK_EN;
		bus_bytes = CAMSV50_BUS_BYTES(conf);
		switch (fmtinfo->bpp) {
		case 8:
			fmt_sel = CAMSV_FMT_SEL_TG1_FMT_RAW_8;
			pak = CAMSV50_PAK_MODE_RAW_8;
			break;
		case 12:
			fmt_sel = CAMSV_FMT_SEL_TG1_FMT_RAW_12;
			pak = CAMSV50_PAK_MODE_RAW_12;
			break;
		case 10:
		default:
			fmt_sel = CAMSV_FMT_SEL_TG1_FMT_RAW_10;
			pak = CAMSV50_PAK_MODE_RAW_10;
			break;
		}
		pak |= FIELD_PREP(CAMSV50_PAK_DBL_MODE, CAMSV50_DBL_MODE(conf));
	}

	stride = CAMSV50_IMGO_STRIDE_BUS_SIZE_EN |
		 FIELD_PREP(CAMSV50_IMGO_STRIDE_BUS_SIZE, bus_bytes - 1);

	mtk_camsv_write(cam_dev, CAMSV50_TG_SEN_MODE, conf->tg_sen_mode);
	/*
	 * The MT8183 reference also writes TG_TIME_STAMP_CTL = 1 here. Its
	 * MT6768 offset is not in the downstream sources (it would be 0x580 if
	 * the TG block is laid out as on MT8183) and timestamps are only used
	 * by the frame header, which is off: not written.
	 */
	mtk_camsv_write(cam_dev, CAMSV50_TG_SEN_GRAB_PXL,
			(w * fmtinfo->w_factor) << 16U);
	mtk_camsv_write(cam_dev, CAMSV50_TG_SEN_GRAB_LIN, h << 16U);

	/* The stock system leaves PATH_CFG at 0 (MT8183 code writes 0x1000) */
	mtk_camsv_write(cam_dev, CAMSV50_TG_PATH_CFG, 0x0U);

	/* Reset CAMSV */
	mtk_camsv_write(cam_dev, CAMSV50_SW_CTL, CAMSV_SW_RST);
	mtk_camsv_write(cam_dev, CAMSV50_SW_CTL, 0x0U);
	mtk_camsv_write(cam_dev, CAMSV50_SW_CTL, CAMSV_IMGO_RST_TRIG);

	readl_poll_timeout_atomic(cam_dev->regs + CAMSV50_SW_CTL, tmp,
				  (tmp == (CAMSV_IMGO_RST_TRIG |
					   CAMSV_IMGO_RST_ST)), 10, 200);

	mtk_camsv_write(cam_dev, CAMSV50_SW_CTL, 0x0U);

	mtk_camsv_write(cam_dev, CAMSV50_INT_EN,
			INT_ST_MASK_CAMSV50 | INT_ST_MASK_CAMSV50_ERR);

	mtk_camsv_write(cam_dev, CAMSV50_MODULE_EN,
			conf->module_en | module_en_pak);
	mtk_camsv_write(cam_dev, CAMSV50_FMT_SEL, fmt_sel);
	mtk_camsv_write(cam_dev, CAMSV50_PAK, pak);

	/* No frame header */
	mtk_camsv_write(cam_dev, CAMSV50_DMA_FH_EN, 0x0U);

	/*
	 * The MT8183 reference writes DMA_RSV1 and DMA_RSV6 here. On the stock
	 * MT6768 system both (0x470, 0x484) read 0 while capturing, as after
	 * reset: not written.
	 */

	mtk_camsv_write(cam_dev, CAMSV50_SPECIAL_FUN_EN, conf->dma_special_fun);

	mtk_camsv_write(cam_dev, CAMSV50_FBC_IMGO_CTL1, 0x0U);
	mtk_camsv_write(cam_dev, CAMSV50_FBC_IMGO_CTL1,
			CAMSV50_FBC_IMGO_CTL1_FBC_MODE);

	mtk_camsv_write(cam_dev, CAMSV50_IMGO_XSIZE, bpl - 1U);
	mtk_camsv_write(cam_dev, CAMSV50_IMGO_YSIZE, h - 1U);
	mtk_camsv_write(cam_dev, CAMSV50_IMGO_STRIDE, stride | bpl);

	mtk_camsv_write(cam_dev, CAMSV50_IMGO_CON, conf->imgo_con);
	mtk_camsv_write(cam_dev, CAMSV50_IMGO_CON2, conf->imgo_con2);
	mtk_camsv_write(cam_dev, CAMSV50_IMGO_CON3, conf->imgo_con3);

	/* CMOS_EN first */
	mtk_camsv_write(cam_dev, CAMSV50_TG_SEN_MODE,
			mtk_camsv_read(cam_dev, CAMSV50_TG_SEN_MODE) |
			CAMSV_TG_SEN_MODE_CMOS_EN);

	/* then FBC_EN and DMA_RING_EN */
	mtk_camsv_write(cam_dev, CAMSV50_FBC_IMGO_CTL1,
			mtk_camsv_read(cam_dev, CAMSV50_FBC_IMGO_CTL1) |
			CAMSV50_FBC_IMGO_CTL1_FBC_EN |
			CAMSV50_FBC_IMGO_CTL1_DMA_RING_EN);

	/* finally IMGO_EN */
	mtk_camsv_write(cam_dev, CAMSV50_MODULE_EN,
			mtk_camsv_read(cam_dev, CAMSV50_MODULE_EN) |
			CAMSV50_MODULE_EN_IMGO_EN);

	/* Enqueue the first buffer */
	spin_lock_irqsave(&cam_dev->buf_list_lock, flags);
	cam_dev->hw_idle = true;
	cam_dev->err_irqs = 0;
	buf = list_first_entry_or_null(&cam_dev->buf_list,
				       struct mtk_cam_dev_buffer, list);
	if (buf)
		mtk_camsv50_update_buffers_add(cam_dev, buf);
	spin_unlock_irqrestore(&cam_dev->buf_list_lock, flags);
}

/*
 * An error interrupt that keeps firing is switched off after this many
 * occurrences without a completed frame in between. Seen on MT6768 before
 * the single-buffer handling below existed: when user space was slower than
 * the sensor, IMGO_ERR | IMGO_OVERR fired about 300000 times per second
 * until the stream was closed.
 */
#define CAMSV50_MAX_ERR_IRQS	64

static irqreturn_t mtk_camsv50_irq(int irq, void *data)
{
	struct mtk_cam_dev *cam_dev = (struct mtk_cam_dev *)data;
	struct mtk_cam_dev_buffer *processed_buf = NULL;
	struct mtk_cam_dev_buffer *head, *next;
	unsigned int irq_status;

	/* INT_STATUS is clear on read */
	irq_status = mtk_camsv_read(cam_dev, CAMSV50_INT_STATUS);

	if (irq_status & INT_ST_MASK_CAMSV50_ERR) {
		dev_err_ratelimited(cam_dev->dev, "irq error 0x%lx\n",
				    irq_status & INT_ST_MASK_CAMSV50_ERR);
		if (++cam_dev->err_irqs == CAMSV50_MAX_ERR_IRQS) {
			mtk_camsv_write(cam_dev, CAMSV50_INT_EN,
					INT_ST_MASK_CAMSV50);
			dev_err(cam_dev->dev,
				"%u error interrupts in a row: masked until the next stream start\n",
				cam_dev->err_irqs);
		}
	}

	if (!(irq_status & CAMSV_IRQ_SW_PASS1_DON))
		return IRQ_HANDLED;

	cam_dev->err_irqs = 0;

	spin_lock(&cam_dev->buf_list_lock);

	/*
	 * The buffer enqueued in the hardware is always the head of the list.
	 * The hardware must never be left without one: if the head is the
	 * only buffer, it is enqueued again and the next frame overwrites it
	 * (user space sees a gap in the sequence numbers). It is handed over
	 * as soon as a second buffer is there to take its place.
	 */
	head = list_first_entry_or_null(&cam_dev->buf_list,
					struct mtk_cam_dev_buffer, list);
	if (head && !cam_dev->hw_idle) {
		cam_dev->sequence++;
		if (list_is_last(&head->list, &cam_dev->buf_list)) {
			mtk_camsv50_update_buffers_add(cam_dev, head);
		} else {
			next = list_next_entry(head, list);
			list_del(&head->list);
			processed_buf = head;
			mtk_camsv50_update_buffers_add(cam_dev, next);
		}
	} else if (head) {
		mtk_camsv50_update_buffers_add(cam_dev, head);
	}

	spin_unlock(&cam_dev->buf_list_lock);

	if (processed_buf) {
		processed_buf->v4l2_buf.sequence = cam_dev->sequence;
		processed_buf->v4l2_buf.vb2_buf.timestamp = ktime_get_ns();
		vb2_buffer_done(&processed_buf->v4l2_buf.vb2_buf,
				VB2_BUF_STATE_DONE);
	}

	return IRQ_HANDLED;
}

static const struct mtk_cam_hw_ops mtk_camsv50_ops = {
	.setup = mtk_camsv50_setup,
	.update_buffers_add = mtk_camsv50_update_buffers_add,
	.vf_enable = mtk_camsv50_cmos_vf_hw_enable,
	.vf_disable = mtk_camsv50_cmos_vf_hw_disable,
	.fbc_init = mtk_camsv50_fbc_init,
	.fbc_inc = mtk_camsv50_fbc_inc,
	.irq = mtk_camsv50_irq,
};

static const struct mtk_cam_hw_ops mtk_camsv30_ops = {
	.setup = mtk_camsv30_setup,
	.update_buffers_add = mtk_camsv30_update_buffers_add,
	.vf_enable = mtk_camsv30_cmos_vf_hw_enable,
	.vf_disable = mtk_camsv30_cmos_vf_hw_disable,
	.fbc_init = mtk_camsv30_fbc_init,
	.fbc_inc = mtk_camsv30_fbc_inc,
	.irq = mtk_camsv30_irq,
};

/* -----------------------------------------------------------------------------
 * Entry points used by the V4L2 part
 */

void mtk_camsv_setup(struct mtk_cam_dev *cam_dev, unsigned int count,
		     u32 width, u32 height, u32 bpl, u32 mbus_fmt)
{
	cam_dev->conf->ops->setup(cam_dev, count, width, height, bpl, mbus_fmt);
}

void mtk_camsv_update_buffers_add(struct mtk_cam_dev *cam_dev,
				  struct mtk_cam_dev_buffer *buf)
{
	cam_dev->conf->ops->update_buffers_add(cam_dev, buf);
}

void mtk_camsv_cmos_vf_hw_enable(struct mtk_cam_dev *cam_dev)
{
	cam_dev->conf->ops->vf_enable(cam_dev);
}

void mtk_camsv_cmos_vf_hw_disable(struct mtk_cam_dev *cam_dev)
{
	cam_dev->conf->ops->vf_disable(cam_dev);
}

void mtk_camsv_fbc_init(struct mtk_cam_dev *cam_dev, unsigned int num_buffers)
{
	cam_dev->conf->ops->fbc_init(cam_dev, num_buffers);
}

void mtk_camsv_fbc_inc(struct mtk_cam_dev *cam_dev)
{
	cam_dev->conf->ops->fbc_inc(cam_dev);
}

static int mtk_camsv_probe(struct platform_device *pdev)
{
	static const char * const clk_names[] = { "cam", "camtg", "camsv"};

	struct mtk_cam_dev *cam_dev;
	struct device *dev = &pdev->dev;
	unsigned int i;
	int ret;

	if (!device_iommu_mapped(dev))
		return -EPROBE_DEFER;

	cam_dev = devm_kzalloc(dev, sizeof(*cam_dev), GFP_KERNEL);
	if (!cam_dev)
		return -ENOMEM;

	cam_dev->conf = device_get_match_data(dev);
	if (!cam_dev->conf)
		return -ENODEV;

	cam_dev->dev = dev;
	dev_set_drvdata(dev, cam_dev);

	cam_dev->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(cam_dev->regs))
		return dev_err_probe(dev, PTR_ERR(cam_dev->regs),
				     "failed to map register base\n");

	if (!cam_dev->conf->single_reg) {
		cam_dev->regs_img0 = devm_platform_ioremap_resource(pdev, 1);
		if (IS_ERR(cam_dev->regs_img0))
			return dev_err_probe(dev, PTR_ERR(cam_dev->regs_img0),
					     "failed to map img0 register base\n");

		cam_dev->regs_tg = devm_platform_ioremap_resource(pdev, 2);
		if (IS_ERR(cam_dev->regs_tg))
			return dev_err_probe(dev, PTR_ERR(cam_dev->regs_tg),
					     "failed to map TG register base\n");
	}

	if (cam_dev->conf->clk_bulk_all) {
		ret = devm_clk_bulk_get_all(dev, &cam_dev->clks);
		if (ret < 0)
			return dev_err_probe(dev, ret,
					     "failed to get clocks\n");
		cam_dev->num_clks = ret;
	} else {
		cam_dev->num_clks = ARRAY_SIZE(clk_names);
		cam_dev->clks = devm_kcalloc(dev, cam_dev->num_clks,
					     sizeof(*cam_dev->clks),
					     GFP_KERNEL);
		if (!cam_dev->clks)
			return -ENOMEM;

		for (i = 0; i < cam_dev->num_clks; ++i)
			cam_dev->clks[i].id = clk_names[i];

		ret = devm_clk_bulk_get(dev, cam_dev->num_clks, cam_dev->clks);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to get clocks: %i\n", ret);
	}

	spin_lock_init(&cam_dev->buf_list_lock);

	ret = platform_get_irq(pdev, 0);
	if (ret < 0)
		return ret;
	cam_dev->irq = ret;

	/*
	 * The interrupt handler reads registers, which is only allowed while
	 * the power domain and clocks are on: keep the line masked outside of
	 * runtime-resumed periods.
	 */
	ret = devm_request_irq(dev, cam_dev->irq, cam_dev->conf->ops->irq,
			       IRQF_NO_AUTOEN, dev_name(dev), cam_dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request irq=%d\n",
				     cam_dev->irq);

	/* initialise runtime power management */
	pm_runtime_set_autosuspend_delay(dev, MTK_CAMSV_AUTOSUSPEND_DELAY_MS);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_set_suspended(dev);
	devm_pm_runtime_enable(dev);

	/* Initialize the v4l2 common part */
	return mtk_cam_dev_init(cam_dev);
}

static void mtk_camsv_remove(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mtk_cam_dev *cam_dev = dev_get_drvdata(dev);

	mtk_cam_dev_cleanup(cam_dev);
	pm_runtime_dont_use_autosuspend(cam_dev->dev);
	pm_runtime_disable(cam_dev->dev);

}

#ifdef CONFIG_PM
static int mtk_camsv_runtime_suspend(struct device *dev)
{
	struct mtk_cam_dev *cam_dev = dev_get_drvdata(dev);
	struct vb2_queue *vbq = &cam_dev->vdev.vbq;

	if (vb2_is_streaming(vbq)) {
		v4l2_subdev_disable_streams(&cam_dev->subdev,
					    cam_dev->subdev_pads[MTK_CAM_CIO_PAD_VIDEO].index,
					    BIT(0));
	}

	disable_irq(cam_dev->irq);
	clk_bulk_disable_unprepare(cam_dev->num_clks, cam_dev->clks);

	return 0;
}

static int mtk_camsv_runtime_resume(struct device *dev)
{
	struct mtk_cam_dev *cam_dev = dev_get_drvdata(dev);
	struct vb2_queue *vbq = &cam_dev->vdev.vbq;
	struct mtk_cam_dev_buffer *buf;
	unsigned long flags = 0;
	int ret;

	ret = clk_bulk_prepare_enable(cam_dev->num_clks, cam_dev->clks);
	if (ret) {
		dev_err(dev, "failed to enable clock:%d\n", ret);
		return ret;
	}

	enable_irq(cam_dev->irq);

	if (vb2_is_streaming(vbq)) {

		spin_lock_irqsave(&cam_dev->buf_list_lock, flags);
		buf = list_first_entry_or_null(&cam_dev->buf_list,
					       struct mtk_cam_dev_buffer,
					       list);
		if (buf)
			mtk_camsv_update_buffers_add(cam_dev, buf);

		spin_unlock_irqrestore(&cam_dev->buf_list_lock, flags);

		/* Stream on the sub-device */
		ret = v4l2_subdev_enable_streams(&cam_dev->subdev,
						 cam_dev->subdev_pads[MTK_CAM_CIO_PAD_VIDEO].index,
						 BIT(0));

		if (ret)
			goto fail_no_stream;
	}

	return 0;

fail_no_stream:
	mtk_cam_vb2_return_all_buffers(cam_dev, VB2_BUF_STATE_QUEUED);
	return ret;
}

static const struct dev_pm_ops mtk_camsv_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(pm_runtime_force_suspend,
				pm_runtime_force_resume)
	SET_RUNTIME_PM_OPS(mtk_camsv_runtime_suspend,
			   mtk_camsv_runtime_resume, NULL)
};
#endif

static const struct of_device_id mtk_camsv_of_ids[] = {
	{ .compatible = "mediatek,mt6768-camsv", .data = &camsv50_mt6768_conf },
	{ .compatible = "mediatek,mt8365-camsv", .data = &camsv_conf },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, mtk_camsv_of_ids);

static struct platform_driver mtk_camsv_driver = {
	.probe = mtk_camsv_probe,
	.remove = mtk_camsv_remove,
	.driver = {
		.name = "mtk-camsv-isp",
		.of_match_table = mtk_camsv_of_ids,
		.pm = &mtk_camsv_pm_ops,
	}
};

module_platform_driver(mtk_camsv_driver);

MODULE_DESCRIPTION("MediaTek CAMSV ISP3.0/ISP5.0 driver");
MODULE_AUTHOR("Florian Sylvestre <fsylvestre@baylibre.com>");
MODULE_LICENSE("GPL");
