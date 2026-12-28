// SPDX-License-Identifier: GPL-2.0
/*
 * MediaTek MT6768 MIPI CSI-2 receiver D-PHY ("MIPI RX ANA" CSIxA/CSIxB)
 *
 * The analog block is the same "CSI v0.5" PHY as on MT8365, handled in
 * mainline by drivers/phy/mediatek/phy-mtk-mipi-csi-0-5.c. The power-on
 * sequence below starts from that driver and follows the MT6768 vendor HAL
 * (SeninfDrvImp::setSeninfCSI2 in libcam.halsensor.so) where the two differ,
 * see below.
 *
 * Why a separate driver: in the MT6768 mainline device tree each PHY half is
 * already a syscon ("mediatek,mt6768-mipi0a" ... "-mipi2b") that provides one
 * clock gate (bit 1 of register 0x80). This driver therefore has no "reg" of
 * its own, it takes the two halves as syscon phandles plus their gate clocks.
 * It also adds what the mainline driver does not have: the 2D1C split mode
 * (CSIxA and CSIxB used as two independent 1- or 2-lane ports).
 *
 * #phy-cells = <1>: 0 = whole port, 4 data lanes + clock (4D1C)
 *                   1 = A half, up to 2 data lanes + clock (2D1C)
 *                   2 = B half, up to 2 data lanes + clock (2D1C)
 *
 * Clock lane position (same as the vendor HAL, fixed here):
 *   4D1C: clock on CSIxA_L2, data on CSIxA_L0, CSIxA_L1, CSIxB_L0, CSIxB_L1
 *   2D1C: clock on L1 of the half, data on L0 and L2
 * The order of the data lanes is not a PHY matter, it is selected in the
 * seninf lane mux (data-lanes of the seninf endpoint). The vendor HAL uses
 * D0 = A_L1, D1 = B_L0, D2 = A_L0, D3 = B_L1 in 4D1C and D0 = L0, D1 = L2 in
 * 2D1C.
 *
 * Checked against register dumps of the stock system (stock_dumps/,
 * 2026-12-11): CSI1 and CSI2 streaming in 4D1C (ANA00 = 0x1a4e on the A half,
 * 0x124e on the B half, ANA18 = 0x88518851, ANA1C = 0x8851, ANA24 =
 * 0x40000000, ANA40 = 0, ANA80 = 2, ANAA8 = 7) and CSI0B left configured in
 * 2D1C (ANA00 = 0x00800102, i.e. clock mode on L1 and no shared clock). Two
 * things the mainline MT8365 driver does not do are taken from the stock
 * system: the per-lane offset calibration (OS_CAL_EN, then wait for the
 * completion flags in ANA48) and, optionally, the HS termination codes that
 * the vendor HAL copies from efuse into ANA08/ANA0C. ANA40 is only written
 * on the C/D-PHY port (0x90, which is also its reset value there).
 *
 * Optional property, raw register values for this unit as read back from the
 * stock system: mediatek,hsrt-codes = <ANA08_A ANA0C_A ANA08_B ANA0C_B>;
 *
 * NOT TESTED ON HARDWARE.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/phy/phy.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

#define MIPI_RX_ANA00_CSIXA			0x0000
#define RG_CSI0A_CPHY_EN			BIT(0)
#define RG_CSIXA_EQ_PROTECT_EN			BIT(1)
#define RG_CSIXA_BG_LPF_EN			BIT(2)
#define RG_CSIXA_BG_CORE_EN			BIT(3)
#define RG_CSIXA_DPHY_L0_CKMODE_EN		BIT(5)
#define RG_CSIXA_DPHY_L0_CKSEL			BIT(6)
#define RG_CSIXA_DPHY_L1_CKMODE_EN		BIT(8)
#define RG_CSIXA_DPHY_L1_CKSEL			BIT(9)
#define RG_CSIXA_DPHY_L2_CKMODE_EN		BIT(11)
#define RG_CSIXA_DPHY_L2_CKSEL			BIT(12)

/* HS termination codes, 5 bits per pin, from efuse on the stock system */
#define MIPI_RX_ANA08_CSIXA			0x0008
#define MIPI_RX_ANA0C_CSIXA			0x000c

#define MIPI_RX_ANA18_CSIXA			0x0018
#define MIPI_RX_ANA1C_CSIXA			0x001c
#define MIPI_RX_ANA20_CSI0A			0x0020
#define RG_EQ_IS_LO				GENMASK(5, 4)
#define RG_EQ_BW_LO				GENMASK(7, 6)
#define RG_EQ_IS_HI				GENMASK(21, 20)
#define RG_EQ_BW_HI				GENMASK(23, 22)
/* Offset calibration enable of the lane in the low / high half of the word */
#define RG_EQ_OS_CAL_EN_LO			BIT(0)
#define RG_EQ_OS_CAL_EN_HI			BIT(16)

#define MIPI_RX_ANA24_CSIXA			0x0024
#define RG_CSIXA_RESERVE			GENMASK(31, 24)

#define MIPI_RX_ANA40_CSIXA			0x0040

/* Read-only: offset calibration results and completion flags */
#define MIPI_RX_ANA48_CSIXA			0x0048
#define RGS_CSIXA_OS_CAL_CPLT			GENMASK(5, 3)
#define RGS_CSI0X_OS_CAL_CPLT_CDPHY		(BIT(0) | BIT(3) | BIT(5))

#define MIPI_RX_WRAPPER80_CSIXA			0x0080
#define CSR_CSI_RST_MODE			GENMASK(17, 16)

#define MIPI_RX_ANAA8_CSIXA			0x00a8
#define RG_CSIXA_CDPHY_L0_T0_BYTECK_INVERT	BIT(0)
#define RG_CSIXA_DPHY_L1_BYTECK_INVERT		BIT(1)
#define RG_CSIXA_CDPHY_L2_T1_BYTECK_INVERT	BIT(2)

enum mt6768_csi_phy_id {
	MT6768_CSI_PHY_FULL,
	MT6768_CSI_PHY_A,
	MT6768_CSI_PHY_B,
	MT6768_CSI_PHY_NUM,
};

struct mt6768_csi_port;

struct mt6768_csi_phy {
	struct mt6768_csi_port *port;
	enum mt6768_csi_phy_id id;
	struct phy *phy;
	bool powered;
};

struct mt6768_csi_port {
	struct device *dev;
	struct regmap *half[2];		/* CSIxA, CSIxB */
	struct clk_bulk_data *clks;
	int num_clks;
	bool cdphy;			/* C/D-PHY capable port (CSI0) */
	bool has_hsrt;
	u32 hsrt[4];			/* ANA08/ANA0C of A, ANA08/ANA0C of B */
	struct mutex lock;		/* serialises power on/off */
	struct mt6768_csi_phy phys[MT6768_CSI_PHY_NUM];
};

static void mt6768_csi_field(struct regmap *map, u32 reg, u32 mask, u32 val)
{
	regmap_update_bits(map, reg, mask, val << __ffs(mask));
}

static void mt6768_csi_eq_tune(struct mt6768_csi_port *port, struct regmap *map)
{
	if (port->cdphy) {
		mt6768_csi_field(map, MIPI_RX_ANA18_CSIXA, RG_EQ_IS_LO, 1);
		mt6768_csi_field(map, MIPI_RX_ANA18_CSIXA, RG_EQ_BW_LO, 1);
		mt6768_csi_field(map, MIPI_RX_ANA1C_CSIXA, RG_EQ_IS_HI, 1);
		mt6768_csi_field(map, MIPI_RX_ANA1C_CSIXA, RG_EQ_BW_HI, 1);
		mt6768_csi_field(map, MIPI_RX_ANA20_CSI0A, RG_EQ_IS_HI, 1);
		mt6768_csi_field(map, MIPI_RX_ANA20_CSI0A, RG_EQ_BW_HI, 1);
	} else {
		mt6768_csi_field(map, MIPI_RX_ANA18_CSIXA, RG_EQ_IS_LO, 1);
		mt6768_csi_field(map, MIPI_RX_ANA18_CSIXA, RG_EQ_BW_LO, 1);
		mt6768_csi_field(map, MIPI_RX_ANA18_CSIXA, RG_EQ_IS_HI, 1);
		mt6768_csi_field(map, MIPI_RX_ANA18_CSIXA, RG_EQ_BW_HI, 1);
		mt6768_csi_field(map, MIPI_RX_ANA1C_CSIXA, RG_EQ_IS_LO, 1);
		mt6768_csi_field(map, MIPI_RX_ANA1C_CSIXA, RG_EQ_BW_LO, 1);
	}
}

/*
 * Configure one half. @clk_lane is the lane (0..2) of this half that carries
 * the clock, or -1 when the half only carries data lanes of a 4D1C port.
 * @shared_clk selects the clock of the other half (4D1C) instead of the
 * half's own clock lane (2D1C).
 */
static void mt6768_csi_half_setup(struct mt6768_csi_port *port,
				  struct regmap *map, int clk_lane,
				  bool shared_clk)
{
	static const u32 ckmode[] = {
		RG_CSIXA_DPHY_L0_CKMODE_EN,
		RG_CSIXA_DPHY_L1_CKMODE_EN,
		RG_CSIXA_DPHY_L2_CKMODE_EN,
	};
	static const u32 cksel[] = {
		RG_CSIXA_DPHY_L0_CKSEL,
		RG_CSIXA_DPHY_L1_CKSEL,
		RG_CSIXA_DPHY_L2_CKSEL,
	};
	unsigned int i;

	/* Only D-PHY mode is supported on the C/D-PHY capable port. */
	if (port->cdphy)
		regmap_clear_bits(map, MIPI_RX_ANA00_CSIXA, RG_CSI0A_CPHY_EN);

	for (i = 0; i < ARRAY_SIZE(ckmode); i++) {
		mt6768_csi_field(map, MIPI_RX_ANA00_CSIXA, ckmode[i],
				 (int)i == clk_lane);
		mt6768_csi_field(map, MIPI_RX_ANA00_CSIXA, cksel[i],
				 shared_clk);
	}

	/* Byte clock invert */
	regmap_set_bits(map, MIPI_RX_ANAA8_CSIXA,
			RG_CSIXA_CDPHY_L0_T0_BYTECK_INVERT |
			RG_CSIXA_DPHY_L1_BYTECK_INVERT |
			RG_CSIXA_CDPHY_L2_T1_BYTECK_INVERT);

	mt6768_csi_eq_tune(port, map);

	/*
	 * ANA40 exists in the A half of the C/D-PHY port only; the vendor HAL
	 * writes 0x90 there for every CSI0 mode and never on CSI1/CSI2.
	 */
	if (port->cdphy)
		regmap_write(port->half[0], MIPI_RX_ANA40_CSIXA, 0x90);

	mt6768_csi_field(map, MIPI_RX_ANA24_CSIXA, RG_CSIXA_RESERVE, 0x40);
	mt6768_csi_field(map, MIPI_RX_WRAPPER80_CSIXA, CSR_CSI_RST_MODE, 0);
}

/*
 * Offset calibration, as done by the vendor HAL after the bandgap is up:
 * enable it on the three lanes of the half, then wait (3 ms at most) for a
 * completion flag. The enable bits stay set while streaming on the stock
 * system. A timeout is not fatal there either.
 */
static void mt6768_csi_half_os_cal(struct mt6768_csi_port *port,
				   struct regmap *map)
{
	u32 done = RGS_CSIXA_OS_CAL_CPLT;
	u32 val;

	if (port->cdphy) {
		/* L0 = T0AB, L1 = T1AB, L2 = T1BC */
		regmap_set_bits(map, MIPI_RX_ANA18_CSIXA, RG_EQ_OS_CAL_EN_LO);
		regmap_set_bits(map, MIPI_RX_ANA1C_CSIXA, RG_EQ_OS_CAL_EN_HI);
		regmap_set_bits(map, MIPI_RX_ANA20_CSI0A, RG_EQ_OS_CAL_EN_HI);
		done |= RGS_CSI0X_OS_CAL_CPLT_CDPHY;
	} else {
		regmap_set_bits(map, MIPI_RX_ANA18_CSIXA,
				RG_EQ_OS_CAL_EN_LO | RG_EQ_OS_CAL_EN_HI);
		regmap_set_bits(map, MIPI_RX_ANA1C_CSIXA, RG_EQ_OS_CAL_EN_LO);
	}

	usleep_range(1, 10);

	if (regmap_read_poll_timeout(map, MIPI_RX_ANA48_CSIXA, val,
				     val & done, 30, 3000))
		dev_warn(port->dev, "offset calibration timeout (0x%x)\n", val);
}

static void mt6768_csi_half_hsrt(struct mt6768_csi_port *port, unsigned int half)
{
	if (!port->has_hsrt)
		return;

	regmap_write(port->half[half], MIPI_RX_ANA08_CSIXA,
		     port->hsrt[half * 2]);
	regmap_write(port->half[half], MIPI_RX_ANA0C_CSIXA,
		     port->hsrt[half * 2 + 1]);
}

static void mt6768_csi_half_bandgap(struct regmap *map, bool on)
{
	if (on) {
		regmap_set_bits(map, MIPI_RX_ANA00_CSIXA, RG_CSIXA_BG_CORE_EN);
		usleep_range(20, 40);
		regmap_set_bits(map, MIPI_RX_ANA00_CSIXA, RG_CSIXA_BG_LPF_EN);
	} else {
		regmap_clear_bits(map, MIPI_RX_ANA00_CSIXA,
				  RG_CSIXA_BG_CORE_EN | RG_CSIXA_BG_LPF_EN);
	}
}

static int mt6768_csi_phy_power_on(struct phy *phy)
{
	struct mt6768_csi_phy *p = phy_get_drvdata(phy);
	struct mt6768_csi_port *port = p->port;
	struct regmap *a = port->half[0];
	struct regmap *b = port->half[1];
	int ret = 0;

	mutex_lock(&port->lock);

	/* The whole port and its halves are mutually exclusive. */
	if (p->id == MT6768_CSI_PHY_FULL ?
	    (port->phys[MT6768_CSI_PHY_A].powered ||
	     port->phys[MT6768_CSI_PHY_B].powered) :
	    port->phys[MT6768_CSI_PHY_FULL].powered) {
		ret = -EBUSY;
		goto unlock;
	}

	ret = clk_bulk_prepare_enable(port->num_clks, port->clks);
	if (ret)
		goto unlock;

	switch (p->id) {
	case MT6768_CSI_PHY_FULL:
		/* 4D1C: clock on CSIxA_L2, shared with the B half. */
		mt6768_csi_half_setup(port, a, 2, true);
		mt6768_csi_half_setup(port, b, -1, true);
		mt6768_csi_half_hsrt(port, 0);
		mt6768_csi_half_hsrt(port, 1);
		mt6768_csi_half_bandgap(a, true);
		mt6768_csi_half_bandgap(b, true);
		mt6768_csi_half_os_cal(port, a);
		mt6768_csi_half_os_cal(port, b);
		break;
	case MT6768_CSI_PHY_A:
		/* 2D1C: clock on L1 of the half. */
		mt6768_csi_half_setup(port, a, 1, false);
		mt6768_csi_half_hsrt(port, 0);
		mt6768_csi_half_bandgap(a, true);
		mt6768_csi_half_os_cal(port, a);
		break;
	case MT6768_CSI_PHY_B:
		mt6768_csi_half_setup(port, b, 1, false);
		mt6768_csi_half_hsrt(port, 1);
		mt6768_csi_half_bandgap(b, true);
		mt6768_csi_half_os_cal(port, b);
		break;
	default:
		break;
	}

	p->powered = true;

unlock:
	mutex_unlock(&port->lock);
	return ret;
}

static int mt6768_csi_phy_power_off(struct phy *phy)
{
	struct mt6768_csi_phy *p = phy_get_drvdata(phy);
	struct mt6768_csi_port *port = p->port;

	mutex_lock(&port->lock);

	if (!p->powered)
		goto unlock;

	if (p->id == MT6768_CSI_PHY_FULL || p->id == MT6768_CSI_PHY_A)
		mt6768_csi_half_bandgap(port->half[0], false);
	if (p->id == MT6768_CSI_PHY_FULL || p->id == MT6768_CSI_PHY_B)
		mt6768_csi_half_bandgap(port->half[1], false);

	clk_bulk_disable_unprepare(port->num_clks, port->clks);
	p->powered = false;

unlock:
	mutex_unlock(&port->lock);
	return 0;
}

static const struct phy_ops mt6768_csi_phy_ops = {
	.power_on = mt6768_csi_phy_power_on,
	.power_off = mt6768_csi_phy_power_off,
	.owner = THIS_MODULE,
};

static struct phy *mt6768_csi_phy_xlate(struct device *dev,
					const struct of_phandle_args *args)
{
	struct mt6768_csi_port *port = dev_get_drvdata(dev);

	if (args->args_count != 1 || args->args[0] >= MT6768_CSI_PHY_NUM) {
		dev_err(dev, "invalid PHY specifier\n");
		return ERR_PTR(-EINVAL);
	}

	return port->phys[args->args[0]].phy;
}

static int mt6768_csi_phy_probe(struct platform_device *pdev)
{
	static const char * const half_props[] = {
		"mediatek,csi-a", "mediatek,csi-b"
	};
	struct device *dev = &pdev->dev;
	struct phy_provider *provider;
	struct mt6768_csi_port *port;
	unsigned int i;

	port = devm_kzalloc(dev, sizeof(*port), GFP_KERNEL);
	if (!port)
		return -ENOMEM;

	port->dev = dev;
	mutex_init(&port->lock);
	dev_set_drvdata(dev, port);

	for (i = 0; i < ARRAY_SIZE(half_props); i++) {
		port->half[i] = syscon_regmap_lookup_by_phandle(dev->of_node,
								half_props[i]);
		if (IS_ERR(port->half[i]))
			return dev_err_probe(dev, PTR_ERR(port->half[i]),
					     "failed to get %s regmap\n",
					     half_props[i]);
	}

	port->cdphy = of_property_read_bool(dev->of_node, "mediatek,cdphy");
	port->has_hsrt = !of_property_read_u32_array(dev->of_node,
						     "mediatek,hsrt-codes",
						     port->hsrt,
						     ARRAY_SIZE(port->hsrt));

	port->num_clks = devm_clk_bulk_get_all(dev, &port->clks);
	if (port->num_clks < 0)
		return dev_err_probe(dev, port->num_clks,
				     "failed to get clocks\n");

	for (i = 0; i < MT6768_CSI_PHY_NUM; i++) {
		struct mt6768_csi_phy *p = &port->phys[i];

		p->port = port;
		p->id = i;
		p->phy = devm_phy_create(dev, NULL, &mt6768_csi_phy_ops);
		if (IS_ERR(p->phy))
			return dev_err_probe(dev, PTR_ERR(p->phy),
					     "failed to create PHY %u\n", i);
		phy_set_drvdata(p->phy, p);
	}

	provider = devm_of_phy_provider_register(dev, mt6768_csi_phy_xlate);

	return PTR_ERR_OR_ZERO(provider);
}

static const struct of_device_id mt6768_csi_phy_of_match[] = {
	{ .compatible = "mediatek,mt6768-csi-rx" },
	{ /* sentinel */ },
};
MODULE_DEVICE_TABLE(of, mt6768_csi_phy_of_match);

static struct platform_driver mt6768_csi_phy_driver = {
	.probe = mt6768_csi_phy_probe,
	.driver = {
		.name = "mtk-mipi-csi-mt6768",
		.of_match_table = mt6768_csi_phy_of_match,
	},
};
module_platform_driver(mt6768_csi_phy_driver);

MODULE_DESCRIPTION("MediaTek MT6768 MIPI CSI-2 RX D-PHY driver");
MODULE_LICENSE("GPL");
