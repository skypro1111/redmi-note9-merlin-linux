// SPDX-License-Identifier: GPL-2.0
/*
 * MT6358: read (and optionally force on) the XO_NFC clock buffer, the 26 MHz
 * reference of the NFC controller.
 *
 * NOT TESTED ON HARDWARE.
 *
 * The buffer is XO_EXTBUF3 in PMIC register DCXO_CW00:
 *   vendor include/linux/mfd/mt6358/registers.h:342-344
 *     DCXO_CW00 0x788, DCXO_CW00_SET 0x78a, DCXO_CW00_CLR 0x78c
 *   vendor include/linux/mfd/mt6358/registers.h:4420-4425
 *     XO_EXTBUF3_MODE mask 0x3 shift 6, XO_EXTBUF3_EN_M mask 0x1 shift 8
 *   vendor drivers/misc/mediatek/base/power/clkbuf_v1/mt6768/mtk_clkbuf_hw.c:83-86
 *     mode 0 BUF_MAN_M (software, EN_M decides), 1 EN_BB_M, 2 SIG_CTRL_M,
 *     3 CO_BUF_M
 *
 * On the stock system nothing in the kernel switches this buffer for NFC:
 * the chip's clock request pin (GPIO11 in mode SRCLKENAI0) makes the PMIC
 * wrapper do it (DCXO_ENABLE bit 0 and DCXO_NFC_ADR/WDATA at pwrap + 0x190 to
 * 0x1b0, written by the preloader). Whether that still works under the
 * mainline kernel is not known. This module shows the register, and can
 * switch the buffer on by software as the vendor's CLK_BUF_FORCE_ON does
 * (mtk_clkbuf_hw.c:386-399) if the hardware path turns out dead.
 *
 * Load without parameters: prints DCXO_CW00, changes nothing.
 *   insmod mt6358_xo_nfc.ko
 * Force the buffer on (the old bits are put back at rmmod):
 *   insmod mt6358_xo_nfc.ko force_on=1
 *
 * Only bits 8:6 (buffer 3) are ever written, through the PMIC's own
 * set/clear registers. The other buffers (SoC, WiFi/BT, modem) are not
 * touched.
 */

#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

#define MT6358_DCXO_CW00	0x788
#define MT6358_DCXO_CW00_SET	0x78a
#define MT6358_DCXO_CW00_CLR	0x78c
#define XO_EXTBUF3_MODE		(0x3 << 6)
#define XO_EXTBUF3_EN_M		BIT(8)
#define XO_EXTBUF3_BITS		(XO_EXTBUF3_MODE | XO_EXTBUF3_EN_M)

static bool force_on;
module_param(force_on, bool, 0444);
MODULE_PARM_DESC(force_on, "1: buffer 3 to software mode and enabled");

static struct regmap *pmic;
static u32 saved;
static bool changed;

static void show(const char *when, u32 val)
{
	pr_info("mt6358_xo_nfc: %s DCXO_CW00 = 0x%04x: XO_NFC mode=%u en_m=%u\n",
		when, val, (val >> 6) & 3, (val >> 8) & 1);
}

static int __init mt6358_xo_nfc_init(void)
{
	struct platform_device *pdev;
	struct device_node *np;
	u32 val;
	int ret;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6358");
	if (!np)
		return -ENODEV;
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return -ENODEV;

	/* same lookup as mt6397-core: the regmap belongs to the pwrap device */
	pmic = dev_get_regmap(pdev->dev.parent, NULL);
	put_device(&pdev->dev);
	if (!pmic) {
		pr_err("mt6358_xo_nfc: no PMIC regmap\n");
		return -ENODEV;
	}

	ret = regmap_read(pmic, MT6358_DCXO_CW00, &val);
	if (ret)
		return ret;
	show("now", val);

	if (!force_on)
		return 0;

	saved = val & XO_EXTBUF3_BITS;
	/* mtk_clkbuf_hw.c:391-398, without the pwrap DCXO_ENABLE write */
	ret = regmap_write(pmic, MT6358_DCXO_CW00_CLR, XO_EXTBUF3_MODE);
	if (ret)
		return ret;
	changed = true;
	ret = regmap_write(pmic, MT6358_DCXO_CW00_SET, XO_EXTBUF3_EN_M);
	if (ret)
		return ret;

	ret = regmap_read(pmic, MT6358_DCXO_CW00, &val);
	if (ret)
		return ret;
	show("forced", val);

	return 0;
}

static void __exit mt6358_xo_nfc_exit(void)
{
	u32 val;

	if (!changed)
		return;

	regmap_write(pmic, MT6358_DCXO_CW00_CLR, XO_EXTBUF3_BITS);
	if (saved)
		regmap_write(pmic, MT6358_DCXO_CW00_SET, saved);
	if (!regmap_read(pmic, MT6358_DCXO_CW00, &val))
		show("restored", val);
}

module_init(mt6358_xo_nfc_init);
module_exit(mt6358_xo_nfc_exit);

MODULE_DESCRIPTION("MT6358 XO_NFC clock buffer probe");
MODULE_LICENSE("GPL");
