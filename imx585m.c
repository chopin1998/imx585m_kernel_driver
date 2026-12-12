// SPDX-License-Identifier: GPL-2.0
/*
 * Sony IMX585 monochrome image sensor
 * Derived from the Raspberry Pi sony-starvis2 driver and Will Whang's
 * IMX585 mode tables. See docs/sources.md for the exact revisions.
 *
 * Copyright (C) 2026 Ideas On Board Oy.
 *
 * Based on Sony IMX585 driver prepared by Will Whang & Soho Enterprise Ltd.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/media-bus-format.h>
#include <linux/module.h>
#include <linux/property.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-mediabus.h>
#include <media/v4l2-rect.h>
#include <media/v4l2-subdev.h>

#include "include/imx585m-controls.h"

/* Standby or streaming mode */
#define IMX585_REG_MODE_SELECT          CCI_REG8(0x3000)
#define IMX585_REG_REGHOLD              CCI_REG8(0x3001)
#define IMX585_MODE_STANDBY             0x01
#define IMX585_MODE_STREAMING           0x00
#define IMX585_STREAM_DELAY_US          25000
#define IMX585_STREAM_DELAY_RANGE_US    1000

/* XVS/XHS sync control */
#define IMX585_REG_XMSTA                CCI_REG8(0x3002)
#define IMX585_REG_XXS_DRV              CCI_REG8(0x30a6)
#define IMX585_REG_XXS_OUTSEL           CCI_REG8(0x30a4)

/* Clk selection */
#define IMX585_REG_INCK_SEL             CCI_REG8(0x3014)

/* Link Speed */
#define IMX585_REG_DATARATE_SEL         CCI_REG8(0x3015)

/* Lane Count */
#define IMX585_REG_LANEMODE             CCI_REG8(0x3040)

/* VMAX - Frame Length in Lines */
#define IMX585_REG_VMAX                 CCI_REG24_LE(0x3028)
#define IMX585_VMAX_MAX                 0xfffff

/* HMAX - Line Length in Cycles (8 Pixels) */
#define IMX585_REG_HMAX                 CCI_REG16_LE(0x302c)
#define IMX585_HMAX_MAX                 0xffff

/* SHR internal */
#define IMX585_REG_SHR                  CCI_REG24_LE(0x3050)
#define IMX585_SHR_MIN                  8

/* Exposure control */
#define IMX585_EXPOSURE_MIN             2
#define IMX585_EXPOSURE_STEP            2
#define IMX585_EXPOSURE_DEFAULT         1000

/*
 * Gain control
 * Range is from 0 to 100 (0dB - 30dB) analogue gain with 0.3dB step size
 * Values from 101 to 240 are valid but correspond to additional digital gain
 * (0.3dB - 42dB).
 */
#define IMX585_REG_GAIN			CCI_REG16_LE(0x306c)
#define IMX585_ANA_GAIN_MIN_NORMAL      0
#define IMX585_ANA_GAIN_MIN_HCG         34
#define IMX585_ANA_GAIN_MAX_NORMAL      240
#define IMX585_ANA_GAIN_STEP            1
#define IMX585_ANA_GAIN_DEFAULT         0

#define IMX585_REG_FDG_SEL0		CCI_REG8(0x3030)
#define IMX585_FDG_SEL0_HCG		BIT(0)

/* Crop */
#define IMX585_REG_WINMODE		CCI_REG8(0x3018)
#define IMX585_REG_WINMODE_MASK	0x0f
#define IMX585_REG_PIX_HST		CCI_REG16_LE(0x303c)
#define IMX585_REG_PIX_HWIDTH		CCI_REG16_LE(0x303e)
#define IMX585_REG_PIX_VST		CCI_REG16_LE(0x3044)
#define IMX585_REG_PIX_VWIDTH		CCI_REG16_LE(0x3046)

/* Flip */
#define IMX585_REG_WINMODEH             CCI_REG8(0x3020)
#define IMX585_REG_WINMODEV             CCI_REG8(0x3021)

/* Sensor Identification */
#define IMX585_REG_MONOCHROME		CCI_REG8(0x5a18)
#define IMX585_TYPE			BIT(0)
#define IMX585_MODULE_ID_DELAY		80000

/* Common configuration registers */
#define IMX585_REG_WDMODE               CCI_REG8(0x301a)
#define IMX585_REG_ADDMODE              CCI_REG8(0x301b)
#define IMX585_REG_THIN_V_EN            CCI_REG8(0x301c)
#define IMX585_REG_VCMODE               CCI_REG8(0x301e)
#define IMX585_REG_ADBIT                CCI_REG8(0x3022)
#define IMX585_REG_MDBIT                CCI_REG8(0x3023)
#define IMX585_REG_GAIN_PGC_FIDMD       CCI_REG8(0x3400)

/* Test pattern generator */
#define IMX585_REG_TPG_EN_DUOUT		CCI_REG8(0x30e0)
#define IMX585_REG_TPG_PATSEL_DUOUT	CCI_REG8(0x30e2)
#define IMX585_TPG_ALL_000		0
#define IMX585_TPG_ALL_FFF		1
#define IMX585_TPG_ALL_555		2
#define IMX585_TPG_ALL_AAA		3
#define IMX585_TPG_TOG_555_AAA	4
#define IMX585_TPG_TOG_AAA_555	5
#define IMX585_TPG_TOG_000_555	6
#define IMX585_TPG_TOG_555_000	7
#define IMX585_TPG_TOG_000_FFF	8
#define IMX585_TPG_TOG_FFF_000	9
#define IMX585_TPG_H_COLOR_BARS	10
#define IMX585_TPG_V_COLOR_BARS	11
#define IMX585_REG_TPG_COLORWIDTH	CCI_REG8(0x30e4)
#define IMX585_TPG_COLORWIDTH_80PIX	0
#define IMX585_TPG_COLORWIDTH_160PIX	1
#define IMX585_TPG_COLORWIDTH_320PIX	2
#define IMX585_TPG_COLORWIDTH_640PIX	3

#define IMX585_REG_INTERFACE_SEL	CCI_REG8(0x4e3c)
#define IMX585_INTERFACE_2L_4L	0x07
#define IMX585_INTERFACE_8L_2x4L	0x7f

/* Subdev pads */
#define IMX585_SOURCE_PAD		0

enum imx585_lanemode {
	IMX585_LANEMODE_2L = 1,
	IMX585_LANEMODE_4L = 3,
};

/* Link frequency setup (DDR: lane rate = 2 x link freq) */
enum {
	IMX585_LINK_FREQ_1188MHZ = 0x00,
	IMX585_LINK_FREQ_1039MHZ = 0x01,
	IMX585_LINK_FREQ_891MHZ = 0x02,
	IMX585_LINK_FREQ_720MHZ = 0x03,
	IMX585_LINK_FREQ_594MHZ = 0x04,
	IMX585_LINK_FREQ_445MHZ = 0x05,
	IMX585_LINK_FREQ_360MHZ = 0x06,
	IMX585_LINK_FREQ_297MHZ = 0x07,
};

static const u64 link_freqs[] = {
	[IMX585_LINK_FREQ_297MHZ]  = 297000000,
	[IMX585_LINK_FREQ_360MHZ]  = 360000000,
	[IMX585_LINK_FREQ_445MHZ]  = 445500000,
	[IMX585_LINK_FREQ_594MHZ]  = 594000000,
	[IMX585_LINK_FREQ_720MHZ]  = 720000000,
	[IMX585_LINK_FREQ_891MHZ]  = 891000000,
	[IMX585_LINK_FREQ_1039MHZ] = 1039500000,
	[IMX585_LINK_FREQ_1188MHZ] = 1188000000,
};

struct imx585_inck_cfg {
	u32 xclk_hz;   /* platform clock rate  */
	u8  inck_sel;  /* value for reg        */
};

static const struct imx585_inck_cfg imx585_inck_table[] = {
	{ 74250000, 0x00 },
	{ 37125000, 0x01 },
	{ 72000000, 0x02 },
	{ 27000000, 0x03 },
	{ 24000000, 0x04 },
};

static const char * const imx585_tpg_menu[] = {
	"Disabled",
	"All 000h",
	"All FFFh",
	"All 555h",
	"All AAAh",
	"Toggle 555/AAAh",
	"Toggle AAA/555h",
	"Toggle 000/555h",
	"Toggle 555/000h",
	"Toggle 000/FFFh",
	"Toggle FFF/000h",
	"Horizontal color bars",
	"Vertical color bars",
};

static const int imx585_tpg_val[] = {
	IMX585_TPG_ALL_000,
	IMX585_TPG_ALL_000,
	IMX585_TPG_ALL_FFF,
	IMX585_TPG_ALL_555,
	IMX585_TPG_ALL_AAA,
	IMX585_TPG_TOG_555_AAA,
	IMX585_TPG_TOG_AAA_555,
	IMX585_TPG_TOG_000_555,
	IMX585_TPG_TOG_555_000,
	IMX585_TPG_TOG_000_FFF,
	IMX585_TPG_TOG_FFF_000,
	IMX585_TPG_H_COLOR_BARS,
	IMX585_TPG_V_COLOR_BARS,
};

/* The module has one die and one active pixel array. */
static const struct v4l2_rect imx585_native = { 0, 0, 3857, 2201 };
static const struct v4l2_rect imx585_active = { 0, 20, 3856, 2180 };

#define IMX585_REG_CHIP_ID       CCI_REG16_LE(0x5a1d)
#define IMX585_CHIP_ID           0x259
#define IMX585_PIXEL_RATE        594000000
#define IMX585_PIX_PER_CLK       8
#define IMX585_DEFAULT_VMAX      2250
#define IMX585_REG_DIGITAL_CLAMP CCI_REG8(0x3458)

#include "imx585m-tables.h"

static const u16 imx585_min_hmax_2lane[] = {
	[IMX585_LINK_FREQ_297MHZ] = 2984,
	[IMX585_LINK_FREQ_360MHZ] = 2464,
	[IMX585_LINK_FREQ_445MHZ] = 2004,
	[IMX585_LINK_FREQ_594MHZ] = 1512,
	[IMX585_LINK_FREQ_720MHZ] = 1226,
	[IMX585_LINK_FREQ_891MHZ] = 996,
	[IMX585_LINK_FREQ_1039MHZ] = 856,
	[IMX585_LINK_FREQ_1188MHZ] = 856,
};

static const char * const imx585_supply_name[] = {
	"avdd",  /* Analog (3.3V) supply */
	"dvdd",  /* Digital Core (1.1V) supply */
	"ovdd",  /* IF (1.8V) supply */
};

struct imx585 {
	struct v4l2_subdev sd;
	struct media_pad pad;
	struct regmap *cci;

	struct clk *xclk;
	u32 xclk_freq;

	/* chosen INCK_SEL register value */
	u8 inck_sel_val;

	/* Link configurations */
	enum imx585_lanemode lane_mode;
	unsigned long link_freq_bitmap;

	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[ARRAY_SIZE(imx585_supply_name)];

	struct v4l2_ctrl_handler ctrl_handler;

	/* V4L2 Controls */
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *gain;
	struct v4l2_ctrl *hcg;
	struct v4l2_ctrl *mode;
	struct v4l2_ctrl *ext[8]; /* same order as imx585_hdr_controls */
	unsigned int sync;

	/* Track VMAX for exposure updates */
	u32 vmax;
};

static inline struct imx585 *to_imx585(struct v4l2_subdev *_sd)
{
	return container_of_const(_sd, struct imx585, sd);
}

struct imx585_reg_ctrl {
	const char *name;
	u32 reg;
	int min, max, def;
};

static const struct imx585_reg_ctrl imx585_hdr_controls[] = {
	{ "HDR Gain Adder Code", CCI_REG8(0x3081), 0, 5, 2 },
	{ "HDR Blend Code", CCI_REG8(0x36e2), 0, 7, 0 },
	{ "HDR Selection Low", CCI_REG16_LE(0x36d4), 0, 4095, 0 },
	{ "HDR Selection High", CCI_REG16_LE(0x36d0), 0, 4095, 4095 },
	{ "CCMP First Knee", CCI_REG24_LE(0x36e8), 0, 131070, 500 },
	{ "CCMP Second Knee", CCI_REG24_LE(0x36e4), 1, 131071, 11500 },
	{ "CCMP Middle Slope Code", CCI_REG8(0x36ee), 6, 11, 6 },
	{ "CCMP High Slope Code", CCI_REG8(0x36ec), 0, 5, 4 },
};

static const char * const imx585_mode_names[] = {
	"SDR RAW12", "SDR RAW10", "SDR RAW12 2x2 binning",
	"ClearHDR linear RAW16", "ClearHDR CCMP RAW12",
};

static bool imx585_hdr(const struct imx585 *sensor)
{
	return sensor->mode->val >= IMX585M_HDR16;
}

static unsigned int imx585_margin(const struct imx585 *sensor)
{
	return imx585_hdr(sensor) ? 16 : 8;
}

/* HMAX is measured in sensor clocks. The V4L2 interface uses pixel units. */
static unsigned int imx585_min_hmax(const struct imx585 *sensor)
{
	u32 hmax = imx585_min_hmax_2lane[sensor->link_freq->val];

	if (sensor->lane_mode == IMX585_LANEMODE_4L)
		hmax = max(hmax / 2, 550U);

	return hmax;
}

static void imx585_set_layout(struct imx585 *sensor,
			      struct v4l2_subdev_state *state,
			      const struct v4l2_rect *window, int mode)
{
	struct v4l2_mbus_framefmt *fmt = v4l2_subdev_state_get_format(state, 0);
	struct v4l2_rect *crop = v4l2_subdev_state_get_crop(state, 0);

	*crop = *window;
	fmt->width = crop->width;
	fmt->height = crop->height;
	fmt->code = MEDIA_BUS_FMT_Y12_1X12;
	if (mode == IMX585M_BIN12) {
		fmt->width /= 2;
		fmt->height /= 2;
	} else if (mode == IMX585M_SDR10) {
		fmt->code = MEDIA_BUS_FMT_Y10_1X10;
	} else if (mode == IMX585M_HDR16) {
		/* The sensor prepends 20 optical-black lines in linear HDR. */
		fmt->height += 20;
		fmt->code = MEDIA_BUS_FMT_Y16_1X16;
	}
}

static int imx585_frame_limits(struct imx585 *sensor,
				struct v4l2_subdev_state *state)
{
	struct v4l2_mbus_framefmt *fmt = v4l2_subdev_state_get_format(state, 0);
	u32 hblank = imx585_min_hmax(sensor) * 8 - fmt->width;
	u32 vmax = 2250;
	int ret;

	if (imx585_hdr(sensor))
		vmax *= 2;
	else if (sensor->mode->val != IMX585M_BIN12)
		vmax = max(1024U, fmt->height + 70);
	ret = __v4l2_ctrl_modify_range(sensor->hblank, hblank,
				       IMX585_HMAX_MAX * 8 - fmt->width, 8, hblank);
	if (ret)
		return ret;
	ret = __v4l2_ctrl_s_ctrl(sensor->hblank, hblank);
	if (ret)
		return ret;
	ret = __v4l2_ctrl_modify_range(sensor->vblank, vmax - fmt->height,
				       round_down(IMX585_VMAX_MAX, 2) - fmt->height,
				       2, vmax - fmt->height);
	if (ret)
		return ret;

	return __v4l2_ctrl_s_ctrl(sensor->vblank, vmax - fmt->height);
}

/* Sony's built-in HDR combiner requires total gain of 9.6 to 29.1 dB.
 * Express all terms in the analogue gain control's units (0.3 dB).
 */
static void imx585_hdr_gain_range(int adder, int *min, int *max)
{
	static const u8 gain_steps[] = { 0, 20, 40, 60, 80, 97 };

	*min = max_t(int, 0, 32 - gain_steps[adder]);
	*max = min_t(int, 80, 97 - gain_steps[adder]);
}

static struct v4l2_rect imx585_default_window(int mode)
{
	if (mode < IMX585M_BIN12)
		return imx585_active;

	return (struct v4l2_rect){ 8, 32, 3840, mode == IMX585M_HDR16 ? 2180 : 2160 };
}

static int imx585_apply_mode(struct imx585 *sensor,
			     struct v4l2_subdev_state *state, int mode)
{
	struct v4l2_rect r = imx585_default_window(mode);
	bool hdr = mode >= IMX585M_HDR16;
	int min = sensor->hcg->val ? 34 : 0, max = 240;
	unsigned int i;
	int ret;

	/* Handler setup replays controls on stream-on. Preserve the user's ROI. */
	if (mode == sensor->mode->cur.val)
		return 0;
	if (hdr && sensor->hcg->val)
		return -EINVAL;

	if (hdr)
		imx585_hdr_gain_range(sensor->ext[0]->val, &min, &max);
	imx585_set_layout(sensor, state, &r, mode);
	v4l2_ctrl_activate(sensor->hcg, !hdr);
	for (i = 0; i < ARRAY_SIZE(sensor->ext); i++)
		v4l2_ctrl_activate(sensor->ext[i], hdr && (i < 4 || mode == IMX585M_HDR12_CCMP));
	ret = __v4l2_ctrl_modify_range(sensor->gain, min, max, 1, min);
	if (ret)
		return ret;

	return imx585_frame_limits(sensor, state);
}

static int imx585_reinitialize(struct imx585 *sensor);

static int imx585_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct imx585 *sensor = container_of(ctrl->handler, struct imx585, ctrl_handler);
	struct i2c_client *client = v4l2_get_subdevdata(&sensor->sd);
	const struct v4l2_mbus_framefmt *format;
	struct v4l2_subdev_state *state;
	int ret = 0;

	state = v4l2_subdev_get_locked_active_state(&sensor->sd);
	format = v4l2_subdev_state_get_format(state, IMX585_SOURCE_PAD);

	if (ctrl->id == IMX585M_CID_REINITIALIZE)
		return imx585_reinitialize(sensor);

	if (ctrl->id == IMX585M_CID_MODE)
		return imx585_apply_mode(sensor, state, ctrl->val);

	if (ctrl->id >= IMX585M_CID_HDR_GAIN && ctrl->id <= IMX585M_CID_SLOPE2) {
		if (!imx585_hdr(sensor) ||
		    (ctrl->id >= IMX585M_CID_KNEE1 &&
		     sensor->mode->val != IMX585M_HDR12_CCMP))
			return 0;
		if ((ctrl->id == IMX585M_CID_HDR_LOW && ctrl->val > sensor->ext[3]->val) ||
		    (ctrl->id == IMX585M_CID_HDR_HIGH && ctrl->val < sensor->ext[2]->val) ||
		    (ctrl->id == IMX585M_CID_KNEE1 && ctrl->val >= sensor->ext[5]->val) ||
		    (ctrl->id == IMX585M_CID_KNEE2 && ctrl->val <= sensor->ext[4]->val))
			return -ERANGE;
	}

	if (ctrl->id == IMX585M_CID_HDR_GAIN && imx585_hdr(sensor)) {
		int min, max;

		imx585_hdr_gain_range(ctrl->val, &min, &max);
		if (sensor->gain->val < min || sensor->gain->val > max)
			return -ERANGE;
	}

	if (ctrl->id == IMX585M_CID_HCG && ctrl->val &&
	    sensor->gain->val < IMX585_ANA_GAIN_MIN_HCG)
		return -ERANGE;

	if (ctrl->id == V4L2_CID_VBLANK) {
		u32 current_exposure = sensor->exposure->cur.val;

		sensor->vmax = format->height + ctrl->val;

		current_exposure = clamp_t(u32, current_exposure,
					   IMX585_EXPOSURE_MIN,
					   sensor->vmax - imx585_margin(sensor));
		ret = __v4l2_ctrl_modify_range(sensor->exposure,
					       IMX585_EXPOSURE_MIN,
					       sensor->vmax - imx585_margin(sensor),
					       2, current_exposure & ~1U);
		if (ret)
			return ret;
	}

	if (ctrl->id == V4L2_CID_LINK_FREQ) {
		s32 hblank = imx585_min_hmax(sensor) * 8 - format->width;

		ret = __v4l2_ctrl_modify_range(sensor->hblank, hblank,
					       IMX585_HMAX_MAX * 8 - format->width,
					       8, hblank);
		if (ret)
			return ret;
	}

	/*
	 * Only apply control values when device is powered on (RPM ACTIVE)
	 * and streaming (usage count != 0)
	 */
	if (!pm_runtime_get_if_in_use(&client->dev))
		goto update_limits;

	switch (ctrl->id) {
	case V4L2_CID_VBLANK: {
		u32 shr = sensor->vmax - sensor->exposure->val;
		int hold_ret = 0;

		/* Latch VMAX and SHR together at the next frame boundary (SRM p.28). */
		cci_write(sensor->cci, IMX585_REG_REGHOLD, 0x01, &ret);
		cci_write(sensor->cci, IMX585_REG_VMAX, sensor->vmax, &ret);
		cci_write(sensor->cci, IMX585_REG_SHR, shr, &ret);
		cci_write(sensor->cci, IMX585_REG_REGHOLD, 0x00, &hold_ret);
		if (!ret)
			ret = hold_ret;
		break;
	}
	case V4L2_CID_EXPOSURE: {
		u32 shr = sensor->vmax - sensor->exposure->val;

		cci_write(sensor->cci, IMX585_REG_SHR, shr, &ret);
		break;
	}
	case IMX585M_CID_HDR_GAIN ... IMX585M_CID_SLOPE2:
		cci_write(sensor->cci, imx585_hdr_controls[ctrl->id - IMX585M_CID_HDR_GAIN].reg,
			  ctrl->val, &ret);
		break;
	case IMX585M_CID_PATTERN_WIDTH:
		cci_write(sensor->cci, IMX585_REG_TPG_COLORWIDTH, ctrl->val, &ret);
		break;
	case IMX585M_CID_HCG:
		cci_write(sensor->cci, IMX585_REG_FDG_SEL0, ctrl->val, &ret);
		break;
	case IMX585M_CID_CLAMP:
		/* Auto preserves the SDR pedestal and disables the HDR feedback loop. */
		cci_write(sensor->cci, IMX585_REG_DIGITAL_CLAMP,
			  ctrl->val ? ctrl->val == 2 : !imx585_hdr(sensor), &ret);
		break;
	case IMX585M_CID_BLACK_LEVEL:
		cci_write(sensor->cci, CCI_REG16_LE(0x30dc), ctrl->val, &ret);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		cci_write(sensor->cci, IMX585_REG_GAIN, ctrl->val, &ret);
		break;
	case V4L2_CID_HBLANK: {
		u32 hmax = (format->width + ctrl->val) /
						IMX585_PIX_PER_CLK;

		cci_write(sensor->cci, IMX585_REG_HMAX, hmax, &ret);
		break;
	}
	case V4L2_CID_TEST_PATTERN: {
		cci_write(sensor->cci, IMX585_REG_TPG_PATSEL_DUOUT,
			  imx585_tpg_val[ctrl->val], &ret);
		cci_write(sensor->cci, IMX585_REG_TPG_EN_DUOUT,
			  (ctrl->val) ? 1 : 0,
			  &ret);
		break;
	}
	case V4L2_CID_HFLIP:
		cci_write(sensor->cci, IMX585_REG_WINMODEH, ctrl->val,
			  &ret);
		break;
	case V4L2_CID_VFLIP:
		cci_write(sensor->cci, IMX585_REG_WINMODEV, ctrl->val,
			  &ret);
		break;
	case V4L2_CID_LINK_FREQ:
		/* The IMX585_LINK_FREQ_ enums match up with the register */
		cci_write(sensor->cci, IMX585_REG_DATARATE_SEL, ctrl->val,
			  &ret);
		break;

	default:
		dev_warn(&client->dev,
			 "ctrl(id:0x%x,val:0x%x) is not handled\n",
			 ctrl->id, ctrl->val);
		break;
	}

	pm_runtime_put(&client->dev);
update_limits:
	if (!ret && ctrl->id == IMX585M_CID_HDR_GAIN && imx585_hdr(sensor)) {
		int min, max;

		imx585_hdr_gain_range(ctrl->val, &min, &max);
		ret = __v4l2_ctrl_modify_range(sensor->gain, min, max, 1, min);
	}
	if (!ret && ctrl->id == IMX585M_CID_HCG && !imx585_hdr(sensor)) {
		int min = ctrl->val ? IMX585_ANA_GAIN_MIN_HCG : 0;

		ret = __v4l2_ctrl_modify_range(sensor->gain, min, 240, 1, min);
	}

	return ret;
}

static const struct v4l2_ctrl_ops imx585_ctrl_ops = {
	.s_ctrl = imx585_set_ctrl,
};

static const struct v4l2_ctrl_config imx585_mode_ctrl = {
	.ops = &imx585_ctrl_ops,
	.id = IMX585M_CID_MODE,
	.name = "Sensor Readout Mode",
	.type = V4L2_CTRL_TYPE_MENU,
	.max = ARRAY_SIZE(imx585_mode_names) - 1,
	.qmenu = imx585_mode_names,
	.flags = V4L2_CTRL_FLAG_MODIFY_LAYOUT,
};

static struct v4l2_ctrl *imx585_new_ctrl(struct imx585 *sensor, u32 id,
					const char *name, int min, int max, int def)
{
	struct v4l2_ctrl_config cfg = {
		.ops = &imx585_ctrl_ops,
		.id = id,
		.name = name,
		.type = V4L2_CTRL_TYPE_INTEGER,
		.min = min,
		.max = max,
		.step = 1,
		.def = def,
	};

	if (min == max)
		cfg.flags = V4L2_CTRL_FLAG_READ_ONLY;

	return v4l2_ctrl_new_custom(&sensor->ctrl_handler, &cfg, NULL);
}

static int imx585_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->pad || code->index)
		return -EINVAL;
	code->code = v4l2_subdev_state_get_format(state, 0)->code;
	return 0;
}

static int imx585_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	struct imx585 *sensor = to_imx585(sd);
	struct v4l2_mbus_framefmt *fmt = v4l2_subdev_state_get_format(state, 0);

	if (fse->pad || fse->index || fse->code != fmt->code)
		return -EINVAL;
	if (sensor->mode->val <= IMX585M_SDR10) {
		fse->min_width = 1024;
		fse->min_height = 956;
		fse->max_width = 3856;
		fse->max_height = 2180;
	} else {
		fse->min_width = fse->max_width = fmt->width;
		fse->min_height = fse->max_height = fmt->height;
	}
	return 0;
}

static int imx585_set_selection(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_selection *sel)
{
	struct imx585 *sensor = to_imx585(sd);
	struct v4l2_rect *r = &sel->r;

	if (sel->pad || sel->target != V4L2_SEL_TGT_CROP)
		return -EINVAL;
	if (sel->which == V4L2_SUBDEV_FORMAT_ACTIVE && v4l2_subdev_is_streaming(sd))
		return -EBUSY;
	if (sensor->mode->val >= IMX585M_BIN12)
		return -EINVAL;

	/* Sony SW reference, window cropping: x/2, y/4, width/16, height/4. */
	r->width = round_down(clamp(r->width, 1024U, 3856U), 16);
	r->height = round_down(clamp(r->height, 956U, 2180U), 4);
	r->left = round_down(clamp_t(int, r->left, 0, 3856 - r->width), 2);
	r->top = 20 + round_down(clamp_t(int, r->top - 20, 0, 2180 - r->height), 4);
	imx585_set_layout(sensor, state, r, sensor->mode->val);
	if (sel->which == V4L2_SUBDEV_FORMAT_ACTIVE)
		return imx585_frame_limits(sensor, state);
	return 0;
}

static int imx585_set_fmt(struct v4l2_subdev *sd,
			  struct v4l2_subdev_state *state,
			  struct v4l2_subdev_format *fmt)
{
	struct imx585 *sensor = to_imx585(sd);
	struct v4l2_subdev_selection sel = {
		.which = fmt->which,
		.target = V4L2_SEL_TGT_CROP,
	};
	int ret;

	if (fmt->pad)
		return -EINVAL;
	if (sensor->mode->val <= IMX585M_SDR10) {
		sel.r = *v4l2_subdev_state_get_crop(state, 0);
		sel.r.width = fmt->format.width;
		sel.r.height = fmt->format.height;
		ret = imx585_set_selection(sd, state, &sel);
		if (ret)
			return ret;
	}
	fmt->format = *v4l2_subdev_state_get_format(state, 0);
	return 0;
}

static int imx585_get_selection(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *sd_state,
				  struct v4l2_subdev_selection *sel)
{
	if (sel->pad)
		return -EINVAL;

	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
		sel->r = *v4l2_subdev_state_get_crop(sd_state, sel->pad);
		return 0;

	case V4L2_SEL_TGT_NATIVE_SIZE:
		sel->r = imx585_native;
		return 0;

	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
		sel->r = imx585_active;
		return 0;
	}

	return -EINVAL;
}

static int imx585_init_state(struct v4l2_subdev *sd,
			       struct v4l2_subdev_state *state)
{
	struct imx585 *sensor = to_imx585(sd);
	struct v4l2_mbus_framefmt *format;
	int mode = sensor->mode->cur.val;
	struct v4l2_rect crop = imx585_default_window(mode);

	imx585_set_layout(sensor, state, &crop, mode);
	format = v4l2_subdev_state_get_format(state, IMX585_SOURCE_PAD);
	format->field = V4L2_FIELD_NONE;
	format->colorspace = V4L2_COLORSPACE_RAW;
	format->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
	format->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	format->xfer_func = V4L2_XFER_FUNC_NONE;

	return 0;
}

static int imx585_write_common(struct imx585 *sensor)
{
	int ret = 0;

	cci_multi_reg_write(sensor->cci, imx585_common_regs,
			    ARRAY_SIZE(imx585_common_regs), &ret);

	cci_write(sensor->cci, IMX585_REG_INCK_SEL, sensor->inck_sel_val,
		  &ret);
	cci_write(sensor->cci, IMX585_REG_LANEMODE, sensor->lane_mode,
		  &ret);

	cci_write(sensor->cci, IMX585_REG_INTERFACE_SEL,
		  IMX585_INTERFACE_2L_4L, &ret);

	return ret;
}

static int imx585_program_window(struct imx585 *sensor,
				 const struct v4l2_rect *crop)
{
	int mode = sensor->mode->val;
	bool bin = mode == IMX585M_BIN12;
	bool ten = mode == IMX585M_SDR10;
	int ret = 0;

	if (imx585_hdr(sensor))
		cci_multi_reg_write(sensor->cci, imx585_hdr_regs,
				    ARRAY_SIZE(imx585_hdr_regs), &ret);
	else
		cci_multi_reg_write(sensor->cci, imx585_sdr_regs,
				    ARRAY_SIZE(imx585_sdr_regs), &ret);

	cci_write(sensor->cci, CCI_REG8(0x36ef), mode == IMX585M_HDR12_CCMP, &ret);
	cci_write(sensor->cci, CCI_REG8(0x3019), 1, &ret); /* mono binning */
	cci_write(sensor->cci, IMX585_REG_ADDMODE, bin, &ret);
	cci_write(sensor->cci, CCI_REG8(0x30d5), bin ? 2 : 4, &ret);
	cci_update_bits(sensor->cci, IMX585_REG_WINMODE, IMX585_REG_WINMODE_MASK, 4, &ret);
	cci_write(sensor->cci, IMX585_REG_PIX_HST, crop->left, &ret);
	cci_write(sensor->cci, IMX585_REG_PIX_HWIDTH, crop->width, &ret);
	cci_write(sensor->cci, IMX585_REG_PIX_VST, crop->top - 20, &ret);
	cci_write(sensor->cci, IMX585_REG_PIX_VWIDTH, crop->height, &ret);
	cci_write(sensor->cci, IMX585_REG_ADBIT, ten || bin ? 0 : 2, &ret);
	cci_write(sensor->cci, IMX585_REG_MDBIT,
		  mode == IMX585M_HDR16 ? 3 : !ten, &ret);
	if (ten) {
		cci_write(sensor->cci, CCI_REG8(0x3930), 0x66, &ret);
		cci_write(sensor->cci, CCI_REG8(0x3931), 0, &ret);
	}
	/* External sync also requires the appropriate module XMASTER strap. */
	cci_write(sensor->cci, CCI_REG8(0x30ce), sensor->sync == 1, &ret);
	cci_write(sensor->cci, IMX585_REG_XXS_DRV,
		  sensor->sync == 2 ? 0x0f : sensor->sync == 1 ? 3 : 0, &ret);
	cci_write(sensor->cci, IMX585_REG_XXS_OUTSEL,
		  sensor->sync == 2 ? 0 : sensor->sync == 1 ? 8 : 10, &ret);

	return ret;
}

static int imx585_enable_streams(struct v4l2_subdev *sd,
				   struct v4l2_subdev_state *state, u32 pad,
				   u64 mask)
{
	struct i2c_client *client = v4l2_get_subdevdata(sd);
	struct imx585 *sensor = to_imx585(sd);
	const struct v4l2_rect *crop;
	int ret;

	ret = pm_runtime_resume_and_get(&client->dev);
	if (ret < 0)
		return ret;

	ret = imx585_write_common(sensor);
	if (ret)
		goto err_rpm_put;

	crop = v4l2_subdev_state_get_crop(state, pad);
	ret = imx585_program_window(sensor, crop);
	if (ret) {
		dev_err(&client->dev, "%s failed to set mode\n", __func__);
		goto err_rpm_put;
	}

	ret = __v4l2_ctrl_handler_setup(sensor->sd.ctrl_handler);
	if (ret) {
		dev_err(&client->dev, "%s failed to apply user values\n",
			__func__);
		goto err_rpm_put;
	}

	cci_write(sensor->cci, IMX585_REG_MODE_SELECT,
		  IMX585_MODE_STREAMING, &ret);
	usleep_range(IMX585_STREAM_DELAY_US, IMX585_STREAM_DELAY_US +
		     IMX585_STREAM_DELAY_RANGE_US);
	if (sensor->sync != 2)
		cci_write(sensor->cci, IMX585_REG_XMSTA, 0x00, &ret);

	if (ret) {
		dev_err(&client->dev, "%s failed to start streaming\n",
			__func__);
		goto err_rpm_put;
	}

	__v4l2_ctrl_grab(sensor->link_freq, true);
	__v4l2_ctrl_grab(sensor->mode, true);
	return 0;

err_rpm_put:
	pm_runtime_put(&client->dev);

	return ret;
}

static int imx585_disable_streams(struct v4l2_subdev *sd,
				    struct v4l2_subdev_state *state,
				    u32 pad, u64 mask)
{
	struct i2c_client *client = v4l2_get_subdevdata(sd);
	struct imx585 *sensor = to_imx585(sd);
	int ret = 0;

	/* Master mode disable */
	cci_write(sensor->cci, IMX585_REG_XMSTA, 0x01, &ret);
	/* Standby */
	cci_write(sensor->cci, IMX585_REG_MODE_SELECT,
		  IMX585_MODE_STANDBY, &ret);
	if (ret)
		dev_err(&client->dev, "%s failed to stop stream\n", __func__);

	__v4l2_ctrl_grab(sensor->link_freq, false);
	__v4l2_ctrl_grab(sensor->mode, false);

	if (ret) {
		/* A disconnected sensor cannot acknowledge standby. If it was
		 * suspended, release the framework stream state for a later retry.
		 */
		pm_runtime_put_sync_suspend(&client->dev);
		if (pm_runtime_status_suspended(&client->dev))
			return 0;
	} else {
		pm_runtime_put(&client->dev);
	}

	return ret;
}

static int imx585_power_on(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct imx585 *sensor = to_imx585(sd);
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(imx585_supply_name),
				    sensor->supplies);
	if (ret) {
		dev_err(&client->dev, "%s: failed to enable regulators\n",
			__func__);
		return ret;
	}

	fsleep(1); /* Tlow > 500ns */

	gpiod_set_value_cansleep(sensor->reset_gpio, 0);

	fsleep(1); /* T3 > 1us */

	ret = clk_prepare_enable(sensor->xclk);
	if (ret) {
		dev_err(&client->dev, "%s: failed to enable clock\n",
			__func__);
		goto reg_off;
	}

	fsleep(20); /* T4 > 20us */

	/* Keep I2C errors out of runtime resume. A missing ACK must not
	 * latch a PM error and prevent a later user-requested recovery.
	 */
	return 0;

reg_off:
	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(imx585_supply_name),
			       sensor->supplies);

	return ret;
}

static int imx585_power_off(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct imx585 *sensor = to_imx585(sd);

	clk_disable_unprepare(sensor->xclk);
	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(imx585_supply_name),
			       sensor->supplies);

	return 0;
}

static int imx585_identify_model(struct imx585 *sensor)
{
	struct device *dev = sensor->sd.dev;
	u64 id = 0, mono = 0;
	int ret = 0;

	cci_write(sensor->cci, IMX585_REG_MODE_SELECT, 0, &ret);
	fsleep(IMX585_MODULE_ID_DELAY);
	cci_read(sensor->cci, IMX585_REG_CHIP_ID, &id, &ret);
	cci_read(sensor->cci, IMX585_REG_MONOCHROME, &mono, &ret);
	cci_write(sensor->cci, IMX585_REG_MODE_SELECT, IMX585_MODE_STANDBY, &ret);
	if (ret)
		return ret;
	if ((id & GENMASK(9, 0)) != IMX585_CHIP_ID ||
	    !(mono & IMX585_TYPE))
		return dev_err_probe(dev, -ENODEV, "expected a monochrome IMX585\n");

	return 0;
}

/* Power transitions are owned by runtime PM. Keep the cached pad layout
 * and controls so stream-on can replay them after a camera-link fault.
 */
static int imx585_reinitialize(struct imx585 *sensor)
{
	struct device *dev = sensor->sd.dev;
	int ret;

	if (v4l2_subdev_is_streaming(&sensor->sd))
		return -EBUSY;

	ret = pm_runtime_resume_and_get(dev);
	if (ret < 0)
		return ret;

	if (sensor->reset_gpio) {
		gpiod_set_value_cansleep(sensor->reset_gpio, 1);
		usleep_range(1000, 1500);
		gpiod_set_value_cansleep(sensor->reset_gpio, 0);
		usleep_range(1000, 1500);
	}

	ret = imx585_identify_model(sensor);
	pm_runtime_put_sync(dev);

	return ret;
}

static const struct v4l2_ctrl_config imx585_reset_ctrl = {
	.ops = &imx585_ctrl_ops,
	.id = IMX585M_CID_REINITIALIZE,
	.name = "Reinitialize Sensor",
	.type = V4L2_CTRL_TYPE_BUTTON,
	.flags = V4L2_CTRL_FLAG_WRITE_ONLY | V4L2_CTRL_FLAG_EXECUTE_ON_WRITE,
};

static const struct v4l2_subdev_video_ops imx585_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops imx585_pad_ops = {
	.enum_mbus_code = imx585_enum_mbus_code,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = imx585_set_fmt,
	.set_selection = imx585_set_selection,
	.get_selection = imx585_get_selection,
	.enum_frame_size = imx585_enum_frame_size,
	.enable_streams = imx585_enable_streams,
	.disable_streams = imx585_disable_streams,
};

static const struct v4l2_subdev_ops imx585_subdev_ops = {
	.video = &imx585_video_ops,
	.pad = &imx585_pad_ops,
};

static const struct v4l2_subdev_internal_ops imx585_internal_ops = {
	.init_state = imx585_init_state,
};

static int imx585_init_controls(struct imx585 *sensor)
{
	struct v4l2_ctrl_handler *ctrl_hdlr;
	struct i2c_client *client = v4l2_get_subdevdata(&sensor->sd);
	struct v4l2_fwnode_device_properties props;
	s32 hblank, max_hblank, vblank, max_vblank;
	u32 hmax;
	int ret;

	ret = v4l2_fwnode_device_parse(&client->dev, &props);
	if (ret < 0)
		return ret;

	ctrl_hdlr = &sensor->ctrl_handler;
	ret = v4l2_ctrl_handler_init(ctrl_hdlr, 25);
	if (ret)
		return ret;

	sensor->vmax = IMX585_DEFAULT_VMAX;

	/* PIXEL_RATE is fixed and read-only */
	v4l2_ctrl_new_std(ctrl_hdlr, &imx585_ctrl_ops, V4L2_CID_PIXEL_RATE,
			  IMX585_PIXEL_RATE,
			  IMX585_PIXEL_RATE, 1,
			  IMX585_PIXEL_RATE);

	sensor->link_freq =
		v4l2_ctrl_new_int_menu(ctrl_hdlr, &imx585_ctrl_ops,
				       V4L2_CID_LINK_FREQ,
				       __fls(sensor->link_freq_bitmap),
				       __ffs(sensor->link_freq_bitmap),
				       link_freqs);
	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		v4l2_ctrl_handler_free(ctrl_hdlr);
		return ret;
	}
	__v4l2_ctrl_modify_range(sensor->link_freq,
				 __ffs(sensor->link_freq_bitmap),
				 __fls(sensor->link_freq_bitmap),
				 ~(sensor->link_freq_bitmap),
				 __ffs(sensor->link_freq_bitmap));

	vblank = sensor->vmax - imx585_active.height;
	max_vblank = round_down(IMX585_VMAX_MAX, 2) - imx585_active.height;
	sensor->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &imx585_ctrl_ops,
					     V4L2_CID_VBLANK, vblank, max_vblank,
					     2, vblank);

	hmax = imx585_min_hmax(sensor);

	hblank = hmax * IMX585_PIX_PER_CLK -
					imx585_active.width;
	max_hblank = IMX585_HMAX_MAX * IMX585_PIX_PER_CLK -
		     imx585_active.width;
	sensor->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &imx585_ctrl_ops,
					     V4L2_CID_HBLANK, hblank, max_hblank,
					     IMX585_PIX_PER_CLK,
					     hblank);

	sensor->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &imx585_ctrl_ops,
					       V4L2_CID_EXPOSURE,
					       IMX585_EXPOSURE_MIN,
					       IMX585_DEFAULT_VMAX -
					       IMX585_SHR_MIN,
					       IMX585_EXPOSURE_STEP,
					       IMX585_EXPOSURE_DEFAULT);

	sensor->gain = v4l2_ctrl_new_std(ctrl_hdlr, &imx585_ctrl_ops,
					   V4L2_CID_ANALOGUE_GAIN, 0, 240, 1, 0);
	sensor->hcg = imx585_new_ctrl(sensor, IMX585M_CID_HCG, "High Conversion Gain", 0, 1, 0);
	imx585_new_ctrl(sensor, IMX585M_CID_BLACK_LEVEL, "Black Level Code", 0, 1023, 50);
	/*
	 * Default digital OB clamp to Off (1). With unisolated 3.3 V AVDD rails,
	 * per-frame OB feedback latches instantaneous rail ripple during top OB
	 * rows and turns it into multi-thousand-DN full-frame strobing at high gain.
	 */
	imx585_new_ctrl(sensor, IMX585M_CID_CLAMP, "Digital Clamp Mode", 0, 2, 1);
	imx585_new_ctrl(sensor, IMX585M_CID_PATTERN_WIDTH, "Test Pattern Width Code", 0, 3, 1);
	sensor->mode = v4l2_ctrl_new_custom(ctrl_hdlr, &imx585_mode_ctrl, NULL);
	v4l2_ctrl_new_custom(ctrl_hdlr, &imx585_reset_ctrl, NULL);
	for (unsigned int i = 0; i < ARRAY_SIZE(imx585_hdr_controls); i++) {
		const struct imx585_reg_ctrl *c = &imx585_hdr_controls[i];

		sensor->ext[i] = imx585_new_ctrl(sensor, IMX585M_CID_HDR_GAIN + i,
						 c->name, c->min, c->max, c->def);
		if (sensor->ext[i])
			v4l2_ctrl_activate(sensor->ext[i], false);
	}
	imx585_new_ctrl(sensor, IMX585M_CID_LANES, "CSI-2 Data Lanes",
			sensor->lane_mode + 1, sensor->lane_mode + 1, sensor->lane_mode + 1);
	imx585_new_ctrl(sensor, IMX585M_CID_SYNC, "Synchronization Mode",
			sensor->sync, sensor->sync, sensor->sync);

	v4l2_ctrl_new_std(ctrl_hdlr, &imx585_ctrl_ops, V4L2_CID_HFLIP,
			  0, 1, 1, 0);
	v4l2_ctrl_new_std(ctrl_hdlr, &imx585_ctrl_ops, V4L2_CID_VFLIP,
			  0, 1, 1, 0);

	v4l2_ctrl_new_std_menu_items(ctrl_hdlr, &imx585_ctrl_ops,
				     V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(imx585_tpg_menu) - 1, 0, 0,
				     imx585_tpg_menu);

	v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &imx585_ctrl_ops, &props);

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		dev_err(&client->dev, "%s control init failed (%d)\n",
			__func__, ret);
		v4l2_ctrl_handler_free(ctrl_hdlr);
		return ret;
	}

	sensor->sd.ctrl_handler = ctrl_hdlr;

	return 0;
}

static int imx585_check_hwcfg(struct device *dev, struct imx585 *sensor)
{
	struct fwnode_handle *endpoint;
	struct v4l2_fwnode_endpoint ep_cfg = {
		.bus_type = V4L2_MBUS_CSI2_DPHY
	};
	int ret = -EINVAL;

	endpoint = fwnode_graph_get_endpoint_by_id(dev_fwnode(dev), 0, 0, 0);
	if (!endpoint) {
		dev_err(dev, "endpoint node not found\n");
		return -EINVAL;
	}

	if (v4l2_fwnode_endpoint_alloc_parse(endpoint, &ep_cfg)) {
		dev_err(dev, "could not parse endpoint\n");
		goto error_out;
	}

	switch (ep_cfg.bus.mipi_csi2.num_data_lanes) {
	case 2:
		sensor->lane_mode = IMX585_LANEMODE_2L;
		break;
	case 4:
		sensor->lane_mode = IMX585_LANEMODE_4L;
		break;
	default:
		dev_err(dev,
			"only 2 or 4 CSI2 data lanes are currently supported\n");
		goto error_out;
	}

	ret = v4l2_link_freq_to_bitmap(dev, ep_cfg.link_frequencies,
				       ep_cfg.nr_of_link_frequencies,
				       link_freqs, ARRAY_SIZE(link_freqs),
				       &sensor->link_freq_bitmap);

error_out:
	v4l2_fwnode_endpoint_free(&ep_cfg);
	fwnode_handle_put(endpoint);

	return ret;
}

static int imx585_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct imx585 *sensor;
	int ret, i;

	sensor = devm_kzalloc(&client->dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;

	v4l2_i2c_subdev_init(&sensor->sd, client, &imx585_subdev_ops);

	sensor->cci = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(sensor->cci))
		return dev_err_probe(dev, PTR_ERR(sensor->cci),
				     "failed to init CCI\n");

	ret = imx585_check_hwcfg(dev, sensor);
	if (ret)
		return ret;
	if (device_property_present(dev, "sony,sync-mode")) {
		static const char * const names[] = {
			"internal-leader", "internal-follower", "external",
		};
		const char *role;

		if (device_property_read_string(dev, "sony,sync-mode", &role))
			return -EINVAL;
		ret = match_string(names, ARRAY_SIZE(names), role);
		if (ret < 0)
			return dev_err_probe(dev, ret, "unknown synchronization mode\n");
		sensor->sync = ret;
	}

	sensor->xclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(sensor->xclk))
		return dev_err_probe(dev, PTR_ERR(sensor->xclk),
				     "failed to get xclk\n");

	sensor->xclk_freq = clk_get_rate(sensor->xclk);

	for (i = 0; i < ARRAY_SIZE(imx585_inck_table); ++i) {
		if (imx585_inck_table[i].xclk_hz == sensor->xclk_freq) {
			sensor->inck_sel_val = imx585_inck_table[i].inck_sel;
			break;
		}
	}

	if (i == ARRAY_SIZE(imx585_inck_table))
		return dev_err_probe(dev, -EINVAL,
				     "unsupported XCLK rate %u Hz\n",
				     sensor->xclk_freq);

	for (i = 0; i < ARRAY_SIZE(imx585_supply_name); i++)
		sensor->supplies[i].supply = imx585_supply_name[i];

	ret = devm_regulator_bulk_get(&client->dev,
				      ARRAY_SIZE(imx585_supply_name),
				      sensor->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	sensor->reset_gpio = devm_gpiod_get_optional(dev, "reset",
						       GPIOD_OUT_HIGH);
	if (IS_ERR(sensor->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(sensor->reset_gpio),
				     "failed to get reset GPIO\n");

	ret = imx585_power_on(dev);
	if (ret)
		return ret;

	ret = imx585_identify_model(sensor);
	if (ret)
		goto error_power_off;

	v4l2_i2c_subdev_set_name(&sensor->sd, client, "imx585",
				 NULL);

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);

	ret = imx585_init_controls(sensor);
	if (ret)
		goto error_pm_runtime;

	sensor->sd.internal_ops = &imx585_internal_ops;
	sensor->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sensor->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;

	sensor->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&sensor->sd.entity, 1, &sensor->pad);
	if (ret) {
		dev_err_probe(dev, ret, "failed to init entity pads\n");
		goto error_handler_free;
	}

	sensor->sd.state_lock = sensor->ctrl_handler.lock;
	ret = v4l2_subdev_init_finalize(&sensor->sd);
	if (ret < 0) {
		dev_err_probe(dev, ret, "subdev init error\n");
		goto error_media_entity;
	}

	ret = v4l2_async_register_subdev_sensor(&sensor->sd);
	if (ret < 0) {
		dev_err_probe(dev, ret,
			      "failed to register sensor sub-device\n");
		goto error_subdev_cleanup;
	}

	pm_runtime_idle(dev);

	return 0;

error_subdev_cleanup:
	v4l2_subdev_cleanup(&sensor->sd);

error_media_entity:
	media_entity_cleanup(&sensor->sd.entity);

error_handler_free:
	v4l2_ctrl_handler_free(sensor->sd.ctrl_handler);

error_pm_runtime:
	pm_runtime_disable(&client->dev);
	pm_runtime_set_suspended(&client->dev);

error_power_off:
	imx585_power_off(&client->dev);

	return ret;
}

static void imx585_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct imx585 *sensor = to_imx585(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sensor->sd.ctrl_handler);

	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		imx585_power_off(&client->dev);
	pm_runtime_set_suspended(&client->dev);
}

static const struct dev_pm_ops imx585_pm_ops = {
	SET_RUNTIME_PM_OPS(imx585_power_off, imx585_power_on, NULL)
};

static const struct of_device_id imx585_of_match[] = {
	{ .compatible = "rawcam,imx585m" },
	{ }
};

MODULE_DEVICE_TABLE(of, imx585_of_match);

static struct i2c_driver imx585_i2c_driver = {
	.driver = {
		.name = "imx585m",
		.of_match_table = imx585_of_match,
		.pm = pm_ptr(&imx585_pm_ops),
	},
	.probe = imx585_probe,
	.remove = imx585_remove,
};

module_i2c_driver(imx585_i2c_driver);

MODULE_AUTHOR("Will Whang <will@willwhang.com>");
MODULE_AUTHOR("Tetsuya NOMURA <tetsuya.nomura@soho-enterprise.com>");
MODULE_AUTHOR("Jai Luthra <jai.luthra@ideasonboard.com>");
MODULE_DESCRIPTION("Sony IMX585 monochrome CSI-2 sensor");
MODULE_LICENSE("GPL");
