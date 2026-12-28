// SPDX-License-Identifier: GPL-2.0
/*
 * dsi_dcs_peek - read a few DCS registers of an already bound MIPI DSI panel.
 *
 * Bring-up tool for the Redmi Note 9 (merlin) display. It sends DCS *read*
 * commands only, through the panel's own mipi_dsi_device, and prints the
 * answers. It changes no panel register. (Reading 0x05 clears the panel's DSI
 * error counter, that is what the register is for.)
 *
 * Why: the DSI host reports "command sent" whether a panel listens or not, so
 * a bound panel driver proves nothing. An answer to a read proves that the
 * panel has power, is out of reset, and that the LP link works in both
 * directions. Register 0x0a tells what the panel thinks it is doing:
 * the stock kernel's ESD check expects 0x9c there
 * (drivers/misc/mediatek/lcm/nt36672A_fhdp_dsi_vdo_tianma/
 *  nt36672A_fhdp_dsi_vdo_tianma.c:285-287) = booster on, sleep out, normal
 * mode, display on.
 *
 * insmod dsi_dcs_peek.ko [node=/soc/dsi@14014000/panel@0] [force=1]
 * The reads run once, in module init; read the result with dmesg, then rmmod.
 *
 * Safety: mtk_dsi's transfer function reads DSI registers first. If the
 * display pipeline is off the DSI clocks are gated and such a read hangs the
 * SoC. So the module refuses to run unless the DRM panel is in the "enabled"
 * state (force=1 skips the check: do not use it).
 * While the pipeline is in video mode mtk_dsi stops the video, sends the
 * command in command mode and starts the video again
 * (drivers/gpu/drm/mediatek/mtk_dsi.c mtk_dsi_host_transfer), so the picture
 * blinks once per read.
 */

#include <linux/module.h>
#include <linux/of.h>
#include <linux/delay.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_panel.h>

static char *node = "/soc/dsi@14014000/panel@0";
module_param(node, charp, 0444);
MODULE_PARM_DESC(node, "device tree path of the panel node");

static bool force;
module_param(force, bool, 0444);
MODULE_PARM_DESC(force, "read even if the panel is not in the enabled state (can hang the SoC)");

struct peek {
	u8 cmd;
	u8 len;
	const char *what;
};

static const struct peek peeks[] = {
	{ 0x0a, 1, "RDDPM power mode; stock ESD check expects 9c" },
	{ 0x0b, 1, "RDDMADCTL" },
	{ 0x0c, 1, "RDDCOLMOD pixel format; 77 = 24 bit" },
	{ 0x0d, 1, "RDDIM image mode" },
	{ 0x0e, 1, "RDDSM signal mode" },
	{ 0x0f, 1, "RDDSDR self diagnostic" },
	{ 0x05, 1, "RDNUMED DSI error count (cleared by this read)" },
	{ 0x52, 1, "RDDISBV brightness; init wrote 51 = ff" },
	{ 0x54, 1, "RDCTRLD; init wrote 53 = 24" },
	{ 0x56, 1, "RDCABC; init wrote 55 = 00" },
	{ 0xda, 1, "ID1" },
	{ 0xdb, 1, "ID2" },
	{ 0xdc, 1, "ID3" },
	{ 0xa1, 4, "DDB; stock LK lcm_compare_id wants bytes 2,3 = 19 11" },
};

static int __init dsi_dcs_peek_init(void)
{
	struct mipi_dsi_device *dsi;
	struct drm_panel *panel;
	struct device_node *np;
	int answered = 0;
	int i;

	np = of_find_node_by_path(node);
	if (!np) {
		pr_err("dsi_dcs_peek: no device tree node %s\n", node);
		return -ENODEV;
	}

	dsi = of_find_mipi_dsi_device_by_node(np);
	panel = of_drm_find_panel(np);
	of_node_put(np);
	if (!dsi) {
		pr_err("dsi_dcs_peek: no DSI device for %s\n", node);
		return -ENODEV;
	}
	if (IS_ERR(panel)) {
		pr_err("dsi_dcs_peek: no DRM panel for %s (%ld)\n", node,
		       PTR_ERR(panel));
		put_device(&dsi->dev);
		return -ENODEV;
	}

	pr_info("dsi_dcs_peek: %s driver %s, panel prepared=%d enabled=%d, lanes %u, mode_flags 0x%lx\n",
		dev_name(&dsi->dev),
		dsi->dev.driver ? dsi->dev.driver->name : "(none)",
		panel->prepared, panel->enabled, dsi->lanes, dsi->mode_flags);

	if (!panel->enabled && !force) {
		pr_err("dsi_dcs_peek: panel is not enabled (display blanked or off): not reading, the DSI host may be clock gated\n");
		put_device(&dsi->dev);
		return -EBUSY;
	}

	for (i = 0; i < ARRAY_SIZE(peeks); i++) {
		u8 buf[8] = { 0 };
		ssize_t ret;

		ret = mipi_dsi_dcs_read(dsi, peeks[i].cmd, buf, peeks[i].len);
		if (ret < 0) {
			pr_info("dsi_dcs_peek: read %02x: error %zd  (%s)\n",
				peeks[i].cmd, ret, peeks[i].what);
		} else if (ret == 0) {
			pr_info("dsi_dcs_peek: read %02x: no data  (%s)\n",
				peeks[i].cmd, peeks[i].what);
		} else {
			answered++;
			pr_info("dsi_dcs_peek: read %02x: %*ph  (%s)\n",
				peeks[i].cmd, (int)ret, buf, peeks[i].what);
		}
		msleep(20);
	}

	pr_info("dsi_dcs_peek: %d of %zu reads answered\n", answered,
		ARRAY_SIZE(peeks));

	put_device(&dsi->dev);
	return 0;
}

static void __exit dsi_dcs_peek_exit(void)
{
}

module_init(dsi_dcs_peek_init);
module_exit(dsi_dcs_peek_exit);

MODULE_DESCRIPTION("Read-only DCS register reads from a bound DSI panel (bring-up tool)");
MODULE_LICENSE("GPL");
