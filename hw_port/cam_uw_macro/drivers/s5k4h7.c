// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S5K4H7 (S5K4H7YX) 8 MP raw Bayer sensor, MIPI CSI-2, 4 data lanes.
 * Rear ultrawide camera of the Xiaomi Redmi Note 9 (merlin).
 *
 * Written from the vendor (Xiaomi/MediaTek) driver of this phone:
 *   drivers/misc/mediatek/imgsensor/src/mt6768/camera_project/k69v1_64/
 *     s5k4h7yx_mipi_raw/s5k4h7yxmipi_Sensor.c        ("vendor" below)
 *     camera_hw/imgsensor_cfg_table.c                 (power sequence)
 * The register map follows MIPI CCS / SMIA as far as the vendor driver uses
 * it. Structure after drivers/media/i2c/s5kjn1.c.
 *
 * Two modes, both 10 bit, 30 fps, 350 MHz link (700 Mbit/s per lane):
 * 3264x2448 (vendor capture_setting) and the binned 1632x1224 preview
 * (vendor preview_setting). set_fmt picks the mode by size.
 * See ../NOTES.md for the source of every value.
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

/*
 * op PLL: 24 MHz / 6 (0x030d) * 175 (0x030e/f) = 700 Mbit/s per lane; the
 * vendor table also requests 700 in 0x0820/0x0821. Link frequency = half.
 */
#define S5K4H7_LINK_FREQ_350MHZ		(350ULL * HZ_PER_MHZ)
#define S5K4H7_MCLK_FREQ_24MHZ		(24 * HZ_PER_MHZ)
#define S5K4H7_DATA_LANES		4
/* vendor imgsensor_info: pclk = 280000000 (= 700 Mbit/s * 4 lanes / 10 bit) */
#define S5K4H7_PIXEL_RATE		(280ULL * HZ_PER_MHZ)

/* vendor return_sensor_id(): (0x0000 << 8) | 0x0001 == S5K4H7YX_SENSOR_ID */
#define S5K4H7_REG_CHIP_ID_H		CCI_REG8(0x0000)
#define S5K4H7_REG_CHIP_ID_L		CCI_REG8(0x0001)
#define S5K4H7_CHIP_ID			0x487b

/* Reads 0xff while the sensor sends no frame (vendor: "stream is off") */
#define S5K4H7_REG_FRAME_COUNT		CCI_REG8(0x0005)

#define S5K4H7_REG_MODE_SELECT		CCI_REG8(0x0100)
#define S5K4H7_MODE_STREAMING		BIT(0)

/* vendor write_shutter(): min_shutter 4, frame length >= shutter + margin 4 */
#define S5K4H7_REG_EXPOSURE		0x0202	/* high byte, low byte at +1 */
#define S5K4H7_EXPOSURE_MIN		4
#define S5K4H7_EXPOSURE_MARGIN		4

/* vendor set_gain(): register = gain / 2 with gain 64 = 1x, so 32 = 1x; 16x max */
#define S5K4H7_REG_AGAIN		0x0204	/* high byte, low byte at +1 */
#define S5K4H7_AGAIN_MIN		32
#define S5K4H7_AGAIN_MAX		512
#define S5K4H7_AGAIN_DEFAULT		32

#define S5K4H7_REG_VTS			0x0340	/* high byte, low byte at +1 */
/* vendor imgsensor_info: max_frame_length = 0xffff - 5 */
#define S5K4H7_VTS_MAX			0xfffa

/* CCS test_pattern_mode, low byte. The vendor driver only ever writes 2. */
#define S5K4H7_REG_TEST_PATTERN		CCI_REG8(0x0601)

/*
 * Pixel array. The vendor table reads out x 8..3271, y 8..2455. The full
 * array size is not in the vendor source; 3280x2464 is assumed from the 8
 * pixel border on the top and left.
 */
#define S5K4H7_NATIVE_WIDTH		3280
#define S5K4H7_NATIVE_HEIGHT		2464
#define S5K4H7_ACTIVE_LEFT		8
#define S5K4H7_ACTIVE_TOP		8
/* vendor imgsensor_info.cap and .pre: linelength 3688, framelength 2530 (30 fps) */
#define S5K4H7_HTS			3688
#define S5K4H7_VTS_30FPS		2530

/* vendor imgsensor_info: sensor_output_dataformat = SENSOR_OUTPUT_FORMAT_RAW_Gr */
#define S5K4H7_MBUS_CODE		MEDIA_BUS_FMT_SGRBG10_1X10

#define to_s5k4h7(_sd)			container_of(_sd, struct s5k4h7, sd)

static const s64 s5k4h7_link_freq_menu[] = {
	S5K4H7_LINK_FREQ_350MHZ,
};

/* Menu index = register value */
static const char * const s5k4h7_test_pattern_menu[] = {
	"Disabled",
	"Solid color",
	"Color bars",
	"Fade to grey color bars",
	"PN9",
};

static const char * const s5k4h7_supply_names[] = {
	"vdda",		/* analog 2.8 V */
	"vddd",		/* digital core 1.2 V */
	"vddio",	/* I/O 1.8 V */
};

#define S5K4H7_NUM_SUPPLIES		ARRAY_SIZE(s5k4h7_supply_names)

struct s5k4h7 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator *supplies[S5K4H7_NUM_SUPPLIES];

	struct v4l2_subdev sd;
	struct media_pad pad;

	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *hblank;

	const struct s5k4h7_mode *mode;
	bool streaming;
};

struct s5k4h7_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts;			/* default and minimum frame length */
	struct v4l2_rect crop;		/* readout window on the pixel array */
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

/*
 * Copied from the vendor sensor_init(), lines 676-704 ("Base on
 * S5K4H7_EVT0_Reference_setfile_v0.91"), without the two writes of 0 to
 * 0x0100. Byte writes in the vendor's order.
 */
static const struct cci_reg_sequence s5k4h7_init_regs[] = {
	{ CCI_REG8(0x0b05), 0x01 },
	{ CCI_REG8(0x3074), 0x06 },
	{ CCI_REG8(0x3075), 0x2f },
	{ CCI_REG8(0x308a), 0x20 },
	{ CCI_REG8(0x308b), 0x08 },
	{ CCI_REG8(0x308c), 0x0b },
	{ CCI_REG8(0x3081), 0x07 },
	{ CCI_REG8(0x307b), 0x85 },
	{ CCI_REG8(0x307a), 0x0a },
	{ CCI_REG8(0x3079), 0x0a },
	{ CCI_REG8(0x306e), 0x71 },
	{ CCI_REG8(0x306f), 0x28 },
	{ CCI_REG8(0x301f), 0x20 },
	{ CCI_REG8(0x306b), 0x9a },
	{ CCI_REG8(0x3091), 0x1f },
	{ CCI_REG8(0x30c4), 0x06 },
	{ CCI_REG8(0x3200), 0x09 },
	{ CCI_REG8(0x306a), 0x79 },
	{ CCI_REG8(0x30b0), 0xff },
	{ CCI_REG8(0x306d), 0x08 },
	{ CCI_REG8(0x3080), 0x00 },
	{ CCI_REG8(0x3929), 0x3f },
	{ CCI_REG8(0x3084), 0x16 },
	{ CCI_REG8(0x3070), 0x0f },
	{ CCI_REG8(0x3b45), 0x01 },
	{ CCI_REG8(0x30c2), 0x05 },
	{ CCI_REG8(0x3069), 0x87 },
};

/*
 * Copied from the vendor capture_setting(), lines 788-860, 30 fps branch
 * (the same values as normal_video_setting(), lines 883-933). Left out,
 * because this driver writes them itself: 0x0100 (stream on/off), 0x0340/41
 * frame length (V4L2_CID_VBLANK; vendor value 0x09e2 = 2530) and 0x0202/03
 * coarse integration time (V4L2_CID_EXPOSURE; vendor value 0x0208).
 *
 * What the table sets, read with the CCS register names:
 *   0x0136 = 0x1800   external clock 24.0 MHz
 *   0x0305, 0x0306    pre-divider 6, multiplier 0x8c = 140: 560 MHz
 *   0x030d, 0x030e    op pre-divider 6, multiplier 0xaf = 175: 700 MHz
 *   0x0820 = 0x02bc   requested link bit rate 700 Mbit/s per lane
 *   0x0112 = 0x0a0a   RAW10, 0x0114 = 3: four lanes
 *   0x0344..0x034b    readout window x 8..3271, y 8..2455
 *   0x034c, 0x034e    output 3264 x 2448
 *   0x0900 = 0        no binning, 0x0381..0x0387 = 1: no subsampling
 *   0x0101 = 0        no mirror, no flip
 *   0x0342 = 0x0e68   line length 3688
 */
static const struct cci_reg_sequence s5k4h7_3264x2448_regs[] = {
	{ CCI_REG8(0x0136), 0x18 },
	{ CCI_REG8(0x0137), 0x00 },
	{ CCI_REG8(0x0305), 0x06 },
	{ CCI_REG8(0x0306), 0x00 },
	{ CCI_REG8(0x0307), 0x8c },
	{ CCI_REG8(0x030d), 0x06 },
	{ CCI_REG8(0x030e), 0x00 },
	{ CCI_REG8(0x030f), 0xaf },
	{ CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x3c17), 0x00 },
	{ CCI_REG8(0x3c1c), 0x05 },
	{ CCI_REG8(0x3c1d), 0x15 },
	{ CCI_REG8(0x0301), 0x04 },
	{ CCI_REG8(0x0820), 0x02 },
	{ CCI_REG8(0x0821), 0xbc },
	{ CCI_REG8(0x0822), 0x00 },
	{ CCI_REG8(0x0823), 0x00 },
	{ CCI_REG8(0x0112), 0x0a },
	{ CCI_REG8(0x0113), 0x0a },
	{ CCI_REG8(0x0114), 0x03 },
	{ CCI_REG8(0x3906), 0x04 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x08 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x08 },
	{ CCI_REG8(0x0348), 0x0c },
	{ CCI_REG8(0x0349), 0xc7 },
	{ CCI_REG8(0x034a), 0x09 },
	{ CCI_REG8(0x034b), 0x97 },
	{ CCI_REG8(0x034c), 0x0c },
	{ CCI_REG8(0x034d), 0xc0 },
	{ CCI_REG8(0x034e), 0x09 },
	{ CCI_REG8(0x034f), 0x90 },
	{ CCI_REG8(0x0900), 0x00 },
	{ CCI_REG8(0x0901), 0x00 },
	{ CCI_REG8(0x0381), 0x01 },
	{ CCI_REG8(0x0383), 0x01 },
	{ CCI_REG8(0x0385), 0x01 },
	{ CCI_REG8(0x0387), 0x01 },
	{ CCI_REG8(0x0101), 0x00 },
	{ CCI_REG8(0x0342), 0x0e },
	{ CCI_REG8(0x0343), 0x68 },
	{ CCI_REG8(0x0200), 0x0d },
	{ CCI_REG8(0x0201), 0xd8 },
	{ CCI_REG8(0x3400), 0x01 },
};

/*
 * Copied from the vendor preview_setting(), lines 728-778, left out as
 * above (0x0100, 0x0340/41 = 0x09e2, 0x0202/03 = 0x0208). Against the
 * capture table it differs in seven registers:
 *   0x3906 = 0x00 (capture 0x04)
 *   0x034c, 0x034e  output 1632 x 1224
 *   0x0900 = 0x01, 0x0901 = 0x22   2x2 binning
 *   0x0387 = 0x03   odd y increment 3 (vertical subsampling by 2)
 * The readout window stays x 8..3271, y 8..2455: the full field of view.
 * Line length 3688 and frame length 2530 as in capture: 30 fps.
 */
static const struct cci_reg_sequence s5k4h7_1632x1224_regs[] = {
	{ CCI_REG8(0x0136), 0x18 },
	{ CCI_REG8(0x0137), 0x00 },
	{ CCI_REG8(0x0305), 0x06 },
	{ CCI_REG8(0x0306), 0x00 },
	{ CCI_REG8(0x0307), 0x8c },
	{ CCI_REG8(0x030d), 0x06 },
	{ CCI_REG8(0x030e), 0x00 },
	{ CCI_REG8(0x030f), 0xaf },
	{ CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x3c17), 0x00 },
	{ CCI_REG8(0x3c1c), 0x05 },
	{ CCI_REG8(0x3c1d), 0x15 },
	{ CCI_REG8(0x0301), 0x04 },
	{ CCI_REG8(0x0820), 0x02 },
	{ CCI_REG8(0x0821), 0xbc },
	{ CCI_REG8(0x0822), 0x00 },
	{ CCI_REG8(0x0823), 0x00 },
	{ CCI_REG8(0x0112), 0x0a },
	{ CCI_REG8(0x0113), 0x0a },
	{ CCI_REG8(0x0114), 0x03 },
	{ CCI_REG8(0x3906), 0x00 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x08 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x08 },
	{ CCI_REG8(0x0348), 0x0c },
	{ CCI_REG8(0x0349), 0xc7 },
	{ CCI_REG8(0x034a), 0x09 },
	{ CCI_REG8(0x034b), 0x97 },
	{ CCI_REG8(0x034c), 0x06 },
	{ CCI_REG8(0x034d), 0x60 },
	{ CCI_REG8(0x034e), 0x04 },
	{ CCI_REG8(0x034f), 0xc8 },
	{ CCI_REG8(0x0900), 0x01 },
	{ CCI_REG8(0x0901), 0x22 },
	{ CCI_REG8(0x0381), 0x01 },
	{ CCI_REG8(0x0383), 0x01 },
	{ CCI_REG8(0x0385), 0x01 },
	{ CCI_REG8(0x0387), 0x03 },
	{ CCI_REG8(0x0101), 0x00 },
	{ CCI_REG8(0x0342), 0x0e },
	{ CCI_REG8(0x0343), 0x68 },
	{ CCI_REG8(0x0200), 0x0d },
	{ CCI_REG8(0x0201), 0xd8 },
	{ CCI_REG8(0x3400), 0x01 },
};

/* The first entry is the default mode */
static const struct s5k4h7_mode s5k4h7_modes[] = {
	{
		.width = 3264,
		.height = 2448,
		.hts = S5K4H7_HTS,
		.vts = S5K4H7_VTS_30FPS,
		.crop = { S5K4H7_ACTIVE_LEFT, S5K4H7_ACTIVE_TOP, 3264, 2448 },
		.regs = s5k4h7_3264x2448_regs,
		.num_regs = ARRAY_SIZE(s5k4h7_3264x2448_regs),
	},
	{
		.width = 1632,
		.height = 1224,
		.hts = S5K4H7_HTS,
		.vts = S5K4H7_VTS_30FPS,
		.crop = { S5K4H7_ACTIVE_LEFT, S5K4H7_ACTIVE_TOP, 3264, 2448 },
		.regs = s5k4h7_1632x1224_regs,
		.num_regs = ARRAY_SIZE(s5k4h7_1632x1224_regs),
	},
};

/*
 * 16-bit value as two single byte writes, high byte first: the vendor driver
 * writes exposure, gain and frame length this way and never as one transfer.
 */
static int s5k4h7_write16(struct s5k4h7 *s5k4h7, u16 reg, u32 val)
{
	int ret = 0;

	cci_write(s5k4h7->regmap, CCI_REG8(reg), (val >> 8) & 0xff, &ret);
	cci_write(s5k4h7->regmap, CCI_REG8(reg + 1), val & 0xff, &ret);

	return ret;
}

static int s5k4h7_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k4h7 *s5k4h7 = container_of(ctrl->handler, struct s5k4h7,
					     ctrl_handler);
	s64 exposure_max;
	int ret;

	if (ctrl->id == V4L2_CID_VBLANK) {
		/* The longest exposure follows the frame length */
		exposure_max = s5k4h7->mode->height + ctrl->val -
			       S5K4H7_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(s5k4h7->exposure,
					 s5k4h7->exposure->minimum,
					 exposure_max, s5k4h7->exposure->step,
					 exposure_max);
	}

	/* Controls reach the chip when it is powered up for streaming */
	if (!pm_runtime_get_if_active(s5k4h7->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = s5k4h7_write16(s5k4h7, S5K4H7_REG_AGAIN, ctrl->val);
		break;
	case V4L2_CID_EXPOSURE:
		ret = s5k4h7_write16(s5k4h7, S5K4H7_REG_EXPOSURE, ctrl->val);
		break;
	case V4L2_CID_VBLANK:
		ret = s5k4h7_write16(s5k4h7, S5K4H7_REG_VTS,
				     s5k4h7->mode->height + ctrl->val);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = cci_write(s5k4h7->regmap, S5K4H7_REG_TEST_PATTERN,
				ctrl->val, NULL);
		break;
	case V4L2_CID_HBLANK:
		/* Read only, follows the mode table */
		ret = 0;
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(s5k4h7->dev);

	return ret;
}

static const struct v4l2_ctrl_ops s5k4h7_ctrl_ops = {
	.s_ctrl = s5k4h7_set_ctrl,
};

static int s5k4h7_init_controls(struct s5k4h7 *s5k4h7)
{
	struct v4l2_ctrl_handler *hdl = &s5k4h7->ctrl_handler;
	const struct s5k4h7_mode *mode = s5k4h7->mode;
	struct v4l2_fwnode_device_properties props;
	struct v4l2_ctrl *ctrl;
	s64 hblank, vblank, exposure_max;
	int ret;

	v4l2_ctrl_handler_init(hdl, 9);

	ctrl = v4l2_ctrl_new_int_menu(hdl, &s5k4h7_ctrl_ops,
				      V4L2_CID_LINK_FREQ,
				      ARRAY_SIZE(s5k4h7_link_freq_menu) - 1, 0,
				      s5k4h7_link_freq_menu);
	if (ctrl)
		ctrl->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	v4l2_ctrl_new_std(hdl, &s5k4h7_ctrl_ops, V4L2_CID_PIXEL_RATE,
			  S5K4H7_PIXEL_RATE, S5K4H7_PIXEL_RATE, 1,
			  S5K4H7_PIXEL_RATE);

	hblank = mode->hts - mode->width;
	s5k4h7->hblank = v4l2_ctrl_new_std(hdl, &s5k4h7_ctrl_ops,
					   V4L2_CID_HBLANK, hblank, hblank, 1,
					   hblank);
	if (s5k4h7->hblank)
		s5k4h7->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	/* The vendor driver never goes below its 30 fps frame length */
	vblank = mode->vts - mode->height;
	s5k4h7->vblank = v4l2_ctrl_new_std(hdl, &s5k4h7_ctrl_ops,
					   V4L2_CID_VBLANK, vblank,
					   S5K4H7_VTS_MAX - mode->height, 1,
					   vblank);

	exposure_max = mode->vts - S5K4H7_EXPOSURE_MARGIN;
	s5k4h7->exposure = v4l2_ctrl_new_std(hdl, &s5k4h7_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     S5K4H7_EXPOSURE_MIN, exposure_max,
					     1, exposure_max);

	v4l2_ctrl_new_std(hdl, &s5k4h7_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5K4H7_AGAIN_MIN, S5K4H7_AGAIN_MAX, 1,
			  S5K4H7_AGAIN_DEFAULT);

	v4l2_ctrl_new_std_menu_items(hdl, &s5k4h7_ctrl_ops,
				     V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(s5k4h7_test_pattern_menu) - 1,
				     0, 0, s5k4h7_test_pattern_menu);

	ret = v4l2_fwnode_device_parse(s5k4h7->dev, &props);
	if (ret)
		goto err_free;

	v4l2_ctrl_new_fwnode_properties(hdl, &s5k4h7_ctrl_ops, &props);

	if (hdl->error) {
		ret = hdl->error;
		goto err_free;
	}

	s5k4h7->sd.ctrl_handler = hdl;

	return 0;

err_free:
	v4l2_ctrl_handler_free(hdl);

	return ret;
}

/*
 * The vendor mode functions write 0 to 0x0100 and then wait, 1 ms at a time
 * and 100 ms at most, until the frame counter reads 0xff, before they write
 * the mode table. Like there, a timeout is not an error.
 */
static void s5k4h7_wait_stream_off(struct s5k4h7 *s5k4h7)
{
	unsigned int i;
	u64 val = 0;

	for (i = 0; i < 100; i++) {
		if (cci_read(s5k4h7->regmap, S5K4H7_REG_FRAME_COUNT, &val,
			     NULL))
			return;
		if (val == 0xff)
			return;
		usleep_range(1000, 1500);
	}

	dev_dbg(s5k4h7->dev, "frame counter still 0x%02llx after 100 ms\n",
		val);
}

static int s5k4h7_enable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5k4h7 *s5k4h7 = to_s5k4h7(sd);
	int ret;

	ret = pm_runtime_resume_and_get(s5k4h7->dev);
	if (ret)
		return ret;

	cci_write(s5k4h7->regmap, S5K4H7_REG_MODE_SELECT, 0, &ret);
	if (ret)
		goto error;

	s5k4h7_wait_stream_off(s5k4h7);

	cci_multi_reg_write(s5k4h7->regmap, s5k4h7_init_regs,
			    ARRAY_SIZE(s5k4h7_init_regs), &ret);
	cci_multi_reg_write(s5k4h7->regmap, s5k4h7->mode->regs,
			    s5k4h7->mode->num_regs, &ret);
	if (ret)
		goto error;

	/* Frame length, exposure, gain, test pattern */
	ret = __v4l2_ctrl_handler_setup(s5k4h7->sd.ctrl_handler);
	if (ret)
		goto error;

	ret = cci_write(s5k4h7->regmap, S5K4H7_REG_MODE_SELECT,
			S5K4H7_MODE_STREAMING, NULL);
	if (ret)
		goto error;

	s5k4h7->streaming = true;

	return 0;

error:
	dev_err(s5k4h7->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(s5k4h7->dev);

	return ret;
}

static int s5k4h7_disable_streams(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state, u32 pad,
				  u64 streams_mask)
{
	struct s5k4h7 *s5k4h7 = to_s5k4h7(sd);
	int ret;

	s5k4h7->streaming = false;
	ret = cci_write(s5k4h7->regmap, S5K4H7_REG_MODE_SELECT, 0, NULL);
	if (ret)
		dev_err(s5k4h7->dev, "failed to stop streaming: %d\n", ret);

	pm_runtime_put_autosuspend(s5k4h7->dev);

	return ret;
}

static void s5k4h7_fill_format(const struct s5k4h7_mode *mode,
			       struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = S5K4H7_MBUS_CODE;
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

/* The mode nearest to the requested size */
static int s5k4h7_set_pad_format(struct v4l2_subdev *sd,
				 const struct v4l2_subdev_client_info *ci,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_format *fmt)
{
	struct s5k4h7 *s5k4h7 = to_s5k4h7(sd);
	const struct s5k4h7_mode *mode;
	s64 hblank, vblank, exposure_max;
	int ret;

	mode = v4l2_find_nearest_size(s5k4h7_modes, ARRAY_SIZE(s5k4h7_modes),
				      width, height, fmt->format.width,
				      fmt->format.height);
	s5k4h7_fill_format(mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE && mode != s5k4h7->mode) {
		if (s5k4h7->streaming)
			return -EBUSY;

		s5k4h7->mode = mode;

		hblank = mode->hts - mode->width;
		ret = __v4l2_ctrl_modify_range(s5k4h7->hblank, hblank, hblank,
					       1, hblank);
		if (ret)
			return ret;

		/* Frame length and exposure back to the 30 fps defaults */
		vblank = mode->vts - mode->height;
		ret = __v4l2_ctrl_modify_range(s5k4h7->vblank, vblank,
					       S5K4H7_VTS_MAX - mode->height,
					       1, vblank);
		if (ret)
			return ret;
		ret = __v4l2_ctrl_s_ctrl(s5k4h7->vblank, vblank);
		if (ret)
			return ret;

		exposure_max = mode->vts - S5K4H7_EXPOSURE_MARGIN;
		ret = __v4l2_ctrl_modify_range(s5k4h7->exposure,
					       S5K4H7_EXPOSURE_MIN,
					       exposure_max, 1, exposure_max);
		if (ret)
			return ret;
		ret = __v4l2_ctrl_s_ctrl(s5k4h7->exposure, exposure_max);
		if (ret)
			return ret;
	}

	*v4l2_subdev_state_get_format(state, 0) = fmt->format;

	return 0;
}

static int s5k4h7_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;

	code->code = S5K4H7_MBUS_CODE;

	return 0;
}

static int s5k4h7_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(s5k4h7_modes) ||
	    fse->code != S5K4H7_MBUS_CODE)
		return -EINVAL;

	fse->min_width = s5k4h7_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5k4h7_modes[fse->index].height;
	fse->max_height = fse->min_height;

	return 0;
}

static int s5k4h7_get_selection(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_selection *sel)
{
	struct s5k4h7 *s5k4h7 = to_s5k4h7(sd);

	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
		sel->r = s5k4h7->mode->crop;
		return 0;
	case V4L2_SEL_TGT_CROP_DEFAULT:
		sel->r = s5k4h7_modes[0].crop;
		return 0;
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_NATIVE_SIZE:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = S5K4H7_NATIVE_WIDTH;
		sel->r.height = S5K4H7_NATIVE_HEIGHT;
		return 0;
	default:
		return -EINVAL;
	}
}

static int s5k4h7_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct s5k4h7 *s5k4h7 = to_s5k4h7(sd);

	s5k4h7_fill_format(s5k4h7->mode, v4l2_subdev_state_get_format(state, 0));

	return 0;
}

static const struct v4l2_subdev_video_ops s5k4h7_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k4h7_pad_ops = {
	.set_fmt = s5k4h7_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.get_selection = s5k4h7_get_selection,
	.enum_mbus_code = s5k4h7_enum_mbus_code,
	.enum_frame_size = s5k4h7_enum_frame_size,
	.enable_streams = s5k4h7_enable_streams,
	.disable_streams = s5k4h7_disable_streams,
};

static const struct v4l2_subdev_ops s5k4h7_subdev_ops = {
	.video = &s5k4h7_video_ops,
	.pad = &s5k4h7_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k4h7_internal_ops = {
	.init_state = s5k4h7_init_state,
};

static const struct media_entity_operations s5k4h7_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

/*
 * The I2C controller of this SoC reports no NACK, and a read from an absent
 * chip returns made-up bytes: only the comparison below shows that the
 * sensor is there and powered. The two bytes are read one by one, as the
 * vendor driver does.
 */
static int s5k4h7_identify(struct s5k4h7 *s5k4h7)
{
	u64 hi, lo;
	int ret = 0;
	u32 id;

	cci_read(s5k4h7->regmap, S5K4H7_REG_CHIP_ID_H, &hi, &ret);
	cci_read(s5k4h7->regmap, S5K4H7_REG_CHIP_ID_L, &lo, &ret);
	if (ret)
		return dev_err_probe(s5k4h7->dev, ret,
				     "failed to read the chip ID\n");

	id = (hi << 8) | lo;
	if (id != S5K4H7_CHIP_ID)
		return dev_err_probe(s5k4h7->dev, -ENODEV,
				     "chip ID 0x%04x, expected 0x%04x\n", id,
				     S5K4H7_CHIP_ID);

	dev_info(s5k4h7->dev, "chip ID 0x%04x\n", id);

	return 0;
}

static int s5k4h7_check_hwcfg(struct s5k4h7 *s5k4h7)
{
	struct fwnode_handle *fwnode = dev_fwnode(s5k4h7->dev), *ep;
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

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != S5K4H7_DATA_LANES) {
		dev_err(s5k4h7->dev, "%u data lanes, the mode table needs %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes,
			S5K4H7_DATA_LANES);
		ret = -EINVAL;
		goto out;
	}

	ret = v4l2_link_freq_to_bitmap(s5k4h7->dev, bus_cfg.link_frequencies,
				       bus_cfg.nr_of_link_frequencies,
				       s5k4h7_link_freq_menu,
				       ARRAY_SIZE(s5k4h7_link_freq_menu),
				       &freq_bitmap);

out:
	v4l2_fwnode_endpoint_free(&bus_cfg);

	return ret;
}

/*
 * Vendor power sequence, imgsensor_cfg_table.c lines 369-381
 * (SENSOR_DRVNAME_S5K4H7YX_MIPI_RAW), delay in ms after each step:
 *   MCLK on (2), RST low (1), AVDD 2.8 V (1), DVDD 1.2 V (1), DOVDD 1.8 V (1),
 *   RST high (0).
 * Power off is the same list backwards with the same delays
 * (imgsensor_hw_power_sequence() in common/v1_1/imgsensor_hw.c).
 * Added here, not in the vendor table: 5 ms after reset is released before
 * the first I2C transfer.
 */
static int s5k4h7_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k4h7 *s5k4h7 = to_s5k4h7(sd);
	int i, ret;

	ret = clk_prepare_enable(s5k4h7->mclk);
	if (ret)
		return ret;
	usleep_range(2000, 2500);

	gpiod_set_value_cansleep(s5k4h7->reset_gpio, 1);
	usleep_range(1000, 1500);

	for (i = 0; i < S5K4H7_NUM_SUPPLIES; i++) {
		ret = regulator_enable(s5k4h7->supplies[i]);
		if (ret) {
			dev_err(dev, "failed to enable %s: %d\n",
				s5k4h7_supply_names[i], ret);
			goto err_supplies;
		}
		usleep_range(1000, 1500);
	}

	gpiod_set_value_cansleep(s5k4h7->reset_gpio, 0);
	usleep_range(5000, 6000);

	return 0;

err_supplies:
	while (--i >= 0)
		regulator_disable(s5k4h7->supplies[i]);
	clk_disable_unprepare(s5k4h7->mclk);

	return ret;
}

static int s5k4h7_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k4h7 *s5k4h7 = to_s5k4h7(sd);
	int i;

	gpiod_set_value_cansleep(s5k4h7->reset_gpio, 1);

	for (i = S5K4H7_NUM_SUPPLIES - 1; i >= 0; i--) {
		regulator_disable(s5k4h7->supplies[i]);
		usleep_range(1000, 1500);
	}

	usleep_range(1000, 1500);
	clk_disable_unprepare(s5k4h7->mclk);
	usleep_range(2000, 2500);

	return 0;
}

static int s5k4h7_probe(struct i2c_client *client)
{
	struct s5k4h7 *s5k4h7;
	unsigned long freq;
	unsigned int i;
	int ret;

	s5k4h7 = devm_kzalloc(&client->dev, sizeof(*s5k4h7), GFP_KERNEL);
	if (!s5k4h7)
		return -ENOMEM;

	s5k4h7->dev = &client->dev;
	v4l2_i2c_subdev_init(&s5k4h7->sd, client, &s5k4h7_subdev_ops);

	s5k4h7->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s5k4h7->regmap))
		return dev_err_probe(s5k4h7->dev, PTR_ERR(s5k4h7->regmap),
				     "failed to init CCI\n");

	s5k4h7->mclk = devm_v4l2_sensor_clk_get(s5k4h7->dev, NULL);
	if (IS_ERR(s5k4h7->mclk))
		return dev_err_probe(s5k4h7->dev, PTR_ERR(s5k4h7->mclk),
				     "failed to get the MCLK clock\n");

	/* The mode table programs the PLL for 24 MHz (0x0136 = 0x1800) */
	freq = clk_get_rate(s5k4h7->mclk);
	if (freq != S5K4H7_MCLK_FREQ_24MHZ)
		return dev_err_probe(s5k4h7->dev, -EINVAL,
				     "MCLK is %lu Hz, only 24 MHz is supported\n",
				     freq);

	ret = s5k4h7_check_hwcfg(s5k4h7);
	if (ret)
		return dev_err_probe(s5k4h7->dev, ret,
				     "failed to check the endpoint\n");

	/* Reset stays asserted until s5k4h7_power_on() releases it */
	s5k4h7->reset_gpio = devm_gpiod_get(s5k4h7->dev, "reset",
					    GPIOD_OUT_HIGH);
	if (IS_ERR(s5k4h7->reset_gpio))
		return dev_err_probe(s5k4h7->dev, PTR_ERR(s5k4h7->reset_gpio),
				     "failed to get the reset GPIO\n");

	for (i = 0; i < S5K4H7_NUM_SUPPLIES; i++) {
		s5k4h7->supplies[i] = devm_regulator_get(s5k4h7->dev,
							 s5k4h7_supply_names[i]);
		if (IS_ERR(s5k4h7->supplies[i]))
			return dev_err_probe(s5k4h7->dev,
					     PTR_ERR(s5k4h7->supplies[i]),
					     "failed to get the %s supply\n",
					     s5k4h7_supply_names[i]);
	}

	ret = s5k4h7_power_on(s5k4h7->dev);
	if (ret)
		return ret;

	ret = s5k4h7_identify(s5k4h7);
	if (ret)
		goto err_power_off;

	s5k4h7->mode = &s5k4h7_modes[0];
	ret = s5k4h7_init_controls(s5k4h7);
	if (ret) {
		dev_err_probe(s5k4h7->dev, ret, "failed to init controls\n");
		goto err_power_off;
	}

	s5k4h7->sd.state_lock = s5k4h7->ctrl_handler.lock;
	s5k4h7->sd.internal_ops = &s5k4h7_internal_ops;
	s5k4h7->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s5k4h7->sd.entity.ops = &s5k4h7_entity_ops;
	s5k4h7->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	s5k4h7->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&s5k4h7->sd.entity, 1, &s5k4h7->pad);
	if (ret) {
		dev_err_probe(s5k4h7->dev, ret, "failed to init the pad\n");
		goto err_ctrl_free;
	}

	ret = v4l2_subdev_init_finalize(&s5k4h7->sd);
	if (ret < 0) {
		dev_err_probe(s5k4h7->dev, ret, "failed to init the subdev\n");
		goto err_entity_cleanup;
	}

	pm_runtime_set_active(s5k4h7->dev);
	pm_runtime_enable(s5k4h7->dev);

	ret = v4l2_async_register_subdev_sensor(&s5k4h7->sd);
	if (ret < 0) {
		dev_err_probe(s5k4h7->dev, ret,
			      "failed to register the subdev\n");
		goto err_subdev_cleanup;
	}

	pm_runtime_set_autosuspend_delay(s5k4h7->dev, 1000);
	pm_runtime_use_autosuspend(s5k4h7->dev);
	pm_runtime_idle(s5k4h7->dev);

	return 0;

err_subdev_cleanup:
	v4l2_subdev_cleanup(&s5k4h7->sd);
	pm_runtime_disable(s5k4h7->dev);
	pm_runtime_set_suspended(s5k4h7->dev);

err_entity_cleanup:
	media_entity_cleanup(&s5k4h7->sd.entity);

err_ctrl_free:
	v4l2_ctrl_handler_free(s5k4h7->sd.ctrl_handler);

err_power_off:
	s5k4h7_power_off(s5k4h7->dev);

	return ret;
}

static void s5k4h7_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k4h7 *s5k4h7 = to_s5k4h7(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(s5k4h7->dev);

	if (!pm_runtime_status_suspended(s5k4h7->dev)) {
		s5k4h7_power_off(s5k4h7->dev);
		pm_runtime_set_suspended(s5k4h7->dev);
	}
}

static const struct dev_pm_ops s5k4h7_pm_ops = {
	SET_RUNTIME_PM_OPS(s5k4h7_power_off, s5k4h7_power_on, NULL)
};

static const struct of_device_id s5k4h7_of_match[] = {
	{ .compatible = "samsung,s5k4h7" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k4h7_of_match);

static struct i2c_driver s5k4h7_i2c_driver = {
	.driver = {
		.name = "s5k4h7",
		.pm = &s5k4h7_pm_ops,
		.of_match_table = s5k4h7_of_match,
	},
	.probe = s5k4h7_probe,
	.remove = s5k4h7_remove,
};

module_i2c_driver(s5k4h7_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K4H7 image sensor driver");
MODULE_LICENSE("GPL");
