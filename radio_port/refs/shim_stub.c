// SPDX-License-Identifier: GPL-2.0
/*
 * wifiport_shim - lop dem cho ban forward-port gen4m 4.14 -> 6.18
 *
 * Downstream MediaTek co mot module rieng ten `connadp`
 * (drivers/misc/mediatek/connectivity/common/connectivity_build_in_adapter.c
 *  + wmt_build_in_adapter.c) dong vai tro cau noi giua driver connectivity
 * va cac API RIENG cua kernel MediaTek: SPM, PPM/cpufreq boost, clock buffer
 * (XO_WCN), PMIC/UPMU, MT6306 GPIO expander, EMI MPU, SDIO eirq...
 *
 * Mainline khong co bat ky API nao trong so do. File nay cung cap dung cac
 * symbol ma wmt_drv/wlan_drv_gen4m can, duoi dang STUB, kem ghi chu ro tung
 * cai da bo qua gi va rui ro la gi.
 *
 * QUY UOC:
 *   [VO HAI]   - chi la log/debug/toi uu, bo di khong anh huong chuc nang.
 *   [CAN LAM]  - anh huong that, phai thay bang API mainline tuong duong.
 *   [CHAN]     - neu thieu that su thi phan cung khong chay duoc.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <linux/sched/debug.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/io.h>
#include <linux/moduleparam.h>

/*
 * PORT 6.18: TRUOC DAY dung pr_info_once() -> mot dong tren dmesg khong noi
 * len duoc co bao nhieu loi goi bi bo qua, lam log giau bot su that.
 * Gio dem so lan va in 3 lan dau + moi lan thu 100, kem so dem, de nhin
 * dmesg la biet ngay stub nao bi goi lien tuc.
 */
#define SHIM_ONCE(fmt, ...)						\
	do {								\
		static unsigned long _shim_n;				\
		_shim_n++;						\
		if (_shim_n <= 3 || (_shim_n % 100) == 0)		\
			pr_info("wifiport_shim: STUB[lan %lu] " fmt "\n",\
				_shim_n, ##__VA_ARGS__);		\
	} while (0)

/* ------------------------------------------------------------------ */
/* clock buffer (XO_WCN) - MediaTek clkbuf driver                      */
/* [CHAN] CONNSYS can dong ho 26MHz tu XO_WCN.  Tren mainline dong ho  */
/* nay phai lay qua Common Clock Framework (clk_get/clk_prepare_enable)*/
/* tu node DTS cua consys, chu khong qua clk_buf_ctrl.  Buoc them DTS  */
/* se phai noi lai cho nay.                                            */
/* ------------------------------------------------------------------ */
/*
 * CAI DAT THAT (khong phai stub).  Mainline hoan toan khong co driver
 * clock-buffer cua MediaTek, nen phai lam lai truc tiep day du chuoi ghi
 * ma downstream lam trong
 *   drivers/misc/mediatek/base/power/clkbuf_v1/mt6768/mtk_clkbuf_hw.c
 *   clk_buf_ctrl_internal(CLK_BUF_CONN, ...)
 *
 * Tren lancelot, PMIC la MT6358, treo sau PMIC-wrapper (pwrap @0x1000d000).
 * XO_WCN = XO_EXTBUF2, nam trong thanh ghi DCXO_CW00 (offset 0x788 trong
 * khong gian PMIC), voi cap thanh ghi SET/CLR o 0x78a/0x78c:
 *   XO_EXTBUF2_MODE : bit [4:3]  (0 = do phan mem dieu khien)
 *   XO_EXTBUF2_EN_M : bit  5     (1 = bat)
 * Ngoai ra pwrap co thanh ghi DCXO_ENABLE (MMIO offset 0x190), bit 1
 * (DCXO_CONN_ENABLE) bat che do phan cung tu dong; phai XOA bit nay thi
 * viec bat bang phan mem moi co hieu luc.
 *
 * downstream dat CLK_BUF2_STATUS = CLOCK_BUFFER_SW_CONTROL cho mt6768,
 * tuc XO_WCN THUC SU do phan mem dieu khien -> buoc nay la BAT BUOC,
 * khong bo qua duoc.
 */
#define MT6358_DCXO_CW00		0x0788
#define MT6358_DCXO_CW00_SET		0x078a
#define MT6358_DCXO_CW00_CLR		0x078c
#define XO_EXTBUF2_MODE_MASK		(0x3 << 3)	/* XO_WCN mode   */
#define XO_EXTBUF2_EN_M			(0x1 << 5)	/* XO_WCN enable */

#define PWRAP_DCXO_ENABLE_OFS		0x190
#define PWRAP_DCXO_CONN_ENABLE		(0x1 << 1)

static bool xo_wcn_enable = true;
module_param(xo_wcn_enable, bool, 0644);
MODULE_PARM_DESC(xo_wcn_enable,
	"Bat/tat viec dieu khien XO_WCN qua PMIC MT6358 (mac dinh: bat). "
	"Dat 0 neu nghi buoc nay lam treo may.");

static struct regmap *port_pmic_regmap(void)
{
	static struct regmap *cached;
	struct device_node *np;
	struct platform_device *pdev;

	if (cached)
		return cached;

	/* regmap cua PMIC thuoc ve thiet bi pwrap (xem drivers/mfd/mt6397-core.c:
	 * mt6397->regmap = dev_get_regmap(dev->parent, NULL)) */
	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6768-pwrap");
	if (!np)
		np = of_find_compatible_node(NULL, NULL, "mediatek,mt6765-pwrap");
	if (!np) {
		pr_warn("wifiport_shim: khong tim thay node pwrap\n");
		return NULL;
	}

	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return NULL;

	cached = dev_get_regmap(&pdev->dev, NULL);
	if (!cached)
		pr_warn("wifiport_shim: pwrap chua co regmap\n");
	return cached;
}

static void port_pwrap_clear_hw_auto(void)
{
	struct device_node *np;
	void __iomem *base;
	u32 v;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6768-pwrap");
	if (!np)
		return;
	base = of_iomap(np, 0);
	of_node_put(np);
	if (!base)
		return;

	/* xoa DCXO_CONN_ENABLE de XO_WCN chay theo phan mem, khong theo HW */
	v = readl(base + PWRAP_DCXO_ENABLE_OFS);
	writel(v & ~PWRAP_DCXO_CONN_ENABLE, base + PWRAP_DCXO_ENABLE_OFS);
	iounmap(base);
}

void connectivity_export_clk_buf_ctrl(int id, bool onoff)
{
	struct regmap *map;

	/* CLK_BUF_CONN == 1 trong enum clk_buf_id cua MediaTek */
	if (id != 1)
		return;

	if (!xo_wcn_enable) {
		SHIM_ONCE("XO_WCN bi tat bang module param");
		return;
	}

	map = port_pmic_regmap();
	if (!map) {
		SHIM_ONCE("khong lay duoc regmap PMIC -> KHONG bat duoc XO_WCN");
		return;
	}

	port_pwrap_clear_hw_auto();

	/* dua XO_EXTBUF2 ve che do phan mem dieu khien */
	regmap_write(map, MT6358_DCXO_CW00_CLR, XO_EXTBUF2_MODE_MASK);

	if (onoff)
		regmap_write(map, MT6358_DCXO_CW00_SET, XO_EXTBUF2_EN_M);
	else
		regmap_write(map, MT6358_DCXO_CW00_CLR, XO_EXTBUF2_EN_M);

	/*
	 * Doc lai ngay: "XO_WCN BAT" truoc day chi noi len rang ham da chay,
	 * khong noi len rang bit da vao PMIC.  Gio in ca gia tri that.
	 */
	{
		unsigned int cw00 = 0;

		if (regmap_read(map, MT6358_DCXO_CW00, &cw00) == 0)
			pr_info("wifiport_shim: XO_WCN %s -> DCXO_CW00=0x%04x (XO_EXTBUF2_MODE=%u EN_M=%u, mong doi MODE=0 EN_M=%u)\n",
				onoff ? "BAT" : "TAT", cw00,
				(cw00 >> 3) & 0x3, (cw00 >> 5) & 0x1,
				onoff ? 1 : 0);
		else
			pr_info("wifiport_shim: XO_WCN %s (khong doc lai duoc DCXO_CW00)\n",
				onoff ? "BAT" : "TAT");
	}
}
EXPORT_SYMBOL(connectivity_export_clk_buf_ctrl);

/* [VO HAI] chi in trang thai clock buffer ra dmesg */
void connectivity_export_clk_buf_show_status_info(void) { }
EXPORT_SYMBOL(connectivity_export_clk_buf_show_status_info);

/* ------------------------------------------------------------------ */
/* PMIC / UPMU                                                         */
/* [CAN LAM] dat dien ap cho CONNSYS.  Mainline: regulator framework   */
/* (regulator_get/regulator_enable) lay tu node DTS.  Downstream ghi   */
/* thang thanh ghi PMIC.                                               */
/* ------------------------------------------------------------------ */
/*
 * CAI DAT THAT (truoc day la stub).
 *
 * Downstream ghi truc tiep thanh ghi MT6358 de chuyen cac LDO cua CONNSYS
 * sang che do "HW operation" - tuc de phan cung (sequencer cua CONNSYS)
 * tu bat/tat LDO theo trang thai nguon, thay vi chi bat bang phan mem.
 * regulator_enable() cua Linux CHI bat bang phan mem; no khong dat duoc
 * cac bit HW0_OP_EN/HW0_OP_CFG nay. Vi vay hai viec la BO SUNG cho nhau,
 * khong thay the nhau.
 *
 * Dung dung regmap pwrap ma XO_WCN dang dung - duong ghi do da duoc chung
 * minh chay dung tren may that (dmesg co "XO_WCN BAT" va chip tra ve
 * version id 0x10020501 ngay sau do).
 */
void connectivity_export_upmu_set_reg_value(unsigned int reg, unsigned int val)
{
	struct regmap *map = port_pmic_regmap();

	if (!map) {
		pr_warn("wifiport_shim: khong co regmap PMIC, bo qua ghi 0x%x\n", reg);
		return;
	}
	regmap_write(map, reg, val);
	pr_info("wifiport_shim: PMIC[0x%04x] = 0x%x\n", reg, val);
}
EXPORT_SYMBOL(connectivity_export_upmu_set_reg_value);

/*
 * Downstream goi ham nay bang mot chi so ENUM (vi du 4440 =
 * PMIC_RG_LDO_VCN28_HW0_OP_EN) tra cuu trong mot bang mo ta khong lo ra
 * ngoai. Thay vi chep ca bang, cac diem goi trong mt6768.c da duoc doi sang
 * truyen thang (addr, mask, shift) - xem PORT_PMIC_* trong mt6768.c.
 */
void connectivity_export_pmic_field_write(unsigned int addr, unsigned int mask,
					  unsigned int shift, unsigned int val)
{
	struct regmap *map = port_pmic_regmap();

	if (!map) {
		pr_warn("wifiport_shim: khong co regmap PMIC, bo qua field 0x%x\n", addr);
		return;
	}
	regmap_update_bits(map, addr, mask << shift, (val & mask) << shift);
	pr_info("wifiport_shim: PMIC[0x%04x] field(mask 0x%x<<%u) = %u\n",
		addr, mask, shift, val);
}
EXPORT_SYMBOL(connectivity_export_pmic_field_write);

/*
 * Doc nguoc thanh ghi PMIC / PWRAP.  Chi de chan doan: ghi thanh cong khong
 * chung minh gia tri da vao chip, doc lai thi co.
 */
int connectivity_export_upmu_get_reg_value(unsigned int reg, unsigned int *val)
{
	struct regmap *map = port_pmic_regmap();
	unsigned int v = 0;
	int ret;

	if (!map || !val)
		return -ENODEV;
	ret = regmap_read(map, reg, &v);
	if (ret)
		return ret;
	*val = v;
	return 0;
}
EXPORT_SYMBOL(connectivity_export_upmu_get_reg_value);

int connectivity_export_pwrap_read(unsigned int ofs, unsigned int *val)
{
	struct device_node *np;
	void __iomem *base;

	if (!val)
		return -EINVAL;

	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6768-pwrap");
	if (!np)
		np = of_find_compatible_node(NULL, NULL, "mediatek,mt6765-pwrap");
	if (!np)
		return -ENODEV;
	base = of_iomap(np, 0);
	of_node_put(np);
	if (!base)
		return -ENOMEM;

	*val = readl(base + ofs);
	iounmap(base);
	return 0;
}
EXPORT_SYMBOL(connectivity_export_pwrap_read);

/* giu lai de khong vo ABI neu con cho nao goi kieu cu */
void connectivity_export_pmic_set_register_value(int flagname, unsigned int val)
{
	pr_warn("wifiport_shim: pmic_set_register_value(%d,%u) KHONG duoc xu ly "
		"(diem goi le ra phai dung connectivity_export_pmic_field_write)\n",
		flagname, val);
}
EXPORT_SYMBOL(connectivity_export_pmic_set_register_value);

/* ------------------------------------------------------------------ */
/* GPIO                                                                */
/* [VO HAI] dump_gpio_info chi de debug.                               */
/* [CAN LAM] gpio_get_tristate_input dung de doc chan xac dinh bien the*/
/* phan cung; tra ve -1 = "khong biet", driver se dung mac dinh.       */
/* ------------------------------------------------------------------ */
void connectivity_export_dump_gpio_info(int start, int end) { }
EXPORT_SYMBOL(connectivity_export_dump_gpio_info);

int connectivity_export_gpio_get_tristate_input(unsigned int pin)
{
	SHIM_ONCE("gpio_get_tristate_input(%u) -> -1", pin);
	return -1;
}
EXPORT_SYMBOL(connectivity_export_gpio_get_tristate_input);

/* ------------------------------------------------------------------ */
/* SDIO - may nay dung AXI (_HIF_AXI=1), khong dung SDIO.              */
/* [VO HAI] cac ham nay chi chay o nhanh SDIO, khong bao gio duoc goi. */
/* ------------------------------------------------------------------ */
int connectivity_export_mmc_io_rw_direct(void *card, int write, unsigned int fn,
					 unsigned int addr, u8 in, u8 *out)
{
	return -ENODEV;
}
EXPORT_SYMBOL(connectivity_export_mmc_io_rw_direct);

void wmt_export_mtk_wcn_cmb_sdio_disable_eirq(void) { }
EXPORT_SYMBOL(wmt_export_mtk_wcn_cmb_sdio_disable_eirq);

int wmt_export_mtk_wcn_sdio_irq_flag_set(int flag) { return 0; }
EXPORT_SYMBOL(wmt_export_mtk_wcn_sdio_irq_flag_set);

int mtk_wcn_cmb_sdio_pm_cb(void *data, int on) { return 0; }
EXPORT_SYMBOL(mtk_wcn_cmb_sdio_pm_cb);

void *mtk_wcn_cmb_sdio_pm_data;
EXPORT_SYMBOL(mtk_wcn_cmb_sdio_pm_data);

/* ------------------------------------------------------------------ */
/* debug dump                                                          */
/* [VO HAI]                                                            */
/* ------------------------------------------------------------------ */
void connectivity_export_show_stack(struct task_struct *tsk, unsigned long *sp)
{
	if (tsk)
		sched_show_task(tsk);
}
EXPORT_SYMBOL(connectivity_export_show_stack);

void connectivity_export_dump_thread_state(const char *name) { }
EXPORT_SYMBOL(connectivity_export_dump_thread_state);

/* ------------------------------------------------------------------ */
/* wmt_platform_bridge - cau noi WMT <-> cac subsystem MTK khac        */
/* (thermal, coredump, low-power).  [VO HAI] voi WiFi co ban.          */
/* ------------------------------------------------------------------ */
void wmt_export_platform_bridge_register(void *cb)
{
	SHIM_ONCE("platform_bridge_register() bo qua");
}
EXPORT_SYMBOL(wmt_export_platform_bridge_register);

void wmt_export_platform_bridge_unregister(void) { }
EXPORT_SYMBOL(wmt_export_platform_bridge_unregister);

/* ------------------------------------------------------------------ */
/* CPU perf hint (PPM/topo_ctrl)                                       */
/* [VO HAI] chi de boost CPU khi throughput cao.                       */
/* ------------------------------------------------------------------ */
unsigned int topo_ctrl_get_nr_clusters(void)
{
	return 1;
}
EXPORT_SYMBOL(topo_ctrl_get_nr_clusters);

int update_userlimit_cpu_freq(int kicker, int num_cluster, void *param)
{
	return 0;
}
EXPORT_SYMBOL(update_userlimit_cpu_freq);

/* ------------------------------------------------------------------ */
/* wifi_irq - downstream lay so IRQ tu bien toan cuc do platform code  */
/* MediaTek dat.  Mainline: phai lay tu DTS bang platform_get_irq().   */
/* [CHAN] - phai noi lai o buoc them DTS.                              */
/* ------------------------------------------------------------------ */
unsigned int wifi_irq = 0xffffffff;
EXPORT_SYMBOL(wifi_irq);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Compat/platform shim for the MediaTek gen4m 6.18 forward port");
