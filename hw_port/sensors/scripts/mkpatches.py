#!/usr/bin/env python3
# Makes patches/000[12]-*.patch: edits copies of two mainline files (b/ against a/) and diffs them.
# Run by scripts/build.sh inside the build container; not meant to be run by hand.
import sys
root = sys.argv[1]

# 1. ak8975: AK09916 and AK09918 have no fuse ROM
p = root + "/b/drivers/iio/magnetometer/ak8975.c"
s = open(p).read()
old = r"""	/* Write the fused rom access mode. */
	ret = ak8975_set_mode(data, FUSE_ROM);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Error in setting fuse access mode\n");

	/* Get asa data and store in the device data. */
	ret = i2c_smbus_read_i2c_block_data_or_emulated(client,
							data->def->ctrl_regs[ASA_BASE],
							sizeof(data->asa),
							data->asa);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Not able to read asa data\n");
	if (ret != sizeof(data->asa))
		return dev_err_probe(dev, -EIO, "Error reading asa data\n");

"""
new = r"""	if (data->def->type == AK09916 || data->def->type == AK09918) {
		/*
		 * No fuse ROM in these two: no ASAX..ASAZ registers and no fuse
		 * access mode. The sensitivity is fixed at 0.15 uT/LSB, which
		 * is what the AK09912 formula gives for ASA = 128. Reading
		 * 0x60..0x62 returns 0xff and inflates the scale by
		 * (255 + 128) / 256.
		 */
		memset(data->asa, 128, sizeof(data->asa));
	} else {
		/* Write the fused rom access mode. */
		ret = ak8975_set_mode(data, FUSE_ROM);
		if (ret < 0)
			return dev_err_probe(dev, ret,
					     "Error in setting fuse access mode\n");

		/* Get asa data and store in the device data. */
		ret = i2c_smbus_read_i2c_block_data_or_emulated(client,
							data->def->ctrl_regs[ASA_BASE],
							sizeof(data->asa),
							data->asa);
		if (ret < 0)
			return dev_err_probe(dev, ret, "Not able to read asa data\n");
		if (ret != sizeof(data->asa))
			return dev_err_probe(dev, -EIO, "Error reading asa data\n");
	}

"""
assert s.count(old) == 1
s = s.replace(old, new)
open(p, "w").write(s)

# 2. mt6359-auxadc: MT6357/MT6358 impedance conversion needs its count, mode and period set
p = root + "/b/drivers/iio/adc/mt6359-auxadc.c"
s = open(p).read()
old = """#define MT6358_IMP0_CLEAR		(BIT(14) | BIT(7))
"""
new = """#define MT6358_IMP0_CLEAR		(BIT(14) | BIT(7))
#define MT6358_IMP0_CNT_MASK		GENMASK(5, 0)
#define MT6358_IMP0_MODE		BIT(15)
#define MT6358_IMP1_AUTORPT_PRD_MASK	GENMASK(9, 0)
"""
assert s.count(old) == 1
s = s.replace(old, new)
old = """	regmap_set_bits(regmap, cinfo->regs[PMIC_AUXADC_DCM_CON], MT6358_DCM_CK_SW_EN);
	regmap_set_bits(regmap, cinfo->regs[PMIC_AUXADC_IMP1], MT6358_IMP1_AUTOREPEAT_EN);
"""
new = """	/*
	 * Sample count, mode and repeat period of the impedance conversion.
	 * The vendor kernel writes these once at boot (and its boot loader
	 * before it). With another boot loader they are 3, 0, 3 and the
	 * ready flag does not rise in time; which of the three matters is
	 * not known.
	 */
	regmap_update_bits(regmap, cinfo->regs[PMIC_AUXADC_IMP0],
			   MT6358_IMP0_CNT_MASK | MT6358_IMP0_MODE,
			   FIELD_PREP(MT6358_IMP0_CNT_MASK, 1) | MT6358_IMP0_MODE);
	regmap_update_bits(regmap, cinfo->regs[PMIC_AUXADC_IMP1],
			   MT6358_IMP1_AUTORPT_PRD_MASK,
			   FIELD_PREP(MT6358_IMP1_AUTORPT_PRD_MASK, 6));

	regmap_set_bits(regmap, cinfo->regs[PMIC_AUXADC_DCM_CON], MT6358_DCM_CK_SW_EN);
	regmap_set_bits(regmap, cinfo->regs[PMIC_AUXADC_IMP1], MT6358_IMP1_AUTOREPEAT_EN);
"""
assert s.count(old) == 1
s = s.replace(old, new)
open(p, "w").write(s)
