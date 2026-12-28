// SPDX-License-Identifier: GPL-2.0
/*
 * Offline check of driver/fg_math.h (the arithmetic of mt6358_fg_lite.c), run on the build
 * computer by scripts/build.sh:
 *   gcc -O1 -Wall -o fg_math_test test/fg_math_test.c && ./fg_math_test dts/merlin-battery-nvt.dtso
 *
 * It compares the driver's conversions with a literal transcription of the vendor's arithmetic
 * (/k/kernel/drivers/misc/mediatek/pmic/mt6358/v1/mt6358_gauge.c, lines given below), checks
 * the vendor's units against a log of this phone under stock Android, and checks the OCV table
 * lookup. It cannot check anything about the real PMIC.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int64_t s64; typedef int32_t s32; typedef int16_t s16; typedef uint32_t u32;
static inline s64 div_s64(s64 a, s32 b) { return a / b; }
static inline s32 sign_extend32(u32 v, int index) { int sh = 31 - index; return (s32)(v << sh) >> sh; }
struct power_supply_battery_ocv_table { int ocv; int capacity; };

#include "../driver/fg_math.h"

static int fails;
#define CHECK(cond, ...) do { int ok_ = !!(cond); if (!ok_) fails++; \
	printf("%s  ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); printf("\n"); } while (0)

/* Stock values: R_FG_VALUE 10 and CAR_TUNE_VALUE 99 in the stock device tree, both multiplied
 * by UNIT_TRANS_10 in mtk_battery_core.c lines 484 and 487. */
#define V_R_FG		100
#define V_CAR_TUNE	990

/* vendor fgauge_read_current(), lines 1012-1064: result in 0.1 mA, sign in *charging */
static int vendor_current(unsigned short uvalue16, int *charging)
{
	int dvalue = (unsigned int)uvalue16;
	long long t;

	if (dvalue == 0) {
		t = dvalue; *charging = 0;
	} else if (dvalue > 32767) {
		t = (long long)(dvalue - 65535); t = t - (t * 2); *charging = 0;
	} else {
		t = dvalue; *charging = 1;
	}
	t = t * 381470 / 100000;
	dvalue = (unsigned int)t;
	if (V_R_FG != 100)
		dvalue = (dvalue * 100) / V_R_FG;
	return (dvalue * V_CAR_TUNE) / 1000;
}

/* vendor fgauge_get_coulomb(), lines 1220-1310: result in 0.1 mAh, signed */
static int vendor_coulomb(unsigned int car_15_0, unsigned int car_31_16)
{
	unsigned int ucar = (car_15_0 >> 11) | ((car_31_16 & 0x7fff) << 5);
	unsigned int msb = (car_31_16 & 0x8000) >> 15;
	int dcar = (int)ucar;
	long long t;

	if (ucar == 0 || ucar == 0xfffff) {
		t = 0;
	} else if (msb == 1) {
		t = (long long)(dcar - 0xfffff); t = t - (t * 2);
	} else {
		t = dcar;
	}
	t = t * 108507 / 1000;
	t = t / 10; t = t + 5; t = t / 10;
	dcar = msb == 1 ? (int)(t - (t * 2)) : (int)t;
	if (V_R_FG != 100)
		dcar = (dcar * 100) / V_R_FG;
	return (dcar * V_CAR_TUNE) / 1000;
}

/* vendor fg_get_current_iavg(), lines 420-460: result in 0.1 mA, signed */
static long long vendor_iavg(unsigned int iavg_15_0, unsigned int iavg_27_16)
{
	long long reg = ((long long)iavg_27_16 << 16) + iavg_15_0, ma;
	int sign = (iavg_27_16 & 0x800) >> 11;

	if (sign)
		reg = 0xfffffff - reg + 1;
	ma = reg * 190735 * V_CAR_TUNE;
	ma = ma / 1000000;
	ma = ma / V_R_FG;
	return sign ? 0 - ma : ma;
}

static int load_table(const char *path, const char *prop, struct power_supply_battery_ocv_table *t, int max)
{
	static char buf[1 << 16];
	FILE *f = fopen(path, "r");
	char *p, *end;
	int n = 0;

	if (!f)
		return -1;
	buf[fread(buf, 1, sizeof(buf) - 1, f)] = 0;
	fclose(f);
	p = strstr(buf, prop);
	if (!p)
		return -1;
	end = strchr(p, ';');
	while (n < max && (p = strchr(p, '<')) && p < end) {
		if (sscanf(p, "<%d %d>", &t[n].ocv, &t[n].capacity) == 2)
			n++;
		p++;
	}
	return n;
}

int main(int argc, char **argv)
{
	const u32 R = 10000, TUNE = 990;	/* what the booted device tree gives the driver */
	struct power_supply_battery_ocv_table tab[128];
	double worst;
	int i, n, chg, prev;

	/* 1. current: every raw value, against the vendor's result */
	worst = 0;
	for (i = -32768; i <= 32767; i++) {
		int v = vendor_current((unsigned short)i, &chg);
		double mine = fg_cur_ua(R, TUNE, (s16)i) / 1000.0, theirs = (chg ? v : -v) / 10.0;

		if (abs((int)((mine - theirs) * 1000)) > worst * 1000)
			worst = mine > theirs ? mine - theirs : theirs - mine;
	}
	CHECK(worst <= 0.6, "current_now vs vendor over all 65536 raw values: worst difference %.3f mA (limit 0.6: the vendor truncates to 0.1 mA and is one count off for negative values)", worst);
	CHECK(fg_cur_ua(R, TUNE, 540) > 0 && fg_cur_ua(R, TUNE, -540) < 0, "sign: raw +540 = %d uA (charging), raw -540 = %d uA", fg_cur_ua(R, TUNE, 540), fg_cur_ua(R, TUNE, -540));

	/* 2. coulomb counter: sweep the 32-bit counter, against the vendor's 0.1 mAh */
	worst = 0;
	for (s64 c = -2147483648LL; c <= 2147483647LL; c += 99991) {
		u32 u = (u32)(s32)c;
		double mine = fg_car_uah(R, TUNE, fg_decode_car(u & 0xffff, u >> 16)) / 1000.0;
		double theirs = vendor_coulomb(u & 0xffff, u >> 16) / 10.0, d = mine - theirs;

		if (d < 0)
			d = -d;
		if (((u >> 11) & 0xfffff) == 0 || ((u >> 11) & 0xfffff) == 0xfffff)
			continue;	/* the vendor reports 0 for these two patterns of bits 30..11 */
		if (d > worst)
			worst = d;
	}
	CHECK(worst <= 0.35, "charge_counter vs vendor across the 32-bit range: worst difference %.3f mAh (limit 0.35: the vendor drops the low 11 bits = 0.109 mAh and rounds to 0.1 mAh)", worst);
	CHECK(fg_car_uah(R, TUNE, 18874) >= 988 && fg_car_uah(R, TUNE, 18874) <= 991, "18874 counts (vendor CAR_TO_REG_FACTOR 0x49BA = 1 mAh before car tune) = %lld uAh, expected 990", (long long)fg_car_uah(R, TUNE, 18874));

	/* 3. average current register */
	worst = 0;
	/* +-2^23 counts = +-1584 A; beyond +-2147 A the driver's int of uA would overflow */
	for (i = -(1 << 23); i < (1 << 23); i += 997) {
		u32 u = (u32)i & 0xfffffff;
		double mine = fg_iavg_ua(R, TUNE, fg_decode_iavg(u & 0xffff, u >> 16)) / 1000.0;
		double theirs = vendor_iavg(u & 0xffff, u >> 16) / 10.0, d = mine - theirs;

		if (d < 0)
			d = -d;
		if (d > worst)
			worst = d;
	}
	CHECK(worst <= 0.11, "hardware average current vs vendor: worst difference %.3f mA (limit 0.11)", worst);
	CHECK(fg_decode_iavg(0xffff, 0x0fff) == -1 && fg_decode_iavg(0, 0x8800) == -(1 << 27) && fg_decode_iavg(0x1234, 0x8001) == 0x11234, "average current register: 28-bit sign extension, valid bit ignored");

	/*
	 * 4. The vendor's units against this phone's stock log (device_backups/redmi/
	 * mainline_prep_20261211/info/dmesg.txt, read_fg_hw_info lines at 790.85 s and 838.88 s):
	 * car -131 -> -100 (0.1 mAh) while the gauge's time went 1132 -> 1180 s, Iavg 2335 and
	 * 2231 (0.1 mA), charger attached. 3.1 mAh in 48 s is 232.5 mA.
	 */
	{
		double from_car = (-100 - -131) / 10.0 * 3600 / (1180 - 1132);
		s32 a = fg_decode_car(0, 0xffff) - 247000, b;	/* any start value */
		/* counts that the vendor's formula turns into +3.1 mAh */
		b = a + (s32)(3.1 * 18874 / 0.99);

		CHECK(from_car > 223.1 * 0.97 && from_car < 233.5 * 1.03, "stock log: counter rose 3.1 mAh in 48 s = %.1f mA, the gauge's own average current said 223.1 to 233.5 mA", from_car);
		CHECK(abs(fg_window_ua(R, TUNE, b, a, 48000) - 232500) < 1500, "the same counter step through the driver: %d uA over 48 s (expected 232500)", fg_window_ua(R, TUNE, b, a, 48000));
	}

	/* 5. counter wrap, percent */
	CHECK(fg_car_delta(INT32_MIN + 5, INT32_MAX - 5) == 11, "counter wrap: delta across the 32-bit wrap = %d (expected 11)", fg_car_delta(INT32_MIN + 5, INT32_MAX - 5));
	CHECK(fg_percent(5020000, 5020000) == 100 && fg_percent(-5, 5020000) == 0 && fg_percent(6000000, 5020000) == 100 && fg_percent(3629460, 5020000) == 72, "percent: clamps to 0..100, 3629460 of 5020000 uAh = %d %%", fg_percent(3629460, 5020000));

	/* 6. OCV table of the 25 C profile */
	n = argc > 1 ? load_table(argv[1], "ocv-capacity-table-1", tab, 128) : -1;
	CHECK(n == 101, "25 C table read from %s: %d points (expected 101)", argc > 1 ? argv[1] : "(no file given)", n);
	if (n > 1) {
		CHECK(fg_table_permille(tab, n, 4415000) == 1000 && fg_table_permille(tab, n, 4500000) == 1000, "at and above the top of the table: %d and %d permille", fg_table_permille(tab, n, 4415000), fg_table_permille(tab, n, 4500000));
		CHECK(fg_table_permille(tab, n, 3000000) == 0, "below the table: %d permille", fg_table_permille(tab, n, 3000000));
		for (i = 4500000, prev = 1001, chg = 1; i >= 3000000; i -= 500) {
			int pm = fg_table_permille(tab, n, i);

			if (pm > prev)
				chg = 0;
			prev = pm;
		}
		CHECK(chg, "monotonic from 4.5 V down to 3.0 V in 0.5 mV steps");
		CHECK(fg_table_permille(tab, n, 4100000) >= 715 && fg_table_permille(tab, n, 4100000) <= 730, "rested at the 4.10 V float of battery-care.service: %d permille (stock profile: 4.10 V at 1393 of 5020 mAh discharged = 72.3 %%)", fg_table_permille(tab, n, 4100000));
		printf("      for NOTES.md: 4.40 V %d, 4.35 V %d, 4.20 V %d, 4.10 V %d, 4.00 V %d, 3.90 V %d, 3.80 V %d, 3.70 V %d, 3.60 V %d, 3.40 V %d permille\n",
		       fg_table_permille(tab, n, 4400000), fg_table_permille(tab, n, 4350000), fg_table_permille(tab, n, 4200000), fg_table_permille(tab, n, 4100000),
		       fg_table_permille(tab, n, 4000000), fg_table_permille(tab, n, 3900000), fg_table_permille(tab, n, 3800000), fg_table_permille(tab, n, 3700000),
		       fg_table_permille(tab, n, 3600000), fg_table_permille(tab, n, 3400000));
		printf("      slope: 10 mV of OCV error = %.1f %% at 4.10 V, %.1f %% at 3.80 V, %.1f %% at 3.70 V\n",
		       (fg_table_permille(tab, n, 4105000) - fg_table_permille(tab, n, 4095000)) / 10.0,
		       (fg_table_permille(tab, n, 3805000) - fg_table_permille(tab, n, 3795000)) / 10.0,
		       (fg_table_permille(tab, n, 3705000) - fg_table_permille(tab, n, 3695000)) / 10.0);
	}
	CHECK(fg_ocv_uv(4200000, 1000000, 116685) == 4083315 && fg_ocv_uv(3800000, -500000, 116685) == 3858342, "I*R correction: 4.200 V at +1 A -> %d uV, 3.800 V at -0.5 A -> %d uV", fg_ocv_uv(4200000, 1000000, 116685), fg_ocv_uv(3800000, -500000, 116685));

	printf("%s: %d failed\n", fails ? "FAILED" : "ALL PASSED", fails);
	return fails ? 1 : 0;
}
