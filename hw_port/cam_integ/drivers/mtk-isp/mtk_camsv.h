/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2020 BayLibre
 * Copyright (c) 2022 MediaTek Inc.
 */

#ifndef __MTK_CAMSV_H__
#define __MTK_CAMSV_H__

#include <linux/clk.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/pm_runtime.h>
#include <linux/videodev2.h>
#include <media/media-entity.h>
#include <media/v4l2-subdev.h>
#include <media/videobuf2-core.h>
#include <media/videobuf2-dma-contig.h>
#include <linux/interrupt.h>
#include <media/videobuf2-v4l2.h>
#include <soc/mediatek/smi.h>

#define IMG_MAX_WIDTH			5376U
#define IMG_MAX_HEIGHT			4032U
#define IMG_MIN_WIDTH			80U
#define IMG_MIN_HEIGHT			60U
#define MAX_SUPPORTED_NUM_PLANES	1U

#define MTK_CAM_CIO_PAD_SENINF		0U
#define MTK_CAM_CIO_PAD_VIDEO		1U
#define MTK_CAM_CIO_NUM_PADS		2U

struct mtk_cam_format_info {
	u32 code;
	u32 fourcc;
	u8 bpp;
	u32 w_factor;
	u32 module_en_pak;
	u32 fmt_sel;
	u32 pak;
	u32 imgo_stride;
};

const struct mtk_cam_format_info *mtk_cam_format_info_by_code(u32 code);


struct mtk_cam_dev_buffer {
	struct vb2_v4l2_buffer v4l2_buf;
	struct list_head list;
	dma_addr_t daddr;
};

/**
 * struct mtk_cam_vdev_desc - MTK camera device descriptor
 * @num_fmts: the number of supported node formats
 * @fmts: supported format
 * @frmsizes: supported V4L2 frame size number
 */
struct mtk_cam_vdev_desc {
	u8 num_fmts;
	const u32 *fmts;
	const struct v4l2_frmsizeenum *frmsizes;
};

/**
 * struct mtk_cam_video_device - MediaTek video device structure
 * @desc: The node description of video device
 * @vdev_pad: The media pad graph object of video device
 * @vdev: The video device instance
 * @vbq: A videobuf queue of video device
 * @vdev_lock: Serializes vb2 queue and video device operations
 * @format: The V4L2 format of video device
 * @fmtinfo: Information about the current format
 */
struct mtk_cam_video_device {
	const struct mtk_cam_vdev_desc *desc;

	struct media_pad vdev_pad;
	struct video_device vdev;
	struct vb2_queue vbq;

	/* Serializes vb2 queue and video device operations */
	struct mutex vdev_lock;

	struct v4l2_pix_format_mplane format;
	const struct mtk_cam_format_info *fmtinfo;
};

/**
 * struct mtk_cam_dev - MediaTek camera device structure.
 * @dev: Pointer to device.
 * @regs: Base address of CAMSV.
 * @regs_img0: Base address of CAMSV IMG0.
 * @regs_tg: Base address of CAMSV TG.
 * @num_clks: Number of clocks.
 * @clks: The clocks.
 * @irq: Irq fired when buffer is ready.
 * @conf: soc specific driver data.
 * @pipeline: Media pipeline information.
 * @subdev: The V4L2 sub-device instance.
 * @subdev_pads: Media pads of this sub-device.
 * @vdev: The video device node.
 * @seninf: Pointer to the seninf pad.
 * @sequence: Buffer sequence number.
 * @buf_list_lock: Protects the buffer list.
 * @buf_list: List head for the buffer list.
 * @hw_idle: ISP 5.0 only, protected by @buf_list_lock: no buffer is enqueued
 *	in the hardware (frames are being dropped by the FBC).
 * @err_irqs: ISP 5.0 only: error interrupts seen since the last completed frame
 */
struct mtk_cam_dev {
	struct device *dev;
	void __iomem *regs;
	void __iomem *regs_img0;
	void __iomem *regs_tg;

	unsigned int num_clks;
	struct clk_bulk_data *clks;
	unsigned int irq;
	const struct mtk_cam_conf *conf;

	struct media_pipeline pipeline;
	struct v4l2_subdev subdev;
	struct media_pad subdev_pads[MTK_CAM_CIO_NUM_PADS];
	struct mtk_cam_video_device vdev;
	struct media_pad *seninf;
	unsigned int sequence;

	spinlock_t buf_list_lock;
	struct list_head buf_list;
	bool hw_idle;
	unsigned int err_irqs;
};

/**
 * struct mtk_cam_conf - MediaTek camera configuration structure
 * @tg_sen_mode: TG sensor mode
 * @module_en: module enable
 * @imgo_con: dma control register
 * @imgo_con2: dma control register 2
 */
struct mtk_cam_dev_buffer;

/**
 * struct mtk_cam_hw_ops - SoC generation specific hardware operations
 */
struct mtk_cam_hw_ops {
	void (*setup)(struct mtk_cam_dev *cam_dev, unsigned int count,
		      u32 width, u32 height, u32 bpl, u32 mbus_fmt);
	/* Called with buf_list_lock held, when @buf becomes the list head. */
	void (*update_buffers_add)(struct mtk_cam_dev *cam_dev,
				   struct mtk_cam_dev_buffer *buf);
	void (*vf_enable)(struct mtk_cam_dev *cam_dev);
	void (*vf_disable)(struct mtk_cam_dev *cam_dev);
	void (*fbc_init)(struct mtk_cam_dev *cam_dev, unsigned int num_buffers);
	void (*fbc_inc)(struct mtk_cam_dev *cam_dev);
	irqreturn_t (*irq)(int irq, void *data);
};

struct mtk_cam_conf {
	u32 tg_sen_mode;
	u32 module_en;
	u32 imgo_con;
	u32 imgo_con2;
	u32 imgo_con3;
	u32 dma_special_fun;
	/* Single register window (ISP 5.0) instead of camsv/img0/tg windows */
	bool single_reg;
	/* Take every clock listed in the device tree node */
	bool clk_bulk_all;
	/* ISP 5.0: pixels per bus cycle (1, 2 or 4), 0 = not applicable */
	u8 pixel_mode;
	/* Alignment of bytesperline, 0 = default (2) */
	u8 bpl_align;
	const struct mtk_cam_hw_ops *ops;
};

int mtk_cam_dev_init(struct mtk_cam_dev *cam_dev);
void mtk_cam_dev_cleanup(struct mtk_cam_dev *cam_dev);
int mtk_cam_video_register(struct mtk_cam_dev *cam_dev);
void mtk_cam_video_unregister(struct mtk_cam_video_device *vdev);
void mtk_cam_vb2_return_all_buffers(struct mtk_cam_dev *cam,
				    enum vb2_buffer_state state);


#endif /* __MTK_CAMSV_H__ */
