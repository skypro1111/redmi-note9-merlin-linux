// SPDX-License-Identifier: GPL-2.0
/*
 * OUR code, linked into ccci_compat_stubs.ko: the modem power domain switch
 * that md_sys1_platform.c calls in place of clk_prepare_enable() /
 * pm_runtime_get_sync() of the vendor tree (see md1_pwr_seq.h for why).
 *
 * Also two run-time switches of the port (module parameters of
 * ccci_compat_stubs.ko, read by the edited vendor code):
 *   md_reg_dump=0  md_cd_dump_debug_register() returns at once. The vendor
 *                  dump reads the modem's own register block (0x20000000..)
 *                  after a timeout or exception; with the modem asleep or the
 *                  domain off such a read hangs this SoC, and the SPM call the
 *                  vendor uses to wake the modem first (AP_MDSRC_REQ) is not
 *                  served by mainline TF-A. Default 0 (no dump).
 */
#include <linux/module.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/printk.h>
#include <linux/mutex.h>
#include "md1_pwr_seq.h"

static bool md_reg_dump;
module_param(md_reg_dump, bool, 0644);
MODULE_PARM_DESC(md_reg_dump, "allow the vendor modem register dump (may hang the SoC)");

static DEFINE_MUTEX(m1_lock);

struct m1_ctx {
	void __iomem *base[2];
};

static u32 m1k_rd(void *c, int blk, unsigned int offs)
{
	return readl(((struct m1_ctx *)c)->base[blk] + offs);
}

static void m1k_wr(void *c, int blk, unsigned int offs, u32 val)
{
	writel(val, ((struct m1_ctx *)c)->base[blk] + offs);
}

static void m1k_delay(void *c, unsigned int us)
{
	udelay(us);
}

static __printf(2, 3) void m1k_say(void *c, const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	pr_info("ccci compat md1: %pV", &vaf);
	va_end(args);
}

static const struct m1_ops m1k_ops = {
	.rd = m1k_rd, .wr = m1k_wr, .delay_us = m1k_delay, .say = m1k_say,
};

/* on = 1: power on (from off only); on = 0: power off (from any state) */
int ccci_compat_md1_mtcmos(int on)
{
	struct m1_ctx c;
	struct m1_run r = { .ops = &m1k_ops, .ctx = &c };
	int ret;

	c.base[M1_INFRA] = ioremap(0x10001000, 0x1000);
	c.base[M1_SPM] = ioremap(0x10006000, 0x1000);
	if (!c.base[M1_INFRA] || !c.base[M1_SPM]) {
		if (c.base[M1_INFRA])
			iounmap(c.base[M1_INFRA]);
		if (c.base[M1_SPM])
			iounmap(c.base[M1_SPM]);
		return -ENOMEM;
	}
	mutex_lock(&m1_lock);
	m1_state(&r, on ? "before-on" : "before-off");
	ret = on ? m1_on(&r) : m1_off(&r);
	m1_state(&r, on ? "after-on" : "after-off");
	pr_info("ccci compat md1: RESULT %s ret=%d writes=%u step=%s why=%s\n",
		on ? "on" : "off", ret, r.writes, r.step, r.why);
	mutex_unlock(&m1_lock);
	iounmap(c.base[M1_SPM]);
	iounmap(c.base[M1_INFRA]);
	/* ret 1 = off done without a bus protection acknowledge: not an error */
	return ret < 0 ? -EIO : 0;
}
EXPORT_SYMBOL_GPL(ccci_compat_md1_mtcmos);

bool ccci_compat_md_reg_dump_allowed(void)
{
	return md_reg_dump;
}
EXPORT_SYMBOL_GPL(ccci_compat_md_reg_dump_allowed);
