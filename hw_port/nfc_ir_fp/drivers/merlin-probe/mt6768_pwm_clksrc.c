// SPDX-License-Identifier: GPL-2.0
/*
 * MT6768: read (and optionally set) the clock source of the SoC PWM channels.
 *
 * NOT TESTED ON HARDWARE.
 *
 * Why: the vendor PWM code of this SoC ("PWM_HW_V_1_0") selects the clock of
 * each PWM channel in infracfg_ao + 0x410, two bits per channel, and repeats
 * the value in bits 13:12:
 *   vendor drivers/misc/mediatek/pwm/mt6768/include/mach/mtk_pwm_prv.h:81-82
 *     PWM_CLK_SRC_CTRL = infracfg_ao + 0x410, PWM_BCLK_SW_CTRL_OFFSET = 12
 *   vendor drivers/misc/mediatek/pwm/mt6768/mtk_pwm_hal.c:564-598
 *     0 = 32K, 1 = 26M, 2 = 78M ("not recommend"), 3 = 66M ("topckgen default")
 * The vendor IR transmitter always selects 26M before it sends
 * (pwm/mtk_pwm.c:1133) and computes its timing for 26 MHz
 * (irtx/mtk_irtx_pwm.c:48).
 *
 * The mainline pwm-mediatek driver never writes this register. It computes
 * the period from the rate of its "pwmN" clock (infra_pwmN <- pwm_sel). If
 * the field selects something else than that clock, the carrier is off by
 * the ratio of the two rates. Its reset value is not known to us.
 *
 * Load without parameters: prints the register, changes nothing.
 *   insmod mt6768_pwm_clksrc.ko
 * Select a source for one channel the way the vendor code does:
 *   insmod mt6768_pwm_clksrc.ko channel=0 src=1     (1 = 26M)
 * Unloading does not restore the old value (it is printed at load).
 */

#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/regmap.h>

#define PWM_CLK_SRC_CTRL	0x410
#define PWM_BCLK_SW_CTRL_SHIFT	12

static int channel;
module_param(channel, int, 0444);
MODULE_PARM_DESC(channel, "PWM channel 0..5 (IR LED: 0)");

static int src = -1;
module_param(src, int, 0444);
MODULE_PARM_DESC(src, "-1: only print; 0 32K, 1 26M, 2 78M, 3 topckgen");

static const char * const src_name[] = { "32K", "26M", "78M", "topckgen" };

static void show(const char *when, u32 val)
{
	pr_info("mt6768_pwm_clksrc: %s infracfg_ao+0x410 = 0x%08x: pwm0=%s pwm1=%s pwm2=%s pwm3=%s pwm4=%s pwm5=%s bclk_sw=%u\n",
		when, val,
		src_name[val & 3], src_name[(val >> 2) & 3],
		src_name[(val >> 4) & 3], src_name[(val >> 6) & 3],
		src_name[(val >> 8) & 3], src_name[(val >> 10) & 3],
		(val >> PWM_BCLK_SW_CTRL_SHIFT) & 3);
}

static int __init mt6768_pwm_clksrc_init(void)
{
	struct regmap *infra;
	u32 val, mask, bits;
	int ret;

	if (channel < 0 || channel > 5 || src < -1 || src > 3)
		return -EINVAL;

	infra = syscon_regmap_lookup_by_compatible("mediatek,mt6768-infracfg-ao");
	if (IS_ERR(infra)) {
		pr_err("mt6768_pwm_clksrc: no infracfg_ao syscon: %ld\n",
		       PTR_ERR(infra));
		return PTR_ERR(infra);
	}

	ret = regmap_read(infra, PWM_CLK_SRC_CTRL, &val);
	if (ret)
		return ret;
	show("now", val);

	if (src < 0)
		return 0;

	/* mtk_pwm_hal.c:564-598: clear both fields, then set both */
	mask = (3 << (channel * 2)) | (3 << PWM_BCLK_SW_CTRL_SHIFT);
	bits = (src << (channel * 2)) | (src << PWM_BCLK_SW_CTRL_SHIFT);
	ret = regmap_update_bits(infra, PWM_CLK_SRC_CTRL, mask, bits);
	if (ret)
		return ret;

	ret = regmap_read(infra, PWM_CLK_SRC_CTRL, &val);
	if (ret)
		return ret;
	show("set", val);

	return 0;
}

static void __exit mt6768_pwm_clksrc_exit(void)
{
}

module_init(mt6768_pwm_clksrc_init);
module_exit(mt6768_pwm_clksrc_exit);

MODULE_DESCRIPTION("MT6768 PWM clock source probe (infracfg_ao + 0x410)");
MODULE_LICENSE("GPL");
