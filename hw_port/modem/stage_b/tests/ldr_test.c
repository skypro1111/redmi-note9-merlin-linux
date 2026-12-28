// SPDX-License-Identifier: GPL-2.0
/*
 * Host test of mdldr_plan.h: runs the loader's decisions against a copy of
 * the md1img partition and simulates the copy into a 128 MiB buffer.
 *
 *   ldr_test IMAGE            plan, crc32 of what stays in memory, tag block
 *   ldr_test IMAGE --neg      also the refusal cases (corrupted copies in RAM)
 *   ldr_test IMAGE --dump DIR write rom/drdi/dsp payloads to DIR (for sha256)
 *
 * Output lines are the same names the kernel module prints (PLAN, CRC, TAGS).
 * crc32 here is the zlib one (= ~crc32_le(~0, ...) in the kernel).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../mdldr_plan.h"

static u32 crc_tab[256];

static void crc_init(void)
{
	u32 i, j, c;

	for (i = 0; i < 256; i++) {
		c = i;
		for (j = 0; j < 8; j++)
			c = (c & 1) ? 0xedb88320U ^ (c >> 1) : c >> 1;
		crc_tab[i] = c;
	}
}

static u32 crc32z(const u8 *p, size_t n)
{
	u32 c = 0xffffffffU;

	while (n--)
		c = crc_tab[(c ^ *p++) & 0xff] ^ (c >> 8);
	return c ^ 0xffffffffU;
}

/* the module's flow, on a buffer instead of the block device */
static const char *run(const u8 *img, size_t isz, struct ml_plan *p, int quiet)
{
	u32 off = 0;
	int n, found = 0;
	const char *why;
	struct ml_part pt;

	memset(p, 0, sizeof(*p));
	for (n = 0; n < ML_MAX_PARTS; n++) {
		int i;

		if ((size_t)off + ML_IMG_HDR > isz)
			return "container runs past the end";
		why = ml_hdr(img + off, off, isz, &pt);
		if (why)
			return why;
		if (!quiet)
			printf("PART off=0x%08x name=%s dsize=0x%08x\n", off, pt.name, pt.dsize);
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
	if (p->part[ML_ROM].dsize < ML_CHK_SIZE)
		return "md1rom too small";
	memcpy(p->chk_raw, img + p->part[ML_ROM].hdr_off + ML_IMG_HDR +
	       p->part[ML_ROM].dsize - ML_CHK_SIZE, ML_CHK_SIZE);
	return ml_plan_make(p);
}

static int neg(const u8 *img, size_t isz)
{
	struct ml_plan p;
	u8 *c = malloc(isz);
	const char *why;
	int bad = 0;
	u32 chk;

	if (!c)
		return 1;
	if (run(img, isz, &p, 1))
		return 1;
	chk = p.part[ML_ROM].hdr_off + ML_IMG_HDR + p.part[ML_ROM].dsize - ML_CHK_SIZE;
#define NEG(label, mutate) do { \
	memcpy(c, img, isz); mutate; why = run(c, isz, &p, 1); \
	printf("NEG %-28s %s\n", label, why ? why : "ACCEPTED (bad)"); \
	if (!why) bad++; } while (0)
	NEG("container magic", c[0] ^= 1);
	NEG("check header magic", c[chk] = 'X');
	NEG("check header version 5", ml_put32(c + chk + 12, 5));
	NEG("mem_size 0x9000000", ml_put32(c + chk + 172, 0x9000000));
	NEG("dsp_img_size too small", ml_put32(c + chk + 188, 0x1000));
	NEG("dsp offset into rom", ml_put32(c + chk + 184, 0x100000));
	NEG("drdi runtime size 0", ml_put32(c + chk + 376, 0));
	NEG("drdi size mismatch", ml_put32(c + chk + 368, 0x1000));
	NEG("platform MT6765", memcpy(c + chk + 24, "MT6765", 6));
	NEG("truncated image", isz = p.part[ML_DSP].hdr_off + 100);
#undef NEG
	{
		static const u32 badv[] = { 0x007b0079, 0x00bd00bb, 0x00000079, 0x00b700af };
		unsigned int i;

		for (i = 0; i < 4; i++) {
			int ok = ml_remap_ok(badv[i]);

			printf("NEG remap 0x%08x            %s\n", badv[i],
			       ok ? "ACCEPTED (bad)" : "refused");
			bad += ok;
		}
	}
	free(c);
	return bad;
}

int main(int argc, char **argv)
{
	struct ml_plan p;
	struct ml_tagval tv = { .amms_pos_size = 0, .dfd_size = ML_DFD_SIZE, .phy_cap = 0 };
	FILE *f;
	u8 *img, *mem, *tag;
	size_t isz;
	const char *why;
	int i, ntags, bad = 0;
	u32 tsz;

	if (argc < 2) {
		fprintf(stderr, "usage: %s IMAGE [--neg] [--dump DIR]\n", argv[0]);
		return 2;
	}
	crc_init();
	f = fopen(argv[1], "rb");
	if (!f)
		return perror(argv[1]), 2;
	fseek(f, 0, SEEK_END);
	isz = ftell(f);
	fseek(f, 0, SEEK_SET);
	img = malloc(isz);
	mem = calloc(1, ML_MD_SIZE);
	tag = calloc(1, ML_TAG_MAX);
	if (!img || !mem || !tag || fread(img, 1, isz, f) != isz)
		return fprintf(stderr, "read failed\n"), 2;
	fclose(f);

	why = run(img, isz, &p, 0);
	if (why) {
		printf("RESULT plan=refused why=%s\n", why);
		return 1;
	}
	printf("CHK ver=%u type=%u platform=%s mem_size=0x%08x md_img_size=0x%08x dsp=0x%08x/0x%08x drdi=0x%08x/0x%08x rt=0x%08x/0x%08x amms=0x%08x\n",
	       p.chk.ver, p.chk.image_type, p.chk.platform, p.chk.mem_size, p.chk.md_img_size,
	       p.chk.dsp_off, p.chk.dsp_size, p.chk.drdi_off, p.chk.drdi_size,
	       p.chk.drdi_rt_off, p.chk.drdi_rt_size, p.chk.amms_pos_size);
	/* the copy, in the module's order */
	for (i = 0; i < ML_NLOAD; i++) {
		printf("PLAN name=%s src=0x%08x len=0x%08x dst=0x%09llx\n", ml_names[i],
		       p.ld[i].src, p.ld[i].len,
		       (unsigned long long)(ML_MD_BASE + p.ld[i].dst));
		memcpy(mem + p.ld[i].dst, img + p.ld[i].src, p.ld[i].len);
	}
	for (i = 0; i < ML_NLOAD; i++) {
		u32 s = crc32z(img + p.ld[i].src, p.ld[i].vlen);
		u32 m = crc32z(mem + p.ld[i].dst, p.ld[i].vlen);

		printf("CRC name=%s len=0x%08x src=%08x mem=%08x %s\n", ml_names[i],
		       p.ld[i].vlen, s, m, s == m ? "match" : "MISMATCH");
		bad += s != m;
	}
	tsz = ml_tags_build(tag, &p, &tv, &ntags);
	printf("TAGS count=%d size=0x%x crc=%08x\n", ntags, tsz, crc32z(tag, tsz));
	bad += ntags != ML_NTAGS || tsz > ML_TAG_MAX;
	{
		u8 prop[48];

		memset(prop, 0, sizeof(prop));
		ml_put64(prop, ML_TAG_BASE);
		ml_put32(prop + 8, tsz);
		ml_put32(prop + 12, 0);		/* err_no */
		ml_put32(prop + 16, 3);		/* version */
		ml_put32(prop + 20, ntags);
		ml_put32(prop + 24, 1);		/* ld_flag: MD1 loaded */
		printf("DTPROP ccci,modem_info_v2 = [");
		for (i = 0; i < 48; i++)
			printf("%02x%s", prop[i], i == 47 ? "];\n" : " ");
	}
	for (i = 0; i < 4; i++) {
		int ok = ml_remap_ok(ml_bank0[i]) && ml_remap_ok(ml_bank4[i]);

		printf("REMAP slot=%d bank0=0x%08x bank4=0x%08x %s\n", i, ml_bank0[i],
		       ml_bank4[i], ok ? "inside" : "OUTSIDE");
		bad += !ok;
	}
	if (argc >= 4 && !strcmp(argv[2], "--dump")) {
		for (i = 0; i < ML_NLOAD; i++) {
			char fn[4096];
			FILE *o;

			snprintf(fn, sizeof(fn), "%s/%s.bin", argv[3], ml_names[i]);
			o = fopen(fn, "wb");
			if (!o || fwrite(img + p.ld[i].src, 1, p.ld[i].len, o) != p.ld[i].len)
				return fprintf(stderr, "write %s failed\n", fn), 2;
			fclose(o);
		}
		{
			char fn[4096];
			FILE *o;

			snprintf(fn, sizeof(fn), "%s/tags.bin", argv[3]);
			o = fopen(fn, "wb");
			if (!o || fwrite(tag, 1, tsz, o) != tsz)
				return 2;
			fclose(o);
		}
	}
	if (argc >= 3 && !strcmp(argv[2], "--neg"))
		bad += neg(img, isz);
	printf("RESULT %s bad=%d\n", bad ? "FAIL" : "PASS", bad);
	return bad ? 1 : 0;
}
