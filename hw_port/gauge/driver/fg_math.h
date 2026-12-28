/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The arithmetic of mt6358_fg_lite.c, kept apart from the kernel interfaces so that
 * test/fg_math_test.c can run the same code on any computer.
 *
 * "vendor" = /k/kernel/drivers/misc/mediatek/pmic/mt6358/v1/mt6358_gauge.c.
 */
#ifndef FG_MATH_H
#define FG_MATH_H

/* Units, with a 10 mOhm shunt and car tune 1000: */
#define FG_CUR_LSB_NA		381470	/* vendor line 38: UNIT_FGCURRENT, 381.470 uA */
#define FG_CAR_LSB_NAS		190735	/* vendor lines 47-52: 190.735 uAs per count of the full
					 * 32-bit counter (0x49BA = 18874 counts per mAh) */
#define FG_IAVG_LSB_NA		190735	/* vendor line 49: UNIT_FG_IAVG, 190.735 uA */
#define FG_NTER_LSB_MS		500	/* vendor lines 46, 2412: time * 50 / 100 seconds */
#define FG_R_NOMINAL_UOHM	10000	/* vendor lines 1040-1047: no scaling at r_fg_value 100,
					 * whose unit is 0.1 mOhm */
#define FG_CAR_TUNE_NOMINAL	1000	/* vendor line 1058: * car_tune_value / 1000 */

/* FG_CAR_31_16 : FG_CAR_15_00, two's complement, positive = charge went into the battery */
static inline s32 fg_decode_car(u32 lo, u32 hi)
{
	return (s32)(((hi & 0xffff) << 16) | (lo & 0xffff));
}

/* FG_IAVG_27_16 : FG_IAVG_15_00, 28 bits, two's complement (vendor lines 420-431) */
static inline s32 fg_decode_iavg(u32 lo, u32 hi)
{
	return sign_extend32(((hi & 0xfff) << 16) | (lo & 0xffff), 27);
}

/* FG_NTER_29_16 : FG_NTER_15_00 (vendor lines 2406-2410) */
static inline u32 fg_decode_nter(u32 lo, u32 hi)
{
	return ((hi & 0x3fff) << 16) | (lo & 0xffff);
}

/* Shunt and car-tune correction in the vendor's order (lines 1040-1058, 1291-1304) */
static inline s64 fg_scale(u32 r_fg_uohm, u32 car_tune, s64 x)
{
	x = div_s64(x * FG_R_NOMINAL_UOHM, r_fg_uohm);
	return div_s64(x * car_tune, FG_CAR_TUNE_NOMINAL);
}

/* FG_CURRENT_OUT to uA, positive = charging (vendor lines 1012-1058) */
static inline int fg_cur_ua(u32 r_fg_uohm, u32 car_tune, s16 raw)
{
	return (int)div_s64(fg_scale(r_fg_uohm, car_tune, (s64)raw * FG_CUR_LSB_NA), 1000);
}

/* FG_IAVG to uA (vendor lines 438-460). The int holds +-2147 A, the register far more. */
static inline int fg_iavg_ua(u32 r_fg_uohm, u32 car_tune, s32 raw)
{
	return (int)div_s64(fg_scale(r_fg_uohm, car_tune, (s64)raw * FG_IAVG_LSB_NA), 1000);
}

/* The counter, or a difference of two readings, in uAh: nAs / 3600 / 1000 */
static inline s64 fg_car_uah(u32 r_fg_uohm, u32 car_tune, s32 raw)
{
	return div_s64(fg_scale(r_fg_uohm, car_tune, (s64)raw * FG_CAR_LSB_NAS), 3600 * 1000);
}

/* Difference of two counter readings; survives a wrap of the 32-bit counter */
static inline s32 fg_car_delta(s32 now, s32 then)
{
	return (s32)((u32)now - (u32)then);
}

/* Average current in uA between two counter readings dt_ms apart: nAs / ms = uA */
static inline int fg_window_ua(u32 r_fg_uohm, u32 car_tune, s32 now, s32 then, s64 dt_ms)
{
	return (int)div_s64(fg_scale(r_fg_uohm, car_tune,
				     (s64)fg_car_delta(now, then) * FG_CAR_LSB_NAS), (s32)dt_ms);
}

/* Open-circuit voltage from the terminal voltage: charging current raises the terminal voltage */
static inline int fg_ocv_uv(int v_uv, int i_ua, int r_int_uohm)
{
	return v_uv - (int)div_s64((s64)i_ua * r_int_uohm, 1000000);
}

/*
 * OCV table lookup with 0.1 % resolution. The table (simple-battery ocv-capacity-table-N) holds
 * whole percents, highest voltage first.
 */
static inline int fg_table_permille(const struct power_supply_battery_ocv_table *t, int n,
				    int ocv_uv)
{
	int i;

	for (i = 0; i < n; i++)
		if (ocv_uv > t[i].ocv)
			break;
	if (i == 0)
		return t[0].capacity * 10;
	if (i == n)
		return t[n - 1].capacity * 10;
	/* t[i].ocv < ocv_uv <= t[i - 1].ocv */
	return t[i].capacity * 10 +
	       (int)div_s64((s64)(t[i - 1].capacity - t[i].capacity) * 10 * (ocv_uv - t[i].ocv),
			    t[i - 1].ocv - t[i].ocv);
}

/* Charge in the battery (uAh, clamped) to whole percent, rounded */
static inline int fg_percent(s64 q_uah, s64 full_uah)
{
	if (q_uah < 0)
		q_uah = 0;
	if (q_uah > full_uah)
		q_uah = full_uah;
	return (int)div_s64(q_uah * 100 + full_uah / 2, (s32)full_uah);
}

#endif
