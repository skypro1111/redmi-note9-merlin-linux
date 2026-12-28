/* SPDX-License-Identifier: GPL-2.0 */
/*
 * mdldr_plan.h - everything the modem loader decides, without doing it.
 * The same code runs in the kernel module (mdldr.c) and on the build host
 * against the backup of the md1img partition (tests/ldr_test.c).
 *
 *   1. walk the md1img container (512-byte headers) and find md1rom,
 *      md1drdi, md1dsp; nothing else of the partition is used
 *   2. read and check the modem's check header (version 6, last 512 bytes
 *      of md1rom)
 *   3. say where each part goes in the modem block, the way the stock LK
 *      does it, and refuse anything that does not fit
 *   4. build the LK tag block the CCCI driver reads ("ccci,modem_info_v2")
 *   5. the remap values that keep the modem's view inside the two reserved
 *      blocks
 *
 * Sources (file:line in the files named):
 *   [LKA] LK for MT6765, lk/platform/common/md/ccci_ld_md_ass.c
 *         :335-355 (mem_size check, md1img + md1_chk tags, md_type),
 *         :488-520 (dsp at dsp_img_offset, drdi at drdi_offset when
 *         drdi_rt_offset and drdi_rt_size are not 0)
 *   [LKH] same tree, ccci_ld_md_core.h:199-234 (check header v6 layout,
 *         incl. drdi_offset..udc_support that the 6.6 kernel header lacks)
 *   [LKT] ccci_ld_md_tag_dt.c:57-160 (lk info struct, tag v2 layout,
 *         8-byte alignment of each tag, version 3)
 *   [LKP] ccci_lk_load_img_plat.c:925-933 (md1_smem_cahce_offset = 224 MiB:
 *         "CCB must in last 32M"), :957, :964-988 (smem_layout)
 *   [LOG] ../ref/stock_lk_modem_load.log:19,70,87 (this phone's LK: md1rom
 *         at 0xae000000, md1dsp at 0xb5000000, md1drdi at 0xaf596880),
 *         :44-47,:154-162 (remap values)
 *   [K]   ../ccci/src/ccci_util/ccci_util_lib_fo.c:60-113 (structs as the
 *         kernel reads them), :125-170 (tag walk), :680-725 (v2 parse)
 */
#ifndef MDLDR_PLAN_H
#define MDLDR_PLAN_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/string.h>
#else
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#endif

/* ------------------------------------------------------------ fixed numbers */
#define ML_MD_BASE		0xae000000ULL	/* modem block, mdresv.dtso */
#define ML_MD_SIZE		0x08000000U
#define ML_SH_BASE		0x76000000ULL	/* shared block, mdresv.dtso */
#define ML_SH_SIZE		0x04000000U
#define ML_CCB_BASE		0x76000000ULL	/* [LOG] ap_md_c_smem */
#define ML_CCB_SIZE		0x00c00000U
#define ML_SMEM_BASE		0x78000000ULL	/* [LOG] ap_md_nc_smem */
#define ML_SMEM_SIZE		0x01000000U
#define ML_TAG_BASE		0x79ff0000ULL	/* tail of the shared block, unused */
#define ML_TAG_MAX		0x00010000U	/* [K] MAX_LK_INFO_SIZE */
#define ML_CACHE_OFFSET		0x0e000000U	/* [LKP] 224 MiB */
#define ML_DFD_SIZE		0x00070000U	/* 448 KiB: [K] ap_md_mem.c table, UDC at 1 MiB + 448 KiB */

/* ------------------------------------------------------------ container */
#define ML_IMG_MAGIC		0x58881688U
#define ML_IMG_EXT_MAGIC	0x58891689U
#define ML_IMG_HDR		512U
#define ML_MAX_PARTS		64

struct ml_part {
	char name[33];
	u32 hdr_off;		/* offset of the 512-byte header in the partition */
	u32 dsize;		/* payload size */
	u32 align;
	u32 list_end;
};

static inline u32 ml_le32(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline void ml_put32(u8 *p, u32 v)
{
	p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24);
}

static inline void ml_put64(u8 *p, u64 v)
{
	ml_put32(p, (u32)v);
	ml_put32(p + 4, (u32)(v >> 32));
}

/*
 * One container header at partition offset off. Returns 0 and fills *pt, or
 * a reason. Next header: ml_next().
 */
static inline const char *ml_hdr(const u8 *h, u32 off, u64 part_size, struct ml_part *pt)
{
	u32 hs, al;

	if (ml_le32(h) != ML_IMG_MAGIC)
		return "header magic";
	if (ml_le32(h + 48) != ML_IMG_EXT_MAGIC)
		return "extension magic";
	hs = ml_le32(h + 52);
	al = ml_le32(h + 68);
	if (hs != ML_IMG_HDR)
		return "header size is not 512";
	if (al == 0 || al > 4096 || (al & (al - 1)))
		return "alignment";
	memcpy(pt->name, h + 8, 32);
	pt->name[32] = 0;
	pt->hdr_off = off;
	pt->dsize = ml_le32(h + 4);
	pt->align = al;
	pt->list_end = ml_le32(h + 64);
	if ((u64)off + hs + pt->dsize > part_size)
		return "payload runs past the end of the partition";
	return (const char *)0;
}

static inline u32 ml_next(const struct ml_part *pt)
{
	u32 n = pt->hdr_off + ML_IMG_HDR + pt->dsize;

	return (n + pt->align - 1) & ~(pt->align - 1);
}

/* ------------------------------------------------------------ check header */
#define ML_CHK_SIZE		512U
struct ml_chk {
	u32 ver, product, image_type;
	char platform[17];
	u32 mem_size, md_img_size, dsp_off, dsp_size;
	u32 drdi_off, drdi_size, drdi_rt_off, drdi_rt_size;
	u32 amms_pos_size, udc_support, size;
};

static inline const char *ml_chk_parse(const u8 *c, struct ml_chk *k)
{
	if (memcmp(c, "CHECK_HEADER", 12))
		return "no CHECK_HEADER at the end of md1rom";
	k->ver = ml_le32(c + 12);
	k->product = ml_le32(c + 16);
	k->image_type = ml_le32(c + 20);
	memcpy(k->platform, c + 24, 16);
	k->platform[16] = 0;
	k->mem_size = ml_le32(c + 172);
	k->md_img_size = ml_le32(c + 176);
	k->dsp_off = ml_le32(c + 184);
	k->dsp_size = ml_le32(c + 188);
	/* [LKH]: ramdisk_offset 356, ramdisk_size 360, then: */
	k->drdi_off = ml_le32(c + 364);
	k->drdi_size = ml_le32(c + 368);
	k->drdi_rt_off = ml_le32(c + 372);
	k->drdi_rt_size = ml_le32(c + 376);
	k->amms_pos_size = ml_le32(c + 380);
	k->udc_support = ml_le32(c + 388);
	k->size = ml_le32(c + 508);
	if (k->ver != 6)
		return "check header version is not 6";
	if (k->size != ML_CHK_SIZE)
		return "check header size field is not 512";
	if (memcmp(k->platform, "MT6768", 6))
		return "check header platform is not MT6768";
	if (k->mem_size == 0 || k->mem_size > ML_MD_SIZE)
		return "modem asks for more memory than the reserved block";
	return (const char *)0;
}

/* ------------------------------------------------------------ load plan */
enum { ML_ROM = 0, ML_DRDI = 1, ML_DSP = 2, ML_NLOAD = 3 };
static const char * const ml_names[ML_NLOAD] = { "md1rom", "md1drdi", "md1dsp" };

struct ml_load {
	u32 src;		/* partition offset of the payload */
	u32 len;		/* bytes copied */
	u32 dst;		/* offset in the modem block */
	u32 vlen;		/* bytes that stay as copied (rom: up to drdi) */
};

struct ml_plan {
	struct ml_part part[ML_NLOAD];
	struct ml_load ld[ML_NLOAD];
	struct ml_chk chk;
	u8 chk_raw[ML_CHK_SIZE];
};

/* after the three parts are found and chk_raw is read */
static inline const char *ml_plan_make(struct ml_plan *p)
{
	struct ml_chk *k = &p->chk;
	const char *why = ml_chk_parse(p->chk_raw, k);
	int i;

	if (why)
		return why;
	for (i = 0; i < ML_NLOAD; i++)
		p->ld[i].src = p->part[i].hdr_off + ML_IMG_HDR;
	/* md1rom at 0, [LOG]:19 */
	p->ld[ML_ROM].dst = 0;
	p->ld[ML_ROM].len = p->part[ML_ROM].dsize;
	/* md1drdi, [LKA]:510-516 */
	if (!k->drdi_rt_off || !k->drdi_rt_size)
		return "drdi runtime offset/size are 0: LK would place drdi elsewhere, not handled";
	if (k->drdi_size != p->part[ML_DRDI].dsize)
		return "drdi size in the check header differs from the container";
	if (k->drdi_off > p->part[ML_ROM].dsize)
		return "drdi does not start inside md1rom";
	if ((u64)k->drdi_off + k->drdi_size != k->md_img_size)
		return "drdi end is not md_img_size";
	p->ld[ML_DRDI].dst = k->drdi_off;
	p->ld[ML_DRDI].len = k->drdi_size;
	p->ld[ML_ROM].vlen = k->drdi_off;	/* the rest is overwritten by drdi */
	p->ld[ML_DRDI].vlen = k->drdi_size;
	/* md1dsp, [LKA]:488-497 */
	if (p->part[ML_DSP].dsize > k->dsp_size)
		return "md1dsp is larger than the check header allows";
	if (k->dsp_off < k->md_img_size)
		return "md1dsp would overlap md1rom/md1drdi";
	p->ld[ML_DSP].dst = k->dsp_off;
	p->ld[ML_DSP].len = p->part[ML_DSP].dsize;
	p->ld[ML_DSP].vlen = p->ld[ML_DSP].len;
	for (i = 0; i < ML_NLOAD; i++)
		if ((u64)p->ld[i].dst + p->ld[i].len > k->mem_size)
			return "a part runs past mem_size";
	return (const char *)0;
}

/* ------------------------------------------------------------ tag block */
/* [LKT]: tag = name[64], data_offset, data_size, next_tag_offset; 8-aligned */
#define ML_TAG_HDR		76U
#define ML_NTAGS		12

struct ml_tagval {
	u32 amms_pos_size;	/* 0: no AMMS POS (needs TF-A support we lack) */
	u32 dfd_size;
	u32 phy_cap;
};

static inline u32 ml_tag_put(u8 *blk, u32 off, const char *name, const u8 *data, u32 n, int *cnt)
{
	u32 next = (off + ML_TAG_HDR + n + 7) & ~7U;

	if (blk) {
		int i;

		memset(blk + off, 0, next - off);
		for (i = 0; i < 63 && name[i]; i++)	/* no strncpy in this kernel */
			blk[off + i] = (u8)name[i];
		ml_put32(blk + off + 64, off + ML_TAG_HDR);
		ml_put32(blk + off + 68, n);
		ml_put32(blk + off + 72, next);
		memcpy(blk + off + ML_TAG_HDR, data, n);
	}
	(*cnt)++;
	return next;
}

/*
 * Builds the block into blk (ML_TAG_MAX bytes, or NULL to only size it).
 * Returns the used size; *ntags gets the count (must be ML_NTAGS).
 */
static inline u32 ml_tags_build(u8 *blk, const struct ml_plan *p,
				const struct ml_tagval *tv, int *ntags)
{
	u8 b[40];
	u32 off = 0;
	int n = 0;

	/* hdr_count, hdr_tbl_inf: [K] struct _modem_info (24 bytes) */
	memset(b, 0, sizeof(b)); ml_put32(b, 1);
	off = ml_tag_put(blk, off, "hdr_count", b, 4, &n);
	memset(b, 0, sizeof(b));
	ml_put64(b, ML_MD_BASE);
	ml_put32(b + 8, p->chk.mem_size);
	b[12] = 0;			/* md_id: MD_SYS1 */
	b[13] = 0;			/* errno */
	b[14] = (u8)p->chk.image_type;	/* md_type, [LKA]:344 */
	b[15] = 0;			/* ver */
	off = ml_tag_put(blk, off, "hdr_tbl_inf", b, 24, &n);
	memset(b, 0, sizeof(b));
	off = ml_tag_put(blk, off, "retrieve_num", b, 4, &n);	/* 0: no padding given back */
	/* md1img = md_img_size, md1_chk = the header, [LKA]:349-355 */
	ml_put32(b, p->chk.md_img_size);
	off = ml_tag_put(blk, off, "md1img", b, 4, &n);
	off = ml_tag_put(blk, off, "md1_chk", p->chk_raw, ML_CHK_SIZE, &n);
	/* ccb_info: [K] struct _ccb_layout, 16 bytes with padding */
	memset(b, 0, sizeof(b));
	ml_put64(b, ML_CCB_BASE);
	ml_put32(b + 8, ML_CCB_SIZE);
	off = ml_tag_put(blk, off, "ccb_info", b, 16, &n);
	memset(b, 0, sizeof(b)); ml_put32(b, ML_CACHE_OFFSET);
	off = ml_tag_put(blk, off, "md1_smem_cahce_offset", b, 4, &n);
	memset(b, 0, sizeof(b)); ml_put32(b, tv->phy_cap);
	off = ml_tag_put(blk, off, "md1_phy_cap", b, 4, &n);
	/* smem_layout: [K] struct _smem_layout, 40 bytes with padding */
	memset(b, 0, sizeof(b));
	ml_put64(b, ML_SMEM_BASE);
	ml_put32(b + 8, 0);			/* ap_md1_smem_offset */
	ml_put32(b + 12, ML_SMEM_SIZE);		/* ap_md1_smem_size */
	ml_put32(b + 32, ML_SMEM_SIZE);		/* total_smem_size */
	off = ml_tag_put(blk, off, "smem_layout", b, 40, &n);
	memset(b, 0, sizeof(b)); ml_put32(b, tv->dfd_size);
	off = ml_tag_put(blk, off, "smem_dfd_size", b, 4, &n);
	memset(b, 0, sizeof(b)); ml_put32(b, tv->amms_pos_size);
	off = ml_tag_put(blk, off, "smem_amms_pos_size", b, 4, &n);
	memset(b, 0, sizeof(b));
	off = ml_tag_put(blk, off, "smem_align_padding_size", b, 4, &n);
	*ntags = n;
	return off;
}

/* ------------------------------------------------------------ remap */
/*
 * infracfg_ao 0x300-0x30c (BANK0, modem view 0x0000_0000.., 8 x 32 MiB) and
 * 0x320-0x32c (BANK4, modem view 0x4000_0000..). Each 16-bit field is
 * (physical address >> 24) + 1 of a 32 MiB window ([LOG]: 0xaf -> 0xae000000).
 * Stock maps 256 MiB from 0xae000000 and 256 MiB from 0x78000000/0x76000000;
 * the TF-A regions leave the modem only 0xae000000-0xb5ffffff and
 * 0x76000000-0x79ffffff, so every window here lies inside those:
 *   BANK0 slots 0-3 = 0xae,0xb0,0xb2,0xb4 (the 128 MiB block), slots 4-7
 *         repeat them (stock points them past the block);
 *   BANK4 slot 0 = 0x78000000 (non-cached shared memory, view 0x40000000),
 *         slot 7 = 0x76000000 (CCB, view 0x4e000000 = 0x40000000 + 224 MiB),
 *         slots 1-6 repeat slot 0 (stock: 0x7a.. 0x84.., outside).
 */
static const u32 ml_bank0[4] = { 0x00b100af, 0x00b500b3, 0x00b100af, 0x00b500b3 };
static const u32 ml_bank4[4] = { 0x00790079, 0x00790079, 0x00790079, 0x00770079 };

/* every window of a remap value, as physical start; 1 = inside the blocks */
static inline int ml_remap_ok(u32 v)
{
	int i;

	for (i = 0; i < 2; i++) {
		u32 f = (v >> (16 * i)) & 0xffff;
		u64 pa;

		if (f == 0)
			return 0;
		pa = (u64)(f - 1) << 24;
		if (!((pa >= ML_MD_BASE && pa + 0x2000000 <= ML_MD_BASE + ML_MD_SIZE) ||
		      (pa >= ML_SH_BASE && pa + 0x2000000 <= ML_SH_BASE + ML_SH_SIZE)))
			return 0;
	}
	return 1;
}

#endif
