// SPDX-License-Identifier: GPL-2.0
/*
 * mt6358-fg-lite: read-mostly battery fuel gauge for the MediaTek MT6358 PMIC.
 *
 * Out-of-tree module for the Redmi Note 9 (merlin) under mainline Linux 7.4-rc. It binds to
 * the "mediatek,mt6358-gauge" node that the booted device tree already has (the mt6397 MFD core
 * creates the platform device), so loading it needs no device tree change.
 *
 * The kernel tree has drivers/power/supply/mt6358-gauge.c (CONFIG_BATTERY_MT6358, not enabled in
 * the running kernel). This module is not that driver; the differences are deliberate:
 *
 *  - PMIC writes: only FGADC_CON1, and only the "latch the counters for reading" handshake that
 *    the vendor driver does around every read. Nothing is enabled, reset or tuned, no interrupt
 *    is requested, no threshold is set, no RTC cell is written. NOTES.md section 4 lists every
 *    write with the vendor line behind it.
 *  - The coulomb counter is never reset. State of charge = the value at the last anchor + the
 *    counter's change since then.
 *  - The anchor comes from the battery's OCV table: once at load (battery voltage corrected by
 *    current times internal resistance) and again every time the battery has rested.
 *
 * "vendor" below = /k/kernel/drivers/misc/mediatek/pmic/mt6358/v1/mt6358_gauge.c, "upmu_hw.h" =
 * /k/kernel/drivers/misc/mediatek/include/mt-plat/mt6768/include/mach/upmu_hw.h.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/iio/consumer.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

#include "fg_math.h"

/* Register addresses and bits: upmu_hw.h, line in brackets. All read-only here except CON1. */
#define FG_SWCID			0x000a	/* [27] */
#define FG_BM_TOP_CKPDN_CON0		0x0c0c	/* [475] */
#define  FG_FGADC_DIG_CK_PDN		BIT(3)	/* [6076-6078] */
#define  FG_FGADC_ANA_CK_PDN		BIT(4)	/* [6079-6081] */
#define FG_FGADC0_DSN_ID		0x0d00	/* [522] */
#define FG_FGADC_CON0			0x0d08	/* [526] */
#define  FG_ON				BIT(0)	/* [6574-6576] */
#define FG_FGADC_CON1			0x0d0a	/* [527] */
#define  FG_SW_READ_PRE			BIT(0)	/* [6598-6600] */
#define  FG_SW_CLEAR			BIT(3)	/* [6607-6609] */
#define  FG_RESET_BITS			GENMASK(12, 8)	/* [6613-6621] time, charge, ... reset */
#define  FG_LATCHDATA_ST		BIT(15)	/* [6625-6627] */
#define FG_FGADC_RST_CON0		0x0d12	/* [531] */
#define FG_FGADC_CAR_CON0		0x0d14	/* [532] FG_CAR_15_00 */
#define FG_FGADC_CAR_CON1		0x0d16	/* [533] FG_CAR_31_16 */
#define FG_FGADC_IAVG_CON0		0x0d30	/* [546] FG_IAVG_15_00 */
#define FG_FGADC_IAVG_CON1		0x0d32	/* [547] FG_IAVG_27_16, valid in bit 15 */
#define  FG_IAVG_VLD			BIT(15)	/* [6748-6750] */
#define FG_FGADC_NTER_CON0		0x0d3c	/* [552] FG_NTER_15_00 */
#define FG_FGADC_NTER_CON1		0x0d3e	/* [553] FG_NTER_29_16 */
#define FG_FGADC_CUR_CON0		0x0d8a	/* [578] FG_CURRENT_OUT */
#define FG_BATON_ANA_MON0		0x0e0a	/* [592] */
#define  FG_AD_BATON_UNDET		BIT(1)	/* [6958-6960] */

/*
 * The latch handshake, exactly the vendor's three writes:
 *  1. CON1 = 0x0001 under mask 0x1F0F (vendor line 1599; lines 1203 and 2393 use mask 0x1F05,
 *     lines 969 and 401 mask 0x000F): request a latch. The wider mask also writes 0 to the
 *     counter reset bits, as the vendor does on every coulomb read.
 *  2. CON1 = 0x0008 under mask 0x000F (vendor lines 993, 1238, 1630, 2424): release.
 *  3. CON1 = 0x0000 under mask 0x000F (vendor lines 1009, 1250, 1642, 2437): back to idle.
 */
#define FG_CON1_REQ_MASK		(FG_RESET_BITS | GENMASK(3, 0))
#define FG_CON1_REL_MASK		GENMASK(3, 0)

/*
 * Internal resistance used when the battery node has no factory-internal-resistance-micro-ohms:
 * stock device tree, battery0_profile_t1 (25 C), third column, first row = 1130 (0.1 mOhm).
 */
#define FG_DEFAULT_R_INT_UOHM		113000

/* Battery current within this band is neither charging nor discharging for "status" */
#define FG_STATUS_DEADBAND_UA		20000

#define FG_SNAP_MAX_AGE_MS		100

/*
 * How long to wait for FG_LATCHDATA_ST. The vendor polls up to 1000 register reads with no
 * delay (lines 972-980), which is of this order through the PMIC wrapper.
 */
#define FG_LATCH_TIMEOUT_US		(200 * USEC_PER_MSEC)

static unsigned int poll_ms = 10000;
module_param(poll_ms, uint, 0644);
MODULE_PARM_DESC(poll_ms, "Period of the state-of-charge update, ms (default 10000)");

static unsigned int rest_current_ma = 30;
module_param(rest_current_ma, uint, 0644);
MODULE_PARM_DESC(rest_current_ma, "The battery rests while its average current per poll period stays within +-this, mA (default 30)");

static unsigned int rest_time_s = 900;
module_param(rest_time_s, uint, 0644);
MODULE_PARM_DESC(rest_time_s, "Rest time after which the state of charge is re-anchored to the OCV table, s (default 900)");

static bool force;
module_param(force, bool, 0444);
MODULE_PARM_DESC(force, "Load even if FG_ON is clear. Still writes nothing but the read latch");

enum fg_anchor_kind {
	FG_ANCHOR_NONE,
	FG_ANCHOR_LOADED,	/* taken at load time: voltage corrected by I*R, rough */
	FG_ANCHOR_RESTED,	/* taken after rest_time_s of rest: the good one */
};

static const char * const fg_anchor_names[] = { "none", "loaded", "rested" };

struct fg_snap {
	s16 cur;		/* FG_CURRENT_OUT, positive = charging */
	s32 car;		/* coulomb counter, all 32 bits, positive = charged */
	s32 iavg;		/* FG_IAVG, 28 bits sign extended */
	bool iavg_valid;
	u32 nter;		/* time counter, 0.5 s per count */
	unsigned long jif;
	bool valid;
};

struct fg {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct power_supply_desc desc;
	struct power_supply_battery_info *info;
	struct iio_channel *vbat;
	struct thermal_zone_device *tz;
	struct delayed_work work;

	struct mutex io_lock;	/* the latch handshake and the cached snapshot */
	struct fg_snap snap;

	u32 r_fg_uohm;
	u32 car_tune;
	s64 full_uah;

	struct mutex lock;	/* everything below */
	bool ready;
	bool stopping;

	enum fg_anchor_kind anchor_kind;
	s64 anchor_uah;		/* charge in the battery at the anchor */
	s32 anchor_car;		/* coulomb counter at the anchor */
	int anchor_ocv_uv;
	int anchor_permille;
	int anchor_temp_c;
	ktime_t anchor_time;
	unsigned int anchor_count;

	bool have_prev;
	s32 prev_car;
	ktime_t prev_time;
	int win_ua;		/* average current over the last poll period, from the counter */
	s64 rest_ms;

	int last_soc;
	int last_status;
};

/* ---- PMIC access ---------------------------------------------------------------------- */

/* Handshake steps 2 and 3: release the latch and leave FGADC_CON1 idle */
static int fg_release_latch(struct fg *g)
{
	unsigned int st;
	int ret, ret2;

	ret = regmap_update_bits(g->regmap, FG_FGADC_CON1, FG_CON1_REL_MASK, FG_SW_CLEAR);
	if (!ret)
		ret = regmap_read_poll_timeout(g->regmap, FG_FGADC_CON1, st,
					       !(st & FG_LATCHDATA_ST), 100, FG_LATCH_TIMEOUT_US);
	ret2 = regmap_update_bits(g->regmap, FG_FGADC_CON1, FG_CON1_REL_MASK, 0);
	return ret ?: ret2;
}

/*
 * Latch the gauge's counters, read them, release the latch. This and fg_release_latch() are
 * the only places that write to the PMIC.
 */
static int fg_read_counters(struct fg *g, struct fg_snap *s)
{
	static const u16 regs[] = {
		FG_FGADC_CUR_CON0, FG_FGADC_CAR_CON0, FG_FGADC_CAR_CON1, FG_FGADC_IAVG_CON0,
		FG_FGADC_IAVG_CON1, FG_FGADC_NTER_CON0, FG_FGADC_NTER_CON1,
	};
	unsigned int v[ARRAY_SIZE(regs)] = {}, st;
	int ret, ret2;
	size_t i;

	lockdep_assert_held(&g->io_lock);

	ret = regmap_update_bits(g->regmap, FG_FGADC_CON1, FG_CON1_REQ_MASK, FG_SW_READ_PRE);
	if (ret)
		return ret;

	ret = regmap_read_poll_timeout(g->regmap, FG_FGADC_CON1, st, st & FG_LATCHDATA_ST,
				       100, FG_LATCH_TIMEOUT_US);
	for (i = 0; !ret && i < ARRAY_SIZE(regs); i++)
		ret = regmap_read(g->regmap, regs[i], &v[i]);

	/* Release the latch whatever happened above, so that CON1 is left idle */
	ret2 = fg_release_latch(g);
	if (ret || ret2)
		return ret ?: ret2;

	s->cur = (s16)v[0];
	s->car = fg_decode_car(v[1], v[2]);
	s->iavg_valid = v[4] & FG_IAVG_VLD;
	s->iavg = fg_decode_iavg(v[3], v[4]);
	s->nter = fg_decode_nter(v[5], v[6]);
	s->jif = jiffies;
	s->valid = true;
	return 0;
}

static int fg_get_snap(struct fg *g, struct fg_snap *out, bool fresh)
{
	int ret = 0;

	mutex_lock(&g->io_lock);
	if (fresh || !g->snap.valid ||
	    time_after(jiffies, g->snap.jif + msecs_to_jiffies(FG_SNAP_MAX_AGE_MS))) {
		struct fg_snap s = {};

		ret = fg_read_counters(g, &s);
		if (!ret)
			g->snap = s;
		else
			g->snap.valid = false;
	}
	if (!ret)
		*out = g->snap;
	mutex_unlock(&g->io_lock);
	return ret;
}

static int fg_read_vbat_uv(struct fg *g, int *uv)
{
	int ret = iio_read_channel_processed_scale(g->vbat, uv, 1000);

	if (ret < 0)
		return ret;
	if (*uv < 2000000 || *uv > 5000000)
		return -ERANGE;
	return 0;
}

static int fg_read_temp_mc(struct fg *g, int *mc)
{
	if (!g->tz)
		return -ENODATA;
	return thermal_zone_get_temp(g->tz, mc);
}

static int fg_temp_c(struct fg *g)
{
	int mc;

	return fg_read_temp_mc(g, &mc) ? 25 : mc / 1000;
}

static bool fg_present(struct fg *g)
{
	unsigned int v;

	if (regmap_read(g->regmap, FG_BATON_ANA_MON0, &v))
		return true;
	return !(v & FG_AD_BATON_UNDET);	/* vendor: PMIC_AD_BATON_UNDET */
}

/* ---- state of charge ------------------------------------------------------------------ */

static int fg_ocv_to_permille(struct fg *g, int ocv_uv, int temp_c)
{
	const struct power_supply_battery_ocv_table *t;
	int n = 0;

	/* The table of the nearest temperature */
	t = power_supply_find_ocv2cap_table(g->info, temp_c, &n);
	if (!t || n < 1)
		return -EINVAL;
	return fg_table_permille(t, n, ocv_uv);
}

static int fg_r_int_uohm(struct fg *g, int temp_c)
{
	int r = g->info->factory_internal_resistance_uohm;

	if (r <= 0)
		r = FG_DEFAULT_R_INT_UOHM;
	if (g->info->resist_table && g->info->resist_table_size > 0)
		r = r * power_supply_temp2resist_simple(g->info->resist_table,
							g->info->resist_table_size, temp_c) / 100;
	return r;
}

static int fg_set_anchor(struct fg *g, const struct fg_snap *s, int v_uv, int i_ua, int temp_c,
			 enum fg_anchor_kind kind)
{
	int ocv, pm;

	lockdep_assert_held(&g->lock);

	ocv = fg_ocv_uv(v_uv, i_ua, fg_r_int_uohm(g, temp_c));
	pm = fg_ocv_to_permille(g, ocv, temp_c);
	if (pm < 0)
		return pm;
	pm = clamp(pm, 0, 1000);

	g->anchor_kind = kind;
	g->anchor_uah = div_s64(g->full_uah * pm, 1000);
	g->anchor_car = s->car;
	g->anchor_ocv_uv = ocv;
	g->anchor_permille = pm;
	g->anchor_temp_c = temp_c;
	g->anchor_time = ktime_get_boottime();
	g->anchor_count++;
	return 0;
}

static s64 fg_charge_now_uah(struct fg *g, const struct fg_snap *s)
{
	lockdep_assert_held(&g->lock);
	return g->anchor_uah + fg_car_uah(g->r_fg_uohm, g->car_tune,
					  fg_car_delta(s->car, g->anchor_car));
}

static int fg_soc_percent(struct fg *g, s64 q)
{
	return fg_percent(q, g->full_uah);
}

static int fg_status(struct fg *g, int i_ua)
{
	union power_supply_propval v;

	if (!fg_present(g))
		return POWER_SUPPLY_STATUS_UNKNOWN;
	/* The battery is being drained, whatever the charger thinks */
	if (i_ua < -FG_STATUS_DEADBAND_UA)
		return POWER_SUPPLY_STATUS_DISCHARGING;
	if (!power_supply_get_property_from_supplier(g->psy, POWER_SUPPLY_PROP_STATUS, &v) &&
	    v.intval != POWER_SUPPLY_STATUS_UNKNOWN)
		return v.intval;
	return i_ua > FG_STATUS_DEADBAND_UA ? POWER_SUPPLY_STATUS_CHARGING :
					      POWER_SUPPLY_STATUS_NOT_CHARGING;
}

static void fg_poll(struct work_struct *work)
{
	struct fg *g = container_of(work, struct fg, work.work);
	int rest_ua = rest_current_ma * 1000;
	struct fg_snap s;
	bool changed = false;
	int v_uv, i_ua, temp_c, soc, status, ret;
	ktime_t now;
	s64 q, dt_ms;

	ret = fg_get_snap(g, &s, true);
	if (!ret)
		ret = fg_read_vbat_uv(g, &v_uv);
	if (ret) {
		dev_warn_ratelimited(g->dev, "poll: read failed: %d\n", ret);
		goto rearm;
	}
	temp_c = fg_temp_c(g);
	i_ua = fg_cur_ua(g->r_fg_uohm, g->car_tune, s.cur);
	status = fg_status(g, i_ua);
	now = ktime_get_boottime();

	mutex_lock(&g->lock);
	if (g->have_prev) {
		dt_ms = ktime_ms_delta(now, g->prev_time);
		if (dt_ms > 0) {
			g->win_ua = fg_window_ua(g->r_fg_uohm, g->car_tune, s.car, g->prev_car,
						 min_t(s64, dt_ms, S32_MAX));
			/*
			 * The rest timer runs on the average over the poll period, so that a
			 * short burst of load does not throw away a quarter of an hour of rest.
			 */
			if (abs(g->win_ua) <= rest_ua && dt_ms < 6 * (s64)poll_ms)
				g->rest_ms += dt_ms;
			else
				g->rest_ms = 0;
		}
		/*
		 * Rested long enough: anchor on the voltage and the current of this very
		 * moment. If this moment is not quiet, try again at the next poll.
		 */
		if (g->rest_ms >= (s64)rest_time_s * 1000 && abs(i_ua) <= rest_ua) {
			int before = fg_soc_percent(g, fg_charge_now_uah(g, &s));

			if (!fg_set_anchor(g, &s, v_uv, i_ua, temp_c, FG_ANCHOR_RESTED))
				dev_info(g->dev,
					 "rested %lld s at %d uV, %d uA, %d C: OCV %d uV = %d.%d %% (coulomb count said %d %%)\n",
					 div_s64(g->rest_ms, 1000), v_uv, i_ua, temp_c,
					 g->anchor_ocv_uv, g->anchor_permille / 10,
					 g->anchor_permille % 10, before);
			g->rest_ms = 0;
		}
	}
	g->prev_car = s.car;
	g->prev_time = now;
	g->have_prev = true;

	/* A full or empty battery cannot take or give more: move the anchor instead */
	q = fg_charge_now_uah(g, &s);
	if (q > g->full_uah)
		g->anchor_uah -= q - g->full_uah;
	else if (q < 0)
		g->anchor_uah -= q;
	soc = fg_soc_percent(g, q);

	if (soc != g->last_soc || status != g->last_status) {
		g->last_soc = soc;
		g->last_status = status;
		changed = true;
	}
	mutex_unlock(&g->lock);

	if (changed)
		power_supply_changed(g->psy);
rearm:
	mutex_lock(&g->lock);
	if (!g->stopping)
		schedule_delayed_work(&g->work, msecs_to_jiffies(max(poll_ms, 1000U)));
	mutex_unlock(&g->lock);
}

/* ---- power supply class --------------------------------------------------------------- */

static enum power_supply_property fg_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_AVG,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
};

static int fg_get_property(struct power_supply *psy, enum power_supply_property psp,
			   union power_supply_propval *val)
{
	struct fg *g = power_supply_get_drvdata(psy);
	struct fg_snap s;
	int ret, mc;
	s64 q;

	if (!READ_ONCE(g->ready))
		return -ENODATA;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = fg_present(g);
		return 0;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LIPO;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		return fg_read_vbat_uv(g, &val->intval);
	case POWER_SUPPLY_PROP_TEMP:
		ret = fg_read_temp_mc(g, &mc);
		if (ret)
			return ret;
		val->intval = DIV_ROUND_CLOSEST(mc, 100);
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		val->intval = (int)g->full_uah;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN:
		if (g->info->voltage_min_design_uv < 0)
			return -ENODATA;
		val->intval = g->info->voltage_min_design_uv;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		if (g->info->voltage_max_design_uv < 0)
			return -ENODATA;
		val->intval = g->info->voltage_max_design_uv;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_AVG:
		/* Average over the last poll period, computed from the coulomb counter */
		mutex_lock(&g->lock);
		ret = g->have_prev ? 0 : -ENODATA;
		val->intval = g->win_ua;
		mutex_unlock(&g->lock);
		return ret;
	default:
		break;
	}

	ret = fg_get_snap(g, &s, false);
	if (ret)
		return ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = fg_status(g, fg_cur_ua(g->r_fg_uohm, g->car_tune, s.cur));
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		val->intval = fg_cur_ua(g->r_fg_uohm, g->car_tune, s.cur);
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		/* Since the counter was last reset, which this driver never does */
		val->intval = (int)fg_car_uah(g->r_fg_uohm, g->car_tune, s.car);
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_NOW:
	case POWER_SUPPLY_PROP_CAPACITY:
		mutex_lock(&g->lock);
		q = fg_charge_now_uah(g, &s);
		mutex_unlock(&g->lock);
		if (psp == POWER_SUPPLY_PROP_CAPACITY)
			val->intval = fg_soc_percent(g, q);
		else
			val->intval = (int)clamp_t(s64, q, 0, g->full_uah);
		return 0;
	default:
		return -EINVAL;
	}
}

static void fg_external_power_changed(struct power_supply *psy)
{
	struct fg *g = power_supply_get_drvdata(psy);

	mutex_lock(&g->lock);
	if (g->ready && !g->stopping)
		mod_delayed_work(system_wq, &g->work, msecs_to_jiffies(500));
	mutex_unlock(&g->lock);
}

/* One read-only text file with everything needed to judge the gauge: see test/fg_test.sh */
static ssize_t fg_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct fg *g = power_supply_get_drvdata(dev_to_psy(dev));
	unsigned int con0 = 0, con1 = 0, ckpdn = 0, rst = 0;
	struct fg_snap s;
	int len, ret, tables = 0;

	if (!READ_ONCE(g->ready))
		return -ENODATA;
	while (tables < POWER_SUPPLY_OCV_TEMP_MAX && g->info->ocv_table[tables])
		tables++;
	ret = fg_get_snap(g, &s, false);
	if (ret)
		return ret;
	regmap_read(g->regmap, FG_FGADC_CON0, &con0);
	regmap_read(g->regmap, FG_FGADC_CON1, &con1);
	regmap_read(g->regmap, FG_BM_TOP_CKPDN_CON0, &ckpdn);
	regmap_read(g->regmap, FG_FGADC_RST_CON0, &rst);

	mutex_lock(&g->lock);
	len = sysfs_emit(buf,
			 "anchor_kind %s\nanchor_count %u\nanchor_age_s %lld\nanchor_permille %d\n"
			 "anchor_ocv_uv %d\nanchor_temp_c %d\nanchor_car_raw %d\n"
			 "charge_now_uah %lld\nrest_s %lld\nwindow_ua %d\n"
			 "car_raw %d\ncur_raw %d\nnter_raw %u\niavg_raw %d\niavg_valid %d\niavg_ua %d\n"
			 "fgadc_con0 0x%04x\nfgadc_con1 0x%04x\nbm_top_ckpdn_con0 0x%04x\nfgadc_rst_con0 0x%04x\n"
			 "r_fg_uohm %u\ncar_tune %u\nfull_uah %lld\nr_int_uohm %d\nocv_tables %d\n",
			 fg_anchor_names[g->anchor_kind], g->anchor_count,
			 ktime_ms_delta(ktime_get_boottime(), g->anchor_time) / 1000,
			 g->anchor_permille, g->anchor_ocv_uv, g->anchor_temp_c, g->anchor_car,
			 fg_charge_now_uah(g, &s), div_s64(g->rest_ms, 1000), g->win_ua,
			 s.car, s.cur, s.nter, s.iavg, s.iavg_valid, fg_iavg_ua(g->r_fg_uohm, g->car_tune, s.iavg),
			 con0, con1, ckpdn, rst,
			 g->r_fg_uohm, g->car_tune, g->full_uah, fg_r_int_uohm(g, fg_temp_c(g)),
			 tables);
	mutex_unlock(&g->lock);
	return len;
}
static DEVICE_ATTR_RO(fg_state);

static struct attribute *fg_attrs[] = {
	&dev_attr_fg_state.attr,
	NULL
};
ATTRIBUTE_GROUPS(fg);

/* ---- probe ---------------------------------------------------------------------------- */

static int fg_check_running(struct fg *g)
{
	unsigned int id = 0, dsn = 0, con0 = 0, con1 = 0, ckpdn = 0, rst = 0;
	int ret;

	ret = regmap_read(g->regmap, FG_SWCID, &id);
	if (!ret)
		ret = regmap_read(g->regmap, FG_FGADC0_DSN_ID, &dsn);
	if (!ret)
		ret = regmap_read(g->regmap, FG_FGADC_CON0, &con0);
	if (!ret)
		ret = regmap_read(g->regmap, FG_FGADC_CON1, &con1);
	if (!ret)
		ret = regmap_read(g->regmap, FG_BM_TOP_CKPDN_CON0, &ckpdn);
	if (!ret)
		ret = regmap_read(g->regmap, FG_FGADC_RST_CON0, &rst);
	if (ret)
		return dev_err_probe(g->dev, ret, "PMIC read failed\n");

	dev_info(g->dev,
		 "SWCID 0x%04x FGADC0_DSN_ID 0x%04x FGADC_CON0 0x%04x FGADC_CON1 0x%04x BM_TOP_CKPDN_CON0 0x%04x FGADC_RST_CON0 0x%04x\n",
		 id, dsn, con0, con1, ckpdn, rst);

	if ((id >> 8) != 0x58)
		return dev_err_probe(g->dev, -ENODEV, "not an MT6358 (SWCID 0x%04x)\n", id);

	if (con1 & FG_RESET_BITS)
		dev_warn(g->dev,
			 "FGADC_CON1 has counter reset bits set (0x%04x): the counter was held in reset; the read handshake clears them, as the vendor's does\n",
			 con1);

	/*
	 * Nobody has seen the value of the two clock gate bits on a running gauge of this phone,
	 * so they only warn. FG_ON clear is the one sure sign of a stopped gauge.
	 */
	if (ckpdn & (FG_FGADC_DIG_CK_PDN | FG_FGADC_ANA_CK_PDN))
		dev_warn(g->dev,
			 "gauge clock gate bits are set (FGADC_DIG_CK_PDN %d, FGADC_ANA_CK_PDN %d): going on, the reads below will tell\n",
			 !!(ckpdn & FG_FGADC_DIG_CK_PDN), !!(ckpdn & FG_FGADC_ANA_CK_PDN));

	if (!(con0 & FG_ON)) {
		dev_err(g->dev,
			"the fuel gauge is not running (FG_ON clear in FGADC_CON0 0x%04x). This driver does not start it and has written nothing: see NOTES.md section 7\n",
			con0);
		if (!force)
			return -ENODEV;
	}

	if (con1 & (FG_LATCHDATA_ST | FG_CON1_REL_MASK)) {
		dev_warn(g->dev, "FGADC_CON1 0x%04x: a read latch was left pending, releasing it\n",
			 con1);
		mutex_lock(&g->io_lock);
		ret = fg_release_latch(g);
		mutex_unlock(&g->io_lock);
		if (ret)
			return dev_err_probe(g->dev, ret, "cannot release the read latch\n");
	}
	return 0;
}

#define FG_PROBE_SAMPLES	5
#define FG_PROBE_SAMPLE_MS	300

static int fg_probe(struct platform_device *pdev)
{
	struct mt6397_chip *pmic = dev_get_drvdata(pdev->dev.parent);
	struct power_supply_config cfg = {};
	struct device *dev = &pdev->dev;
	struct fg_snap s = {}, first = {};
	s64 v_sum = 0, i_sum = 0;
	int v_uv, i_ua, temp_c, ret, n;
	struct fg *g;

	if (!pmic || !pmic->regmap)
		return -ENODEV;

	g = devm_kzalloc(dev, sizeof(*g), GFP_KERNEL);
	if (!g)
		return -ENOMEM;
	g->dev = dev;
	g->regmap = pmic->regmap;
	mutex_init(&g->io_lock);
	mutex_init(&g->lock);
	g->last_soc = -1;
	g->last_status = -1;
	platform_set_drvdata(pdev, g);

	if (device_property_read_u32(dev, "shunt-resistor-micro-ohms", &g->r_fg_uohm))
		g->r_fg_uohm = FG_R_NOMINAL_UOHM;
	if (device_property_read_u32(dev, "mediatek,car-tune-value", &g->car_tune))
		g->car_tune = FG_CAR_TUNE_NOMINAL;
	if (g->r_fg_uohm < 1000 || g->r_fg_uohm > 100000 || g->car_tune < 500 ||
	    g->car_tune > 2000)
		return dev_err_probe(dev, -EINVAL, "shunt %u uOhm or car tune %u out of range\n",
				     g->r_fg_uohm, g->car_tune);

	g->vbat = devm_iio_channel_get(dev, NULL);
	if (IS_ERR(g->vbat))
		return dev_err_probe(dev, PTR_ERR(g->vbat), "no battery voltage IIO channel\n");

	g->tz = thermal_zone_get_zone_by_name("battery-thermal");
	if (IS_ERR(g->tz)) {
		dev_warn(dev, "no battery-thermal zone (%ld): no temperature, 25 C assumed\n",
			 PTR_ERR(g->tz));
		g->tz = NULL;
	}

	/* Everything up to here and in fg_check_running() only reads the PMIC */
	ret = fg_check_running(g);
	if (ret)
		return ret;

	/* First latch handshakes: is the time counter moving, and what are V and I right now */
	for (n = 0; n < FG_PROBE_SAMPLES; n++) {
		if (n)
			msleep(FG_PROBE_SAMPLE_MS);
		ret = fg_get_snap(g, &s, true);
		if (ret)
			return dev_err_probe(dev, ret,
					     "the gauge did not latch its counters (FGADC_CON1 handshake)\n");
		ret = fg_read_vbat_uv(g, &v_uv);
		if (ret)
			return dev_err_probe(dev, ret, "battery voltage read failed\n");
		if (!n)
			first = s;
		v_sum += v_uv;
		i_sum += fg_cur_ua(g->r_fg_uohm, g->car_tune, s.cur);
	}
	v_uv = (int)div_s64(v_sum, FG_PROBE_SAMPLES);
	i_ua = (int)div_s64(i_sum, FG_PROBE_SAMPLES);

	dev_info(dev,
		 "time counter %u -> %u in %d ms, car_raw %d (%lld uAh), current %d uA, iavg %d uA (valid %d), vbat %d uV\n",
		 first.nter, s.nter, (FG_PROBE_SAMPLES - 1) * FG_PROBE_SAMPLE_MS, s.car,
		 fg_car_uah(g->r_fg_uohm, g->car_tune, s.car), i_ua, fg_iavg_ua(g->r_fg_uohm, g->car_tune, s.iavg), s.iavg_valid, v_uv);
	if (s.nter == first.nter)
		dev_warn(dev,
			 "the gauge's time counter did not advance in %d ms: either the gauge is stopped or it idles in a sleep mode at this current. Watch charge_counter\n",
			 (FG_PROBE_SAMPLES - 1) * FG_PROBE_SAMPLE_MS);

	g->desc.name = "mt6358-battery";
	g->desc.type = POWER_SUPPLY_TYPE_BATTERY;
	g->desc.properties = fg_props;
	g->desc.num_properties = ARRAY_SIZE(fg_props);
	g->desc.get_property = fg_get_property;
	g->desc.external_power_changed = fg_external_power_changed;
	g->desc.no_thermal = true;
	cfg.fwnode = dev_fwnode(dev);
	cfg.drv_data = g;
	cfg.attr_grp = fg_groups;

	g->psy = devm_power_supply_register(dev, &g->desc, &cfg);
	if (IS_ERR(g->psy))
		return dev_err_probe(dev, PTR_ERR(g->psy), "power supply registration failed\n");

	ret = power_supply_get_battery_info(g->psy, &g->info);
	if (ret)
		return dev_err_probe(dev, ret, "no battery information (monitored-battery)\n");
	if (g->info->charge_full_design_uah <= 0 || !g->info->ocv_table[0])
		return dev_err_probe(dev, -EINVAL,
				     "the battery node needs charge-full-design-microamp-hours and an ocv-capacity-table\n");
	g->full_uah = g->info->charge_full_design_uah;

	temp_c = fg_temp_c(g);
	mutex_lock(&g->lock);
	/* A quiet moment at load time is not a rest: "loaded" until a real rest has been seen */
	ret = fg_set_anchor(g, &s, v_uv, i_ua, temp_c, FG_ANCHOR_LOADED);
	mutex_unlock(&g->lock);
	if (ret)
		return dev_err_probe(dev, ret, "OCV table lookup failed\n");

	dev_info(dev,
		 "shunt %u uOhm, car tune %u, full %lld uAh, R_int %d uOhm at %d C; first estimate: OCV %d uV = %d.%d %%\n",
		 g->r_fg_uohm, g->car_tune, g->full_uah, fg_r_int_uohm(g, temp_c), temp_c,
		 g->anchor_ocv_uv, g->anchor_permille / 10, g->anchor_permille % 10);

	INIT_DELAYED_WORK(&g->work, fg_poll);
	WRITE_ONCE(g->ready, true);
	schedule_delayed_work(&g->work, 0);
	return 0;
}

static void fg_stop(struct fg *g)
{
	mutex_lock(&g->lock);
	g->stopping = true;
	mutex_unlock(&g->lock);
	cancel_delayed_work_sync(&g->work);
}

static void fg_remove(struct platform_device *pdev)
{
	fg_stop(platform_get_drvdata(pdev));
}

static int fg_suspend(struct device *dev)
{
	fg_stop(dev_get_drvdata(dev));
	return 0;
}

static int fg_resume(struct device *dev)
{
	struct fg *g = dev_get_drvdata(dev);

	mutex_lock(&g->lock);
	g->stopping = false;
	g->rest_ms = 0;
	mutex_unlock(&g->lock);
	schedule_delayed_work(&g->work, 0);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(fg_pm_ops, fg_suspend, fg_resume);

static const struct of_device_id fg_of_match[] = {
	{ .compatible = "mediatek,mt6358-gauge" },
	{ }
};
MODULE_DEVICE_TABLE(of, fg_of_match);

static struct platform_driver fg_driver = {
	.probe = fg_probe,
	.remove = fg_remove,
	.driver = {
		.name = "mt6358-fg-lite",
		.of_match_table = fg_of_match,
		.pm = pm_sleep_ptr(&fg_pm_ops),
	},
};
module_platform_driver(fg_driver);

MODULE_DESCRIPTION("MT6358 fuel gauge, read-mostly: coulomb counter anchored to the OCV table");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("IIO_CONSUMER");
