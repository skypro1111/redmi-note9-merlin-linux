// SPDX-License-Identifier: GPL-2.0
/*
 * mdsimwatch: READ-ONLY watch of the modem's SIM power and pins (run 15).
 *
 * Run 14: READY, AT+CFUN=1 accepted, but "SIM not inserted" (ESIMS 0); the
 * only VSIM data was a one-shot mdrails dump before the start (en=0, which is
 * also stock: pmic_initial_setting.c:184-185 sets VSIM1/2 SW op mode, SW off;
 * no AP code ever enables them, so the modem switches VSIM itself through its
 * PMIC-wrapper channel when it activates a SIM).
 *
 * At load: a read-only dump of the PMIC-wrapper arbiter/WACS enables (is the
 * modem's PMIC channel enabled?). Then every period_ms (default 10 ms; count
 * samples, 0 = until rmmod), this prints a line whenever something
 * changes (and a heartbeat every 10 s):
 *   vsim1/vsim2: RG_EN (CON0 b0), DA_EN (CON1 b15, real output), OP_EN,
 *                VOSEL (ANA_CON0 [11:8]: 3=1.7 4=1.8 8=2.7 11=3.0 12=3.1 V),
 *                OC raw status (LDO_TOP_INT_RAW_STATUS1 b10/b11);
 *   hp1/hp2:     SIM1/SIM2 hot-plug pins 47/46 input level (MD EINT, mode 1);
 *   s1/s2:       SIM1 (172 SCLK, 173 SRST, 174 SIO) and SIM2 (157 SCLK,
 *                156 SRST, 155 SIO) input levels, plus "act" = pins seen
 *                toggling within a burst of 64 reads (the SIM clock runs at
 *                MHz, so a clocking card interface shows as act on SCLK).
 * Nothing is written anywhere (regmap_read and readl only).
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

static unsigned int period_ms = 10;
module_param(period_ms, uint, 0444);
static unsigned int count;	/* 0 = until rmmod */
module_param(count, uint, 0444);

#define PFX "mdsimwatch: "
#define DIN_PA	0x10005200UL	/* + (pin / 32) * 0x10, bit pin % 32 */

struct vs { u16 con0, con1, ana; };
static const struct vs vsim[2] = {
	{ 0x1d48, 0x1d56, 0x1e2c },
	{ 0x1d5c, 0x1d6a, 0x1e30 },
};
#define LDO_INT_RAW1	0x1a6e

/* PMIC wrapper, vendor mt6768 pwrap_hal.h offsets (read only) */
#define PWRAP_PA	0x1000d000UL
static const struct { u16 off; const char *n; } pw[] = {
	{ 0x54, "WRAP_STA" }, { 0x58, "HARB_INIT" }, { 0x5c, "HARB_HPRIO" },
	{ 0x60, "HPRIO_ARB_EN" }, { 0x64, "HARB_STA0" }, { 0x68, "HARB_STA1" },
	{ 0x6c, "HARB_STA2" }, { 0x80, "WACS0_EN" }, { 0x84, "INIT_DONE0" },
	{ 0x88, "WACS1_EN" }, { 0x8c, "INIT_DONE1" }, { 0x90, "WACS2_EN" },
	{ 0x94, "INIT_DONE2" }, { 0x98, "WACS3_EN" }, { 0x9c, "INIT_DONE3" },
	{ 0xa0, "WACS_P2P_EN" }, { 0xa4, "INIT_DONE_P2P" }, { 0xa8, "WACS_MD32_EN" },
	{ 0xac, "INIT_DONE_MD32" },
};

static struct regmap *pmic;
static void __iomem *din;
static struct task_struct *task;
static ktime_t t0;

static u32 pin(u32 d[6], unsigned int p)
{
	return (d[p / 32] >> (p % 32)) & 1;
}

static void read_din(u32 d[6])
{
	int i;

	for (i = 0; i < 6; i++)
		d[i] = readl(din + i * 0x10);
}

static int snap(char *b, size_t n)
{
	static const u16 sp[2][3] = { { 172, 173, 174 }, { 157, 156, 155 } };
	u32 d[6], or[6] = { 0 }, and[6] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };
	unsigned int c0, c1, op, ana, oc = 0, i, k, len = 0;

	for (k = 0; k < 64; k++) {
		read_din(d);
		for (i = 0; i < 6; i++) {
			or[i] |= d[i];
			and[i] &= d[i];
		}
	}
	regmap_read(pmic, LDO_INT_RAW1, &oc);
	for (k = 0; k < 2; k++) {
		c0 = c1 = op = ana = 0;
		regmap_read(pmic, vsim[k].con0, &c0);
		regmap_read(pmic, vsim[k].con1, &c1);
		regmap_read(pmic, vsim[k].con0 + 2, &op);
		regmap_read(pmic, vsim[k].ana, &ana);
		len += scnprintf(b + len, n - len, "vsim%u en=%u da=%u op=%x vosel=%u oc=%u | ",
				 k + 1, c0 & 1, (c1 >> 15) & 1, op & 0xf, (ana >> 8) & 0xf,
				 (oc >> (10 + k)) & 1);
	}
	len += scnprintf(b + len, n - len, "hp1=%u hp2=%u", pin(d, 47), pin(d, 46));
	for (k = 0; k < 2; k++) {
		len += scnprintf(b + len, n - len, " | s%u clk/rst/io=%u%u%u act=", k + 1,
				 pin(d, sp[k][0]), pin(d, sp[k][1]), pin(d, sp[k][2]));
		for (i = 0; i < 3; i++)
			len += scnprintf(b + len, n - len, "%c",
					 (pin(or, sp[k][i]) != pin(and, sp[k][i])) ? "CRI"[i] : '-');
	}
	return len;
}

static int watch_fn(void *unused)
{
	char cur[320], last[320] = "";
	unsigned int i;
	s64 hb = 0;

	for (i = 0; (!count || i < count) && !kthread_should_stop(); i++) {
		s64 ms = ktime_ms_delta(ktime_get(), t0);

		snap(cur, sizeof(cur));
		if (strcmp(cur, last) || ms - hb >= 10000) {
			pr_info(PFX "t=%lld %s%s\n", ms, cur, strcmp(cur, last) ? "" : " (same)");
			strscpy(last, cur, sizeof(last));
			hb = ms;
		}
		msleep(period_ms);
	}
	pr_info(PFX "END samples=%u\n", i);
	while (!kthread_should_stop())
		msleep(100);
	return 0;
}

static int __init mdsimwatch_init(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "mediatek,mt6358");
	struct platform_device *pdev = np ? of_find_device_by_node(np) : NULL;

	of_node_put(np);
	if (!pdev || !pdev->dev.parent) {
		pr_err(PFX "RESULT no mt6358 device\n");
		return -ENODEV;
	}
	pmic = dev_get_regmap(pdev->dev.parent, NULL);
	put_device(&pdev->dev);
	if (!pmic) {
		pr_err(PFX "RESULT no pwrap regmap\n");
		return -ENODEV;
	}
	if (period_ms < 10)
		return -EINVAL;
	{
		void __iomem *w = ioremap(PWRAP_PA, 0x100);
		unsigned int k;

		if (w) {
			for (k = 0; k < ARRAY_SIZE(pw); k++)
				pr_info(PFX "pwrap %-14s +0x%02x = 0x%08x\n", pw[k].n, pw[k].off,
					readl(w + pw[k].off));
			iounmap(w);
		}
	}
	din = ioremap(DIN_PA, 0x60);
	if (!din)
		return -ENOMEM;
	t0 = ktime_get();
	pr_info(PFX "START period_ms=%u count=%u (read only; t = ms since this load)\n",
		period_ms, count);
	task = kthread_run(watch_fn, NULL, "mdsimwatch");
	if (IS_ERR(task)) {
		iounmap(din);
		return PTR_ERR(task);
	}
	return 0;
}

static void __exit mdsimwatch_exit(void)
{
	kthread_stop(task);
	iounmap(din);
}

module_init(mdsimwatch_init);
module_exit(mdsimwatch_exit);
MODULE_DESCRIPTION("read-only watch of VSIM1/2 and the SIM pins");
MODULE_LICENSE("GPL");
