// SPDX-License-Identifier: GPL-2.0
/*
 * mdrails: stage D, modem rails (MT6358) and pins. Written from the stock
 * 4.14 sources (see the notes below and stage_b/NOTES.md "Stage D"); not yet
 * run on the phone.
 *
 * Default (no parameters): READ ONLY, the module refuses to stay loaded
 * (returns -ENODEV after the dump, like mdldr). Prints, for the modem's MT6358 rails,
 * the SW enable (CON0), the op-mode owner bits (OP_EN / OP_CFG), the real
 * output (CON1 bit 15 = DA_EN), plus PMIC SRCLKEN input mode, DCXO clock
 * buffer registers, VMODEM vosel and the pin modes of the SIM / SRCLKENA /
 * RF control pins. Run it before and after the modem start.
 *
 * apply=1: makes the stock 4.14 settings that are missing, and only those:
 *   - VFE28 / VRF18 / VRF12: HW1 (= PMIC SRCLKEN1 = modem clock request)
 *     ON/OFF op mode, as PMIC_LP_INIT_SETTING() does
 *     (pmic/mt6358/v1/pmic_initial_setting.c:162,163,179 in merlin-r-oss):
 *     OP_EN bit 2 set through OP_EN_SET, OP_CFG bit 2 cleared through
 *     OP_CFG_CLR. Bit layout: upmu_hw.h:14174-14206 (SW_OP_EN bit 0,
 *     HW0 bit 1, HW1 bit 2, HW2 bit 3); golden values
 *     power_gs_v1/plat_k68/mtk_power_gs_6358_array.c:125-130.
 *     >>> RADIO: this powers the RF transceiver / front end whenever the
 *     >>> modem raises SRCLKEN1. With a SIM and VPA the modem can transmit.
 *   - DCXO_CW23 bit 0 (XO_BB_LPM_CEL) cleared, what stock
 *     clk_buf_set_by_flightmode(false) does at every modem power on
 *     (clkbuf_v1/mtk_clkbuf_ctl.c:88-95, mt6768/mtk_clkbuf_hw.c:174-214).
 * Never written: VSIM1/VSIM2/VPA (modem-owned), any voltage, TOP_CON.
 *
 * force_rf=1 (fallback only, NOT stock): RG_EN of VFE28/VRF18/VRF12 = 1,
 * i.e. RF rails on regardless of SRCLKEN1. Use only if the dump shows the
 * HW1 path dead (TOP_CON bit 3 = 0 or SRCLKENA1 pin not in mode 1).
 * >>> RADIO: same mark as above. Put back at rmmod.
 *
 * pins=1: the stock pin modes of the modem RF interface (stock DT
 * gpio_init_default, camera_port/dts/stock_running.decompiled.dts:663):
 * mode 1 for BPI_BUS 52-55,57,69-72,74-78, RFIC0_BSI_D1/D0 59/60,
 * MIPI0-3 61-68, RFIC0_BSI_EN/CK 167/168. Mode field only, through the
 * GPIO_MODE SET/CLR registers (+0x4/+0x8, atomic per bit), so no
 * read-modify-write race with the pinctrl driver. Run 4/5 read mode 0 for
 * all of them. Undone at rmmod.
 * >>> RADIO: connects the modem's RF front-end control lines. With the RF
 * >>> LDOs and VPA off nothing transmits, but mark it like apply.
 *
 * All writes use the PMIC set/clear registers or a single-bit update, are
 * logged with old/new value, and are undone at rmmod (except when
 * keep=1).
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

static bool apply;
module_param(apply, bool, 0444);
static bool force_rf;
module_param(force_rf, bool, 0444);
static bool pins;
module_param(pins, bool, 0444);
static bool keep;
module_param(keep, bool, 0444);

#define TOP_CON		0x001e	/* b0 IN0_EN b1 IN0_HW_MODE b2 IN1_EN b3 IN1_HW_MODE */
#define DCXO_CW00	0x0788
#define DCXO_CW23	0x07be	/* b0 XO_BB_LPM_CEL (upmu_hw.h:4984) */
#define VMODEM_ELR0	0x15a6	/* RG_BUCK_VMODEM_VOSEL [6:0] */
#define VMODEM_DBG0	0x159e	/* DA_VMODEM_VOSEL [6:0] */
#define VPA_CON0	0x1788	/* b0 RG_BUCK_VPA_EN */
#define VPA_CON1	0x178a	/* RG_BUCK_VPA_VOSEL [5:0] */
#define VPA_DBG1	0x1794	/* b0 DA_VPA_EN */

struct ldo {
	const char *name;
	u16 con0;	/* +2 OP_EN, +4 SET, +6 CLR, +8 OP_CFG, +10 SET, +12 CLR */
	u16 con1;	/* b15 DA_EN (real output) */
	bool rf;	/* stock: HW1 (SRCLKEN1) ON/OFF */
};

static const struct ldo ldos[] = {
	{ "vfe28",  0x1c08, 0x1c16, true },
	{ "vrf18",  0x1c1c, 0x1c2a, true },
	{ "vrf12",  0x1c30, 0x1c3e, true },
	/* stock LP init: vsim SW_OP_EN (bit 0) = 1, HW bits untouched */
	{ "vsim1",  0x1d48, 0x1d56, false },
	{ "vsim2",  0x1d5c, 0x1d6a, false },
	{ "vxo22",  0x1a88, 0x1a96, false },
	{ "vbif28", 0x1d9e, 0x1dac, false },
};
#define OP_EN(l)	((l)->con0 + 0x2)
#define OP_EN_SET(l)	((l)->con0 + 0x4)
#define OP_EN_CLR(l)	((l)->con0 + 0x6)
#define OP_CFG(l)	((l)->con0 + 0x8)
#define OP_CFG_SET(l)	((l)->con0 + 0xa)
#define OP_CFG_CLR(l)	((l)->con0 + 0xc)
#define HW1		BIT(2)

/* pins: mode field = 0x10005300 + (pin / 8) * 0x10, 4 bits at (pin % 8) * 4;
 * input level = 0x10005200 + (pin / 32) * 0x10, bit pin % 32
 * (mainline pinctrl-mt6768.c:19-29). Expected mode 1 for all of these. */
static const u16 dump_pins[] = { 46, 47, 148, 149, 155, 156, 157, 167, 168,
			    172, 173, 174, 52, 53, 54, 55, 56, 57, 58, 59, 60,
			    61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73,
			    74, 75, 76, 77, 78 };
/* stock dws table (stock.dts:663 gpio_init_default, applied by preloader):
 * mode 1 for all of them except 56 (swtp EINT), 58 (unused BSI_D2) and 73
 * (GPIO out low). */

static const u16 stock_mode1[] = { 52, 53, 54, 55, 57, 59, 60, 61, 62, 63, 64,
	65, 66, 67, 68, 69, 70, 71, 72, 74, 75, 76, 77, 78, 167, 168 };
static u8 saved_mode[ARRAY_SIZE(stock_mode1)];
static bool did_pins;

static void set_mode(void __iomem *g, u16 p, u32 mode)
{
	u32 reg = 0x300 + (p / 8) * 0x10, sh = (p % 8) * 4;

	writel(0xfu << sh, g + reg + 0x8);	/* GPIO_MODE CLR */
	writel(mode << sh, g + reg + 0x4);	/* GPIO_MODE SET */
}

static u32 get_mode(void __iomem *g, u16 p)
{
	return (readl(g + 0x300 + (p / 8) * 0x10) >> ((p % 8) * 4)) & 0xf;
}

static void do_pins(bool on)
{
	void __iomem *g = ioremap(0x10005000, 0x1000);
	int i;

	if (!g)
		return;
	for (i = 0; i < ARRAY_SIZE(stock_mode1); i++) {
		u16 p = stock_mode1[i];

		if (on) {
			saved_mode[i] = get_mode(g, p);
			if (saved_mode[i] != 1)
				set_mode(g, p, 1);
			pr_info("mdrails: pin %u mode %u->%u\n", p, saved_mode[i], get_mode(g, p));
		} else if (saved_mode[i] != 1) {
			set_mode(g, p, saved_mode[i]);
		}
	}
	iounmap(g);
	did_pins = on;
}

static struct regmap *pmic;
static u32 saved_op_en[3], saved_op_cfg[3], saved_con0[3], saved_cw23;
static bool did_op[3], did_rf[3], did_cw23;

static bool rd_failed;

static u32 rd(u16 reg)
{
	u32 v = 0xdead;

	if (regmap_read(pmic, reg, &v)) {
		pr_err("mdrails: read 0x%04x failed\n", reg);
		rd_failed = true;
	}
	return v;
}

static void dump_soc(const char *when)
{
	void __iomem *b;

	/* INFRA_AO_MD_SRCCLKENA (infracfg_ao 0x10001000 + 0xf0c; run 4 read
	 * 0x10000f0c = topckgen by mistake), stock 0x21 in the low byte */
	b = ioremap(0x10001f0c, 4);
	if (b) {
		pr_info("mdrails: %s infracfg_ao+0xf0c=0x%08x\n", when, readl(b));
		iounmap(b);
	}
	/* SPM_CLK_CON (+0x0c: b13 SRCLKEN0_EN, b14 SRCLKEN1_EN, b8:6
	 * EXT_SRCCLKEN_MASK) and SPM_CLK_SETTLE (+0x10: b24:23
	 * EXT_SRCCLKEN_STA), vendor spm/plat_k68/mtk_spm_reg.h:479-495,862-866 */
	b = ioremap(0x10006000, 0x20);
	if (b) {
		pr_info("mdrails: %s SPM_CLK_CON=0x%08x SPM_CLK_SETTLE=0x%08x\n",
			when, readl(b + 0x0c), readl(b + 0x10));
		iounmap(b);
	}
}

static void dump(const char *when)
{
	void __iomem *gpio;
	u32 v;
	int i;

	for (i = 0; i < ARRAY_SIZE(ldos); i++) {
		const struct ldo *l = &ldos[i];
		u32 con0 = rd(l->con0), en = rd(OP_EN(l)), cfg = rd(OP_CFG(l));

		pr_info("mdrails: %s %-6s CON0=0x%04x(en=%u) OP_EN=0x%04x(sw=%u hw0=%u hw1=%u hw2=%u) OP_CFG=0x%04x CON1=0x%04x(da_en=%lu)\n",
			when, l->name, con0, con0 & 1, en, en & 1, (en >> 1) & 1,
			(en >> 2) & 1, (en >> 3) & 1, cfg, rd(l->con1),
			(rd(l->con1) >> 15) & 1UL);
	}
	pr_info("mdrails: %s vpa CON0=0x%04x VOSEL=0x%02x DA_EN=%u\n", when,
		rd(VPA_CON0), rd(VPA_CON1) & 0x3f, rd(VPA_DBG1) & 1);
	pr_info("mdrails: %s vmodem RG_VOSEL=0x%02x DA_VOSEL=0x%02x\n", when,
		rd(VMODEM_ELR0) & 0x7f, rd(VMODEM_DBG0) & 0x7f);
	v = rd(TOP_CON);
	pr_info("mdrails: %s TOP_CON=0x%04x (in0_hw=%u in1_hw=%u, stock golden 0xA under mask 0xA)\n",
		when, v, (v >> 1) & 1, (v >> 3) & 1);
	v = rd(DCXO_CW00);
	pr_info("mdrails: %s DCXO_CW00=0x%04x XO_CEL mode=%u en_m=%u bb_lpm=%u; CW23=0x%04x\n",
		when, v, (v >> 9) & 3, (v >> 11) & 1, (v >> 12) & 1,
		rd(DCXO_CW23));

	gpio = ioremap(0x10005000, 0x1000);
	if (!gpio)
		return;
	for (i = 0; i < ARRAY_SIZE(dump_pins); i++) {
		u16 p = dump_pins[i];
		u32 mode = (readl(gpio + 0x300 + (p / 8) * 0x10) >> ((p % 8) * 4)) & 0xf;
		u32 din = (readl(gpio + 0x200 + (p / 32) * 0x10) >> (p % 32)) & 1;

		pr_info("mdrails: %s pin %u mode=%u in=%u\n", when, p, mode, din);
	}
	iounmap(gpio);
	dump_soc(when);
}

static int __init mdrails_init(void)
{
	struct platform_device *pdev;
	struct device_node *np;
	int i;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6358");
	if (!np)
		return -ENODEV;
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return -ENODEV;
	pmic = dev_get_regmap(pdev->dev.parent, NULL);	/* the pwrap regmap */
	put_device(&pdev->dev);
	if (!pmic)
		return -ENODEV;

	dump("before");
	if (!apply && !force_rf && !pins) {
		pr_info("mdrails: RESULT mode=dump writes=0\n");
		return -ENODEV;	/* read only: do not stay loaded */
	}
	if (rd_failed) {
		pr_err("mdrails: RESULT mode=apply writes=0 why=a PMIC read failed\n");
		return -EIO;
	}

	for (i = 0; apply && i < 3; i++) {	/* ldos[0..2] are the RF LDOs */
		const struct ldo *l = &ldos[i];

		saved_op_en[i] = rd(OP_EN(l));
		saved_op_cfg[i] = rd(OP_CFG(l));
		if ((saved_op_en[i] & HW1) && !(saved_op_cfg[i] & HW1))
			continue;	/* already as stock */
		regmap_write(pmic, OP_EN_SET(l), HW1);
		regmap_write(pmic, OP_CFG_CLR(l), HW1);
		did_op[i] = true;
		pr_info("mdrails: %s OP_EN 0x%04x->0x%04x OP_CFG 0x%04x->0x%04x\n",
			l->name, saved_op_en[i], rd(OP_EN(l)),
			saved_op_cfg[i], rd(OP_CFG(l)));
	}
	if (apply) {
		saved_cw23 = rd(DCXO_CW23);
		if (saved_cw23 & 1) {
			regmap_update_bits(pmic, DCXO_CW23, 1, 0);
			did_cw23 = true;
			pr_info("mdrails: DCXO_CW23 0x%04x->0x%04x\n",
				saved_cw23, rd(DCXO_CW23));
		}
	}
	for (i = 0; force_rf && i < 3; i++) {
		const struct ldo *l = &ldos[i];

		saved_con0[i] = rd(l->con0);
		if (saved_con0[i] & 1)
			continue;
		regmap_update_bits(pmic, l->con0, 1, 1);
		did_rf[i] = true;
		pr_info("mdrails: %s RG_EN forced on (CON0 0x%04x->0x%04x)\n",
			l->name, saved_con0[i], rd(l->con0));
	}
	if (pins)
		do_pins(true);
	dump("after");
	pr_info("mdrails: RESULT mode=%s%s (stays loaded; rmmod mdrails undoes the writes unless keep=1)\n",
		force_rf ? "apply+force_rf" : apply ? "apply" : "none", pins ? "+pins" : "");
	return 0;
}

static void __exit mdrails_exit(void)
{
	int i;

	if (keep)
		return;
	if (did_pins)
		do_pins(false);
	for (i = 0; i < 3; i++) {
		const struct ldo *l = &ldos[i];

		if (did_rf[i])
			regmap_update_bits(pmic, l->con0, 1, 0);
		if (did_op[i]) {
			if (!(saved_op_en[i] & HW1))
				regmap_write(pmic, OP_EN_CLR(l), HW1);
			if (saved_op_cfg[i] & HW1)
				regmap_write(pmic, OP_CFG_SET(l), HW1);
		}
	}
	if (did_cw23)
		regmap_update_bits(pmic, DCXO_CW23, 1, saved_cw23 & 1);
	dump("rmmod");
}

module_init(mdrails_init);
module_exit(mdrails_exit);
MODULE_DESCRIPTION("MT6358 modem rail state dump / stock LP setting (sketch)");
MODULE_LICENSE("GPL");

/*
 * Replacement for compat/ccci_stubs.c:141 (sketch). The modem passes the
 * number that IPC_RPC_GET_GPIO_NUM_OP returned, i.e. the pin cell from
 * gpio_usage_mapping (our of_get_named_gpio returns args[0]); read the pad
 * input register, valid in any pin mode (the SIM hot-plug pins are in mode 1,
 * MD_INT1/MD_INT2). Read only.
 *
 * int ccci_compat_gpio_get_value(unsigned int gpio)
 * {
 *	static void __iomem *din;
 *
 *	if (gpio > 179)
 *		return -EINVAL;
 *	if (!din)
 *		din = ioremap(0x10005200, 0x100);	// DIN0..DIN5
 *	if (!din)
 *		return 0;
 *	return (readl(din + (gpio / 32) * 0x10) >> (gpio % 32)) & 1;
 * }
 */
