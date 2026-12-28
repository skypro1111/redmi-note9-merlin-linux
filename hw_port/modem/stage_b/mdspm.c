// SPDX-License-Identifier: GPL-2.0
/*
 * mdspm: modem liveness timeline + two optional SPM interventions (run 8).
 *
 * Stays loaded. A delayed work prints one line every period_ms (count
 * samples), "mdspm: s=N t=MS ..." with:
 *   SPM (0x10006000, always-on, NO_SEC for the AP in TF-A devapc):
 *     r15 (PCM_REG15, != 0: SPM firmware kicked), md13 (r13 & the modem's
 *     own request bits, see R13_MD_BITS), r13 (PCM_REG13: live
 *     requests; b2 MD1_SRCCLKENA b3 MD1_APSRC_REQ b8 MD_STATE b12
 *     MD_DDR_EN), r12 (wake events; b25 MD1_WDT), r7, wsta, fsm,
 *     src_req, mask (SPM_SRC_MASK), mask2, sta (SRC_REQ_STA), rdy
 *     (SPM_SRC_RDY_STA), pwr/pwr2 (PWR_STATUS b0 = MD1), md1con, mdsrc
 *     (AP_MDSRC_REQ: b0 req b4 ack), s2md/md2s (SPM<->MD DVFS words);
 *   PMIC: VMODEM vosel RG (0x15a6) / DA (0x159e);
 *   CCIF (only while both CCIF clocks are ungated in infracfg_ao 0x94):
 *     AP side 0x10209000 busy/tch/rch/ack, MD side 0x1020a000 busy/tch/rch/ack;
 *   md_boot_status0/1 (0x1020E300/304; only while MD1 is powered);
 *   secure PCCIF = AP_CCIF1 0x1020b000 (only while infracfg_ao 0x94 bit 12,
 *     CCIF1_AP, is ungated): pc=busy/tch/rch/ack and pcd= the first 4 words
 *     of its channel SRAM (+0x100), where the modem puts its AMMS request
 *     (byte 0 = command, byte 1 = sequence) and TF-A its reply (run 12);
 *   devapc PD (0x10207000, NO_SEC for the AP; only while infra_dapc is
 *     ungated): VIO_STA words 0..8 (0x400..), nonzero ones printed as
 *     vio=i:val; bit 22 of word 0 = INFRA_AO_AES_TOP_0, the one slave whose
 *     modem permission differs from stock (stock NO_SEC, our TF-A FORBID);
 *     START also prints VIO_MASK 0..8 and VIO_DBG0/1;
 *   aesck: infra_aes (infracfg_ao 0xc8 bit 16, 1 = gated).
 * Any change of r13 / md2s / MD-side tchnum / vmodem between samples means
 * the modem CPU is running; pending AP rchnum bits that never clear mean it
 * does not take its CCIF interrupt.
 *
 * Interventions (default off; each a one-shot at T seconds after the load,
 * 0 = at the load, i.e. before the modem start when loaded first):
 *   mdsrc_at=T  AP_MDSRC_REQ |= b0 (AP asks for the modem's clock source, the
 *               request stock makes before reading MD registers), then poll
 *               b4 (ack) up to 10 ms and print the outcome;
 *   mask_at=T   SPM_SRC_MASK |= b9 md_srcclkena_0_infra | b14
 *               md_apsrc_req_0_infra, SPM_SRC2_MASK |= b0 md_ddr_en_0: the
 *               modem's clock/infra/DDR requests reach the SPM (TF-A
 *               mt_spm_vcorefs.c has them 0; the mt8183 suspend and mt8192
 *               vcorefs/suspend TF-A tables have them 1; the stock mt6768
 *               values are in its ATF/SSPM binary and were not found);
 *   ccif_at=T   SPM_SRC_MASK |= b1 ccif0_md_event | b2 ccif0_ap_event (CCIF
 *               events as SPM wake sources; mt8183 suspend has them 1);
 *   vrf18_at=T  SPM_SRC_MASK |= b18 md_vrf18_req_0 (the modem's VRF18 = RF
 *               rail request; mt8183 suspend has it 0, mt8192 1). Separate
 *               because it is RF-related: stageb.sh needs modem-rf-consent.
 * rmmod (stageb.sh stop) writes the saved values back, unless keep=1.
 * Nothing is read from MD-internal address space (0x0dxxxxxx, 0x20xxxxxx).
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

static uint period_ms = 1000;
module_param(period_ms, uint, 0444);
static uint count = 150;
module_param(count, uint, 0444);
static int mdsrc_at = -1;
module_param(mdsrc_at, int, 0444);
static int mask_at = -1;
module_param(mask_at, int, 0444);
static int vrf18_at = -1;
module_param(vrf18_at, int, 0444);
static int ccif_at = -1;
module_param(ccif_at, int, 0444);
static bool keep;
module_param(keep, bool, 0444);

#define SPM_PA		0x10006000UL
#define INFRA_PA	0x10001000UL
#define CCIF_AP_PA	0x10209000UL
#define CCIF_MD_PA	0x1020a000UL
#define PCCIF_PA	0x1020b000UL
#define BOOTSTA_PA	0x1020e300UL
#define DAPC_PD_PA	0x10207000UL
#define VIO_MASK	0x000
#define VIO_STA	0x400
#define VIO_DBG0	0x900
#define VIO_DBG1	0x904
#define VIO_WORDS	9
#define INFRA5_CG_STA	0x0c8
#define CG_AES		BIT(16)
#define CG_DAPC		BIT(20)	/* infra3 */

#define SPM_SRC_REQ	0x0b8
#define SPM_SRC_MASK	0x0bc
#define SPM_SRC2_MASK	0x0c0
#define PCM_REG7	0x11c
#define PCM_REG12	0x130
#define PCM_REG13	0x134
#define PCM_REG15	0x13c
#define SPM_WAKEUP_STA	0x15c
#define PCM_FSM_STA	0x178
#define SRC_REQ_STA	0x17c
#define PWR_STATUS	0x180
#define PWR_STATUS_2ND	0x184
#define SPM_SRC_RDY_STA	0x194
#define MD1_PWR_CON	0x320
#define AP_MDSRC_REQ	0x430
#define SPM2MD_DVFS	0x438
#define MD2SPM_DVFS	0x43c

/* r13 bits driven by the modem: b2 MD1_SRCCLKENA b3 MD1_APSRC_REQ b8 MD_STATE
 * b12 MD_DDR_EN b30 MD1_VRF18_REQ b31 C2K_VRF18_REQ (the others follow AP/DRAM) */
#define R13_MD_BITS	(BIT(2) | BIT(3) | BIT(8) | BIT(12) | BIT(30) | BIT(31))
#define MASK_MD_BITS	(BIT(9) | BIT(14))
#define MASK_VRF18_BIT	BIT(18)
#define MASK_CCIF_BITS	(BIT(1) | BIT(2))
#define MASK2_MD_BITS	BIT(0)

#define INFRA3_CG_STA	0x094	/* bit set = gated */
#define CG_CCIF_AP	BIT(23)
#define CG_CCIF_MD	BIT(26)
#define CG_CCIF1_AP	BIT(12)

#define VMODEM_ELR0	0x15a6
#define VMODEM_DBG0	0x159e

static void __iomem *spm, *infra, *ccif_ap, *ccif_md, *bootsta, *dapc, *pccif;
static struct regmap *pmic;
static struct delayed_work work;
static ktime_t t0;
static uint n;
static bool mdsrc_done, mask_done, vrf18_done, ccif_done;
static u32 sv_mdsrc, sv_mask, sv_mask2, sv_vrf18, sv_ccif;

static u32 pm(u32 reg)
{
	u32 v;

	if (!pmic || regmap_read(pmic, reg, &v))
		return 0xffff;
	return v & 0x7f;
}

static void sample(s64 ms)
{
	u32 pwr = readl(spm + PWR_STATUS), pwr2 = readl(spm + PWR_STATUS_2ND);
	u32 cg = readl(infra + INFRA3_CG_STA);
	char ccif[160] = "ccif=gated", bs[40] = "bs=off", vio[200] = "vio=gated";
	char pc[96] = "pc=gated";
	int i, o;

	if (!(cg & (CG_CCIF_AP | CG_CCIF_MD)))
		snprintf(ccif, sizeof(ccif),
			 "ap=%x/%x/%x/%x md=%x/%x/%x/%x",
			 readl(ccif_ap + 0x4), readl(ccif_ap + 0xc),
			 readl(ccif_ap + 0x10), readl(ccif_ap + 0x14),
			 readl(ccif_md + 0x4), readl(ccif_md + 0xc),
			 readl(ccif_md + 0x10), readl(ccif_md + 0x14));
	if (!(cg & CG_CCIF1_AP))
		snprintf(pc, sizeof(pc), "pc=%x/%x/%x/%x pcd=%08x,%08x,%08x,%08x",
			 readl(pccif + 0x4), readl(pccif + 0xc),
			 readl(pccif + 0x10), readl(pccif + 0x14),
			 readl(pccif + 0x100), readl(pccif + 0x104),
			 readl(pccif + 0x108), readl(pccif + 0x10c));
	if (!(cg & CG_DAPC)) {
		o = scnprintf(vio, sizeof(vio), "vio=");
		for (i = 0; i < VIO_WORDS; i++) {
			u32 v = readl(dapc + VIO_STA + 4 * i);

			if (v)
				o += scnprintf(vio + o, sizeof(vio) - o, "%d:%08x,", i, v);
		}
		o += scnprintf(vio + o, sizeof(vio) - o, " aes22=%d",
			       !!(readl(dapc + VIO_STA) & BIT(22)));
	}
	if ((pwr & BIT(0)) && (pwr2 & BIT(0)))
		snprintf(bs, sizeof(bs), "bs=%08x/%08x",
			 readl(bootsta), readl(bootsta + 4));

	pr_info("mdspm: s=%u t=%lld r15=%x md13=%08x r13=%08x r12=%08x r7=%08x wsta=%08x fsm=%08x src_req=%x mask=%08x mask2=%08x sta=%08x rdy=%x pwr=%08x/%08x md1con=%08x mdsrc=%x s2md=%08x md2s=%08x vm=%02x/%02x cg=%08x aesck=%d %s %s %s %s\n",
		n, ms, readl(spm + PCM_REG15),
		(u32)(readl(spm + PCM_REG13) & R13_MD_BITS), readl(spm + PCM_REG13),
		readl(spm + PCM_REG12), readl(spm + PCM_REG7),
		readl(spm + SPM_WAKEUP_STA), readl(spm + PCM_FSM_STA),
		readl(spm + SPM_SRC_REQ), readl(spm + SPM_SRC_MASK),
		readl(spm + SPM_SRC2_MASK), readl(spm + SRC_REQ_STA),
		readl(spm + SPM_SRC_RDY_STA), pwr, pwr2,
		readl(spm + MD1_PWR_CON), readl(spm + AP_MDSRC_REQ),
		readl(spm + SPM2MD_DVFS), readl(spm + MD2SPM_DVFS),
		pm(VMODEM_ELR0), pm(VMODEM_DBG0), cg,
		!!(readl(infra + INFRA5_CG_STA) & CG_AES), ccif, pc, bs, vio);
}

static void do_mdsrc(void)
{
	int i;

	sv_mdsrc = readl(spm + AP_MDSRC_REQ);
	writel(sv_mdsrc | BIT(0), spm + AP_MDSRC_REQ);
	mdsrc_done = true;
	for (i = 0; i < 100; i++) {
		if (readl(spm + AP_MDSRC_REQ) & BIT(4))
			break;
		udelay(100);
	}
	pr_info("mdspm: ACTION mdsrc set (was %x) ack=%s after %d us, now %x\n",
		sv_mdsrc, (readl(spm + AP_MDSRC_REQ) & BIT(4)) ? "yes" : "NO",
		i * 100, readl(spm + AP_MDSRC_REQ));
}

static void do_mask(void)
{
	sv_mask = readl(spm + SPM_SRC_MASK);
	sv_mask2 = readl(spm + SPM_SRC2_MASK);
	writel(sv_mask | MASK_MD_BITS, spm + SPM_SRC_MASK);
	writel(sv_mask2 | MASK2_MD_BITS, spm + SPM_SRC2_MASK);
	mask_done = true;
	pr_info("mdspm: ACTION md masks set: mask %08x -> %08x, mask2 %08x -> %08x\n",
		sv_mask, readl(spm + SPM_SRC_MASK), sv_mask2,
		readl(spm + SPM_SRC2_MASK));
}

static void do_vrf18(void)
{
	u32 v = readl(spm + SPM_SRC_MASK);

	sv_vrf18 = v & MASK_VRF18_BIT;
	writel(v | MASK_VRF18_BIT, spm + SPM_SRC_MASK);
	vrf18_done = true;
	pr_info("mdspm: ACTION md vrf18 mask set: mask %08x -> %08x\n", v,
		readl(spm + SPM_SRC_MASK));
}

static void do_ccif(void)
{
	u32 v = readl(spm + SPM_SRC_MASK);

	sv_ccif = v & MASK_CCIF_BITS;
	writel(v | MASK_CCIF_BITS, spm + SPM_SRC_MASK);
	ccif_done = true;
	pr_info("mdspm: ACTION ccif0 event masks set: mask %08x -> %08x\n", v,
		readl(spm + SPM_SRC_MASK));
}

static void interventions(s64 ms)
{
	if (ccif_at >= 0 && !ccif_done && ms >= (s64)ccif_at * 1000)
		do_ccif();
	if (mask_at >= 0 && !mask_done && ms >= (s64)mask_at * 1000)
		do_mask();
	if (vrf18_at >= 0 && !vrf18_done && ms >= (s64)vrf18_at * 1000)
		do_vrf18();
	if (mdsrc_at >= 0 && !mdsrc_done && ms >= (s64)mdsrc_at * 1000)
		do_mdsrc();
}

static void tick(struct work_struct *w)
{
	s64 ms = ktime_ms_delta(ktime_get(), t0);

	interventions(ms);
	sample(ms);
	if (++n < count)
		schedule_delayed_work(&work, msecs_to_jiffies(period_ms));
	else
		pr_info("mdspm: END samples=%u (module stays loaded until rmmod)\n", n);
}

static void unmap_all(void)
{
	if (dapc)
		iounmap(dapc);
	if (bootsta)
		iounmap(bootsta);
	if (ccif_md)
		iounmap(ccif_md);
	if (ccif_ap)
		iounmap(ccif_ap);
	if (pccif)
		iounmap(pccif);
	if (infra)
		iounmap(infra);
	if (spm)
		iounmap(spm);
}

static int __init mdspm_init(void)
{
	struct device_node *np;
	struct platform_device *pdev;

	if (period_ms < 100 || period_ms > 10000 || count < 1 || count > 1200 ||
	    mdsrc_at > 600 || mask_at > 600 || vrf18_at > 600 || ccif_at > 600) {
		pr_err("mdspm: RESULT bad params (period_ms 100..10000, count 1..1200, *_at -1..600)\n");
		return -EINVAL;
	}
	spm = ioremap(SPM_PA, 0x1000);
	infra = ioremap(INFRA_PA, 0x1000);
	ccif_ap = ioremap(CCIF_AP_PA, 0x100);
	ccif_md = ioremap(CCIF_MD_PA, 0x100);
	pccif = ioremap(PCCIF_PA, 0x200);
	bootsta = ioremap(BOOTSTA_PA, 0x8);
	dapc = ioremap(DAPC_PD_PA, 0x1000);
	if (!spm || !infra || !ccif_ap || !ccif_md || !bootsta || !dapc || !pccif) {
		unmap_all();
		pr_err("mdspm: RESULT ioremap failed\n");
		return -ENOMEM;
	}
	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6358");
	pdev = np ? of_find_device_by_node(np) : NULL;
	of_node_put(np);
	if (pdev) {
		pmic = dev_get_regmap(pdev->dev.parent, NULL);
		put_device(&pdev->dev);
	}
	t0 = ktime_get();
	pr_info("mdspm: START period_ms=%u count=%u mdsrc_at=%d mask_at=%d ccif_at=%d vrf18_at=%d keep=%d pmic=%s writes=%s\n",
		period_ms, count, mdsrc_at, mask_at, ccif_at, vrf18_at, keep,
		pmic ? "ok" : "none",
		(mdsrc_at >= 0 || mask_at >= 0 || vrf18_at >= 0 || ccif_at >= 0) ? "planned" : "none");
	if (!(readl(infra + INFRA3_CG_STA) & CG_DAPC)) {
		int i;

		for (i = 0; i < VIO_WORDS; i++)
			pr_info("mdspm: DAPC word %d mask=%08x sta=%08x\n", i,
				readl(dapc + VIO_MASK + 4 * i),
				readl(dapc + VIO_STA + 4 * i));
		pr_info("mdspm: DAPC dbg0=%08x dbg1=%08x\n",
			readl(dapc + VIO_DBG0), readl(dapc + VIO_DBG1));
	} else {
		pr_info("mdspm: DAPC clock gated, not read\n");
	}
	interventions(0);
	sample(0);
	n = 1;
	INIT_DELAYED_WORK(&work, tick);
	if (count > 1)
		schedule_delayed_work(&work, msecs_to_jiffies(period_ms));
	return 0;
}

static void __exit mdspm_exit(void)
{
	cancel_delayed_work_sync(&work);
	sample(ktime_ms_delta(ktime_get(), t0));
	if (!keep && mask_done) {
		writel(sv_mask, spm + SPM_SRC_MASK);
		writel(sv_mask2, spm + SPM_SRC2_MASK);
	}
	if (!keep && vrf18_done)
		writel((readl(spm + SPM_SRC_MASK) & ~MASK_VRF18_BIT) | sv_vrf18,
		       spm + SPM_SRC_MASK);
	if (!keep && ccif_done)
		writel((readl(spm + SPM_SRC_MASK) & ~MASK_CCIF_BITS) | sv_ccif,
		       spm + SPM_SRC_MASK);
	if (!keep && mdsrc_done)
		writel(sv_mdsrc, spm + AP_MDSRC_REQ);
	pr_info("mdspm: RESULT rmmod samples=%u ccif=%s vrf18=%s mask=%s mdsrc=%s\n", n,
		ccif_done ? (keep ? "kept" : "restored") : "untouched",
		vrf18_done ? (keep ? "kept" : "restored") : "untouched",
		mask_done ? (keep ? "kept" : "restored") : "untouched",
		mdsrc_done ? (keep ? "kept" : "restored") : "untouched");
	unmap_all();
}

module_init(mdspm_init);
module_exit(mdspm_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("modem liveness timeline and optional SPM interventions (stage B run 8)");
