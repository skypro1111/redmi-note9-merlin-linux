// SPDX-License-Identifier: GPL-2.0
/*
 * mdcldma v2: READ-ONLY snapshot for the "no downlink" question (runs 17-19).
 * Loads, prints, and refuses to stay loaded (-EAGAIN), so
 * `insmod mdcldma.ko tag=X [md=1|2] [emi=0] [gpd=N]` = one snapshot.
 *
 * 1. AP CLDMA registers. Bases from our DT node (reg 0 = AP_CLDMA_AO
 *    0x10014000, reg 1 = AP_CLDMA_PDN 0x1021b000), offsets from
 *    eccci/hif/cldma_reg.h (v1 mislabelled AO +0x000/+0x010 and PDN +0x010;
 *    fixed). Gen 93: 4 TX queues, 1 RX queue (q0).
 * Order: EMI status first, then AP registers, ring walks, MD side last.
 * Addresses print as h_llllllll (36 bit) so the 9-digit log mask keeps them.
 * 2. AP RX GPD ring (gpd=N, default 8; 0 = off): walk from RQSAR0 (+4MSB)
 *    through next pointers, each 16-byte GPD read through a temporary
 *    non-cacheable vmap of its page (the same attribute as the DMA alias, so
 *    no stale cache lines). Prints flags (bit0 HWO = owned by the CLDMA,
 *    bit7 IOC), allow_len, data_len, data/next pointers; then counts the whole
 *    ring (stops at the start address or after 1024). TX q0 is walked the
 *    same way for comparison.
 * 3. EMI MPU violation status (emi=1 default): CEN_EMI 0x10219000 +0x1F0
 *    MPUS, +0x1F8 MPUT, +0x1FC MPUT_2ND, +0x160.. MPUD0..15_ST, +0x200..
 *    MPUD0..15_ST2 (vendor emi/mt6768/mt_emi.h), decoded as the vendor does
 *    (mpu_v1.c): master = MPUS & 0xffff, domain = (MPUS >> 21) & 0xf,
 *    wr_vio = (MPUS >> 29) & 3. The same block precheck --with-emi-vio read.
 *    Never cleared here.
 * 4. Modem-side CLDMA (opt-in, read LAST, after everything above is printed;
 *    run 2 hung on a bus access): md=1 reads MD_CLDMA_PDN 0x1021c000 (stock DT
 *    mdcldmain/mdcldmaout; TF-A devapc row INFRASYS_CLDMA_PDN_MD is NO_SEC
 *    for the AP); md=2 also MD_CLDMA_AO 0x10015000 (stock mdcldmain_ao; its
 *    devapc row is the INFRA_AO_RESERVE right after INFRA_AO_CLDMA_AO_AP,
 *    NO_SEC for the AP, but the row-to-address mapping is not proven). Same
 *    offsets as the AP block (vendor 4.14 reads cldma_md_pdn_base with the
 *    CLDMA_AP_* offsets), plus raw words +0x900..+0x93c (stock mdcldmamisc).
 * The CLDMA bus clock (DT clocks[0]) is held around the reads. Nothing is
 * written anywhere.
 */
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/vmalloc.h>

static char *tag = "x";
module_param(tag, charp, 0444);
static int md;
module_param(md, int, 0444);
static int emi = 1;
module_param(emi, int, 0444);
static int gpd = 8;
module_param(gpd, int, 0444);

#define PFX "mdcldma: "
#define EMI_BASE	0x10219000
#define MD_PDN_BASE	0x1021c000
#define MD_AO_BASE	0x10015000

struct reg { u16 off; const char *n; };

static const struct reg ao[] = {
	{ 0x400, "SO_CFG" }, { 0x404, "SO_START_ADDR_0 (RQSAR0)" },
	{ 0x408, "SO_CURRENT_ADDR_0 (RQCPR0)" }, { 0x40c, "SO_START_ADDR_4MSB" },
	{ 0x410, "SO_CURRENT_ADDR_4MSB" }, { 0x414, "SO_STATUS" },
	{ 0x418, "DL_MTU_SIZE" }, { 0x800, "L2RIMR0 (RX irq mask, 1=masked)" },
	{ 0x804, "L2RIMCR0 (read back)" }, { 0x808, "L2RIMSR0 (read back)" },
	{ 0x004, "UL_START_ADDR_BK_0" }, { 0x014, "UL_START_ADDR_BK_4MSB" },
	{ 0x018, "UL_CURRENT_ADDR_BK_0" }, { 0x028, "UL_CURRENT_ADDR_BK_4MSB" },
};
static const struct reg pdn[] = {
	{ 0x000, "UL_START_ADDR_0 (TQSAR0)" }, { 0x010, "UL_START_ADDR_4MSB" },
	{ 0x014, "UL_CURRENT_ADDR_0 (TQCPR0)" }, { 0x024, "UL_CURR_ADDR_4MSB" },
	{ 0x028, "UL_STATUS" }, { 0x03c, "UL_ERROR" }, { 0x040, "UL_CFG" },
	{ 0x044, "UL_LAST_UPDATE_ADDR_0" },
	{ 0x060, "UL_DEBUG_0" }, { 0x064, "UL_DEBUG_1" }, { 0x068, "UL_DEBUG_2" },
	{ 0x06c, "UL_DEBUG_3" },
	{ 0x400, "SO_ERROR" }, { 0x410, "DL_DEBUG_0" }, { 0x414, "DL_DEBUG_1" },
	{ 0x418, "DL_DEBUG_2" }, { 0x41c, "DL_DEBUG_3" },
	{ 0x800, "L2TISAR0 (TX irq status)" }, { 0x804, "L2TIMR0 (TX irq mask)" },
	{ 0x830, "L2RISAR0 (RX irq status)" }, { 0x834, "L2RISAR1" },
	{ 0x838, "L3RISAR0" }, { 0x83c, "L3RISAR1" }, { 0x840, "L3RIMR0" },
};

static void dump(const char *which, void __iomem *b, const struct reg *r, int n)
{
	int i;

	for (i = 0; i < n; i++)
		pr_info(PFX "tag=%s %-6s +0x%03x %-30s = 0x%08x\n", tag, which,
			r[i].off, r[i].n, readl(b + r[i].off));
}

/* read 16 bytes at a physical address through a non-cacheable mapping */
static int read_gpd(u64 pa, u8 *out)
{
	unsigned long pfn = pa >> PAGE_SHIFT;
	struct page *pg;
	void *v;

	if ((pa & 0xf) || !pfn_valid(pfn))
		return -EINVAL;
	pg = pfn_to_page(pfn);
	v = vmap(&pg, 1, VM_MAP, pgprot_writecombine(PAGE_KERNEL));
	if (!v)
		return -ENOMEM;
	memcpy_fromio(out, (void __iomem *)(v + (pa & ~PAGE_MASK)), 16);
	vunmap(v);
	return 0;
}

/* print a 36-bit address as h_llllllll so the 9+ digit log mask cannot eat it */
#define A36(x) (unsigned int)((u64)(x) >> 32), (unsigned int)(x)

/*
 * Layouts from eccci/hif/ccci_hif_cldma.h (packed, 16 bytes):
 * rgpd: u8 flags, u8 -, u16 allow_len, u32 next, u32 data, u16 data_len,
 *       u8 msb (low nibble data[35:32], high nibble next[35:32]), u8 -
 * tgpd: u8 flags, u8 -, u8 msb (same nibbles), u8 netif, u32 next, u32 data,
 *       u16 data_len, u16 psn
 * Sanity stop: flags outside IOC|BDP|HWO (0x83), or an RX allow_len other
 * than the ring's (the first GPD's) value.
 */
static void walk(const char *which, u64 start, int show, int rx)
{
	u64 pa = start, next = 0;
	int i, hwo = 0, n = 0, first_free = -1, closed = 0, insane = 0;
	u16 allow0 = 0;
	u8 g[16];

	if (!start) {
		pr_info(PFX "tag=%s %s ring: start address 0, not walked\n", tag, which);
		return;
	}
	for (i = 0; i < 1024; i++) {
		u16 allow = 0, len;
		u32 nx, dp;
		u8 msb;

		if (read_gpd(pa, g)) {
			pr_info(PFX "tag=%s %s gpd[%d] pa=%x_%08x not readable (not RAM?)\n", tag, which, i, A36(pa));
			break;
		}
		msb = rx ? g[14] : g[2];
		if (rx)
			allow = g[2] | (g[3] << 8);
		nx = g[4] | (g[5] << 8) | (g[6] << 16) | ((u32)g[7] << 24);
		dp = g[8] | (g[9] << 8) | (g[10] << 16) | ((u32)g[11] << 24);
		len = g[12] | (g[13] << 8);
		next = nx | ((u64)(msb >> 4) << 32);
		if (i == 0)
			allow0 = allow;
		if (i < show || (g[0] & ~0x83) || allow != allow0)
			pr_info(PFX "tag=%s %s gpd[%d] pa=%x_%08x flags=0x%02x%s%s allow=%u len=%u data=%x_%08x next=%x_%08x%s\n",
				tag, which, i, A36(pa), g[0], (g[0] & 1) ? " HWO" : " sw", (g[0] & 0x80) ? "|IOC" : "",
				allow, len, (unsigned int)(msb & 0xf), dp, A36(next), rx ? "" : (g[3] ? " (netif set)" : ""));
		n++;
		if ((g[0] & ~0x83) || allow != allow0) {
			insane = 1;
			break;
		}
		if (g[0] & 1)
			hwo++;
		else if (first_free < 0)
			first_free = i;
		if (next == start)
			closed = 1;
		if (!next || next == start)
			break;
		pa = next;
	}
	pr_info(PFX "tag=%s %s ring: %d gpds walked (%s), HWO set on %d, first without HWO at %d\n",
		tag, which, n, insane ? "STOPPED: gpd fails the sanity check" : closed ? "closed ring" : "NOT closed",
		hwo, first_free);
}

static void emi_vio(void)
{
	void __iomem *e = ioremap(EMI_BASE, 0x1000);
	u32 mpus, mput, mput2;
	int d;

	if (!e) {
		pr_info(PFX "tag=%s EMI cannot map\n", tag);
		return;
	}
	mpus = readl(e + 0x1f0);
	mput = readl(e + 0x1f8);
	mput2 = readl(e + 0x1fc);
	pr_info(PFX "tag=%s EMI MPUS=0x%08x MPUT=0x%08x MPUT_2ND=0x%08x -> %s master=0x%04x domain=%u wr_vio=%u addr(+DRAM 0x40000000)=%x_%08x\n",
		tag, mpus, mput, mput2, mpus ? "VIOLATION" : "none",
		mpus & 0xffff, (mpus >> 21) & 0xf, (mpus >> 29) & 3,
		A36((((u64)(mput2 & 0xf)) << 32) + mput + 0x40000000ULL));
	for (d = 0; d < 16; d++) {
		u32 st = readl(e + 0x160 + 4 * d), st2 = readl(e + 0x200 + 4 * d);

		if (st || st2)
			pr_info(PFX "tag=%s EMI MPUD%d_ST=0x%08x ST2=0x%08x (region bits / hp)\n", tag, d, st, st2);
	}
	iounmap(e);
}

static int __init mdcldma_init(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "mediatek,ccci_cldma");
	void __iomem *a = NULL, *p = NULL, *m;
	struct clk *clk = NULL;
	u64 rx, tx;

	if (!np) {
		pr_err(PFX "RESULT no mediatek,ccci_cldma node\n");
		return -ENODEV;
	}
	clk = of_clk_get(np, 0);
	a = of_iomap(np, 0);
	p = of_iomap(np, 1);
	of_node_put(np);
	if (IS_ERR(clk) || !a || !p) {
		pr_err(PFX "RESULT cannot map/clock (clk %ld)\n", IS_ERR(clk) ? PTR_ERR(clk) : 0);
		goto out;
	}
	if (clk_prepare_enable(clk)) {
		pr_err(PFX "RESULT clock enable failed\n");
		goto out;
	}
	pr_info(PFX "tag=%s v2 AO 0x10014000 / PDN 0x1021b000 md=%d emi=%d gpd=%d\n", tag, md, emi, gpd);
	if (emi)
		emi_vio();		/* first: nothing below can disturb it */
	dump("AO", a, ao, ARRAY_SIZE(ao));
	dump("PDN", p, pdn, ARRAY_SIZE(pdn));
	rx = readl(a + 0x404) | ((u64)(readl(a + 0x40c) & 0xf) << 32);
	tx = readl(p + 0x000) | ((u64)(readl(p + 0x010) & 0xf) << 32);
	clk_disable_unprepare(clk);
	if (gpd > 0) {
		walk("RXq0", rx, gpd, 1);
		walk("TXq0", tx, gpd < 4 ? gpd : 4, 0);
	}
	/* last, opt-in: the modem-side view (bus-hang risk; run 2 hung on one) */
	if (md >= 1 && !clk_prepare_enable(clk)) {
		pr_info(PFX "tag=%s reading modem-side CLDMA PDN 0x1021c000 (md=%d)\n", tag, md);
		m = ioremap(MD_PDN_BASE, 0x1000);
		if (m) {
			int i;

			dump("MDPDN", m, pdn, ARRAY_SIZE(pdn));
			for (i = 0x900; i < 0x940; i += 4)	/* stock DT mdcldmamisc @ +0x900 */
				pr_info(PFX "tag=%s MDPDN  +0x%03x %-30s = 0x%08x\n", tag, i, "misc (raw)", readl(m + i));
			iounmap(m);
		}
		if (md >= 2) {
			m = ioremap(MD_AO_BASE, 0x1000);
			if (m) {
				dump("MDAO", m, ao, ARRAY_SIZE(ao));
				iounmap(m);
			}
		}
		clk_disable_unprepare(clk);
	}
	pr_info(PFX "tag=%s RESULT done (read only)\n", tag);
out:
	if (!IS_ERR_OR_NULL(clk))
		clk_put(clk);
	if (a)
		iounmap(a);
	if (p)
		iounmap(p);
	return -EAGAIN;	/* one-shot: never stays loaded */
}

module_init(mdcldma_init);
MODULE_DESCRIPTION("read-only AP/MD CLDMA, RX ring and EMI MPU violation snapshot");
MODULE_LICENSE("GPL");
