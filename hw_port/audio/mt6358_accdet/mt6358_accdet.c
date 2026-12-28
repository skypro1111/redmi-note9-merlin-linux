// SPDX-License-Identifier: GPL-2.0
/*
 * MT6358 accessory detection for the Xiaomi Redmi Note 9 (merlin, MT6768):
 * headset jack plug and unplug, cable type (3 or 4 pole), three buttons.
 *
 * This is a port of the vendor driver
 *   drivers/misc/mediatek/accdet/mt6358/accdet.c      ("V:" = line there)
 *   drivers/misc/mediatek/accdet/mt6358/reg_accdet.h  ("R:" = line there)
 * and only of the branch that merlin_defconfig builds:
 *   CONFIG_ACCDET_EINT_IRQ + CONFIG_ACCDET_SUPPORT_EINT0 (plug detection on
 *   the PMIC pin HP_EINT), software mode (HW_MODE_SUPPORT is commented out,
 *   V:96), three keys, no moisture detection (the stock device tree has no
 *   "moisture-water-r", so water_r = 0, V:1881-1885).
 * Left out: EINT1, both EINTs, AP GPIO EINT, high level polarity, moisture,
 * four keys, the char device, the "h2w" switch class, suspend and resume.
 *
 * Mainline has no MFD cell and no device tree node for the MT6358 accdet
 * block. The driver therefore works in two ways:
 *  - a top level node "mediatek,mt6358-accdet" (see mt6358-accdet.dtsi), or
 *  - no node at all: the module creates its own platform device and uses the
 *    values of the stock device tree, which are built in as defaults.
 * In both cases the PMIC regmap and interrupt domain are taken from the
 * mt6397 MFD core device.
 *
 * Events go to a plain input device: SW_HEADPHONE_INSERT,
 * SW_MICROPHONE_INSERT, KEY_PLAYPAUSE, KEY_VOLUMEUP, KEY_VOLUMEDOWN.
 *
 * NOT TESTED ON HARDWARE. It was compiled against the running kernel only.
 */

#include <linux/bitops.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/iio/consumer.h>
#include <linux/iio/iio.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/irqdomain.h>
#include <linux/mfd/mt6358/core.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/workqueue.h>

#define DRV_NAME "mt6358-accdet"

/* Registers, R:25-88. The values are the same as in mainline mt6358.h. */
#define AUD_TOP_CKPDN_CON0	0x220c	/* R:38 */
#define AUD_TOP_RST_CON0	0x2220	/* R:39 */
#define AUD_TOP_INT_CON0	0x2228	/* R:40 */
#define AUD_TOP_INT_MASK_CON0	0x222e	/* R:44 */
#define AUD_TOP_INT_STATUS0	0x2234	/* R:47 */
#define AUDENC_ANA_CON6		0x2394	/* R:51 */
#define AUDENC_ANA_CON9		0x239a	/* R:53 */
#define AUDENC_ANA_CON10	0x239c	/* R:55 */
#define AUDENC_ANA_CON11	0x239e	/* R:57 */
#define ACCDET_RSV		0x2508	/* R:60 */
#define ACCDET_CTRL		0x250a	/* R:61 */
#define ACCDET_STATE_SWCTRL	0x250c	/* R:62 */
#define ACCDET_PWM_WIDTH	0x250e	/* R:63 */
#define ACCDET_PWM_THRESH	0x2510	/* R:64 */
#define ACCDET_EN_DELAY_NUM	0x2512	/* R:65 */
#define ACCDET_DEBOUNCE0	0x2514	/* R:66 */
#define ACCDET_DEBOUNCE1	0x2516	/* R:67 */
#define ACCDET_DEBOUNCE2	0x2518	/* R:68 */
#define ACCDET_DEBOUNCE3	0x251a	/* R:69 */
#define ACCDET_DEBOUNCE4	0x251c	/* R:70 */
#define ACCDET_DEFAULT_STATE_RG	0x251e	/* R:71 */
#define ACCDET_IRQ_STS		0x2520	/* R:72 */
#define ACCDET_CONTROL_RG	0x2522	/* R:73, "ACCDET_CON13" in mt6358.h */
#define ACCDET_STATE_RG		0x2524	/* R:74 */
#define ACCDET_EINT0_CTL	0x2526	/* R:75 */
#define ACCDET_HW_MODE_DFF	0x2538	/* R:84 */
#define ACCDET_EINT1_CUR_DEB	0x2540	/* R:88, last register of the block */

/* Bits */
#define RG_ACCDET_CK_PDN_B0		BIT(0)		/* R:93 */
#define RG_ACCDET_RST_B1		BIT(1)		/* R:96 */
#define RG_INT_STATUS_ACCDET_B5		BIT(5)		/* R:114 */
#define RG_INT_STATUS_ACCDET_EINT0_B6	BIT(6)		/* R:115 */
#define RG_AUDSPARE_FSTDSCHRG_ANALOG_DIR_EN BIT(5)	/* R:121 */
#define RG_AUDSPARE_FSTDSCHRG_IMPR_EN	BIT(6)		/* R:122 */
#define RG_AUD_MICBIAS1_LOWP_EN		BIT(2)		/* R:126 */
#define RG_AUDMICBIAS1_VREF_MASK	(0x7 << 4)	/* mt6358.h RG_AUDMICBIAS1VREF */
#define RG_ACCDET_MODE_ANA11_MODE1	0x0807		/* R:129 */
#define ACCDET_ENABLE_B0		BIT(0)		/* R:177 */
#define ACCDET_SEQ_INIT_EN_B1		BIT(1)		/* R:178 */
#define ACCDET_EINT0_EN_B2		BIT(2)		/* R:179 */
#define ACCDET_EINT0_PWM_IDLE_B11	BIT(11)		/* R:200 */
#define ACCDET_PWM_IDLE			(0x07 << 8)	/* R:205 */
#define ACCDET_EINT0_PWM_EN_B3		BIT(3)		/* R:207 */
#define ACCDET_PWM_EN			0x07		/* R:211 */
#define ACCDET_EINT0_IRQ_POL_B14	BIT(14)		/* R:238 */
#define ACCDET_EINT0_IRQ_CLR_B10	BIT(10)		/* R:242 */
#define ACCDET_IRQ_CLR_B8		BIT(8)		/* R:244 */
#define ACCDET_EINT0_IRQ_B2		BIT(2)		/* R:247 */
#define ACCDET_EINT_IRQ_B2_B3		(0x03 << 2)	/* R:248 */
#define ACCDET_IRQ_B0			BIT(0)		/* R:249 */
#define ACCDET_STATE_MEM_IN_OFFSET	6		/* R:262 */
#define ACCDET_STATE_AB_MASK		0x03		/* R:263 */
#define ACCDET_STATE_AB_00		0x00		/* R:264 */
#define ACCDET_STATE_AB_01		0x01		/* R:265 */
#define ACCDET_STATE_AB_11		0x03		/* R:267 */
#define ACCDET_EINT0_DEB_OUT_012	(0x01 << 3)	/* R:276 */
#define ACCDET_EINT0_DEB_IN_256		(0x0e << 3)	/* R:282 */
#define ACCDET_EINT0_DEB_CLR		(0x0f << 3)	/* R:285 */
#define ACCDET_EINT0_PWM_THRSH_MASK	(0x07 << 8)	/* R:286 */
#define ACCDET_EINT0_PWM_WIDTH_MASK	(0x03 << 12)	/* R:287 */
#define ACCDET_EINT0_PWM_THRSH		(0x06 << 8)	/* R:290 */
#define ACCDET_EINT0_PWM_WIDTH		(0x02 << 12)	/* R:292 */
#define ACCDET_HWMODE_SEL		BIT(2)		/* R:329 */
#define ACCDET_FAST_DISCAHRGE		BIT(4)		/* R:331 */

/* accdet.h */
#define NO_KEY	0x0
#define UP_KEY	0x01
#define MD_KEY	0x02
#define DW_KEY	0x04
#define HEADSET_MODE_1	1

enum { NO_DEVICE, HEADSET_MIC, HEADSET_NO_MIC };		/* accdet.h */
enum { PLUG_OUT, MIC_BIAS, HOOK_SWITCH };			/* accdet.h */
enum { EINT_PIN_PLUG_OUT, EINT_PIN_PLUG_IN };			/* V:84-85 */

#define MICBIAS_DISABLE_TIMER	(6 * HZ)			/* V:151 */
#define REGISTER_VAL(x)		((x) - 1)			/* V:77 */

static const char * const accdet_status_str[] = {		/* V:103 */
	"Plug_out", "Headset_plug_in", "Hook_switch",
};

static const char * const accdet_report_str[] = {		/* V:115 */
	"No_device", "Headset_mic", "Headset_no_mic",
};

/* Customisation. Defaults = stock device tree of the phone, node /accdet. */
struct accdet_cfg {
	u32 mic_vol;		/* accdet-mic-vol = <6>, MICBIAS1 2.6 V */
	u32 mic_mode;		/* accdet-mic-mode = <1>, ACC */
	u32 eint_pol;		/* headset-eint-level-pol = <8>, level low */
	u32 pwm_deb[8];		/* headset-mode-setting */
	u32 three_key[4];	/* headset-three-key-threshold, mV */
};

static const struct accdet_cfg accdet_cfg_stock = {
	.mic_vol = 6,
	.mic_mode = HEADSET_MODE_1,
	.eint_pol = IRQ_TYPE_LEVEL_LOW,
	/* pwm_width pwm_thresh fall_delay rise_delay deb0 deb1 deb3 deb4 */
	.pwm_deb = { 0x500, 0x500, 0x1, 0x1f0, 0x800, 0x800, 0x20, 0x44 },
	/* unused, mid, up, down */
	.three_key = { 0, 80, 220, 400 },
};

struct mt6358_accdet {
	struct device *dev;
	struct device *pmic_dev;
	struct regmap *regmap;
	struct irq_domain *domain;
	struct input_dev *input;
	struct device *adc_dev;		/* reference on the IIO device */
	struct iio_channel adc;
	struct accdet_cfg cfg;
	int irq_accdet, irq_eint0;
	bool irq_accdet_on, irq_eint0_on;

	struct workqueue_struct *wq;
	struct work_struct accdet_work;
	struct work_struct eint_work;
	struct delayed_work dis_micbias_work;

	struct mutex sync_lock;		/* accdet_eint_irq_sync_mutex, V:165 */
	bool eint_accdet_sync_flag;
	u32 cur_eint_state;
	u32 accdet_status;
	u32 cable_type;
	u32 cur_key;
	u32 cali_voltage;
	u32 button_press_debounce;

	/* register values found at probe, put back at remove */
	u32 saved_control_rg, saved_ana6, saved_ana10, saved_ana11;
	u32 control_rg_after_reset;

	unsigned long n_irq_accdet, n_irq_eint, n_key, n_adc_err;
	u32 last_key, last_key_mv, last_ab;
	struct dentry *dbg;
};

/* Efuse offset of the accdet ADC channel in mV. The vendor reads it from the
 * PMIC efuse (V:766-770); mainline has no efuse reader for the MT6358, so it
 * is a parameter. The value is at most +-64 mV.
 */
static int auxadc_offset_mv;
module_param(auxadc_offset_mv, int, 0644);
MODULE_PARM_DESC(auxadc_offset_mv, "offset subtracted from the accdet ADC reading (mV)");

static u32 pmic_read(struct mt6358_accdet *a, u32 addr)
{
	u32 val = 0;

	regmap_read(a->regmap, addr, &val);
	return val;
}

static void pmic_write(struct mt6358_accdet *a, u32 addr, u32 val)
{
	regmap_write(a->regmap, addr, val);
}

/* V:736-754. The vendor reads AUXADC_LIST_ACCDET; here it is the IIO channel
 * "acc_det" of the mainline mt6359-auxadc driver (already scaled to mV).
 */
static u32 accdet_get_auxadc(struct mt6358_accdet *a)
{
	int vol = 0, ret;

	ret = iio_read_channel_processed(&a->adc, &vol);
	if (ret < 0) {
		a->n_adc_err++;
		dev_warn(a->dev, "accdet ADC read failed: %d\n", ret);
		return 0;
	}
	if (vol < auxadc_offset_mv)
		return 0;
	return vol - auxadc_offset_mv;
}

/* V:875-886 */
static u32 key_check(struct mt6358_accdet *a, u32 v)
{
	u32 mid = a->cfg.three_key[1], up = a->cfg.three_key[2];
	u32 down = a->cfg.three_key[3];

	if (v < down && v >= up)
		return DW_KEY;
	if (v < up && v >= mid)
		return UP_KEY;
	if (v < mid)
		return MD_KEY;
	return NO_KEY;
}

/* V:889-913. The vendor sends BTN_1 for "up" and BTN_2 for "down"; the usual
 * mainline codes are used here instead.
 */
static void send_key_event(struct mt6358_accdet *a, u32 keycode, u32 flag)
{
	unsigned int code;

	switch (keycode) {
	case DW_KEY:
		code = KEY_VOLUMEDOWN;
		break;
	case UP_KEY:
		code = KEY_VOLUMEUP;
		break;
	case MD_KEY:
		code = KEY_PLAYPAUSE;
		break;
	default:
		return;
	}
	input_report_key(a->input, code, flag);
	input_sync(a->input);
	if (flag) {
		a->n_key++;
		a->last_key = keycode;
		a->last_key_mv = a->cali_voltage;
	}
	dev_info(a->dev, "key 0x%x %s (%u mV)\n", keycode,
		 flag ? "down" : "up", a->cali_voltage);
}

/* V:915-962 */
static void send_accdet_status_event(struct mt6358_accdet *a, u32 cable_type,
				     u32 status)
{
	switch (cable_type) {
	case HEADSET_NO_MIC:
		input_report_switch(a->input, SW_HEADPHONE_INSERT, status);
		if (status == 0)
			input_report_switch(a->input, SW_MICROPHONE_INSERT, 0);
		input_sync(a->input);
		dev_info(a->dev, "headphones (3 pole) %s\n",
			 status ? "plugged" : "unplugged");
		break;
	case HEADSET_MIC:
		/* The vendor reports only the microphone switch on plug in
		 * (V:943); Android treats that as a headset. A plain Linux
		 * user space expects both switches, so both are set.
		 */
		input_report_switch(a->input, SW_HEADPHONE_INSERT, status);
		input_report_switch(a->input, SW_MICROPHONE_INSERT, status);
		input_sync(a->input);
		dev_info(a->dev, "headset (4 pole) %s\n",
			 status ? "plugged" : "unplugged");
		break;
	default:
		break;
	}
}

/* V:981-1012 */
static void multi_key_detection(struct mt6358_accdet *a, u32 cur_ab)
{
	bool irq_bit;

	if (cur_ab == ACCDET_STATE_AB_00)
		a->cur_key = key_check(a, a->cali_voltage);

	/* wait for a plug out interrupt that may be on its way (V:990-994) */
	msleep(10);

	irq_bit = !(pmic_read(a, ACCDET_IRQ_STS) & ACCDET_EINT_IRQ_B2_B3);
	if (irq_bit && a->cur_eint_state == EINT_PIN_PLUG_IN) {
		send_key_event(a, a->cur_key, !cur_ab);
	} else {
		dev_info(a->dev, "key 0x%x dropped: plug out in progress\n",
			 a->cur_key);
		a->cur_key = NO_KEY;
	}

	if (cur_ab)
		a->cur_key = NO_KEY;
}

/* Wait until a status bit of ACCDET_IRQ_STS has gone. The vendor polls for
 * 400 us (ACCDET_TIME_OUT, V:1027-1029); a pwrap read takes about that long
 * here, so the limit is 2 ms.
 */
static void accdet_wait_sts_clear(struct mt6358_accdet *a, u32 bit)
{
	u32 val;

	regmap_read_poll_timeout(a->regmap, ACCDET_IRQ_STS, val,
				 !(val & bit), 100, 2000);
}

/* V:1015-1021 */
static void clear_accdet_int(struct mt6358_accdet *a)
{
	pmic_write(a, ACCDET_IRQ_STS,
		   pmic_read(a, ACCDET_IRQ_STS) | ACCDET_IRQ_CLR_B8);
}

/* V:1023-1034 */
static void clear_accdet_int_check(struct mt6358_accdet *a)
{
	accdet_wait_sts_clear(a, ACCDET_IRQ_B0);
	pmic_write(a, ACCDET_IRQ_STS,
		   pmic_read(a, ACCDET_IRQ_STS) & ~ACCDET_IRQ_CLR_B8);
	pmic_write(a, AUD_TOP_INT_STATUS0, RG_INT_STATUS_ACCDET_B5);
}

/* V:1037-1050, EINT0 only */
static void clear_accdet_eint(struct mt6358_accdet *a)
{
	pmic_write(a, ACCDET_IRQ_STS,
		   pmic_read(a, ACCDET_IRQ_STS) | ACCDET_EINT0_IRQ_CLR_B10);
}

/* V:1052-1063, EINT0 only */
static void clear_accdet_eint_check(struct mt6358_accdet *a)
{
	accdet_wait_sts_clear(a, ACCDET_EINT0_IRQ_B2);
	pmic_write(a, ACCDET_IRQ_STS,
		   pmic_read(a, ACCDET_IRQ_STS) & ~ACCDET_EINT0_IRQ_CLR_B10);
	pmic_write(a, AUD_TOP_INT_STATUS0, RG_INT_STATUS_ACCDET_EINT0_B6);
}

/* V:1081-1092, EINT0 only */
static void eint_debounce_set(struct mt6358_accdet *a, u32 debounce)
{
	pmic_write(a, ACCDET_EINT0_CTL,
		   pmic_read(a, ACCDET_EINT0_CTL) & ~ACCDET_EINT0_DEB_CLR);
	pmic_write(a, ACCDET_EINT0_CTL,
		   pmic_read(a, ACCDET_EINT0_CTL) | debounce);
}

/* V:1124-1143, EINT0 and level low only (accdet_eint_type = LEVEL_LOW, V:192).
 * After a plug in the interrupt is turned to fire on plug out and back.
 */
static void eint_polarity_reverse(struct mt6358_accdet *a)
{
	u32 val = pmic_read(a, ACCDET_IRQ_STS);

	if (a->cur_eint_state == EINT_PIN_PLUG_OUT)
		pmic_write(a, ACCDET_IRQ_STS, val | ACCDET_EINT0_IRQ_POL_B14);
	else
		pmic_write(a, ACCDET_IRQ_STS, val & ~ACCDET_EINT0_IRQ_POL_B14);
}

/* V:1166-1178 */
static void enable_accdet(struct mt6358_accdet *a, u32 state_swctrl)
{
	pmic_write(a, ACCDET_STATE_SWCTRL,
		   pmic_read(a, ACCDET_STATE_SWCTRL) | state_swctrl);
	pmic_write(a, ACCDET_CTRL, pmic_read(a, ACCDET_CTRL) | ACCDET_ENABLE_B0);
}

/* V:1180-1200 */
static void disable_accdet(struct mt6358_accdet *a)
{
	clear_accdet_int(a);
	udelay(200);
	mutex_lock(&a->sync_lock);
	clear_accdet_int_check(a);
	mutex_unlock(&a->sync_lock);

	pmic_write(a, ACCDET_CTRL,
		   pmic_read(a, ACCDET_CTRL) & ~ACCDET_ENABLE_B0);
	/* clear the accdet PWM enable to avoid leakage */
	pmic_write(a, ACCDET_STATE_SWCTRL,
		   pmic_read(a, ACCDET_STATE_SWCTRL) & ~ACCDET_PWM_EN);
}

/* V:1202-1217 */
static void headset_plug_out(struct mt6358_accdet *a)
{
	send_accdet_status_event(a, a->cable_type, 0);
	a->accdet_status = PLUG_OUT;
	a->cable_type = NO_DEVICE;

	if (a->cur_key != NO_KEY) {
		send_key_event(a, a->cur_key, 0);
		a->cur_key = NO_KEY;
	}
}

/* V:1228-1239. Six seconds after a plug in: a 3 pole plug has no microphone,
 * so the accdet unit (and with it the pulsed MICBIAS1) is switched off.
 */
static void dis_micbias_work_callback(struct work_struct *work)
{
	struct mt6358_accdet *a = container_of(to_delayed_work(work),
					       struct mt6358_accdet,
					       dis_micbias_work);

	if (a->cable_type == HEADSET_NO_MIC) {
		pmic_write(a, ACCDET_STATE_SWCTRL,
			   pmic_read(a, ACCDET_STATE_SWCTRL) & ~ACCDET_PWM_IDLE);
		disable_accdet(a);
		dev_info(a->dev, "3 pole plug: accdet and MICBIAS1 off\n");
	}
}

/* V:1296-1320, the states that are used */
static void accdet_set_debounce(struct mt6358_accdet *a, u32 reg, u32 debounce)
{
	pmic_write(a, reg, debounce);
}

/* V:2236-2262 */
static void accdet_init(struct mt6358_accdet *a)
{
	const u32 *d = a->cfg.pwm_deb;

	/* set and clear the initial bit at every plug in */
	pmic_write(a, ACCDET_CTRL,
		   pmic_read(a, ACCDET_CTRL) | ACCDET_SEQ_INIT_EN_B1);
	usleep_range(2000, 2500);
	pmic_write(a, ACCDET_CTRL,
		   pmic_read(a, ACCDET_CTRL) & ~ACCDET_SEQ_INIT_EN_B1);
	usleep_range(1000, 1500);

	/* debounce times, in 1/32768 s */
	accdet_set_debounce(a, ACCDET_DEBOUNCE0, d[4]);
	accdet_set_debounce(a, ACCDET_DEBOUNCE1, d[5]);
	accdet_set_debounce(a, ACCDET_DEBOUNCE3, d[6]);
	accdet_set_debounce(a, ACCDET_DEBOUNCE4, d[7]);
}

/* V:1243-1294 */
static void eint_work_callback(struct work_struct *work)
{
	struct mt6358_accdet *a = container_of(work, struct mt6358_accdet,
					       eint_work);

	if (a->cur_eint_state == EINT_PIN_PLUG_IN) {
		mutex_lock(&a->sync_lock);
		a->eint_accdet_sync_flag = true;
		mutex_unlock(&a->sync_lock);

		accdet_init(a);

		/* PWM idle on, then start the unit */
		pmic_write(a, ACCDET_STATE_SWCTRL,
			   pmic_read(a, ACCDET_STATE_SWCTRL) | ACCDET_PWM_IDLE);
		enable_accdet(a, ACCDET_EINT0_PWM_IDLE_B11 | ACCDET_PWM_EN);
	} else {
		mutex_lock(&a->sync_lock);
		a->eint_accdet_sync_flag = false;
		mutex_unlock(&a->sync_lock);
		cancel_delayed_work_sync(&a->dis_micbias_work);

		pmic_write(a, ACCDET_STATE_SWCTRL,
			   pmic_read(a, ACCDET_STATE_SWCTRL) & ~ACCDET_PWM_IDLE);
		disable_accdet(a);
		headset_plug_out(a);
	}
}

/* V:1322-1465. A and B are the two comparator outputs of the microphone
 * line: 11 = open, 01 = microphone present, 00 = shorted (3 pole plug, or a
 * button pressed on a 4 pole headset).
 */
static void check_cable_type(struct mt6358_accdet *a)
{
	u32 cur_ab, pre_status = a->accdet_status;

	cur_ab = pmic_read(a, ACCDET_STATE_RG) >> ACCDET_STATE_MEM_IN_OFFSET;
	cur_ab &= ACCDET_STATE_AB_MASK;
	a->last_ab = cur_ab;

	mutex_lock(&a->sync_lock);
	if (!a->eint_accdet_sync_flag) {
		/* the plug is already out, V: "headset has been plug-out" */
		if (a->accdet_status == PLUG_OUT &&
		    cur_ab == ACCDET_STATE_AB_01) {
			/* the vendor sets this debounce outside the lock
			 * whether plugged or not (V:1375)
			 */
			accdet_set_debounce(a, ACCDET_DEBOUNCE0,
					    a->button_press_debounce);
		}
		mutex_unlock(&a->sync_lock);
		return;
	}

	switch (a->accdet_status) {
	case PLUG_OUT:
		if (cur_ab == ACCDET_STATE_AB_00) {
			a->cable_type = HEADSET_NO_MIC;
			a->accdet_status = HOOK_SWITCH;
		} else if (cur_ab == ACCDET_STATE_AB_01) {
			a->accdet_status = MIC_BIAS;
			a->cable_type = HEADSET_MIC;
			/* ABC=110 debounce = 30 ms */
			accdet_set_debounce(a, ACCDET_DEBOUNCE3,
					    a->cfg.pwm_deb[6] * 30);
			/* short hook switch debounce so that a quick key
			 * press is not missed
			 */
			accdet_set_debounce(a, ACCDET_DEBOUNCE0,
					    a->button_press_debounce);
		} else if (cur_ab == ACCDET_STATE_AB_11) {
			a->accdet_status = PLUG_OUT;
			a->cable_type = NO_DEVICE;
		}
		break;
	case MIC_BIAS:
		if (cur_ab == ACCDET_STATE_AB_00) {
			a->accdet_status = HOOK_SWITCH;
			multi_key_detection(a, cur_ab);
		} else if (cur_ab == ACCDET_STATE_AB_01) {
			a->accdet_status = MIC_BIAS;
			a->cable_type = HEADSET_MIC;
		} else if (cur_ab == ACCDET_STATE_AB_11) {
			/* no plug out event here: that comes from EINT0 */
			a->accdet_status = PLUG_OUT;
		}
		break;
	case HOOK_SWITCH:
		if (cur_ab == ACCDET_STATE_AB_01) {
			multi_key_detection(a, cur_ab);
			a->accdet_status = MIC_BIAS;
			a->cable_type = HEADSET_MIC;
		} else if (cur_ab == ACCDET_STATE_AB_11) {
			a->accdet_status = PLUG_OUT;
		}
		break;
	default:
		break;
	}
	mutex_unlock(&a->sync_lock);

	dev_dbg(a->dev, "AB=%u cable %s, state %s -> %s\n", cur_ab,
		accdet_report_str[a->cable_type], accdet_status_str[pre_status],
		accdet_status_str[a->accdet_status]);
}

/* V:1468-1488 */
static void accdet_work_callback(struct work_struct *work)
{
	struct mt6358_accdet *a = container_of(work, struct mt6358_accdet,
					       accdet_work);
	u32 pre_cable_type = a->cable_type;

	check_cable_type(a);

	mutex_lock(&a->sync_lock);
	if (a->eint_accdet_sync_flag && pre_cable_type != a->cable_type)
		send_accdet_status_event(a, a->cable_type, 1);
	mutex_unlock(&a->sync_lock);
}

/* V:1490-1504 */
static void accdet_queue_work(struct mt6358_accdet *a)
{
	/* read the microphone line now: a pressed button pulls it down */
	if (a->accdet_status == MIC_BIAS)
		a->cali_voltage = accdet_get_auxadc(a);

	queue_work(a->wq, &a->accdet_work);
}

/* V:1507-1535, EINT0 branch */
static void pmic_eint_queue_work(struct mt6358_accdet *a)
{
	if (a->cur_eint_state == EINT_PIN_PLUG_IN) {
		eint_debounce_set(a, ACCDET_EINT0_DEB_IN_256);
		accdet_set_debounce(a, ACCDET_DEBOUNCE3, a->cfg.pwm_deb[6]);
		a->cur_eint_state = EINT_PIN_PLUG_OUT;
	} else {
		eint_debounce_set(a, ACCDET_EINT0_DEB_OUT_012);
		a->cur_eint_state = EINT_PIN_PLUG_IN;
		mod_delayed_work(system_wq, &a->dis_micbias_work,
				 MICBIAS_DISABLE_TIMER);
	}
	queue_work(a->wq, &a->eint_work);
}

/* V:1662-1720 without the moisture branch (water_r = 0) */
static void accdet_irq_handle(struct mt6358_accdet *a)
{
	u32 irq_status = pmic_read(a, ACCDET_IRQ_STS);
	bool eint = (irq_status & ACCDET_EINT0_IRQ_B2) == ACCDET_EINT0_IRQ_B2;

	if ((irq_status & ACCDET_IRQ_B0) && !eint) {
		clear_accdet_int(a);
		accdet_queue_work(a);
		clear_accdet_int_check(a);
	} else if (eint) {
		eint_polarity_reverse(a);
		clear_accdet_eint(a);
		clear_accdet_eint_check(a);
		pmic_eint_queue_work(a);
	}
}

/* Both PMIC interrupts end in the same handler, as in the vendor driver
 * (V:1722-1733). They are nested interrupts of the PMIC thread, so this runs
 * in a thread and one at a time.
 */
static irqreturn_t accdet_irq_thread(int irq, void *data)
{
	struct mt6358_accdet *a = data;

	if (irq == a->irq_eint0)
		a->n_irq_eint++;
	else
		a->n_irq_accdet++;
	accdet_irq_handle(a);
	return IRQ_HANDLED;
}

/* V:2086-2234, software mode, EINT0, level low */
static void accdet_init_once(struct mt6358_accdet *a)
{
	const u32 *d = a->cfg.pwm_deb;
	u32 reg;

	/* reset the accdet unit (V:2091-2093) */
	regmap_update_bits(a->regmap, AUD_TOP_RST_CON0, RG_ACCDET_RST_B1,
			   RG_ACCDET_RST_B1);
	regmap_update_bits(a->regmap, AUD_TOP_RST_CON0, RG_ACCDET_RST_B1, 0);

	/* The mainline codec driver writes ACCDET_CONTROL_RG = 0x700e at its
	 * probe ("accdet s/w enable": comparator, threshold and MICBIAS1
	 * switched by software and on all the time). The vendor never writes
	 * this register (it is not in accdet.c at all), so it runs with the
	 * value after reset. ASSUMED: that value is 0 and the unit reset above
	 * restores it. If the register still holds something, it is cleared
	 * here: the only write of this driver without a vendor line.
	 */
	a->control_rg_after_reset = pmic_read(a, ACCDET_CONTROL_RG);
	if (a->control_rg_after_reset)
		pmic_write(a, ACCDET_CONTROL_RG, 0);

	/* PWM frequency, duty, rise and fall delay (V:2097-2100) */
	pmic_write(a, ACCDET_PWM_WIDTH, REGISTER_VAL(d[0]));
	pmic_write(a, ACCDET_PWM_THRESH, REGISTER_VAL(d[1]));
	pmic_write(a, ACCDET_EN_DELAY_NUM, d[2] << 15 | d[3]);

	/* MICBIAS1 voltage and low power mode (V:2103-2105) */
	reg = pmic_read(a, AUDENC_ANA_CON10);
	pmic_write(a, AUDENC_ANA_CON10,
		   reg | (a->cfg.mic_vol << 4) | RG_AUD_MICBIAS1_LOWP_EN);

	/* microphone mode 1 = ACC (V:2108-2112) */
	reg = pmic_read(a, AUDENC_ANA_CON11);
	pmic_write(a, AUDENC_ANA_CON11, reg | RG_ACCDET_MODE_ANA11_MODE1);

	/* analog fast discharge, for level low polarity (V:2130-2135) */
	reg = pmic_read(a, AUDENC_ANA_CON6);
	pmic_write(a, AUDENC_ANA_CON6, reg | RG_AUDSPARE_FSTDSCHRG_IMPR_EN |
		   RG_AUDSPARE_FSTDSCHRG_ANALOG_DIR_EN);

	/* software mode (V:2162-2164) */
	reg = pmic_read(a, ACCDET_HW_MODE_DFF);
	pmic_write(a, ACCDET_HW_MODE_DFF,
		   (reg & ~ACCDET_HWMODE_SEL) | ACCDET_FAST_DISCAHRGE);

	/* EINT0 PWM width and threshold, enable the EINT0 PWM (V:2170-2180) */
	reg = pmic_read(a, ACCDET_EINT0_CTL);
	reg &= ~(ACCDET_EINT0_PWM_THRSH_MASK | ACCDET_EINT0_PWM_WIDTH_MASK);
	pmic_write(a, ACCDET_EINT0_CTL, reg);
	reg = pmic_read(a, ACCDET_EINT0_CTL);
	pmic_write(a, ACCDET_EINT0_CTL,
		   reg | ACCDET_EINT0_PWM_THRSH | ACCDET_EINT0_PWM_WIDTH);

	reg = pmic_read(a, ACCDET_STATE_SWCTRL);
	pmic_write(a, ACCDET_STATE_SWCTRL,
		   reg | ACCDET_EINT0_PWM_EN_B3 | ACCDET_EINT0_PWM_IDLE_B11);

	/* open the EINT0 interrupt (V:2184, CONFIG_MTK_PMIC_WRAP_HAL=y) */
	pmic_write(a, ACCDET_CTRL,
		   pmic_read(a, ACCDET_CTRL) | ACCDET_EINT0_EN_B2);
}

static void accdet_hw_stop(struct mt6358_accdet *a)
{
	/* stop the unit, then put back what was found at probe */
	pmic_write(a, ACCDET_CTRL, 0);
	pmic_write(a, ACCDET_STATE_SWCTRL, 0);
	regmap_update_bits(a->regmap, AUD_TOP_RST_CON0, RG_ACCDET_RST_B1,
			   RG_ACCDET_RST_B1);
	regmap_update_bits(a->regmap, AUD_TOP_RST_CON0, RG_ACCDET_RST_B1, 0);
	pmic_write(a, ACCDET_CONTROL_RG, a->saved_control_rg);
	regmap_update_bits(a->regmap, AUDENC_ANA_CON10,
			   RG_AUDMICBIAS1_VREF_MASK | RG_AUD_MICBIAS1_LOWP_EN,
			   a->saved_ana10);
	regmap_update_bits(a->regmap, AUDENC_ANA_CON11,
			   RG_ACCDET_MODE_ANA11_MODE1, a->saved_ana11);
	regmap_update_bits(a->regmap, AUDENC_ANA_CON6,
			   RG_AUDSPARE_FSTDSCHRG_IMPR_EN |
			   RG_AUDSPARE_FSTDSCHRG_ANALOG_DIR_EN, a->saved_ana6);
}

/* debugfs: state and a read only register dump */
static int accdet_status_show(struct seq_file *s, void *unused)
{
	struct mt6358_accdet *a = s->private;

	seq_printf(s, "eint_state: %s\n",
		   a->cur_eint_state == EINT_PIN_PLUG_IN ? "plug_in" : "plug_out");
	seq_printf(s, "cable: %s\n", accdet_report_str[a->cable_type]);
	seq_printf(s, "fsm: %s\n", accdet_status_str[a->accdet_status]);
	seq_printf(s, "last_ab: %u\n", a->last_ab);
	seq_printf(s, "irq_eint0: %lu\n", a->n_irq_eint);
	seq_printf(s, "irq_accdet: %lu\n", a->n_irq_accdet);
	seq_printf(s, "keys: %lu\n", a->n_key);
	seq_printf(s, "last_key: 0x%x at %u mV\n", a->last_key, a->last_key_mv);
	seq_printf(s, "adc_errors: %lu\n", a->n_adc_err);
	seq_printf(s, "control_rg: 0x%04x at load, 0x%04x after reset\n",
		   a->saved_control_rg, a->control_rg_after_reset);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(accdet_status);

static int accdet_regs_show(struct seq_file *s, void *unused)
{
	static const u16 extra[] = {
		AUD_TOP_CKPDN_CON0, AUD_TOP_RST_CON0, AUD_TOP_INT_CON0,
		AUD_TOP_INT_MASK_CON0, AUD_TOP_INT_STATUS0, AUDENC_ANA_CON6,
		AUDENC_ANA_CON9, AUDENC_ANA_CON10, AUDENC_ANA_CON11,
	};
	struct mt6358_accdet *a = s->private;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(extra); i++)
		seq_printf(s, "%04x: %04x\n", extra[i], pmic_read(a, extra[i]));
	for (i = ACCDET_RSV; i <= ACCDET_EINT1_CUR_DEB; i += 2)
		seq_printf(s, "%04x: %04x\n", i, pmic_read(a, i));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(accdet_regs);

/* the microphone line voltage, read on request */
static int accdet_mic_mv_show(struct seq_file *s, void *unused)
{
	struct mt6358_accdet *a = s->private;

	seq_printf(s, "%u\n", accdet_get_auxadc(a));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(accdet_mic_mv);

static void accdet_get_dts_data(struct mt6358_accdet *a)
{
	struct device_node *np = a->dev->of_node;

	a->cfg = accdet_cfg_stock;
	if (!np)
		return;
	/* same property names as the vendor node (V:1903-1948) */
	of_property_read_u32(np, "accdet-mic-vol", &a->cfg.mic_vol);
	of_property_read_u32(np, "accdet-mic-mode", &a->cfg.mic_mode);
	of_property_read_u32(np, "headset-eint-level-pol", &a->cfg.eint_pol);
	of_property_read_u32_array(np, "headset-mode-setting", a->cfg.pwm_deb,
				   ARRAY_SIZE(a->cfg.pwm_deb));
	of_property_read_u32_array(np, "headset-three-key-threshold",
				   a->cfg.three_key,
				   ARRAY_SIZE(a->cfg.three_key));
}

/* Find the IIO channel "acc_det" of the PMIC ADC. With a device tree node
 * that has io-channels the normal consumer lookup is used; without one the
 * IIO device is looked up by the node of the ADC.
 */
static int accdet_get_adc(struct mt6358_accdet *a)
{
	struct device_node *np;
	struct iio_channel *ch;
	struct iio_dev *indio;
	struct device *d;
	int i;

	if (a->dev->of_node &&
	    of_property_present(a->dev->of_node, "io-channels")) {
		ch = devm_iio_channel_get(a->dev, "accdet");
		if (IS_ERR(ch))
			return PTR_ERR(ch);
		a->adc = *ch;
		return 0;
	}

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6358-auxadc");
	if (!np)
		return -ENODEV;
	d = bus_find_device_by_of_node(&iio_bus_type, np);
	of_node_put(np);
	if (!d)
		return -EPROBE_DEFER;
	if (!d->type || !d->type->name || strcmp(d->type->name, "iio_device")) {
		put_device(d);
		return -ENODEV;
	}
	indio = dev_to_iio_dev(d);
	for (i = 0; i < indio->num_channels; i++) {
		const char *n = indio->channels[i].datasheet_name;

		if (n && !strcmp(n, "acc_det")) {
			a->adc_dev = d;
			a->adc.indio_dev = indio;
			a->adc.channel = &indio->channels[i];
			return 0;
		}
	}
	put_device(d);
	return -ENODEV;
}

static int accdet_get_pmic(struct mt6358_accdet *a)
{
	struct platform_device *pmic_pdev;
	struct mt6397_chip *chip;
	struct device_node *np;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6358");
	if (!np)
		return -ENODEV;
	pmic_pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pmic_pdev)
		return -EPROBE_DEFER;
	chip = platform_get_drvdata(pmic_pdev);
	if (!chip || !chip->regmap || !chip->irq_domain) {
		put_device(&pmic_pdev->dev);
		return -EPROBE_DEFER;
	}
	a->pmic_dev = &pmic_pdev->dev;
	a->regmap = chip->regmap;
	a->domain = chip->irq_domain;
	return 0;
}

static int accdet_get_irq(struct mt6358_accdet *a, const char *name,
			  unsigned int hwirq)
{
	int irq;

	if (a->dev->of_node) {
		irq = platform_get_irq_byname_optional(to_platform_device(a->dev),
						       name);
		if (irq > 0)
			return irq;
	}
	irq = irq_create_mapping(a->domain, hwirq);
	return irq ? irq : -ENXIO;
}

/* Stop everything. With hw set, the PMIC registers are put back as well. */
static void accdet_stop(struct mt6358_accdet *a, bool hw)
{
	debugfs_remove_recursive(a->dbg);
	if (a->irq_eint0_on)
		free_irq(a->irq_eint0, a);
	if (a->irq_accdet_on)
		free_irq(a->irq_accdet, a);
	if (a->wq)
		destroy_workqueue(a->wq);
	cancel_delayed_work_sync(&a->dis_micbias_work);
	if (hw) {
		if (a->cable_type != NO_DEVICE)
			headset_plug_out(a);
		accdet_hw_stop(a);
	}
	if (a->adc_dev)
		put_device(a->adc_dev);
	if (a->pmic_dev)
		put_device(a->pmic_dev);
}

static int mt6358_accdet_probe(struct platform_device *pdev)
{
	struct mt6358_accdet *a;
	u32 ck;
	int ret;

	a = devm_kzalloc(&pdev->dev, sizeof(*a), GFP_KERNEL);
	if (!a)
		return -ENOMEM;
	a->dev = &pdev->dev;
	mutex_init(&a->sync_lock);
	INIT_WORK(&a->accdet_work, accdet_work_callback);
	INIT_WORK(&a->eint_work, eint_work_callback);
	INIT_DELAYED_WORK(&a->dis_micbias_work, dis_micbias_work_callback);
	platform_set_drvdata(pdev, a);

	accdet_get_dts_data(a);
	if (a->cfg.mic_mode != HEADSET_MODE_1 ||
	    a->cfg.eint_pol != IRQ_TYPE_LEVEL_LOW || a->cfg.mic_vol > 7) {
		dev_err(a->dev, "only mic mode 1 and level low polarity are ported\n");
		return -EINVAL;
	}
	/* for discharge (V:1957) */
	a->button_press_debounce = a->cfg.pwm_deb[4] >> 1;

	ret = accdet_get_pmic(a);
	if (ret)
		return ret;
	ret = accdet_get_adc(a);
	if (ret)
		goto err;

	a->input = devm_input_allocate_device(a->dev);
	if (!a->input) {
		ret = -ENOMEM;
		goto err;
	}
	a->input->name = "MT6358 Headset Jack";
	a->input->id.bustype = BUS_HOST;
	input_set_capability(a->input, EV_KEY, KEY_PLAYPAUSE);
	input_set_capability(a->input, EV_KEY, KEY_VOLUMEUP);
	input_set_capability(a->input, EV_KEY, KEY_VOLUMEDOWN);
	input_set_capability(a->input, EV_SW, SW_HEADPHONE_INSERT);
	input_set_capability(a->input, EV_SW, SW_MICROPHONE_INSERT);
	ret = input_register_device(a->input);
	if (ret)
		goto err;

	a->wq = alloc_ordered_workqueue("mt6358-accdet", 0);
	if (!a->wq) {
		ret = -ENOMEM;
		goto err;
	}

	/* The accdet clock is on after reset and neither the vendor driver
	 * nor the mainline codec touches the bit; only report it.
	 */
	ck = pmic_read(a, AUD_TOP_CKPDN_CON0);
	if (ck & RG_ACCDET_CK_PDN_B0)
		dev_warn(a->dev, "accdet clock is gated (AUD_TOP_CKPDN_CON0=0x%04x)\n",
			 ck);

	a->saved_control_rg = pmic_read(a, ACCDET_CONTROL_RG);
	a->saved_ana6 = pmic_read(a, AUDENC_ANA_CON6);
	a->saved_ana10 = pmic_read(a, AUDENC_ANA_CON10);
	a->saved_ana11 = pmic_read(a, AUDENC_ANA_CON11);

	a->irq_accdet = accdet_get_irq(a, "accdet", MT6358_IRQ_ACCDET);
	a->irq_eint0 = accdet_get_irq(a, "accdet_eint0", MT6358_IRQ_ACCDET_EINT0);
	if (a->irq_accdet < 0 || a->irq_eint0 < 0) {
		ret = -ENXIO;
		goto err;
	}

	/* the vendor does this from a timer 10 s after probe, or when the
	 * codec has finished its DC trim (V:2265-2293)
	 */
	accdet_init(a);
	accdet_init_once(a);

	/* open the two PMIC interrupts (V:2462-2466) */
	ret = request_threaded_irq(a->irq_accdet, NULL, accdet_irq_thread,
				   IRQF_ONESHOT, "mt6358-accdet", a);
	if (ret)
		goto err_hw;
	a->irq_accdet_on = true;
	ret = request_threaded_irq(a->irq_eint0, NULL, accdet_irq_thread,
				   IRQF_ONESHOT, "mt6358-accdet-eint0", a);
	if (ret)
		goto err_hw;
	a->irq_eint0_on = true;

	a->dbg = debugfs_create_dir("mt6358-accdet", NULL);
	debugfs_create_file("status", 0444, a->dbg, a, &accdet_status_fops);
	debugfs_create_file("regs", 0444, a->dbg, a, &accdet_regs_fops);
	debugfs_create_file("mic_mv", 0444, a->dbg, a, &accdet_mic_mv_fops);

	dev_info(a->dev, "ready: irq accdet %d, eint0 %d, mic bias sel %u, keys <%u <%u <%u mV, %s\n",
		 a->irq_accdet, a->irq_eint0, a->cfg.mic_vol,
		 a->cfg.three_key[1], a->cfg.three_key[2], a->cfg.three_key[3],
		 a->dev->of_node ? "device tree node" : "built-in stock values");
	dev_info(a->dev, "ACCDET_CONTROL_RG (0x2522): 0x%04x at load, 0x%04x after the unit reset, 0x%04x now\n",
		 a->saved_control_rg, a->control_rg_after_reset,
		 pmic_read(a, ACCDET_CONTROL_RG));
	return 0;

err_hw:
	accdet_stop(a, true);
	return ret;
err:
	accdet_stop(a, false);
	return ret;
}

static void mt6358_accdet_remove(struct platform_device *pdev)
{
	struct mt6358_accdet *a = platform_get_drvdata(pdev);

	accdet_stop(a, true);
}

static const struct of_device_id mt6358_accdet_of_match[] = {
	{ .compatible = "mediatek,mt6358-accdet" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6358_accdet_of_match);

static struct platform_driver mt6358_accdet_driver = {
	.probe = mt6358_accdet_probe,
	.remove = mt6358_accdet_remove,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = mt6358_accdet_of_match,
	},
};

static struct platform_device *accdet_self_pdev;

static int __init mt6358_accdet_module_init(void)
{
	struct device_node *np;
	int ret;

	ret = platform_driver_register(&mt6358_accdet_driver);
	if (ret)
		return ret;

	/* no device tree node: create the device here */
	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6358-accdet");
	if (np && of_device_is_available(np)) {
		of_node_put(np);
		return 0;
	}
	of_node_put(np);

	accdet_self_pdev = platform_device_register_simple(DRV_NAME,
							   PLATFORM_DEVID_NONE,
							   NULL, 0);
	if (IS_ERR(accdet_self_pdev)) {
		ret = PTR_ERR(accdet_self_pdev);
		accdet_self_pdev = NULL;
		platform_driver_unregister(&mt6358_accdet_driver);
		return ret;
	}
	return 0;
}
module_init(mt6358_accdet_module_init);

static void __exit mt6358_accdet_module_exit(void)
{
	if (accdet_self_pdev)
		platform_device_unregister(accdet_self_pdev);
	platform_driver_unregister(&mt6358_accdet_driver);
}
module_exit(mt6358_accdet_module_exit);

MODULE_DESCRIPTION("MT6358 headset jack detection (port of the vendor accdet driver, EINT0)");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("IIO_CONSUMER");
