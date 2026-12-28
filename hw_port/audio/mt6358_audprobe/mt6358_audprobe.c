// SPDX-License-Identifier: GPL-2.0
/*
 * Test helper for the MT6358 audio downlink of the Redmi Note 9 (merlin).
 *
 * The MT6358 has a "trim buffer": an amplifier whose input can be switched to
 * one of the audio outputs (HPL, HPR, HSP, HSN, LOLP, LOLN) and whose output
 * goes to the PMIC ADC channel "hp_ofs_cal". The vendor codec driver uses it
 * to measure the DC offset of the headphone amplifier. Mainline has no control
 * for it. With this module a script can select the input and then read the
 * voltage through the normal IIO sysfs file, so a DC level played through the
 * downlink can be seen electrically, without any sound.
 *
 * debugfs, directory mt6358-audprobe:
 *   regs     read only: the audio downlink registers of the PMIC, with names
 *   trimbuf  read: current setting
 *            write "<input> [gain_db]" or "off"            *** NOT READ-ONLY ***
 *            input: open hpl hpr hsp hsn lolp loln refn avss28 gnd
 *            gain_db: 0 6 12 18 (default 0)
 *
 * Writing "trimbuf" changes AUDDEC_ANA_CON8 bits [6:0], AUDDEC_ANA_CON9 bit 1
 * and AUXADC_CON10 bits [2:0]. "off" and unloading the module put all three
 * back as they were found. Nothing else is ever written.
 *
 * Use it only while a playback stream is running: the buffer is supplied by
 * the 1.5 V LDO that the codec switches on with the output path, and the codec
 * rewrites AUDDEC_ANA_CON9 when an output powers up or down. Write "off"
 * before the stream ends.
 *
 * Vendor source ("C:" = line of sound/soc/codecs/mt6358.c of the vendor tree):
 *   input numbers C:3864-3877, gain C:3879-3884, the three register fields
 *   C:3886-3905, "Enable Trim buffer VA28 reference" = AUDDEC_ANA_CON9 bit 1
 *   C:4323-4325 and C:2135-2137, ADC averaging C:4816-4817 (AUXADC_AVG_256 = 7,
 *   C:103-110).
 *
 * NOT TESTED ON HARDWARE. It was compiled against the running kernel only.
 */

#include <linux/debugfs.h>
#include <linux/mfd/mt6397/core.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#define MT6358_AUXADC_CON10		0x11a0
#define MT6358_AUDDEC_ANA_CON8		0x2418
#define MT6358_AUDDEC_ANA_CON9		0x241a
#define TRIMBUF_VA28_REF		0x0002	/* bit 1 of RG_ABIDEC_RSVD0_VA28 */
#define TRIMBUF_MUX_MASK		0x000f	/* RG_AUDTRIMBUF_INPUTMUXSEL */
#define TRIMBUF_GAIN_MASK		0x0030	/* RG_AUDTRIMBUF_GAINSEL */
#define TRIMBUF_GAIN_SFT		4
#define TRIMBUF_EN			0x0040	/* RG_AUDTRIMBUF_EN */
#define TRIMBUF_ALL			0x007f
#define AUXADC_AVG_MASK			0x0007
#define AUXADC_AVG_256			7

static const char * const trim_inputs[] = {	/* C:3864-3877 */
	"open", "hpl", "hpr", "hsp", "hsn", "lolp", "loln", "refn",
	"avss28", "avss28_2", "unused", "gnd",
};

struct reg_name {
	u16 reg;
	const char *name;
};

/* Addresses from mainline sound/soc/codecs/mt6358.h (same as the vendor's). */
static const struct reg_name dl_regs[] = {
	{ 0x0030, "SMT_CON1" },
	{ 0x003c, "DRV_CON3" },
	{ 0x0088, "GPIO_DIR0" },
	{ 0x00d8, "GPIO_MODE2" },
	{ 0x00de, "GPIO_MODE3" },
	{ 0x010c, "TOP_CKPDN_CON0" },
	{ 0x07ac, "DCXO_CW14" },
	{ 0x11a0, "AUXADC_CON10" },
	{ 0x220c, "AUD_TOP_CKPDN_CON0" },
	{ 0x223a, "AUDNCP_CLKDIV_CON0" },
	{ 0x223c, "AUDNCP_CLKDIV_CON1" },
	{ 0x223e, "AUDNCP_CLKDIV_CON2" },
	{ 0x2240, "AUDNCP_CLKDIV_CON3" },
	{ 0x2242, "AUDNCP_CLKDIV_CON4" },
	{ 0x2288, "AFE_UL_DL_CON0" },
	{ 0x228a, "AFE_DL_SRC2_CON0_L" },
	{ 0x2290, "AFE_TOP_CON0" },
	{ 0x2292, "AUDIO_TOP_CON0" },
	{ 0x2296, "AFUNC_AUD_CON0" },
	{ 0x229a, "AFUNC_AUD_CON2" },
	{ 0x22a4, "AFUNC_AUD_MON0" },
	{ 0x22a8, "AFE_ADDA_MTKAIF_FIFO_CFG0" },
	{ 0x22aa, "AFE_ADDA_MTKAIF_FIFO_LOG_MON1" },
	{ 0x22ac, "AFE_ADDA_MTKAIF_MON0" },
	{ 0x22ae, "AFE_ADDA_MTKAIF_MON1" },
	{ 0x22b0, "AFE_ADDA_MTKAIF_MON2" },
	{ 0x22b2, "AFE_ADDA_MTKAIF_MON3" },
	{ 0x22b4, "AFE_ADDA_MTKAIF_CFG0" },
	{ 0x22b6, "AFE_ADDA_MTKAIF_RX_CFG0" },
	{ 0x22b8, "AFE_ADDA_MTKAIF_RX_CFG1" },
	{ 0x22ba, "AFE_ADDA_MTKAIF_RX_CFG2" },
	{ 0x22bc, "AFE_ADDA_MTKAIF_RX_CFG3" },
	{ 0x22c0, "AFE_SGEN_CFG0" },
	{ 0x22c2, "AFE_SGEN_CFG1" },
	{ 0x22cc, "AFE_AUD_PAD_TOP" },
	{ 0x2408, "AUDDEC_ANA_CON0" },
	{ 0x240a, "AUDDEC_ANA_CON1" },
	{ 0x240c, "AUDDEC_ANA_CON2" },
	{ 0x240e, "AUDDEC_ANA_CON3" },
	{ 0x2410, "AUDDEC_ANA_CON4" },
	{ 0x2412, "AUDDEC_ANA_CON5" },
	{ 0x2414, "AUDDEC_ANA_CON6" },
	{ 0x2416, "AUDDEC_ANA_CON7" },
	{ 0x2418, "AUDDEC_ANA_CON8" },
	{ 0x241a, "AUDDEC_ANA_CON9" },
	{ 0x241c, "AUDDEC_ANA_CON10" },
	{ 0x241e, "AUDDEC_ANA_CON11" },
	{ 0x2420, "AUDDEC_ANA_CON12" },
	{ 0x2422, "AUDDEC_ANA_CON13" },
	{ 0x2424, "AUDDEC_ANA_CON14" },
	{ 0x2426, "AUDDEC_ANA_CON15" },
	{ 0x2488, "ZCD_CON0" },
	{ 0x248a, "ZCD_CON1" },
	{ 0x248c, "ZCD_CON2" },
	{ 0x248e, "ZCD_CON3" },
	{ 0x2522, "ACCDET_CON13" },
};

static struct regmap *pmic_regmap;
static struct device *pmic_dev;
static struct dentry *dbg_dir;
static DEFINE_MUTEX(probe_lock);
static bool trim_active;
static unsigned int saved_con8, saved_con9, saved_auxadc10;

static int regs_show(struct seq_file *s, void *unused)
{
	unsigned int i, val;

	for (i = 0; i < ARRAY_SIZE(dl_regs); i++) {
		if (regmap_read(pmic_regmap, dl_regs[i].reg, &val))
			seq_printf(s, "%04x: ---- %s\n", dl_regs[i].reg,
				   dl_regs[i].name);
		else
			seq_printf(s, "%04x: %04x %s\n", dl_regs[i].reg, val,
				   dl_regs[i].name);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(regs);

static void trimbuf_off(void)
{
	if (!trim_active)
		return;
	/* disable first (C:3900-3905), then put the fields back */
	regmap_update_bits(pmic_regmap, MT6358_AUDDEC_ANA_CON8, TRIMBUF_EN, 0);
	regmap_update_bits(pmic_regmap, MT6358_AUDDEC_ANA_CON8, TRIMBUF_ALL,
			   saved_con8);
	regmap_update_bits(pmic_regmap, MT6358_AUDDEC_ANA_CON9,
			   TRIMBUF_VA28_REF, saved_con9);
	regmap_update_bits(pmic_regmap, MT6358_AUXADC_CON10, AUXADC_AVG_MASK,
			   saved_auxadc10);
	trim_active = false;
}

static int trimbuf_show(struct seq_file *s, void *unused)
{
	unsigned int con8 = 0, con9 = 0, a10 = 0;

	mutex_lock(&probe_lock);
	regmap_read(pmic_regmap, MT6358_AUDDEC_ANA_CON8, &con8);
	regmap_read(pmic_regmap, MT6358_AUDDEC_ANA_CON9, &con9);
	regmap_read(pmic_regmap, MT6358_AUXADC_CON10, &a10);
	seq_printf(s, "input=%s gain_db=%u enabled=%u va28_ref=%u by_module=%u AUDDEC_ANA_CON8=0x%04x AUDDEC_ANA_CON9=0x%04x AUXADC_CON10=0x%04x\n",
		   (con8 & TRIMBUF_MUX_MASK) < ARRAY_SIZE(trim_inputs) ?
		   trim_inputs[con8 & TRIMBUF_MUX_MASK] : "?",
		   ((con8 & TRIMBUF_GAIN_MASK) >> TRIMBUF_GAIN_SFT) * 6,
		   !!(con8 & TRIMBUF_EN), !!(con9 & TRIMBUF_VA28_REF),
		   trim_active, con8, con9, a10);
	mutex_unlock(&probe_lock);
	return 0;
}

static int trimbuf_open(struct inode *inode, struct file *file)
{
	return single_open(file, trimbuf_show, inode->i_private);
}

static ssize_t trimbuf_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	char buf[32], name[16];
	unsigned int gain = 0;
	int n, mux;

	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = 0;
	n = sscanf(buf, "%15s %u", name, &gain);
	if (n < 1)
		return -EINVAL;

	mutex_lock(&probe_lock);
	if (!strcmp(name, "off")) {
		trimbuf_off();
		mutex_unlock(&probe_lock);
		return count;
	}
	mux = match_string(trim_inputs, ARRAY_SIZE(trim_inputs), name);
	if (mux < 0 || gain > 18 || gain % 6) {
		mutex_unlock(&probe_lock);
		return -EINVAL;
	}
	if (!trim_active) {
		regmap_read(pmic_regmap, MT6358_AUDDEC_ANA_CON8, &saved_con8);
		regmap_read(pmic_regmap, MT6358_AUDDEC_ANA_CON9, &saved_con9);
		regmap_read(pmic_regmap, MT6358_AUXADC_CON10, &saved_auxadc10);
		saved_con8 &= TRIMBUF_ALL;
		saved_con9 &= TRIMBUF_VA28_REF;
		saved_auxadc10 &= AUXADC_AVG_MASK;
		trim_active = true;
		/* 256 samples per ADC reading (C:4816-4817) */
		regmap_update_bits(pmic_regmap, MT6358_AUXADC_CON10,
				   AUXADC_AVG_MASK, AUXADC_AVG_256);
		/* trim buffer VA28 reference (C:4323-4325) */
		regmap_update_bits(pmic_regmap, MT6358_AUDDEC_ANA_CON9,
				   TRIMBUF_VA28_REF, TRIMBUF_VA28_REF);
	}
	/* input, gain, enable: the order of C:4826-4828 */
	regmap_update_bits(pmic_regmap, MT6358_AUDDEC_ANA_CON8,
			   TRIMBUF_MUX_MASK, mux);
	regmap_update_bits(pmic_regmap, MT6358_AUDDEC_ANA_CON8,
			   TRIMBUF_GAIN_MASK, (gain / 6) << TRIMBUF_GAIN_SFT);
	regmap_update_bits(pmic_regmap, MT6358_AUDDEC_ANA_CON8,
			   TRIMBUF_EN, TRIMBUF_EN);
	mutex_unlock(&probe_lock);
	return count;
}

static const struct file_operations trimbuf_fops = {
	.owner = THIS_MODULE,
	.open = trimbuf_open,
	.read = seq_read,
	.write = trimbuf_write,
	.llseek = seq_lseek,
	.release = single_release,
};

static int __init audprobe_init(void)
{
	struct platform_device *pdev;
	struct mt6397_chip *chip;
	struct device_node *np;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6358");
	if (!np)
		return -ENODEV;
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return -ENODEV;
	chip = platform_get_drvdata(pdev);
	if (!chip || !chip->regmap) {
		put_device(&pdev->dev);
		return -ENODEV;
	}
	pmic_dev = &pdev->dev;
	pmic_regmap = chip->regmap;

	dbg_dir = debugfs_create_dir("mt6358-audprobe", NULL);
	debugfs_create_file("regs", 0444, dbg_dir, NULL, &regs_fops);
	debugfs_create_file("trimbuf", 0644, dbg_dir, NULL, &trimbuf_fops);
	pr_info("mt6358-audprobe: loaded; writing trimbuf changes PMIC registers\n");
	return 0;
}
module_init(audprobe_init);

static void __exit audprobe_exit(void)
{
	debugfs_remove_recursive(dbg_dir);
	mutex_lock(&probe_lock);
	trimbuf_off();
	mutex_unlock(&probe_lock);
	put_device(pmic_dev);
}
module_exit(audprobe_exit);

MODULE_DESCRIPTION("MT6358 audio downlink test helper (trim buffer to ADC)");
MODULE_LICENSE("GPL");
