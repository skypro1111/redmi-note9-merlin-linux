// SPDX-License-Identifier: GPL-2.0
/*
 * Read or change MT6358 TOP_RST_MISC (0x14c) bit 1, RG_WDTRSTB_MODE, through the pwrap regmap.
 * bit 0 RG_WDTRSTB_EN: the AP watchdog reset line (WDTRSTB) resets the PMIC
 * bit 1 RG_WDTRSTB_MODE: what that reset does (layout from the sister MT6357 header)
 * Load with mode=0|1 to set the bit, mode=-1 (default) to only print. Unloads itself (returns -EAGAIN).
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/device.h>

static int mode = -1;
module_param(mode, int, 0);

#define TOP_RST_MISC 0x14c

static int __init pmic_rst_init(void)
{
	struct device *dev;
	struct regmap *map;
	unsigned int before = 0, after = 0;
	int ret;

	dev = bus_find_device_by_name(&platform_bus_type, NULL, "1000d000.pwrap");
	if (!dev)
		return -ENODEV;
	map = dev_get_regmap(dev, NULL);
	if (!map) {
		put_device(dev);
		return -ENODEV;
	}
	ret = regmap_read(map, TOP_RST_MISC, &before);
	if (!ret && (mode == 0 || mode == 1))
		ret = regmap_update_bits(map, TOP_RST_MISC, BIT(1), mode ? BIT(1) : 0);
	if (!ret)
		ret = regmap_read(map, TOP_RST_MISC, &after);
	pr_info("pmic_rst: TOP_RST_MISC before 0x%04x after 0x%04x (ret %d)\n", before, after, ret);
	put_device(dev);
	return -EAGAIN;
}
module_init(pmic_rst_init);
MODULE_LICENSE("GPL");
