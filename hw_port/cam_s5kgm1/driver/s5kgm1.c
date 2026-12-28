// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S5KGM1 (S5KGM1SP) image sensor driver.
 *
 * 48 MP quad-Bayer sensor that bins on chip: the largest output is a 12 MP
 * (4000x3000) ordinary Bayer image, RAW10, on four CSI-2 D-PHY data lanes.
 * Written for the main rear camera of the Xiaomi Redmi Note 9 (merlin,
 * MT6768). Structure follows the mainline s5kjn1 driver (same register
 * family); every register value comes from the vendor driver
 *   drivers/misc/mediatek/imgsensor/src/mt6768/camera_project/k69v1_64/
 *   s5kgm1sp_mipi_raw/s5kgm1sp_mipiraw_sensor.c   ("vendor:NNN" below = line)
 * and the power sequence from camera_hw/imgsensor_cfg_table.c of the same
 * directory ("cfg:NNN"). See ../NOTES.md.
 *
 * Two modes: 4000x3000 (vendor capture_setting) and the 2x2 binned
 * 2000x1500 preview (vendor custom1_setting), both 30 fps; set_fmt picks the
 * mode by size.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/units.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>

#include "s5kgm1_tables.h"

/* vendor:164 (.mclk = 24) and register 0x0136 = 0x1800 in the mode table */
#define S5KGM1_MCLK_FREQ_24MHZ		(24 * HZ_PER_MHZ)
/* vendor:165 (SENSOR_MIPI_4_LANE) */
#define S5KGM1_DATA_LANES		4

/*
 * Derived, not in the vendor source as such: the mode table sets the MIPI
 * PLL to 24 MHz / 3 (0x030e) * 144 (0x0310) / 1 (0x0312) = 1152 Mbit/s per
 * lane, i.e. a 576 MHz clock lane. It agrees with the vendor's
 * mipi_pixel_rate of 460800000 (vendor:55): 1152e6 * 4 lanes / 10 bit.
 */
#define S5KGM1_LINK_FREQ_576MHZ		(576ULL * HZ_PER_MHZ)
/*
 * custom1 (2000x1500): 0x0310 = 0x95 = 149, 24 / 3 * 149 = 1192 Mbit/s per
 * lane, a 596 MHz clock lane; vendor custom1.mipi_pixel_rate 476800000 =
 * 1192e6 * 4 / 10.
 */
#define S5KGM1_LINK_FREQ_596MHZ		(596ULL * HZ_PER_MHZ)

/* vendor:3559-3562 (return_sensor_id) and S5KGM1SP_SENSOR_ID, kd_imgsensor.h:226 */
#define S5KGM1_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5KGM1_CHIP_ID			0x08d1

/* vendor:407: reads 0xff while the sensor does not stream */
#define S5KGM1_REG_FRAME_COUNT		CCI_REG8(0x0005)
#define S5KGM1_FRAME_COUNT_IDLE		0xff

/* vendor:423, 435 (8-bit writes) */
#define S5KGM1_REG_CTRL_MODE		CCI_REG8(0x0100)
#define S5KGM1_MODE_STREAMING		BIT(0)

/* vendor:809 (8-bit write, 0 = no mirror, no flip) */
#define S5KGM1_REG_ORIENTATION		CCI_REG8(0x0101)

/* vendor:595; limits vendor:142-144 (margin 5, min_shutter 5) */
#define S5KGM1_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5KGM1_EXPOSURE_MIN		5
#define S5KGM1_EXPOSURE_MARGIN		5
#define S5KGM1_EXPOSURE_STEP		1

/*
 * vendor:722-767: register = gain / 2 with gain in 1/64 steps, allowed range
 * 1x..16x, so the register counts in 1/32 steps: 0x20 = 1x, 0x200 = 16x.
 * The control carries the register value.
 */
#define S5KGM1_REG_AGAIN		CCI_REG16(0x0204)
#define S5KGM1_AGAIN_MIN		0x20
#define S5KGM1_AGAIN_MAX		0x200
#define S5KGM1_AGAIN_STEP		1
#define S5KGM1_AGAIN_DEFAULT		0x20

/* vendor:369, 591; maximum vendor:144 (max_frame_length = 0xffff) */
#define S5KGM1_REG_VTS			CCI_REG16(0x0340)
#define S5KGM1_VTS_MAX			0xffff

/* vendor:5152, 5155 */
#define S5KGM1_REG_TEST_PATTERN		CCI_REG16(0x0600)

/* vendor:422: high word of the address used by the 0x602a / 0x6f12 window */
#define S5KGM1_REG_PAGE			CCI_REG16(0x6028)
#define S5KGM1_PAGE_REGISTERS		0x4000

#define to_s5kgm1(_sd)			container_of(_sd, struct s5kgm1, sd)

/*
 * How the vendor init table (firmware patch) is sent at stream start. It can
 * be changed at run time through /sys/module/s5kgm1/parameters/init_mode and
 * is read at every stream start.
 *
 * 0: 16-bit writes, as the table is meant (and as the vendor's own
 *    non-MULTI_WRITE branch sends it, vendor:1514-2154). Default.
 * 1: byte for byte what the vendor kernel puts on the bus. Its table writer
 *    (vendor:285-323, built with MULTI_WRITE = 1) sends three bytes per entry:
 *    address high, address low and only the LOW byte of the data, so on the
 *    stock system the patch never reaches the sensor RAM and the direct
 *    registers get one byte each. The stock camera works that way.
 * 2: no init table at all, only the software reset.
 */
static int init_mode;
module_param(init_mode, int, 0644);
MODULE_PARM_DESC(init_mode,
		 "init table: 0 = 16-bit writes (default), 1 = as the vendor kernel sends it (low bytes only), 2 = skip");

/*
 * The 4000x3000 table makes the sensor send its phase detection data as a
 * second CSI-2 stream (virtual channel 1, data type 0x30, 620x736: vendor:188-
 * 207) next to the image on virtual channel 0. The stock receiver selects by
 * virtual channel and data type; a receiver that does not may be disturbed.
 * pdaf_off=1 overrides two registers of the mode table, 0x0d00 = 0x0100
 * instead of 0x0101 and 0x0114 = 0x0300 instead of 0x0301. Those are the
 * values of the vendor's slim_video and custom2 tables (vendor:3364, 3366),
 * the only places where the vendor tables differ in these registers; the
 * mainline s5kjn1 tables pair the same values the same way. The bits are not
 * documented.
 *
 * Tested on the phone (2026-12-12, mtk-seninf + mtk-camsv of camera_port):
 * with pdaf_off=0 the CAMSV reports "irq error 0x10000" and delivers no
 * frame; with pdaf_off=1 it delivers clean 4000x3000 frames at 30 fps. So 1
 * is the default until the receiver filters by virtual channel and data type.
 */
static bool pdaf_off = true;
module_param(pdaf_off, bool, 0644);
MODULE_PARM_DESC(pdaf_off,
		 "1 = switch off the phase detection stream on virtual channel 1 (default; the receiver cannot take it), 0 = leave it on");

static const s64 s5kgm1_link_freq_menu[] = {
	S5KGM1_LINK_FREQ_576MHZ,
	S5KGM1_LINK_FREQ_596MHZ,
};

struct s5kgm1_mode {
	u32 width;			/* Frame width in pixels */
	u32 height;			/* Frame height in pixels */
	u32 hts;			/* Horizontal timing size */
	u32 vts;			/* Default (and minimum) vertical timing size */
	u32 exposure;			/* Default exposure value */
	u64 pixel_rate;			/* Pixel clock of the timing generator */
	u32 code;			/* Media bus code */
	u32 link_freq_index;		/* Index into s5kgm1_link_freq_menu */

	const struct s5kgm1_reg *regs;
	unsigned int num_regs;
};

/*
 * CCS test pattern numbering. The vendor driver only ever writes 2
 * (vendor:5152); the other entries are the standard meanings of the same
 * register, as in the mainline s5kjn1 driver, and are not in the vendor source.
 */
static const char * const s5kgm1_test_pattern_menu[] = {
	"Disabled",
	"Solid color",
	"Color bars",
	"Fade to grey color bars",
	"PN9",
};

static const char * const s5kgm1_supply_names[] = {
	"dovdd",	/* Digital I/O power, 1.8 V */
	"avdd",		/* Analog power */
	"dvdd",		/* Digital core power */
};

#define S5KGM1_NUM_SUPPLIES		ARRAY_SIZE(s5kgm1_supply_names)

struct s5kgm1 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator *supplies[S5KGM1_NUM_SUPPLIES];

	struct v4l2_subdev sd;
	struct media_pad pad;

	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;

	const struct s5kgm1_mode *mode;
	bool streaming;
	/*
	 * Reset and init table written since the last power-up. The vendor
	 * driver runs sensor_init() once per open() and then only writes mode
	 * tables, so a stream start while the sensor is still powered (1 s
	 * autosuspend) writes the mode table alone: a mode switch costs about
	 * a third of the I2C traffic of a cold start.
	 */
	bool initialised;
};

static const struct s5kgm1_mode s5kgm1_supported_modes[] = {
	{
		/*
		 * Vendor capture_setting(), with the timing the vendor driver
		 * states for it (vendor:46-57): line length 5024 (0x0342 =
		 * 0x13a0), frame length 3194 (0x0340 = 0x0c7a), pclk 482 MHz,
		 * 30.04 frames per second. The stock kernel log agrees with
		 * these three numbers: a frame length of 7679 lines gave a
		 * frame interval of 80.04 ms.
		 * First pixel is Gr (vendor:163, SENSOR_OUTPUT_FORMAT_RAW_Gr).
		 */
		.width = 4000,
		.height = 3000,
		.hts = 5024,
		.vts = 3194,
		.exposure = 3000,
		.pixel_rate = 482000000ULL,
		.code = MEDIA_BUS_FMT_SGRBG10_1X10,
		.link_freq_index = 0,
		.regs = s5kgm1_mode_4000x3000_regs,
		.num_regs = ARRAY_SIZE(s5kgm1_mode_4000x3000_regs),
	},
	{
		/*
		 * Vendor custom1_setting(), timing vendor:118-129: line
		 * length 2514 (0x0342 = 0x09d2), frame length 6388 (0x0340 =
		 * 0x18f4), pclk 482 MHz: 30.01 frames per second. 2x2 binned
		 * (0x0900 = 0x0121), the full field of view of 4000x3000.
		 */
		.width = 2000,
		.height = 1500,
		.hts = 2514,
		.vts = 6388,
		.exposure = 3000,
		.pixel_rate = 482000000ULL,
		.code = MEDIA_BUS_FMT_SGRBG10_1X10,
		.link_freq_index = 1,
		.regs = s5kgm1_mode_2000x1500_regs,
		.num_regs = ARRAY_SIZE(s5kgm1_mode_2000x1500_regs),
	},
};

static int s5kgm1_write_table(struct s5kgm1 *s5kgm1,
			      const struct s5kgm1_reg *regs, unsigned int num,
			      bool low_byte_only)
{
	unsigned int i;
	int ret = 0;

	for (i = 0; i < num && !ret; i++) {
		if (low_byte_only)
			cci_write(s5kgm1->regmap, CCI_REG8(regs[i].addr),
				  regs[i].val & 0xff, &ret);
		else
			cci_write(s5kgm1->regmap, CCI_REG16(regs[i].addr),
				  regs[i].val, &ret);
	}

	return ret;
}

static int s5kgm1_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5kgm1 *s5kgm1 = container_of(ctrl->handler, struct s5kgm1,
					     ctrl_handler);
	const struct s5kgm1_mode *mode = s5kgm1->mode;
	s64 exposure_max;
	int ret;

	/* Propagate change of current control to all related controls */
	switch (ctrl->id) {
	case V4L2_CID_VBLANK:
		/* Update max exposure while meeting expected vblanking */
		exposure_max = mode->height + ctrl->val -
			       S5KGM1_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(s5kgm1->exposure,
					 s5kgm1->exposure->minimum,
					 exposure_max,
					 s5kgm1->exposure->step,
					 min_t(s64, exposure_max,
					       s5kgm1->exposure->default_value));
		break;
	}

	/*
	 * Controls reach the sensor at stream start (after the mode table,
	 * which holds its own exposure and gain) and while it streams.
	 */
	if (!s5kgm1->streaming)
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(s5kgm1->regmap, S5KGM1_REG_AGAIN,
				ctrl->val, NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(s5kgm1->regmap, S5KGM1_REG_EXPOSURE,
				ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(s5kgm1->regmap, S5KGM1_REG_VTS,
				ctrl->val + mode->height, NULL);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = cci_write(s5kgm1->regmap, S5KGM1_REG_TEST_PATTERN,
				ctrl->val, NULL);
		break;
	default:
		/* Read-only and fwnode controls: nothing to write */
		ret = 0;
		break;
	}

	return ret;
}

static const struct v4l2_ctrl_ops s5kgm1_ctrl_ops = {
	.s_ctrl = s5kgm1_set_ctrl,
};

static int s5kgm1_init_controls(struct s5kgm1 *s5kgm1)
{
	struct v4l2_ctrl_handler *ctrl_hdlr = &s5kgm1->ctrl_handler;
	const struct s5kgm1_mode *mode = s5kgm1->mode;
	struct v4l2_fwnode_device_properties props;
	s64 hblank, vblank, exposure_max;
	int ret;

	v4l2_ctrl_handler_init(ctrl_hdlr, 9);

	s5kgm1->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr, &s5kgm1_ctrl_ops,
					V4L2_CID_LINK_FREQ,
					ARRAY_SIZE(s5kgm1_link_freq_menu) - 1,
					0, s5kgm1_link_freq_menu);
	/* The default (index 0) is the link frequency of the probe mode */
	if (s5kgm1->link_freq)
		s5kgm1->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	/*
	 * The pixel rate is the rate of the sensor's timing generator (what
	 * line length, frame length and exposure count in), not the CSI-2
	 * rate: the receiver takes the bus speed from V4L2_CID_LINK_FREQ.
	 */
	s5kgm1->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &s5kgm1_ctrl_ops,
					       V4L2_CID_PIXEL_RATE,
					       mode->pixel_rate,
					       mode->pixel_rate, 1,
					       mode->pixel_rate);

	hblank = mode->hts - mode->width;
	s5kgm1->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5kgm1_ctrl_ops,
					   V4L2_CID_HBLANK, hblank,
					   hblank, 1, hblank);
	if (s5kgm1->hblank)
		s5kgm1->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	/* The vendor driver never goes below the frame length of the table */
	vblank = mode->vts - mode->height;
	s5kgm1->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5kgm1_ctrl_ops,
					   V4L2_CID_VBLANK, vblank,
					   S5KGM1_VTS_MAX - mode->height, 1,
					   vblank);

	v4l2_ctrl_new_std(ctrl_hdlr, &s5kgm1_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5KGM1_AGAIN_MIN, S5KGM1_AGAIN_MAX,
			  S5KGM1_AGAIN_STEP, S5KGM1_AGAIN_DEFAULT);

	exposure_max = mode->vts - S5KGM1_EXPOSURE_MARGIN;
	s5kgm1->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &s5kgm1_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     S5KGM1_EXPOSURE_MIN,
					     exposure_max,
					     S5KGM1_EXPOSURE_STEP,
					     mode->exposure);

	v4l2_ctrl_new_std_menu_items(ctrl_hdlr, &s5kgm1_ctrl_ops,
				     V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(s5kgm1_test_pattern_menu) - 1,
				     0, 0, s5kgm1_test_pattern_menu);

	ret = v4l2_fwnode_device_parse(s5kgm1->dev, &props);
	if (ret)
		goto error_free_hdlr;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &s5kgm1_ctrl_ops,
					      &props);
	if (ret)
		goto error_free_hdlr;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		goto error_free_hdlr;
	}

	s5kgm1->sd.ctrl_handler = ctrl_hdlr;

	return 0;

error_free_hdlr:
	v4l2_ctrl_handler_free(ctrl_hdlr);

	return ret;
}

/*
 * Software reset and the vendor init table (vendor sensor_init(),
 * vendor:1500-1513).
 */
static int s5kgm1_init_sensor(struct s5kgm1 *s5kgm1)
{
	const struct s5kgm1_reg *regs = s5kgm1_init_regs;
	unsigned int num = ARRAY_SIZE(s5kgm1_init_regs);
	int mode = READ_ONCE(init_mode);
	int ret;

	/* vendor:1503-1507: four 16-bit writes, the last is the reset, 3 ms */
	ret = s5kgm1_write_table(s5kgm1, regs, S5KGM1_INIT_PREAMBLE_LEN, false);
	if (ret)
		return ret;

	usleep_range(3 * USEC_PER_MSEC, 4 * USEC_PER_MSEC);

	switch (mode) {
	case 1:
		/*
		 * The vendor table writer starts again at entry 0 and sends
		 * the low byte of every value (see init_mode above).
		 */
		return s5kgm1_write_table(s5kgm1, regs, num, true);
	case 2:
		return 0;
	default:
		/*
		 * Entries 0..3 repeat the reset preamble; a second reset with
		 * no delay after it is not wanted, and the vendor's 16-bit
		 * branch does not repeat it either (vendor:1514).
		 */
		return s5kgm1_write_table(s5kgm1,
					  regs + S5KGM1_INIT_PREAMBLE_LEN,
					  num - S5KGM1_INIT_PREAMBLE_LEN,
					  false);
	}
}

static int s5kgm1_enable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5kgm1 *s5kgm1 = to_s5kgm1(sd);
	const struct s5kgm1_mode *mode = s5kgm1->mode;
	int ret;

	ret = pm_runtime_resume_and_get(s5kgm1->dev);
	if (ret)
		return ret;

	dev_dbg(s5kgm1->dev, "stream start, init_mode %d, pdaf_off %d\n",
		READ_ONCE(init_mode), READ_ONCE(pdaf_off));

	if (!s5kgm1->initialised) {
		ret = s5kgm1_init_sensor(s5kgm1);
		if (ret)
			goto error;
		s5kgm1->initialised = true;
	}

	/* vendor preview()/capture(): mode table, then no mirror (vendor:4456-4457) */
	ret = s5kgm1_write_table(s5kgm1, mode->regs, mode->num_regs, false);
	/*
	 * Not in the vendor code at this point: the mode table leaves the
	 * 0x602a/0x6f12 window on the RAM page (0x2000). Put it back on the
	 * register page before the plain register writes below, as the vendor
	 * code does before every write of 0x0100. If plain addresses do not
	 * depend on it (likely), this write changes nothing.
	 */
	cci_write(s5kgm1->regmap, S5KGM1_REG_PAGE, S5KGM1_PAGE_REGISTERS, &ret);
	if (READ_ONCE(pdaf_off)) {
		cci_write(s5kgm1->regmap, CCI_REG16(0x0d00), 0x0100, &ret);
		cci_write(s5kgm1->regmap, CCI_REG16(0x0114), 0x0300, &ret);
	}
	cci_write(s5kgm1->regmap, S5KGM1_REG_ORIENTATION, 0, &ret);
	if (ret)
		goto error;

	/* vendor:4517 (capture() waits 10 ms after the table) */
	usleep_range(10 * USEC_PER_MSEC, 11 * USEC_PER_MSEC);

	/* Exposure, gain, frame length and test pattern as the controls say */
	s5kgm1->streaming = true;
	ret = __v4l2_ctrl_handler_setup(s5kgm1->sd.ctrl_handler);

	/* vendor:422-423 (streaming_control) */
	cci_write(s5kgm1->regmap, S5KGM1_REG_PAGE, S5KGM1_PAGE_REGISTERS, &ret);
	cci_write(s5kgm1->regmap, S5KGM1_REG_CTRL_MODE,
		  S5KGM1_MODE_STREAMING, &ret);
	if (ret)
		goto error;

	return 0;

error:
	s5kgm1->streaming = false;
	/* Start from the reset next time */
	s5kgm1->initialised = false;
	dev_err(s5kgm1->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(s5kgm1->dev);

	return ret;
}

static int s5kgm1_disable_streams(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state, u32 pad,
				  u64 streams_mask)
{
	struct s5kgm1 *s5kgm1 = to_s5kgm1(sd);
	unsigned int i;
	u64 val = 0;
	int ret = 0;

	s5kgm1->streaming = false;

	/* vendor:434-435 */
	cci_write(s5kgm1->regmap, S5KGM1_REG_PAGE, S5KGM1_PAGE_REGISTERS, &ret);
	cci_write(s5kgm1->regmap, S5KGM1_REG_CTRL_MODE, 0, &ret);
	if (ret)
		dev_err(s5kgm1->dev, "failed to stop streaming: %d\n", ret);

	/*
	 * vendor:400-413 (check_streamoff): the running frame is finished
	 * first; the frame counter reads 0xff once the output has stopped.
	 * Wait for at most 100 ms more than the vendor's 3 ms.
	 */
	usleep_range(3 * USEC_PER_MSEC, 4 * USEC_PER_MSEC);
	for (i = 0; i < 50 && !ret; i++) {
		ret = cci_read(s5kgm1->regmap, S5KGM1_REG_FRAME_COUNT, &val,
			       NULL);
		if (ret || val == S5KGM1_FRAME_COUNT_IDLE)
			break;
		usleep_range(2 * USEC_PER_MSEC, 3 * USEC_PER_MSEC);
	}
	if (!ret && val != S5KGM1_FRAME_COUNT_IDLE)
		dev_dbg(s5kgm1->dev, "output still running (frame count %llu)\n",
			val);

	pm_runtime_put_autosuspend(s5kgm1->dev);

	return ret;
}

static void s5kgm1_update_pad_format(const struct s5kgm1_mode *mode,
				     struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = mode->code;
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5kgm1_set_pad_format(struct v4l2_subdev *sd,
				 const struct v4l2_subdev_client_info *ci,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_format *fmt)
{
	struct s5kgm1 *s5kgm1 = to_s5kgm1(sd);
	s64 hblank, vblank, exposure_max;
	const struct s5kgm1_mode *mode;

	mode = v4l2_find_nearest_size(s5kgm1_supported_modes,
				      ARRAY_SIZE(s5kgm1_supported_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	s5kgm1_update_pad_format(mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY || s5kgm1->mode == mode)
		goto set_format;

	if (s5kgm1->streaming)
		return -EBUSY;

	s5kgm1->mode = mode;

	/* seninf reads the link frequency at stream start */
	__v4l2_ctrl_s_ctrl(s5kgm1->link_freq, mode->link_freq_index);

	/* Update limits and set FPS and exposure to default values */
	hblank = mode->hts - mode->width;
	__v4l2_ctrl_modify_range(s5kgm1->hblank, hblank, hblank, 1, hblank);

	__v4l2_ctrl_modify_range(s5kgm1->pixel_rate, mode->pixel_rate,
				 mode->pixel_rate, 1, mode->pixel_rate);

	vblank = mode->vts - mode->height;
	__v4l2_ctrl_modify_range(s5kgm1->vblank, vblank,
				 S5KGM1_VTS_MAX - mode->height, 1, vblank);
	__v4l2_ctrl_s_ctrl(s5kgm1->vblank, vblank);

	exposure_max = mode->vts - S5KGM1_EXPOSURE_MARGIN;
	__v4l2_ctrl_modify_range(s5kgm1->exposure, S5KGM1_EXPOSURE_MIN,
				 exposure_max, S5KGM1_EXPOSURE_STEP,
				 mode->exposure);
	__v4l2_ctrl_s_ctrl(s5kgm1->exposure, mode->exposure);

	if (s5kgm1->sd.ctrl_handler->error)
		return s5kgm1->sd.ctrl_handler->error;

set_format:
	*v4l2_subdev_state_get_format(state, 0) = fmt->format;

	return 0;
}

static int s5kgm1_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *sd_state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;

	code->code = s5kgm1_supported_modes[0].code;

	return 0;
}

static int s5kgm1_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *sd_state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(s5kgm1_supported_modes))
		return -EINVAL;

	if (fse->code != s5kgm1_supported_modes[fse->index].code)
		return -EINVAL;

	fse->min_width = s5kgm1_supported_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5kgm1_supported_modes[fse->index].height;
	fse->max_height = fse->min_height;

	return 0;
}

static int s5kgm1_get_selection(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *sd_state,
				struct v4l2_subdev_selection *sel)
{
	if (sel->which != V4L2_SUBDEV_FORMAT_ACTIVE)
		return -EINVAL;

	/*
	 * The 4000x3000 output (quad-Bayer binned on chip) is the only view of
	 * the pixel array this driver knows: the vendor tables give no size of
	 * the full array. Both modes read all of it (2000x1500 bins it 2x2).
	 */
	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_NATIVE_SIZE:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = s5kgm1_supported_modes[0].width;
		sel->r.height = s5kgm1_supported_modes[0].height;
		return 0;
	default:
		return -EINVAL;
	}
}

static int s5kgm1_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct s5kgm1 *s5kgm1 = to_s5kgm1(sd);
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.width = s5kgm1->mode->width,
			.height = s5kgm1->mode->height,
		},
	};

	s5kgm1_set_pad_format(sd, NULL, state, &fmt);

	return 0;
}

static const struct v4l2_subdev_video_ops s5kgm1_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5kgm1_pad_ops = {
	.set_fmt = s5kgm1_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.get_selection = s5kgm1_get_selection,
	.enum_mbus_code = s5kgm1_enum_mbus_code,
	.enum_frame_size = s5kgm1_enum_frame_size,
	.enable_streams = s5kgm1_enable_streams,
	.disable_streams = s5kgm1_disable_streams,
};

static const struct v4l2_subdev_ops s5kgm1_subdev_ops = {
	.video = &s5kgm1_video_ops,
	.pad = &s5kgm1_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5kgm1_internal_ops = {
	.init_state = s5kgm1_init_state,
};

static const struct media_entity_operations s5kgm1_subdev_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

/*
 * The I2C controller of this SoC reports no NACK under the mainline driver: a
 * read from an address without a chip returns invented bytes, and the transfer
 * after it times out once (camera_port/NOTES.md). So the chip ID comparison
 * below is the only proof that the sensor is powered and answers, and every
 * attempt is logged: "read 0x...." followed by "-110" is the signature of no
 * chip at this address, not of a broken bus.
 * The vendor driver reads the ID up to twice per address (vendor:4290, 4356).
 */
static int s5kgm1_identify_sensor(struct s5kgm1 *s5kgm1)
{
	unsigned int i;
	u64 val = 0;
	int ret;

	for (i = 0; i < 3; i++) {
		ret = cci_read(s5kgm1->regmap, S5KGM1_REG_CHIP_ID, &val, NULL);
		if (!ret && val == S5KGM1_CHIP_ID) {
			dev_info(s5kgm1->dev, "chip ID 0x%04llx\n", val);
			return 0;
		}

		if (ret)
			dev_warn(s5kgm1->dev, "chip ID read %u failed: %d\n",
				 i + 1, ret);
		else
			dev_warn(s5kgm1->dev,
				 "chip ID mismatch: read 0x%04llx, expected 0x%04x\n",
				 val, S5KGM1_CHIP_ID);

		usleep_range(2 * USEC_PER_MSEC, 3 * USEC_PER_MSEC);
	}

	return ret ? ret : -ENODEV;
}

static int s5kgm1_check_hwcfg(struct s5kgm1 *s5kgm1)
{
	struct fwnode_handle *fwnode = dev_fwnode(s5kgm1->dev), *ep;
	struct v4l2_fwnode_endpoint bus_cfg = {
		.bus_type = V4L2_MBUS_CSI2_DPHY,
	};
	unsigned long freq_bitmap;
	int ret;

	if (!fwnode)
		return -ENODEV;

	ep = fwnode_graph_get_next_endpoint(fwnode, NULL);
	if (!ep)
		return -EINVAL;

	ret = v4l2_fwnode_endpoint_alloc_parse(ep, &bus_cfg);
	fwnode_handle_put(ep);
	if (ret)
		return ret;

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != S5KGM1_DATA_LANES) {
		dev_err(s5kgm1->dev, "Invalid number of data lanes: %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes);
		ret = -EINVAL;
		goto endpoint_free;
	}

	ret = v4l2_link_freq_to_bitmap(s5kgm1->dev, bus_cfg.link_frequencies,
				       bus_cfg.nr_of_link_frequencies,
				       s5kgm1_link_freq_menu,
				       ARRAY_SIZE(s5kgm1_link_freq_menu),
				       &freq_bitmap);

endpoint_free:
	v4l2_fwnode_endpoint_free(&bus_cfg);

	return ret;
}

/*
 * Power-up order and delays of the vendor table for S5KGM1SP_MIPI_RAW
 * (cfg:325-337):
 *   MCLK on (0 ms), DOVDD (0), AVDD (0), DVDD (2 ms), AFVDD (5 ms),
 *   RST low (5 ms), RST high (1 ms), then 5 ms more (imgsensor_hw.c:177).
 * AFVDD is not switched by that step on this phone (the pin is not in the
 * table of the main sensor, cfg:35-48): the 5 ms are kept, the rail belongs
 * to the lens driver.
 */
static int s5kgm1_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5kgm1 *s5kgm1 = to_s5kgm1(sd);
	unsigned int i;
	int ret;

	s5kgm1->initialised = false;

	ret = clk_prepare_enable(s5kgm1->mclk);
	if (ret)
		return ret;

	for (i = 0; i < S5KGM1_NUM_SUPPLIES; i++) {
		ret = regulator_enable(s5kgm1->supplies[i]);
		if (ret) {
			dev_err(dev, "failed to enable %s: %d\n",
				s5kgm1_supply_names[i], ret);
			goto disable_supplies;
		}
	}

	/* DVDD 2 ms + the AFVDD step 5 ms */
	usleep_range(7 * USEC_PER_MSEC, 8 * USEC_PER_MSEC);

	gpiod_set_value_cansleep(s5kgm1->reset_gpio, 1);
	usleep_range(5 * USEC_PER_MSEC, 6 * USEC_PER_MSEC);

	gpiod_set_value_cansleep(s5kgm1->reset_gpio, 0);
	/* RST high 1 ms + 5 ms */
	usleep_range(6 * USEC_PER_MSEC, 7 * USEC_PER_MSEC);

	return 0;

disable_supplies:
	while (i--)
		regulator_disable(s5kgm1->supplies[i]);

	clk_disable_unprepare(s5kgm1->mclk);

	return ret;
}

/* The vendor code walks the same table backwards with the same delays. */
static int s5kgm1_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5kgm1 *s5kgm1 = to_s5kgm1(sd);
	unsigned int i = S5KGM1_NUM_SUPPLIES;

	s5kgm1->initialised = false;
	gpiod_set_value_cansleep(s5kgm1->reset_gpio, 1);
	/* RST 5 ms, AFVDD step 5 ms, DVDD 2 ms */
	usleep_range(12 * USEC_PER_MSEC, 13 * USEC_PER_MSEC);

	while (i--)
		regulator_disable(s5kgm1->supplies[i]);

	clk_disable_unprepare(s5kgm1->mclk);

	return 0;
}

static int s5kgm1_probe(struct i2c_client *client)
{
	struct s5kgm1 *s5kgm1;
	unsigned long freq;
	unsigned int i;
	int ret;

	s5kgm1 = devm_kzalloc_obj(&client->dev, *s5kgm1);
	if (!s5kgm1)
		return -ENOMEM;

	s5kgm1->dev = &client->dev;
	v4l2_i2c_subdev_init(&s5kgm1->sd, client, &s5kgm1_subdev_ops);

	s5kgm1->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s5kgm1->regmap))
		return dev_err_probe(s5kgm1->dev, PTR_ERR(s5kgm1->regmap),
				     "failed to init CCI\n");

	s5kgm1->mclk = devm_v4l2_sensor_clk_get(s5kgm1->dev, NULL);
	if (IS_ERR(s5kgm1->mclk))
		return dev_err_probe(s5kgm1->dev, PTR_ERR(s5kgm1->mclk),
				     "failed to get MCLK clock\n");

	freq = clk_get_rate(s5kgm1->mclk);
	if (freq != S5KGM1_MCLK_FREQ_24MHZ)
		return dev_err_probe(s5kgm1->dev, -EINVAL,
				     "MCLK clock frequency %lu is not supported\n",
				     freq);

	ret = s5kgm1_check_hwcfg(s5kgm1);
	if (ret)
		return dev_err_probe(s5kgm1->dev, ret,
				     "failed to check HW configuration\n");

	/* Held in reset until power-on */
	s5kgm1->reset_gpio = devm_gpiod_get(s5kgm1->dev, "reset",
					    GPIOD_OUT_HIGH);
	if (IS_ERR(s5kgm1->reset_gpio))
		return dev_err_probe(s5kgm1->dev, PTR_ERR(s5kgm1->reset_gpio),
				     "cannot get reset GPIO\n");

	for (i = 0; i < S5KGM1_NUM_SUPPLIES; i++) {
		s5kgm1->supplies[i] = devm_regulator_get(s5kgm1->dev,
						s5kgm1_supply_names[i]);
		if (IS_ERR(s5kgm1->supplies[i]))
			return dev_err_probe(s5kgm1->dev,
					     PTR_ERR(s5kgm1->supplies[i]),
					     "failed to get %s regulator\n",
					     s5kgm1_supply_names[i]);
	}

	/* The sensor must be powered on to read the CHIP_ID register */
	ret = s5kgm1_power_on(s5kgm1->dev);
	if (ret)
		return ret;

	ret = s5kgm1_identify_sensor(s5kgm1);
	if (ret) {
		dev_err_probe(s5kgm1->dev, ret, "failed to find sensor\n");
		goto power_off;
	}

	s5kgm1->mode = &s5kgm1_supported_modes[0];
	ret = s5kgm1_init_controls(s5kgm1);
	if (ret) {
		dev_err_probe(s5kgm1->dev, ret, "failed to init controls\n");
		goto power_off;
	}

	s5kgm1->sd.state_lock = s5kgm1->ctrl_handler.lock;
	s5kgm1->sd.internal_ops = &s5kgm1_internal_ops;
	s5kgm1->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s5kgm1->sd.entity.ops = &s5kgm1_subdev_entity_ops;
	s5kgm1->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	s5kgm1->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&s5kgm1->sd.entity, 1, &s5kgm1->pad);
	if (ret) {
		dev_err_probe(s5kgm1->dev, ret,
			      "failed to init media entity pads\n");
		goto v4l2_ctrl_handler_free;
	}

	ret = v4l2_subdev_init_finalize(&s5kgm1->sd);
	if (ret < 0) {
		dev_err_probe(s5kgm1->dev, ret,
			      "failed to init subdev state\n");
		goto media_entity_cleanup;
	}

	pm_runtime_set_active(s5kgm1->dev);
	pm_runtime_enable(s5kgm1->dev);

	ret = v4l2_async_register_subdev_sensor(&s5kgm1->sd);
	if (ret < 0) {
		dev_err_probe(s5kgm1->dev, ret,
			      "failed to register V4L2 subdev\n");
		goto subdev_cleanup;
	}

	pm_runtime_set_autosuspend_delay(s5kgm1->dev, 1000);
	pm_runtime_use_autosuspend(s5kgm1->dev);
	pm_runtime_idle(s5kgm1->dev);

	return 0;

subdev_cleanup:
	v4l2_subdev_cleanup(&s5kgm1->sd);
	pm_runtime_disable(s5kgm1->dev);
	pm_runtime_set_suspended(s5kgm1->dev);

media_entity_cleanup:
	media_entity_cleanup(&s5kgm1->sd.entity);

v4l2_ctrl_handler_free:
	v4l2_ctrl_handler_free(s5kgm1->sd.ctrl_handler);

power_off:
	s5kgm1_power_off(s5kgm1->dev);

	return ret;
}

static void s5kgm1_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5kgm1 *s5kgm1 = to_s5kgm1(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(s5kgm1->dev);

	if (!pm_runtime_status_suspended(s5kgm1->dev)) {
		s5kgm1_power_off(s5kgm1->dev);
		pm_runtime_set_suspended(s5kgm1->dev);
	}
}

static const struct dev_pm_ops s5kgm1_pm_ops = {
	SET_RUNTIME_PM_OPS(s5kgm1_power_off, s5kgm1_power_on, NULL)
};

static const struct of_device_id s5kgm1_of_match[] = {
	{ .compatible = "samsung,s5kgm1" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5kgm1_of_match);

static struct i2c_driver s5kgm1_i2c_driver = {
	.driver = {
		.name = "s5kgm1",
		.pm = &s5kgm1_pm_ops,
		.of_match_table = s5kgm1_of_match,
	},
	.probe = s5kgm1_probe,
	.remove = s5kgm1_remove,
};

module_i2c_driver(s5kgm1_i2c_driver);

MODULE_DESCRIPTION("Samsung S5KGM1 image sensor driver");
MODULE_LICENSE("GPL");
