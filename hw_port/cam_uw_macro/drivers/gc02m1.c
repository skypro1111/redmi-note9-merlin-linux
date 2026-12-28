// SPDX-License-Identifier: GPL-2.0
/*
 * GalaxyCore GC02M1 2 MP raw Bayer sensor, MIPI CSI-2, 1 data lane.
 * Rear macro camera of the Xiaomi Redmi Note 9 (merlin).
 *
 * Written from the vendor (Xiaomi/MediaTek) driver of this phone:
 *   drivers/misc/mediatek/imgsensor/src/mt6768/camera_project/k69v1_64/
 *     gc02m1_macro_mipi_raw/gc02m1_macro_mipiraw_Sensor.c   ("vendor" below)
 *     gc02m1_macro_sunny_mipi_raw/...                       (same tables)
 *     camera_hw/imgsensor_cfg_table.c                       (power sequence)
 * Structure after drivers/media/i2c/s5kjn1.c.
 *
 * The chip has 8-bit register addresses and a page register (0xfe). Every
 * function below that touches a paged register selects the page first and
 * leaves page 0 selected, as the vendor driver does. All register access
 * from the V4L2 side runs under the control handler lock (which is also the
 * subdev state lock), so a page selection is never separated from its write.
 * Only single byte transfers are used: the vendor driver never relies on
 * address auto-increment.
 *
 * One mode: 1600x1200, 10 bit, 30 fps.
 *
 * NOT TESTED ON HARDWARE. See ../NOTES.md for the source of every value.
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
 * vendor imgsensor_info: mipi_pixel_rate = 67200000 on one lane at 10 bit,
 * so 672 Mbit/s and a 336 MHz link. The frame timing runs on another clock:
 * pclk = 84000000 with linelength 2192 and framelength 1276 (30.03 fps).
 */
#define GC02M1_LINK_FREQ_336MHZ		(336ULL * HZ_PER_MHZ)
#define GC02M1_PIXEL_RATE		(84ULL * HZ_PER_MHZ)
#define GC02M1_MCLK_FREQ_24MHZ		(24 * HZ_PER_MHZ)
#define GC02M1_DATA_LANES		1

#define GC02M1_REG_PAGE			CCI_REG8(0xfe)

/*
 * vendor return_sensor_id(): (0xf0 << 8) | 0xf1. The vendor driver adds 2
 * to that and compares with GC02M1_MACRO_SENSOR_ID (0x02e2), so the chip
 * answers 0x02e0 (= GC02M1_SENSOR_ID in kd_imgsensor.h).
 */
#define GC02M1_REG_CHIP_ID_H		CCI_REG8(0xf0)
#define GC02M1_REG_CHIP_ID_L		CCI_REG8(0xf1)
#define GC02M1_CHIP_ID			0x02e0

/* Page 0. vendor set_shutter(): 0x03 = bits 13..8, 0x04 = bits 7..0 */
#define GC02M1_REG_EXPOSURE_H		CCI_REG8(0x03)
#define GC02M1_REG_EXPOSURE_L		CCI_REG8(0x04)
/* vendor imgsensor_info: min_shutter 4, margin 16 */
#define GC02M1_EXPOSURE_MIN		4
#define GC02M1_EXPOSURE_MARGIN		16

/* Page 0. vendor set_dummy(): frame length, 0x41 = bits 13..8, 0x42 = low */
#define GC02M1_REG_VTS_H		CCI_REG8(0x41)
#define GC02M1_REG_VTS_L		CCI_REG8(0x42)
/* vendor imgsensor_info: max_frame_length = 0x3fff */
#define GC02M1_VTS_MAX			0x3fff

/* Page 0. Stream on: vendor addr_data_pair_preview_gc02m1_macro[] */
#define GC02M1_REG_STREAM		CCI_REG8(0x3e)
#define GC02M1_STREAM_ON		0x90
#define GC02M1_STREAM_OFF		0x00

/* Page 0. vendor set_gain(): analog gain step, then a 1/1024 fine gain */
#define GC02M1_REG_AGAIN_STEP		CCI_REG8(0xb6)
#define GC02M1_REG_FINE_GAIN_H		CCI_REG8(0xb1)
#define GC02M1_REG_FINE_GAIN_L		CCI_REG8(0xb2)
/*
 * The control uses the vendor unit: 64 = 1x. The vendor header limits the
 * gain to 12x (GC02M1_MACRO_SENSOR_GAIN_MAX).
 */
#define GC02M1_GAIN_MIN			64
#define GC02M1_GAIN_MAX			768
#define GC02M1_GAIN_DEFAULT		64

/* Page 1. vendor set_test_pattern_mode() */
#define GC02M1_REG_TEST_PATTERN		CCI_REG8(0x8c)
#define GC02M1_TEST_PATTERN_ON		0x11
#define GC02M1_TEST_PATTERN_OFF		0x10

#define GC02M1_WIDTH			1600
#define GC02M1_HEIGHT			1200
#define GC02M1_HTS			2192
#define GC02M1_VTS_30FPS		1276

/* vendor imgsensor_info: sensor_output_dataformat = SENSOR_OUTPUT_FORMAT_RAW_R */
#define GC02M1_MBUS_CODE		MEDIA_BUS_FMT_SRGGB10_1X10

#define to_gc02m1(_sd)			container_of(_sd, struct gc02m1, sd)

static const s64 gc02m1_link_freq_menu[] = {
	GC02M1_LINK_FREQ_336MHZ,
};

/*
 * The vendor driver has one pattern, on or off. What it looks like is not
 * stated there: the name of the menu entry is a guess until it is seen.
 */
static const char * const gc02m1_test_pattern_menu[] = {
	"Disabled",
	"Color Bars",
};

static const char * const gc02m1_supply_names[] = {
	"dovdd",	/* I/O 1.8 V */
	"avdd",		/* analog 2.8 V */
};

#define GC02M1_NUM_SUPPLIES		ARRAY_SIZE(gc02m1_supply_names)

/*
 * Copied from the vendor set_gain(), GC02M1_MACRO_AGC_Param[]: total gain
 * (1024 = 1x) reached by each value of register 0xb6.
 */
static const u16 gc02m1_again_steps[] = {
	1024, 1536, 2035, 2519, 3165, 3626, 4147, 4593,
	5095, 5697, 6270, 6714, 7210, 7686, 8214, 10337,
};

struct gc02m1 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator *supplies[GC02M1_NUM_SUPPLIES];

	struct v4l2_subdev sd;
	struct media_pad pad;

	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *exposure;
};

/*
 * Copied from the vendor addr_data_pair_init_gc02m1_macro[], lines 445-658,
 * every write in the vendor's order (the repeated writes to 0xfc, 0xfe and
 * 0xc0 are part of it). GC02M1_MACRO_MIRROR in register 0x17 is 0x80 in the
 * vendor header: no mirror, no flip. The table of the second module maker
 * (gc02m1_macro_sunny_mipi_raw) is identical. It ends on page 0 with the
 * stream off (0x3e = 0x00).
 */
static const struct cci_reg_sequence gc02m1_init_regs[] = {
	{ CCI_REG8(0xfc), 0x01 },
	{ CCI_REG8(0xf4), 0x41 },
	{ CCI_REG8(0xf5), 0xc0 },
	{ CCI_REG8(0xf6), 0x44 },
	{ CCI_REG8(0xf8), 0x38 },
	{ CCI_REG8(0xf9), 0x82 },
	{ CCI_REG8(0xfa), 0x00 },
	{ CCI_REG8(0xfd), 0x80 },
	{ CCI_REG8(0xfc), 0x81 },
	{ CCI_REG8(0xfe), 0x03 },
	{ CCI_REG8(0x01), 0x0b },
	{ CCI_REG8(0xf7), 0x01 },
	{ CCI_REG8(0xfc), 0x80 },
	{ CCI_REG8(0xfc), 0x80 },
	{ CCI_REG8(0xfc), 0x80 },
	{ CCI_REG8(0xfc), 0x8e },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x87), 0x09 },
	{ CCI_REG8(0xee), 0x72 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x8c), 0x90 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x90), 0x00 },
	{ CCI_REG8(0x03), 0x04 },
	{ CCI_REG8(0x04), 0x7d },
	{ CCI_REG8(0x41), 0x04 },
	{ CCI_REG8(0x42), 0xf4 },
	{ CCI_REG8(0x05), 0x04 },
	{ CCI_REG8(0x06), 0x48 },
	{ CCI_REG8(0x07), 0x00 },
	{ CCI_REG8(0x08), 0x18 },
	{ CCI_REG8(0x9d), 0x18 },
	{ CCI_REG8(0x09), 0x00 },
	{ CCI_REG8(0x0a), 0x02 },
	{ CCI_REG8(0x0d), 0x04 },
	{ CCI_REG8(0x0e), 0xbc },
	{ CCI_REG8(0x17), 0x80 },
	{ CCI_REG8(0x19), 0x04 },
	{ CCI_REG8(0x24), 0x00 },
	{ CCI_REG8(0x56), 0x20 },
	{ CCI_REG8(0x5b), 0x00 },
	{ CCI_REG8(0x5e), 0x01 },
	{ CCI_REG8(0x21), 0x3c },
	{ CCI_REG8(0x44), 0x20 },
	{ CCI_REG8(0xcc), 0x01 },
	{ CCI_REG8(0x1a), 0x04 },
	{ CCI_REG8(0x1f), 0x11 },
	{ CCI_REG8(0x27), 0x30 },
	{ CCI_REG8(0x2b), 0x00 },
	{ CCI_REG8(0x33), 0x00 },
	{ CCI_REG8(0x53), 0x90 },
	{ CCI_REG8(0xe6), 0x50 },
	{ CCI_REG8(0x39), 0x07 },
	{ CCI_REG8(0x43), 0x04 },
	{ CCI_REG8(0x46), 0x2a },
	{ CCI_REG8(0x7c), 0xa0 },
	{ CCI_REG8(0xd0), 0xbe },
	{ CCI_REG8(0xd1), 0x60 },
	{ CCI_REG8(0xd2), 0x40 },
	{ CCI_REG8(0xd3), 0xf3 },
	{ CCI_REG8(0xde), 0x1d },
	{ CCI_REG8(0xcd), 0x05 },
	{ CCI_REG8(0xce), 0x6f },
	{ CCI_REG8(0xfc), 0x88 },
	{ CCI_REG8(0xfe), 0x10 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfc), 0x8e },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfc), 0x88 },
	{ CCI_REG8(0xfe), 0x10 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfc), 0x8e },
	{ CCI_REG8(0xfe), 0x04 },
	{ CCI_REG8(0xe0), 0x01 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x53), 0x44 },
	{ CCI_REG8(0x87), 0x53 },
	{ CCI_REG8(0x89), 0x03 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0xb0), 0x74 },
	{ CCI_REG8(0xb1), 0x04 },
	{ CCI_REG8(0xb2), 0x00 },
	{ CCI_REG8(0xb6), 0x00 },
	{ CCI_REG8(0xfe), 0x04 },
	{ CCI_REG8(0xd8), 0x00 },
	{ CCI_REG8(0xc0), 0x40 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x60 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0xc0 },
	{ CCI_REG8(0xc0), 0x2a },
	{ CCI_REG8(0xc0), 0x80 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x40 },
	{ CCI_REG8(0xc0), 0xa0 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x90 },
	{ CCI_REG8(0xc0), 0x19 },
	{ CCI_REG8(0xc0), 0xc0 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0xd0 },
	{ CCI_REG8(0xc0), 0x2f },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x90 },
	{ CCI_REG8(0xc0), 0x39 },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0x20 },
	{ CCI_REG8(0xc0), 0x04 },
	{ CCI_REG8(0xc0), 0x20 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x0f },
	{ CCI_REG8(0xc0), 0x40 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x1a },
	{ CCI_REG8(0xc0), 0x60 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0x20 },
	{ CCI_REG8(0xc0), 0x25 },
	{ CCI_REG8(0xc0), 0x80 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0xa0 },
	{ CCI_REG8(0xc0), 0x2c },
	{ CCI_REG8(0xc0), 0xa0 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x32 },
	{ CCI_REG8(0xc0), 0xc0 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0x20 },
	{ CCI_REG8(0xc0), 0x38 },
	{ CCI_REG8(0xc0), 0xe0 },
	{ CCI_REG8(0xc0), 0x01 },
	{ CCI_REG8(0xc0), 0x60 },
	{ CCI_REG8(0xc0), 0x3c },
	{ CCI_REG8(0xc0), 0x00 },
	{ CCI_REG8(0xc0), 0x02 },
	{ CCI_REG8(0xc0), 0xa0 },
	{ CCI_REG8(0xc0), 0x40 },
	{ CCI_REG8(0xc0), 0x80 },
	{ CCI_REG8(0xc0), 0x02 },
	{ CCI_REG8(0xc0), 0x18 },
	{ CCI_REG8(0xc0), 0x5c },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x9f), 0x10 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x26), 0x20 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x40), 0x22 },
	{ CCI_REG8(0x46), 0x7f },
	{ CCI_REG8(0x49), 0x0f },
	{ CCI_REG8(0x4a), 0xf0 },
	{ CCI_REG8(0xfe), 0x04 },
	{ CCI_REG8(0x14), 0x80 },
	{ CCI_REG8(0x15), 0x80 },
	{ CCI_REG8(0x16), 0x80 },
	{ CCI_REG8(0x17), 0x80 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x41), 0x20 },
	{ CCI_REG8(0x4c), 0x00 },
	{ CCI_REG8(0x4d), 0x0c },
	{ CCI_REG8(0x44), 0x08 },
	{ CCI_REG8(0x48), 0x03 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x90), 0x01 },
	{ CCI_REG8(0x91), 0x00 },
	{ CCI_REG8(0x92), 0x06 },
	{ CCI_REG8(0x93), 0x00 },
	{ CCI_REG8(0x94), 0x06 },
	{ CCI_REG8(0x95), 0x04 },
	{ CCI_REG8(0x96), 0xb0 },
	{ CCI_REG8(0x97), 0x06 },
	{ CCI_REG8(0x98), 0x40 },
	{ CCI_REG8(0xfe), 0x03 },
	{ CCI_REG8(0x01), 0x23 },
	{ CCI_REG8(0x03), 0xce },
	{ CCI_REG8(0x04), 0x48 },
	{ CCI_REG8(0x15), 0x00 },
	{ CCI_REG8(0x21), 0x10 },
	{ CCI_REG8(0x22), 0x05 },
	{ CCI_REG8(0x23), 0x20 },
	{ CCI_REG8(0x25), 0x20 },
	{ CCI_REG8(0x26), 0x08 },
	{ CCI_REG8(0x29), 0x06 },
	{ CCI_REG8(0x2a), 0x0a },
	{ CCI_REG8(0x2b), 0x08 },
	{ CCI_REG8(0xfe), 0x01 },
	{ CCI_REG8(0x8c), 0x10 },
	{ CCI_REG8(0xfe), 0x00 },
	{ CCI_REG8(0x3e), 0x00 },
};

/* 16-bit value into two paged 8-bit registers, high byte masked as the vendor does */
static int gc02m1_write_pair(struct gc02m1 *gc02m1, u32 reg_h, u32 reg_l,
			     u32 val, u32 mask_h)
{
	int ret = 0;

	cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, &ret);
	cci_write(gc02m1->regmap, reg_h, (val >> 8) & mask_h, &ret);
	cci_write(gc02m1->regmap, reg_l, val & 0xff, &ret);

	return ret;
}

/*
 * vendor set_gain(): scale the gain to 1024 = 1x, take the largest analog
 * step that does not exceed it, and make up the rest with the fine gain
 * (1024 = 1x, 13 bits).
 */
static int gc02m1_set_gain(struct gc02m1 *gc02m1, u32 gain)
{
	u32 total = gain << 4;
	u32 fine;
	int i, ret = 0;

	for (i = ARRAY_SIZE(gc02m1_again_steps) - 1; i > 0; i--)
		if (total >= gc02m1_again_steps[i])
			break;

	fine = total * 1024 / gc02m1_again_steps[i];

	cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, &ret);
	cci_write(gc02m1->regmap, GC02M1_REG_AGAIN_STEP, i, &ret);
	cci_write(gc02m1->regmap, GC02M1_REG_FINE_GAIN_H, (fine >> 8) & 0x1f,
		  &ret);
	cci_write(gc02m1->regmap, GC02M1_REG_FINE_GAIN_L, fine & 0xff, &ret);

	return ret;
}

static int gc02m1_set_test_pattern(struct gc02m1 *gc02m1, bool on)
{
	int ret = 0;

	cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x01, &ret);
	cci_write(gc02m1->regmap, GC02M1_REG_TEST_PATTERN,
		  on ? GC02M1_TEST_PATTERN_ON : GC02M1_TEST_PATTERN_OFF, &ret);
	cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, &ret);

	return ret;
}

static int gc02m1_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct gc02m1 *gc02m1 = container_of(ctrl->handler, struct gc02m1,
					     ctrl_handler);
	s64 exposure_max;
	int ret;

	if (ctrl->id == V4L2_CID_VBLANK) {
		/* The longest exposure follows the frame length */
		exposure_max = GC02M1_HEIGHT + ctrl->val -
			       GC02M1_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(gc02m1->exposure,
					 gc02m1->exposure->minimum,
					 exposure_max, gc02m1->exposure->step,
					 exposure_max);
	}

	/* Controls reach the chip when it is powered up for streaming */
	if (!pm_runtime_get_if_active(gc02m1->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = gc02m1_set_gain(gc02m1, ctrl->val);
		break;
	case V4L2_CID_EXPOSURE:
		ret = gc02m1_write_pair(gc02m1, GC02M1_REG_EXPOSURE_H,
					GC02M1_REG_EXPOSURE_L, ctrl->val, 0x3f);
		break;
	case V4L2_CID_VBLANK:
		ret = gc02m1_write_pair(gc02m1, GC02M1_REG_VTS_H,
					GC02M1_REG_VTS_L,
					GC02M1_HEIGHT + ctrl->val, 0x3f);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = gc02m1_set_test_pattern(gc02m1, ctrl->val);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(gc02m1->dev);

	return ret;
}

static const struct v4l2_ctrl_ops gc02m1_ctrl_ops = {
	.s_ctrl = gc02m1_set_ctrl,
};

static int gc02m1_init_controls(struct gc02m1 *gc02m1)
{
	struct v4l2_ctrl_handler *hdl = &gc02m1->ctrl_handler;
	struct v4l2_fwnode_device_properties props;
	struct v4l2_ctrl *ctrl;
	s64 hblank, vblank, exposure_max;
	int ret;

	v4l2_ctrl_handler_init(hdl, 9);

	ctrl = v4l2_ctrl_new_int_menu(hdl, &gc02m1_ctrl_ops,
				      V4L2_CID_LINK_FREQ,
				      ARRAY_SIZE(gc02m1_link_freq_menu) - 1, 0,
				      gc02m1_link_freq_menu);
	if (ctrl)
		ctrl->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	v4l2_ctrl_new_std(hdl, &gc02m1_ctrl_ops, V4L2_CID_PIXEL_RATE,
			  GC02M1_PIXEL_RATE, GC02M1_PIXEL_RATE, 1,
			  GC02M1_PIXEL_RATE);

	hblank = GC02M1_HTS - GC02M1_WIDTH;
	ctrl = v4l2_ctrl_new_std(hdl, &gc02m1_ctrl_ops, V4L2_CID_HBLANK,
				 hblank, hblank, 1, hblank);
	if (ctrl)
		ctrl->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	/* The vendor driver never goes below its 30 fps frame length */
	vblank = GC02M1_VTS_30FPS - GC02M1_HEIGHT;
	v4l2_ctrl_new_std(hdl, &gc02m1_ctrl_ops, V4L2_CID_VBLANK, vblank,
			  GC02M1_VTS_MAX - GC02M1_HEIGHT, 1, vblank);

	exposure_max = GC02M1_VTS_30FPS - GC02M1_EXPOSURE_MARGIN;
	gc02m1->exposure = v4l2_ctrl_new_std(hdl, &gc02m1_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     GC02M1_EXPOSURE_MIN, exposure_max,
					     1, exposure_max);

	v4l2_ctrl_new_std(hdl, &gc02m1_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  GC02M1_GAIN_MIN, GC02M1_GAIN_MAX, 1,
			  GC02M1_GAIN_DEFAULT);

	v4l2_ctrl_new_std_menu_items(hdl, &gc02m1_ctrl_ops,
				     V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(gc02m1_test_pattern_menu) - 1,
				     0, 0, gc02m1_test_pattern_menu);

	ret = v4l2_fwnode_device_parse(gc02m1->dev, &props);
	if (ret)
		goto err_free;

	v4l2_ctrl_new_fwnode_properties(hdl, &gc02m1_ctrl_ops, &props);

	if (hdl->error) {
		ret = hdl->error;
		goto err_free;
	}

	gc02m1->sd.ctrl_handler = hdl;

	return 0;

err_free:
	v4l2_ctrl_handler_free(hdl);

	return ret;
}

static int gc02m1_enable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct gc02m1 *gc02m1 = to_gc02m1(sd);
	int ret;

	ret = pm_runtime_resume_and_get(gc02m1->dev);
	if (ret)
		return ret;

	/* vendor open(): the whole init table, which leaves the stream off */
	ret = cci_multi_reg_write(gc02m1->regmap, gc02m1_init_regs,
				  ARRAY_SIZE(gc02m1_init_regs), NULL);
	if (ret)
		goto error;

	/* Frame length, exposure, gain, test pattern */
	ret = __v4l2_ctrl_handler_setup(gc02m1->sd.ctrl_handler);
	if (ret)
		goto error;

	/* vendor preview_setting(): page 0, 0x3e = 0x90 */
	cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, &ret);
	cci_write(gc02m1->regmap, GC02M1_REG_STREAM, GC02M1_STREAM_ON, &ret);
	if (ret)
		goto error;

	return 0;

error:
	dev_err(gc02m1->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(gc02m1->dev);

	return ret;
}

/*
 * The macro driver that runs on this phone has no stream-off function; the
 * value is the one its init table ends with. The driver of the second module
 * maker (gc02m1_macro_sunny, streaming_control(), lines 1633-1647) writes
 * the same and then waits 2 ms.
 */
static int gc02m1_disable_streams(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state, u32 pad,
				  u64 streams_mask)
{
	struct gc02m1 *gc02m1 = to_gc02m1(sd);
	int ret = 0;

	cci_write(gc02m1->regmap, GC02M1_REG_PAGE, 0x00, &ret);
	cci_write(gc02m1->regmap, GC02M1_REG_STREAM, GC02M1_STREAM_OFF, &ret);
	if (ret)
		dev_err(gc02m1->dev, "failed to stop streaming: %d\n", ret);

	usleep_range(2000, 2500);

	pm_runtime_put_autosuspend(gc02m1->dev);

	return ret;
}

static void gc02m1_fill_format(struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = GC02M1_MBUS_CODE;
	fmt->width = GC02M1_WIDTH;
	fmt->height = GC02M1_HEIGHT;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

/* One mode: every request ends at 1600x1200 */
static int gc02m1_set_pad_format(struct v4l2_subdev *sd,
				 const struct v4l2_subdev_client_info *ci,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_format *fmt)
{
	gc02m1_fill_format(&fmt->format);
	*v4l2_subdev_state_get_format(state, 0) = fmt->format;

	return 0;
}

static int gc02m1_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;

	code->code = GC02M1_MBUS_CODE;

	return 0;
}

static int gc02m1_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index > 0 || fse->code != GC02M1_MBUS_CODE)
		return -EINVAL;

	fse->min_width = GC02M1_WIDTH;
	fse->max_width = GC02M1_WIDTH;
	fse->min_height = GC02M1_HEIGHT;
	fse->max_height = GC02M1_HEIGHT;

	return 0;
}

/*
 * The size of the full pixel array is not in the vendor source, so every
 * rectangle is the 1600x1200 output window.
 */
static int gc02m1_get_selection(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_selection *sel)
{
	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_NATIVE_SIZE:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = GC02M1_WIDTH;
		sel->r.height = GC02M1_HEIGHT;
		return 0;
	default:
		return -EINVAL;
	}
}

static int gc02m1_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	gc02m1_fill_format(v4l2_subdev_state_get_format(state, 0));

	return 0;
}

static const struct v4l2_subdev_video_ops gc02m1_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops gc02m1_pad_ops = {
	.set_fmt = gc02m1_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.get_selection = gc02m1_get_selection,
	.enum_mbus_code = gc02m1_enum_mbus_code,
	.enum_frame_size = gc02m1_enum_frame_size,
	.enable_streams = gc02m1_enable_streams,
	.disable_streams = gc02m1_disable_streams,
};

static const struct v4l2_subdev_ops gc02m1_subdev_ops = {
	.video = &gc02m1_video_ops,
	.pad = &gc02m1_pad_ops,
};

static const struct v4l2_subdev_internal_ops gc02m1_internal_ops = {
	.init_state = gc02m1_init_state,
};

static const struct media_entity_operations gc02m1_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

/*
 * The I2C controller of this SoC reports no NACK, and a read from an absent
 * chip returns made-up bytes: only the comparison below shows that the
 * sensor is there and powered. Registers 0xf0 and 0xf1 are read right after
 * reset, without a page write, as the vendor driver does.
 */
static int gc02m1_identify(struct gc02m1 *gc02m1)
{
	u64 hi, lo;
	int ret = 0;
	u32 id;

	cci_read(gc02m1->regmap, GC02M1_REG_CHIP_ID_H, &hi, &ret);
	cci_read(gc02m1->regmap, GC02M1_REG_CHIP_ID_L, &lo, &ret);
	if (ret)
		return dev_err_probe(gc02m1->dev, ret,
				     "failed to read the chip ID\n");

	id = (hi << 8) | lo;
	if (id != GC02M1_CHIP_ID)
		return dev_err_probe(gc02m1->dev, -ENODEV,
				     "chip ID 0x%04x, expected 0x%04x\n", id,
				     GC02M1_CHIP_ID);

	dev_info(gc02m1->dev, "chip ID 0x%04x\n", id);

	return 0;
}

static int gc02m1_check_hwcfg(struct gc02m1 *gc02m1)
{
	struct fwnode_handle *fwnode = dev_fwnode(gc02m1->dev), *ep;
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

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != GC02M1_DATA_LANES) {
		dev_err(gc02m1->dev, "%u data lanes, the init table needs %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes,
			GC02M1_DATA_LANES);
		ret = -EINVAL;
		goto out;
	}

	ret = v4l2_link_freq_to_bitmap(gc02m1->dev, bus_cfg.link_frequencies,
				       bus_cfg.nr_of_link_frequencies,
				       gc02m1_link_freq_menu,
				       ARRAY_SIZE(gc02m1_link_freq_menu),
				       &freq_bitmap);

out:
	v4l2_fwnode_endpoint_free(&bus_cfg);

	return ret;
}

/*
 * Vendor power sequence, imgsensor_cfg_table.c lines 187-199
 * (SENSOR_DRVNAME_GC02M1_MACRO_MIPI_RAW), delay in ms after each step:
 *   RST low (0), DOVDD 1.8 V (1), AVDD 2.8 V (0), AFVDD 2.8 V (0),
 *   RST high (1), MCLK on (1).
 * The AFVDD step is not done here. In the vendor source it has no effect:
 * the regulator backend rejects every pin above DOVDD
 * (camera_hw/regulator/regulator.c lines 250-254). The rail it names (vldo28,
 * a lens actuator supply) is not a supply of the sensor chip. Whether the
 * module has an actuator at all is not known; see ../NOTES.md, section 4.
 * Power off is the same list backwards with the same delays.
 * Added here, not in the vendor table: 4 more ms after the clock starts
 * before the first I2C transfer.
 */
static int gc02m1_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc02m1 *gc02m1 = to_gc02m1(sd);
	int ret;

	gpiod_set_value_cansleep(gc02m1->reset_gpio, 1);

	ret = regulator_enable(gc02m1->supplies[0]);
	if (ret) {
		dev_err(dev, "failed to enable dovdd: %d\n", ret);
		return ret;
	}
	usleep_range(1000, 1500);

	ret = regulator_enable(gc02m1->supplies[1]);
	if (ret) {
		dev_err(dev, "failed to enable avdd: %d\n", ret);
		goto err_dovdd;
	}

	gpiod_set_value_cansleep(gc02m1->reset_gpio, 0);
	usleep_range(1000, 1500);

	ret = clk_prepare_enable(gc02m1->mclk);
	if (ret)
		goto err_avdd;
	usleep_range(5000, 6000);

	return 0;

err_avdd:
	gpiod_set_value_cansleep(gc02m1->reset_gpio, 1);
	regulator_disable(gc02m1->supplies[1]);
err_dovdd:
	regulator_disable(gc02m1->supplies[0]);

	return ret;
}

static int gc02m1_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct gc02m1 *gc02m1 = to_gc02m1(sd);

	clk_disable_unprepare(gc02m1->mclk);
	usleep_range(1000, 1500);

	gpiod_set_value_cansleep(gc02m1->reset_gpio, 1);
	usleep_range(1000, 1500);

	regulator_disable(gc02m1->supplies[1]);
	regulator_disable(gc02m1->supplies[0]);
	usleep_range(1000, 1500);

	return 0;
}

static int gc02m1_probe(struct i2c_client *client)
{
	struct gc02m1 *gc02m1;
	unsigned long freq;
	unsigned int i;
	int ret;

	gc02m1 = devm_kzalloc(&client->dev, sizeof(*gc02m1), GFP_KERNEL);
	if (!gc02m1)
		return -ENOMEM;

	gc02m1->dev = &client->dev;
	v4l2_i2c_subdev_init(&gc02m1->sd, client, &gc02m1_subdev_ops);

	gc02m1->regmap = devm_cci_regmap_init_i2c(client, 8);
	if (IS_ERR(gc02m1->regmap))
		return dev_err_probe(gc02m1->dev, PTR_ERR(gc02m1->regmap),
				     "failed to init CCI\n");

	gc02m1->mclk = devm_v4l2_sensor_clk_get(gc02m1->dev, NULL);
	if (IS_ERR(gc02m1->mclk))
		return dev_err_probe(gc02m1->dev, PTR_ERR(gc02m1->mclk),
				     "failed to get the MCLK clock\n");

	/* vendor imgsensor_info: mclk = 24, the init table is made for it */
	freq = clk_get_rate(gc02m1->mclk);
	if (freq != GC02M1_MCLK_FREQ_24MHZ)
		return dev_err_probe(gc02m1->dev, -EINVAL,
				     "MCLK is %lu Hz, only 24 MHz is supported\n",
				     freq);

	ret = gc02m1_check_hwcfg(gc02m1);
	if (ret)
		return dev_err_probe(gc02m1->dev, ret,
				     "failed to check the endpoint\n");

	/* Reset stays asserted until gc02m1_power_on() releases it */
	gc02m1->reset_gpio = devm_gpiod_get(gc02m1->dev, "reset",
					    GPIOD_OUT_HIGH);
	if (IS_ERR(gc02m1->reset_gpio))
		return dev_err_probe(gc02m1->dev, PTR_ERR(gc02m1->reset_gpio),
				     "failed to get the reset GPIO\n");

	for (i = 0; i < GC02M1_NUM_SUPPLIES; i++) {
		gc02m1->supplies[i] = devm_regulator_get(gc02m1->dev,
							 gc02m1_supply_names[i]);
		if (IS_ERR(gc02m1->supplies[i]))
			return dev_err_probe(gc02m1->dev,
					     PTR_ERR(gc02m1->supplies[i]),
					     "failed to get the %s supply\n",
					     gc02m1_supply_names[i]);
	}

	ret = gc02m1_power_on(gc02m1->dev);
	if (ret)
		return ret;

	ret = gc02m1_identify(gc02m1);
	if (ret)
		goto err_power_off;

	ret = gc02m1_init_controls(gc02m1);
	if (ret) {
		dev_err_probe(gc02m1->dev, ret, "failed to init controls\n");
		goto err_power_off;
	}

	gc02m1->sd.state_lock = gc02m1->ctrl_handler.lock;
	gc02m1->sd.internal_ops = &gc02m1_internal_ops;
	gc02m1->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	gc02m1->sd.entity.ops = &gc02m1_entity_ops;
	gc02m1->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	gc02m1->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&gc02m1->sd.entity, 1, &gc02m1->pad);
	if (ret) {
		dev_err_probe(gc02m1->dev, ret, "failed to init the pad\n");
		goto err_ctrl_free;
	}

	ret = v4l2_subdev_init_finalize(&gc02m1->sd);
	if (ret < 0) {
		dev_err_probe(gc02m1->dev, ret, "failed to init the subdev\n");
		goto err_entity_cleanup;
	}

	pm_runtime_set_active(gc02m1->dev);
	pm_runtime_enable(gc02m1->dev);

	ret = v4l2_async_register_subdev_sensor(&gc02m1->sd);
	if (ret < 0) {
		dev_err_probe(gc02m1->dev, ret,
			      "failed to register the subdev\n");
		goto err_subdev_cleanup;
	}

	pm_runtime_set_autosuspend_delay(gc02m1->dev, 1000);
	pm_runtime_use_autosuspend(gc02m1->dev);
	pm_runtime_idle(gc02m1->dev);

	return 0;

err_subdev_cleanup:
	v4l2_subdev_cleanup(&gc02m1->sd);
	pm_runtime_disable(gc02m1->dev);
	pm_runtime_set_suspended(gc02m1->dev);

err_entity_cleanup:
	media_entity_cleanup(&gc02m1->sd.entity);

err_ctrl_free:
	v4l2_ctrl_handler_free(gc02m1->sd.ctrl_handler);

err_power_off:
	gc02m1_power_off(gc02m1->dev);

	return ret;
}

static void gc02m1_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct gc02m1 *gc02m1 = to_gc02m1(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(gc02m1->dev);

	if (!pm_runtime_status_suspended(gc02m1->dev)) {
		gc02m1_power_off(gc02m1->dev);
		pm_runtime_set_suspended(gc02m1->dev);
	}
}

static const struct dev_pm_ops gc02m1_pm_ops = {
	SET_RUNTIME_PM_OPS(gc02m1_power_off, gc02m1_power_on, NULL)
};

static const struct of_device_id gc02m1_of_match[] = {
	{ .compatible = "galaxycore,gc02m1" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, gc02m1_of_match);

static struct i2c_driver gc02m1_i2c_driver = {
	.driver = {
		.name = "gc02m1",
		.pm = &gc02m1_pm_ops,
		.of_match_table = gc02m1_of_match,
	},
	.probe = gc02m1_probe,
	.remove = gc02m1_remove,
};

module_i2c_driver(gc02m1_i2c_driver);

MODULE_DESCRIPTION("GalaxyCore GC02M1 image sensor driver");
MODULE_LICENSE("GPL");
