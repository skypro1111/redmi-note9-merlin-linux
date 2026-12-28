// SPDX-License-Identifier: GPL-2.0
/*
 * mdprecheck - read-only pre-check for the modem bring-up plan (LC1, LC2 in
 * hw_port/modem/SCOPING.md). It reads, prints and refuses to stay loaded.
 *
 * What it does at load time, nothing else:
 *
 *   LC1  all 32 EMI MPU regions through the TF-A read call:
 *          SMC 0xC200050B  (MTK_SIP_EMIDBG_CONTROL, function 0x50B,
 *                           plat/mediatek/include/mtk_sip_def.h:18,
 *                           dispatched in mt6768/plat_sip_calls.c:28-34)
 *          a1 = 2          EMIMPU_READ   (drivers/emi_mpu/emi_mpu.c:21,225)
 *          a2 = 0 / 1 / 2  start / end / permissions  (emi_mpu.c:22-24)
 *          a3 = region 0..31,  a4 = group 0..1        (emi_mpu.c:111-134)
 *        The register is read inside TF-A (EL3). The value comes back in a0
 *        as an unsigned 32-bit number; an error is a negative number, so its
 *        upper 32 bits are set (-1 = unknown SMC or invalid parameter,
 *        -2 not supported, -3 invalid range, -4 permission denied,
 *        mtk_sip_svc.h:70-75). This is the same call, in the same form, as
 *        port_emimpu_read() in the WiFi port (/src/port/shim/port_emimpu.c:48),
 *        which runs on this phone at every WiFi start.
 *        The same SMC with a1 = 0 is the SET operation. This file never
 *        issues it: the operation number is the constant MDP_OP_READ.
 *
 *   LC2  registers in two always-clocked blocks, by ioremap + readl:
 *        infracfg_ao 0x10001000: modem remap BANK0/BANK1/BANK4, the remap
 *          lock, MD_SRCCLKENA, bus protection enable/status
 *        SPM 0x10006000: power status, MD1 power control, ext buck iso
 *        Why these two are safe to read: both are "syscon" nodes without a
 *        clocks property in mt6768.dtsi (lines 1474 and 1509), so the
 *        running kernel already reads and writes them with no clock
 *        handling (clock gates and resets live in infracfg_ao; the power
 *        domain driver polls SPM 0x180/0x184 on every domain switch); and
 *        the TF-A access table leaves both open to the non-secure AP
 *        (drivers/devapc/devapc.h:120 and :125).
 *
 *   Only with emi_vio=1 (a separate, opt-in pass; then LC1/LC2 are skipped):
 *        EMI MPU violation status in CEN_EMI 0x10219000 (0x1F0, 0x1F8,
 *        0x1FC and three per-domain words). Access is allowed for the AP
 *        (devapc.h:186), the vendor kernel reads these with no clock
 *        handling (emi/submodule/mpu_v1.c:110-112), and the block is the
 *        DRAM controller, which runs whenever DRAM does. But nothing has
 *        read this block under the mainline boot chain yet, so it is not
 *        part of the default pass.
 *
 * It does not touch: the modem register space (0x2000xxxx), CCIF, CLDMA,
 * the EMI MPU block itself (0x10226000) - all gated or not ours to read.
 * It writes no register: there is no write accessor in this file.
 * Init always returns -ENODEV after unmapping, so the module never stays
 * loaded; insmod reports "No such device", which is the expected result.
 */
#include <linux/arm-smccc.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/types.h>

#include "mdprecheck_decode.h"

#define PFX			"mdprecheck: "
#define MDP_VERSION		3

#define MDP_SIP_EMIMPU		0xc200050bUL
#define MDP_OP_READ		2UL	/* the only operation ever issued */
#define MDP_WHAT_SA		0U
#define MDP_WHAT_EA		1U
#define MDP_WHAT_APC		2U

#define MDP_INFRACFG_AO_BASE	0x10001000UL
#define MDP_SPM_BASE		0x10006000UL
#define MDP_CEN_EMI_BASE	0x10219000UL
#define MDP_BLOCK_SIZE		0x1000UL

static char *tag = "none";
module_param(tag, charp, 0444);
MODULE_PARM_DESC(tag, "run tag echoed in the BEGIN and END lines");

static bool emi_vio;
module_param(emi_vio, bool, 0444);
MODULE_PARM_DESC(emi_vio, "read only the EMI MPU violation status in CEN_EMI (opt-in, default off)");

struct mdp_reg {
	const char *name;
	unsigned int offs;
};

/* infracfg_ao. Sources next to each entry. */
static const struct mdp_reg mdp_infra_regs[] = {
	/* include/linux/soc/mediatek/infracfg.h:472-473, MD1 bits :443-445 */
	{ "TOPAXI_PROTECTEN",		0x220 },
	{ "TOPAXI_PROTECTSTA1",		0x228 },
	/* vendor eccci/mt6768/cldma_reg.h:30-31 */
	{ "TOPAXI_PROTECTEN_1",		0x250 },
	{ "TOPAXI_PROTECTSTA1_1",	0x258 },
	/* stock lk.img disassembly, MT6765 LK ccci_lk_load_img_plat.c:89-109 */
	{ "MD1_BANK0_MAP0",		0x300 },
	{ "MD1_BANK0_MAP1",		0x304 },
	{ "MD1_BANK0_MAP2",		0x308 },
	{ "MD1_BANK0_MAP3",		0x30c },
	{ "MD1_BANK1_MAP0",		0x310 },
	{ "MD1_BANK1_MAP1",		0x314 },
	{ "MD1_BANK1_MAP2",		0x318 },
	{ "MD1_BANK1_MAP3",		0x31c },
	{ "MD1_BANK4_MAP0",		0x320 },
	{ "MD1_BANK4_MAP1",		0x324 },
	{ "MD1_BANK4_MAP2",		0x328 },
	{ "MD1_BANK4_MAP3",		0x32c },
	/* vendor eccci/mt6768/cldma_reg.h:42 */
	{ "MD_SRCCLKENA",		0xf0c },
	{ "MD_HW_REMAP_LOCK",		0xf80 },
};

/* SPM: drivers/pmdomain/mediatek/mt6768-pm-domains.h:35-51 (MD1 domain) */
static const struct mdp_reg mdp_spm_regs[] = {
	{ "PWR_STATUS",			0x180 },
	{ "PWR_STATUS_2ND",		0x184 },
	{ "MD1_PWR_CON",		0x320 },
	{ "EXT_BUCK_ISO",		0x398 },
};

/* CEN_EMI, opt-in: vendor emi/mt6768/mt_emi.h:42-48 */
static const struct mdp_reg mdp_emi_regs[] = {
	{ "EMI_MPUS",			0x1f0 },
	{ "EMI_MPUT",			0x1f8 },
	{ "EMI_MPUT_2ND",		0x1fc },
	{ "EMI_MPUD1_ST",		0x160 + 4 * 1 },
	{ "EMI_MPUD2_ST",		0x160 + 4 * 2 },
	{ "EMI_MPUD7_ST",		0x160 + 4 * 7 },
};

static unsigned int mdp_lines;

#define mdp_out(fmt, ...)						\
	do {								\
		pr_info(PFX fmt, ##__VA_ARGS__);			\
		mdp_lines++;						\
	} while (0)

/*
 * One read through TF-A. Returns 0 and the 32-bit value, or -EIO and the raw
 * a0 in *raw when TF-A answered with an error.
 */
static int mdp_emimpu_read(u32 what, u32 region, u32 group, u32 *val,
			   unsigned long *raw)
{
	struct arm_smccc_res res;

	if (what > MDP_WHAT_APC || region >= MDP_REGIONS || group >= MDP_GROUPS)
		return -EINVAL;

	arm_smccc_smc(MDP_SIP_EMIMPU, MDP_OP_READ, what, region, group,
		      0, 0, 0, &res);
	*raw = res.a0;
	/* registers are 32 bit, the error codes are negative */
	if (upper_32_bits(res.a0))
		return -EIO;
	*val = lower_32_bits(res.a0);
	return 0;
}

/*
 * Which TF-A build runs (run 12). SIP_SVC_CALL_COUNT is answered by the
 * common MediaTek SiP code before any platform handler, without a print,
 * on every project TF-A: 9 on tee1-mdmpu(-mdaes), 0x500a on the pccif
 * build (tfa/build_mdpccif.sh), which handles 0x505 and has the PCCIF
 * responder, 0x500b on pccif2 (tfa/build_mdpccif2.sh: + poll, diagnostics).
 */
#define MDP_SIP_CALL_COUNT	0x8200ff00UL
static void mdp_tfa_build(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MDP_SIP_CALL_COUNT, 0, 0, 0, 0, 0, 0, 0, &res);
	mdp_out("TFA sip_call_count=0x%lx build=%s\n", res.a0,
		res.a0 == 0x500b ? "pccif2" : res.a0 == 0x500a ? "pccif" : "other");
}

static void mdp_lc1(void)
{
	unsigned long raw = 0;
	u32 sa = 0, ea = 0, apc0 = 0, apc1 = 0, v = 0;
	char dom[32];
	u32 r;
	int ret;

	ret = mdp_emimpu_read(MDP_WHAT_SA, 0, 0, &v, &raw);
	mdp_out("SMC fid=0x%08lx op=%lu what=0 region=0 group=0 a0=0x%016lx st=%s\n",
		MDP_SIP_EMIMPU, MDP_OP_READ, raw, ret ? "refused" : "ok");
	if (ret)
		return;

	for (r = 0; r < MDP_REGIONS; r++) {
		u32 what = MDP_WHAT_SA, group = 0;

		ret = mdp_emimpu_read(what, r, group, &sa, &raw);
		if (!ret) {
			what = MDP_WHAT_EA;
			ret = mdp_emimpu_read(what, r, group, &ea, &raw);
		}
		if (!ret) {
			what = MDP_WHAT_APC;
			ret = mdp_emimpu_read(what, r, group, &apc0, &raw);
		}
		if (!ret) {
			group = 1;
			ret = mdp_emimpu_read(what, r, group, &apc1, &raw);
		}
		if (ret) {
			mdp_out("MPU r=%u st=refused what=%u group=%u a0=0x%016lx\n",
				r, what, group, raw);
			continue;
		}
		mdp_domain_string(apc0, apc1, dom);
		mdp_out("MPU r=%u st=ok sa=0x%08x ea=0x%08x apc0=0x%08x apc1=0x%08x start=0x%09llx end=0x%09llx lock=%u dom=%s\n",
			r, sa, ea, apc0, apc1, mdp_region_start(sa),
			mdp_region_end(ea), mdp_region_locked(apc0), dom);
	}
}

static void mdp_block(const char *blk, unsigned long base,
		      const struct mdp_reg *regs, unsigned int n)
{
	void __iomem *va;
	unsigned int i;

	va = ioremap(base, MDP_BLOCK_SIZE);
	if (!va) {
		mdp_out("BLK blk=%s base=0x%08lx st=ioremap_failed\n", blk, base);
		return;
	}
	for (i = 0; i < n; i++)
		mdp_out("REG blk=%s name=%s addr=0x%08lx val=0x%08x\n",
			blk, regs[i].name, base + regs[i].offs,
			readl(va + regs[i].offs));
	iounmap(va);
}

static int __init mdprecheck_init(void)
{
	const char *pass = emi_vio ? "emi_vio" : "main";

	mdp_lines = 0;
	pr_info(PFX "BEGIN tag=%s ver=%d pass=%s\n", tag, MDP_VERSION, pass);

	if (emi_vio) {
		mdp_block("cen_emi", MDP_CEN_EMI_BASE, mdp_emi_regs,
			  ARRAY_SIZE(mdp_emi_regs));
	} else {
		mdp_tfa_build();
		mdp_lc1();
		mdp_block("infracfg_ao", MDP_INFRACFG_AO_BASE, mdp_infra_regs,
			  ARRAY_SIZE(mdp_infra_regs));
		mdp_block("spm", MDP_SPM_BASE, mdp_spm_regs,
			  ARRAY_SIZE(mdp_spm_regs));
	}

	pr_info(PFX "END tag=%s pass=%s lines=%u (init now fails with ENODEV on purpose)\n",
		tag, pass, mdp_lines);
	return -ENODEV;
}
module_init(mdprecheck_init);

MODULE_DESCRIPTION("Read-only modem pre-check: EMI MPU regions, remap registers, MD1 power state");
MODULE_LICENSE("GPL");
