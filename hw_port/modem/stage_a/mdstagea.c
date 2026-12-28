// SPDX-License-Identifier: GPL-2.0
/*
 * mdstagea - stage A of the modem plan (hw_port/modem/SCOPING.md), the part
 * that needs no consent: no modem firmware is loaded or started, nothing can
 * transmit.
 *
 *   insmod mdstagea.ko mode=check      read and print, write nothing (default)
 *   insmod mdstagea.ko mode=poweroff   switch the MD1 power domain off
 *   insmod mdstagea.ko mode=remap      program remap BANK0/BANK4 (domain must be off)
 *   insmod mdstagea.ko mode=all        poweroff, then remap
 *   insmod mdstagea.ko mode=undo       write the eight remap registers back to 0
 *
 * Like mdprecheck it does its work in init and then fails with ENODEV on
 * purpose, so it never stays loaded ("insmod: ... No such device" is the
 * normal end). The result is the RESULT line in the kernel log.
 *
 * All register access is in mdstagea_seq.h, which also holds the list of
 * allowed writes and the source of every step. This file only maps the two
 * register blocks and hands in readl/writel:
 *   infracfg_ao 0x10001000 and SPM 0x10006000. Both are "syscon" nodes
 *   without a clocks property (mt6768.dtsi:1474, :1509) and both were read
 *   on this phone by mdprecheck without a hang (test_runs/). The two SPM
 *   offsets that mdprecheck did not read (0x000, 0x394) are in the same
 *   4 KiB page of the same block.
 * It does not touch the modem's own registers (0x2000_0000), which are
 * behind the power domain and must not be read while it is off.
 *
 * It does not go through the kernel's power-domain driver: that driver has
 * the MD1 domain registered as off and unused (genpd "md1 off-0"), and after
 * mode=poweroff the hardware agrees with it. No other domain of that driver
 * uses what is written here: the bus protection bits (3, 4, 7 and bit 6 of
 * the second register) are MD1's alone in include/linux/soc/mediatek/
 * infracfg.h:443-469 and are written through the set/clear registers (no
 * read-modify-write of a shared register), and SPM 0x320/0x394/0x398 belong
 * to MD1 only.
 */
#define pr_fmt(fmt) fmt

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/string.h>

#include "mdstagea_seq.h"

#define PFX		"mdstagea: "
#define MSA_VERSION	1
#define MSA_INFRA_BASE	0x10001000UL
#define MSA_SPM_BASE	0x10006000UL
#define MSA_SIZE	0x1000UL

static char *tag = "none";
module_param(tag, charp, 0444);
MODULE_PARM_DESC(tag, "run tag echoed in the BEGIN and END lines");

static char *mode = "check";
module_param(mode, charp, 0444);
MODULE_PARM_DESC(mode, "check (default, read-only) | poweroff | remap | all | undo");

struct msa_ctx {
	void __iomem *va[2];
};

static u32 msa_rd(void *ctx, int blk, unsigned int offs)
{
	struct msa_ctx *c = ctx;

	return readl(c->va[blk] + offs);
}

/* the only register write in this module; reached only through sa_wr() */
static void msa_wr(void *ctx, int blk, unsigned int offs, u32 val)
{
	struct msa_ctx *c = ctx;

	writel(val, c->va[blk] + offs);
}

static void msa_delay(void *ctx, unsigned int us)
{
	udelay(us);
}

static __printf(2, 3) void msa_say(void *ctx, const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	pr_info(PFX "%pV", &vaf);
	va_end(args);
}

static const struct sa_ops msa_ops = {
	.rd = msa_rd,
	.wr = msa_wr,
	.delay_us = msa_delay,
	.say = msa_say,
};

static int msa_mode(const char *s, enum sa_mode *m)
{
	if (!strcmp(s, "check"))
		*m = SA_CHECK;
	else if (!strcmp(s, "poweroff"))
		*m = SA_POWEROFF;
	else if (!strcmp(s, "remap"))
		*m = SA_REMAP;
	else if (!strcmp(s, "all"))
		*m = SA_ALL;
	else if (!strcmp(s, "undo"))
		*m = SA_UNDO;
	else
		return -EINVAL;
	return 0;
}

static int __init mdstagea_init(void)
{
	struct msa_ctx c = { };
	struct sa_run r = { .ops = &msa_ops, .ctx = &c };
	enum sa_mode m;

	pr_info(PFX "BEGIN tag=%s ver=%d mode=%s\n", tag, MSA_VERSION, mode);
	if (msa_mode(mode, &m)) {
		pr_info(PFX "RESULT result=refused writes=0 step=mode why=unknown mode\n");
		goto end;
	}
	c.va[SA_INFRA] = ioremap(MSA_INFRA_BASE, MSA_SIZE);
	c.va[SA_SPM] = ioremap(MSA_SPM_BASE, MSA_SIZE);
	if (!c.va[SA_INFRA] || !c.va[SA_SPM]) {
		pr_info(PFX "RESULT result=refused writes=0 step=ioremap why=ioremap failed\n");
		goto unmap;
	}
	sa_execute(&r, m);
unmap:
	if (c.va[SA_INFRA])
		iounmap(c.va[SA_INFRA]);
	if (c.va[SA_SPM])
		iounmap(c.va[SA_SPM]);
end:
	pr_info(PFX "END tag=%s mode=%s (init now fails with ENODEV on purpose)\n", tag, mode);
	return -ENODEV;
}
module_init(mdstagea_init);

MODULE_DESCRIPTION("Modem stage A: MD1 power domain off, remap registers to stock values, no firmware");
MODULE_LICENSE("GPL");
