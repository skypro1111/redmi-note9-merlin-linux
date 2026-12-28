// SPDX-License-Identifier: GPL-2.0
/*
 * mdsmem: READ-ONLY look at the AP<->MD shared memory, for the HS2 hunt.
 * Never stays loaded (returns -ENODEV after printing), writes nothing.
 *
 * Prints, with the prefix "mdsmem: <tag> ":
 *   - hex of the CCB control region (SMEM_USER_RAW_CCB_CTRL, 0x78018000,
 *     first 0x500 bytes = the 20 64-byte DL/UL header slots that stock
 *     ccci_mdinit writes; sizes and magics only);
 *   - hex of the first 0x100 bytes of MDCCCI_DBG (0x78000000) and
 *     MDSS_DBG (0x78000800);
 *   - printable strings (>= minlen chars) found in the non-cached shared
 *     memory 0x78000000..+strlen_scan and in the CCB data 0x76000000..
 *     +strlen_scan, with every run of 6 or more digits replaced by '#'
 *     (so no identifier can appear), at most maxlines lines.
 * Addresses are fixed to the two no-map shared blocks of this phone (DT
 * reserved-memory, ccci_util "smem info" line); nothing else is mapped.
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/ctype.h>

static char *tag = "dump";
module_param(tag, charp, 0444);
static uint scan = 0x100000;
module_param(scan, uint, 0444);
static uint minlen = 8;
module_param(minlen, uint, 0444);
static uint maxlines = 400;
module_param(maxlines, uint, 0444);

#define NC_BASE		0x78000000UL	/* non-cached AP<->MD smem, 16 MB */
#define NC_SIZE		0x01000000UL
#define CCB_BASE	0x76000000UL	/* CCB data, 12 MB */
#define CCB_SIZE	0x00c00000UL
#define CCB_CTRL	0x78018000UL

static uint lines;

static void hex(const char *what, unsigned long pa, size_t len)
{
	void __iomem *v = ioremap_wc(pa, len);
	u32 w[4];
	size_t o;

	if (!v) {
		pr_info("mdsmem: %s %s ioremap 0x%lx failed\n", tag, what, pa);
		return;
	}
	pr_info("mdsmem: %s %s hex 0x%lx +0x%zx (all-zero rows skipped)\n", tag, what, pa, len);
	for (o = 0; o < len; o += 16) {
		memcpy_fromio(w, v + o, 16);
		if (!(w[0] | w[1] | w[2] | w[3]))
			continue;
		pr_info("mdsmem: %s %s +%04zx: %08x %08x %08x %08x\n", tag, what, o,
			w[0], w[1], w[2], w[3]);
	}
	iounmap(v);
}

static void emit(const char *what, size_t off, char *s, size_t n)
{
	size_t i, j, d;

	s[n] = 0;
	for (i = 0; i < n; i = j) {	/* digit runs of 6+ -> '#' */
		for (j = i; j < n && isdigit(s[j]); j++)
			;
		d = j - i;
		if (d >= 6)
			memset(s + i, '#', d);
		if (j == i)
			j++;
	}
	if (lines++ < maxlines)
		pr_info("mdsmem: %s %s str +%06zx: %s\n", tag, what, off, s);
}

static void strs(const char *what, unsigned long pa, size_t len)
{
	void __iomem *v;
	u8 *buf;
	char s[121];
	size_t o, k, n = 0, start = 0;

	buf = kmalloc(PAGE_SIZE, GFP_KERNEL);
	v = ioremap_wc(pa, len);
	if (!buf || !v) {
		pr_info("mdsmem: %s %s map failed\n", tag, what);
		goto out;
	}
	for (o = 0; o < len; o += PAGE_SIZE) {
		memcpy_fromio(buf, v + o, PAGE_SIZE);
		for (k = 0; k < PAGE_SIZE; k++) {
			u8 c = buf[k];

			if (c >= 0x20 && c < 0x7f) {
				if (!n)
					start = o + k;
				if (n < 120)
					s[n++] = c;
				continue;
			}
			if (n >= minlen)
				emit(what, start, s, n);
			n = 0;
		}
	}
	if (n >= minlen)
		emit(what, start, s, n);
out:
	if (v)
		iounmap(v);
	kfree(buf);
}

static int __init mdsmem_init(void)
{
	if (scan > NC_SIZE)
		scan = NC_SIZE;
	scan &= ~(PAGE_SIZE - 1);
	hex("ccb_ctrl", CCB_CTRL, 0x500);
	hex("mdccci_dbg", NC_BASE, 0x100);
	hex("mdss_dbg", NC_BASE + 0x800, 0x100);
	strs("nc_smem", NC_BASE, scan);
	strs("ccb_data", CCB_BASE, min_t(size_t, scan, CCB_SIZE));
	pr_info("mdsmem: %s RESULT lines=%u (cap %u) writes=0\n", tag, lines, maxlines);
	return -ENODEV;
}

module_init(mdsmem_init);
MODULE_DESCRIPTION("read-only AP-MD shared memory look (stage B diagnostics)");
MODULE_LICENSE("GPL");
