// SPDX-License-Identifier: GPL-2.0
/*
 * mdldr - does for the modem what the stock LK does before Linux starts,
 * and nothing more. It never starts the modem: it has no code for the boot
 * slave enable (0x20000024), the modem register block, the PLL, CCIF or
 * CLDMA. Init always returns -ENODEV: the module never stays loaded.
 *
 *   mode=check  read only: parse md1img, print the plan, the guards of
 *               mode=load (DT property, no-map, remap lock), the power state
 *               of the modem domain, remap and lock
 *   mode=off    switch the modem power domain off (md1_pwr_seq.h, any state,
 *               bus protection first). Used by stageb.sh stop and on failure;
 *               works without the CCCI driver
 *   mode=load   1. refuse unless: DT property ccci,modem_info_v2 matches what
 *                  this module writes; both blocks are outside the kernel's
 *                  memory map (no-map); remap lock bit clear
 *               2. power the domain off (if it is not already)
 *               3. zero the modem block, copy md1rom, md1drdi, md1dsp from
 *                  the md1img partition (opened read-only) where LK puts them,
 *                  check crc32 of the source against the expected values and
 *                  of memory against the source
 *               4. write the tag block at 0x79ff0000, read it back
 *               5. program the remap windows (all inside the two blocks),
 *                  read them back; the lock bit is never set
 *
 * See mdldr_plan.h for the sources of every number.
 */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/ioport.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/delay.h>
#include <linux/crc32.h>
#include <linux/of.h>
#include "mdldr_plan.h"
#include "md1_pwr_seq.h"

#define PFX "mdldr: "

static char *mode = "check";
module_param(mode, charp, 0444);
MODULE_PARM_DESC(mode, "check | off | load");
static char *part = "/dev/disk/by-partlabel/md1img";
module_param(part, charp, 0444);
/* expected crc32 (zlib) of what stays in memory; defaults: the backup of
 * this phone's md1img (md5 20bc36b246a1bd2321574efd82c4828f), tests/ */
static uint exp_rom = 0x5572f005, exp_drdi = 0x0a533a70, exp_dsp = 0x1e45c0d2;
module_param(exp_rom, uint, 0444);
module_param(exp_drdi, uint, 0444);
module_param(exp_dsp, uint, 0444);
static uint amms_pos_size;
module_param(amms_pos_size, uint, 0444);
MODULE_PARM_DESC(amms_pos_size, "smem_amms_pos_size tag (0: AMMS POS off)");

#define ML_CHUNK	(1U << 20)

static __printf(1, 2) void say(const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	pr_info(PFX "%pV", &vaf);
	va_end(args);
}

/* ------------------------------------------------------------ power */
struct m1k { void __iomem *b[2]; };
static u32 k_rd(void *c, int blk, unsigned int o) { return readl(((struct m1k *)c)->b[blk] + o); }
static void k_wr(void *c, int blk, unsigned int o, u32 v) { writel(v, ((struct m1k *)c)->b[blk] + o); }
static void k_dl(void *c, unsigned int us) { udelay(us); }
static __printf(2, 3) void k_say(void *c, const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	pr_info(PFX "%pV", &vaf);
	va_end(args);
}
static const struct m1_ops k_ops = { .rd = k_rd, .wr = k_wr, .delay_us = k_dl, .say = k_say };

/* ------------------------------------------------------------ partition */
static int rd(struct file *f, u32 off, void *buf, u32 n)
{
	loff_t pos = off;
	ssize_t r = kernel_read(f, buf, n, &pos);

	return r == n ? 0 : -EIO;
}

static const char *find_parts(struct file *f, u64 psz, struct ml_plan *p, u8 *h)
{
	struct ml_part pt;
	const char *why;
	u32 off = 0;
	int n, i, found = 0;

	memset(p, 0, sizeof(*p));
	for (n = 0; n < ML_MAX_PARTS; n++) {
		if ((u64)off + ML_IMG_HDR > psz || rd(f, off, h, ML_IMG_HDR))
			return "cannot read a container header";
		why = ml_hdr(h, off, psz, &pt);
		if (why)
			return why;
		for (i = 0; i < ML_NLOAD; i++)
			if (!strcmp(pt.name, ml_names[i])) {
				if (found & (1 << i))
					return "a part appears twice";
				p->part[i] = pt;
				found |= 1 << i;
			}
		if (pt.list_end)
			break;
		off = ml_next(&pt);
	}
	if (found != 7)
		return "md1rom, md1drdi or md1dsp missing";
	if (p->part[ML_ROM].dsize < ML_CHK_SIZE ||
	    rd(f, p->part[ML_ROM].hdr_off + ML_IMG_HDR + p->part[ML_ROM].dsize - ML_CHK_SIZE,
	       p->chk_raw, ML_CHK_SIZE))
		return "cannot read the check header";
	return ml_plan_make(p);
}

/* ------------------------------------------------------------ checks */
static const char *check_dt(u32 tag_size)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "mediatek,mddriver");
	const u8 *v;
	int len = 0;
	const char *why = NULL;

	if (!np)
		return "no mediatek,mddriver node (DT overlay mdccci not applied)";
	v = of_get_property(np, "ccci,modem_info_v2", &len);
	if (!v || len < 32)
		why = "no ccci,modem_info_v2 property";
	else if (ml_le32(v) != (u32)ML_TAG_BASE || ml_le32(v + 4))
		why = "property base is not 0x79ff0000";
	else if (ml_le32(v + 8) < tag_size || ml_le32(v + 8) > ML_TAG_MAX)
		why = "property size does not cover the tag block";
	else if (ml_le32(v + 16) != 3)
		why = "property version is not 3";
	else if (ml_le32(v + 20) != ML_NTAGS)
		why = "property tag count differs from this module";
	else
		say("DT ccci,modem_info_v2 base=0x%08x size=0x%x ver=%u tags=%u ld_flag=%u ok\n",
		    ml_le32(v), ml_le32(v + 8), ml_le32(v + 16), ml_le32(v + 20), ml_le32(v + 24));
	of_node_put(np);
	return why;
}

static const char *check_nomap(void)
{
	if (region_intersects(ML_MD_BASE, ML_MD_SIZE, IORESOURCE_SYSTEM_RAM,
			      IORES_DESC_NONE) != REGION_DISJOINT)
		return "modem block 0xae000000 is System RAM (mdresv overlay not applied?)";
	if (region_intersects(ML_SH_BASE, ML_SH_SIZE, IORESOURCE_SYSTEM_RAM,
			      IORES_DESC_NONE) != REGION_DISJOINT)
		return "shared block 0x76000000 is System RAM (mdresv overlay not applied?)";
	return NULL;
}

static void print_remap(void __iomem *infra, const char *phase)
{
	say("REMAP phase=%s bank0=%08x,%08x,%08x,%08x bank1=%08x,%08x,%08x,%08x bank4=%08x,%08x,%08x,%08x lock=0x%08x\n",
	    phase,
	    readl(infra + 0x300), readl(infra + 0x304), readl(infra + 0x308), readl(infra + 0x30c),
	    readl(infra + 0x310), readl(infra + 0x314), readl(infra + 0x318), readl(infra + 0x31c),
	    readl(infra + 0x320), readl(infra + 0x324), readl(infra + 0x328), readl(infra + 0x32c),
	    readl(infra + 0xf80));
}

/* ------------------------------------------------------------ load */
static int copy_part(struct file *f, const struct ml_load *l, u8 *md, u8 *buf, u32 *crc_src)
{
	u32 done = 0, crc = ~0U;

	while (done < l->len) {
		u32 n = min(ML_CHUNK, l->len - done);

		if (rd(f, l->src + done, buf, n))
			return -EIO;
		if (done < l->vlen)
			crc = crc32_le(crc, buf, min(n, l->vlen - done));
		memcpy(md + l->dst + done, buf, n);
		done += n;
	}
	*crc_src = ~crc;
	return 0;
}

static int do_load(struct m1_run *r, void __iomem *infra)
{
	static const char * const nm[ML_NLOAD] = { "md1rom", "md1drdi", "md1dsp" };
	const u32 exp[ML_NLOAD] = { exp_rom, exp_drdi, exp_dsp };
	struct ml_tagval tv = { .amms_pos_size = amms_pos_size, .dfd_size = ML_DFD_SIZE };
	struct ml_plan *p = NULL;
	struct file *f = NULL;
	u8 *buf = NULL, *tag = NULL, *md = NULL, *tb = NULL;
	u32 crc_src[ML_NLOAD], tsz;
	const char *why;
	int i, ntags, ret = -EINVAL;
	u64 psz;

	p = kzalloc(sizeof(*p), GFP_KERNEL);
	buf = vmalloc(ML_CHUNK);
	tag = kzalloc(ML_TAG_MAX, GFP_KERNEL);
	if (!p || !buf || !tag) {
		ret = -ENOMEM;
		goto out;
	}
	f = filp_open(part, O_RDONLY | O_LARGEFILE, 0);
	if (IS_ERR(f)) {
		say("RESULT result=refused why=cannot open %s (%ld)\n", part, PTR_ERR(f));
		ret = PTR_ERR(f);
		f = NULL;
		goto out;
	}
	if (!S_ISBLK(file_inode(f)->i_mode)) {
		say("RESULT result=refused why=%s is not a block device\n", part);
		goto out;
	}
	/* the block device's size: blkdev_open points f_mapping at bd_mapping,
	 * the devtmpfs inode itself has size 0 */
	psz = i_size_read(f->f_mapping->host);
	why = find_parts(f, psz, p, buf);
	if (why) {
		say("RESULT result=refused why=%s\n", why);
		goto out;
	}
	say("CHK ver=%u type=%u platform=%s mem_size=0x%08x md_img_size=0x%08x\n",
	    p->chk.ver, p->chk.image_type, p->chk.platform, p->chk.mem_size, p->chk.md_img_size);
	for (i = 0; i < ML_NLOAD; i++)
		say("PLAN name=%s src=0x%08x len=0x%08x dst=0x%09llx\n", nm[i],
		    p->ld[i].src, p->ld[i].len, ML_MD_BASE + p->ld[i].dst);
	tsz = ml_tags_build(tag, p, &tv, &ntags);
	say("TAGS count=%d size=0x%x crc=%08x\n", ntags, tsz, ~crc32_le(~0U, tag, tsz));
	/* 1. guards (also reported in mode=check, where nothing follows) */
	{
		const char *g_dt = check_dt(tsz), *g_nm = check_nomap(), *g_rm = NULL;

		if (readl(infra + 0xf80) & 0x10000)
			g_rm = "remap lock bit is set";
		for (i = 0; i < 4; i++)
			if (readl(infra + 0x310 + 4 * i))
				g_rm = "a BANK1 remap register is not 0";
		say("GUARD dt=%s nomap=%s remap=%s\n", g_dt ? g_dt : "ok",
		    g_nm ? g_nm : "ok", g_rm ? g_rm : "ok");
		why = g_dt ? g_dt : g_nm ? g_nm : g_rm;
	}
	if (strcmp(mode, "load")) {
		ret = why ? -EINVAL : 0;
		goto out;
	}
	if (why) {
		say("RESULT result=refused why=%s\n", why);
		goto out;
	}
	/* 2. domain off */
	if (m1_off(r) < 0 || !m1_is_off(r)) {
		say("RESULT result=failed step=poweroff why=%s/%s\n", r->step, r->why);
		ret = -EIO;
		goto out;
	}
	/* 3. copy */
	md = memremap(ML_MD_BASE, ML_MD_SIZE, MEMREMAP_WC);
	tb = memremap(ML_TAG_BASE, ML_TAG_MAX, MEMREMAP_WC);
	if (!md || !tb) {
		say("RESULT result=failed step=memremap\n");
		ret = -ENOMEM;
		goto out;
	}
	memset(md, 0, ML_MD_SIZE);
	for (i = 0; i < ML_NLOAD; i++)
		if (copy_part(f, &p->ld[i], md, buf, &crc_src[i])) {
			say("RESULT result=failed step=copy name=%s why=read error\n", nm[i]);
			ret = -EIO;
			goto wipe;
		}
	for (i = 0; i < ML_NLOAD; i++) {
		u32 m = ~crc32_le(~0U, md + p->ld[i].dst, p->ld[i].vlen);

		say("CRC name=%s len=0x%08x src=%08x mem=%08x expected=%08x %s\n", nm[i],
		    p->ld[i].vlen, crc_src[i], m, exp[i],
		    (crc_src[i] == m && m == exp[i]) ? "match" : "MISMATCH");
		if (crc_src[i] != m || m != exp[i]) {
			say("RESULT result=failed step=verify name=%s\n", nm[i]);
			ret = -EIO;
			goto wipe;
		}
	}
	/* 4. tag block */
	memset(tb, 0, ML_TAG_MAX);
	memcpy(tb, tag, tsz);
	if (memcmp(tb, tag, tsz)) {
		say("RESULT result=failed step=tags why=read back differs\n");
		ret = -EIO;
		goto wipe;
	}
	/* 5. remap */
	print_remap(infra, "before");
	for (i = 0; i < 4; i++) {
		if (!ml_remap_ok(ml_bank0[i]) || !ml_remap_ok(ml_bank4[i])) {
			say("RESULT result=fault why=remap value outside the blocks\n");
			ret = -EINVAL;
			goto wipe;
		}
		writel(ml_bank0[i], infra + 0x300 + 4 * i);
		writel(ml_bank4[i], infra + 0x320 + 4 * i);
		if (readl(infra + 0x300 + 4 * i) != ml_bank0[i] ||
		    readl(infra + 0x320 + 4 * i) != ml_bank4[i]) {
			say("RESULT result=failed step=remap slot=%d why=read back differs\n", i);
			ret = -EIO;
			goto wipe;
		}
	}
	print_remap(infra, "after");
	say("RESULT result=ok loaded=3 tags=%d remap=confined lock=clear\n", ntags);
	ret = 0;
	goto out;
wipe:
	/* nothing half-loaded stays behind */
	if (md)
		memset(md, 0, ML_MD_SIZE);
	if (tb)
		memset(tb, 0, ML_TAG_MAX);
out:
	if (tb)
		memunmap(tb);
	if (md)
		memunmap(md);
	if (f)
		filp_close(f, NULL);
	kfree(tag);
	vfree(buf);
	kfree(p);
	return ret;
}

static int __init mdldr_init(void)
{
	struct m1k c;
	struct m1_run r = { .ops = &k_ops, .ctx = &c };
	int ret = 0;

	say("BEGIN mode=%s\n", mode);
	if (strcmp(mode, "check") && strcmp(mode, "off") && strcmp(mode, "load")) {
		say("RESULT result=refused why=unknown mode\n");
		return -EINVAL;
	}
	c.b[M1_INFRA] = ioremap(0x10001000, 0x1000);
	c.b[M1_SPM] = ioremap(0x10006000, 0x1000);
	if (!c.b[M1_INFRA] || !c.b[M1_SPM])
		goto unmap;
	m1_state(&r, "before");
	print_remap(c.b[M1_INFRA], "now");
	if (!strcmp(mode, "off")) {
		ret = m1_off(&r);
		say("RESULT result=%s writes=%u step=%s why=%s\n",
		    ret < 0 ? "failed" : "ok", r.writes, r.step, r.why);
	} else {
		ret = do_load(&r, c.b[M1_INFRA]);
		if (!strcmp(mode, "check"))
			say("RESULT result=%s mode=check writes=0\n", ret ? "not_ready" : "ok");
	}
	m1_state(&r, "after");
unmap:
	if (c.b[M1_SPM])
		iounmap(c.b[M1_SPM]);
	if (c.b[M1_INFRA])
		iounmap(c.b[M1_INFRA]);
	say("END\n");
	return -ENODEV;
}

module_init(mdldr_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("modem image loader (stage B): no execution");
