/*
 * Host test of amms_build_reply() against replies read off the stock ATF
 * disassembly (addresses in amms_proto.h). Prints RESULT amms_test=PASS|FAIL.
 */
#include <stdio.h>
#include "amms_proto.h"

static int fails;

static void req(uint32_t r[4], uint8_t cmd, uint8_t seq, uint32_t w1,
		uint32_t w2, uint32_t w3)
{
	r[0] = cmd | ((uint32_t)seq << 8);
	r[1] = w1;
	r[2] = w2;
	r[3] = w3;
}

static void check(const char *name, struct amms_state *s, const uint32_t r[4],
		  uint32_t e0, uint32_t e1, uint32_t e2, uint32_t e3)
{
	uint32_t p[4];

	amms_build_reply(s, r, p);
	if (p[0] != e0 || p[1] != e1 || p[2] != e2 || p[3] != e3) {
		printf("FAIL %-34s got %08x %08x %08x %08x want %08x %08x %08x %08x\n",
		       name, p[0], p[1], p[2], p[3], e0, e1, e2, e3);
		fails++;
	} else {
		printf("ok   %-34s %08x %08x %08x %08x\n", name, p[0], p[1], p[2], p[3]);
	}
}

int main(void)
{
	struct amms_state s;
	uint32_t r[4];

	amms_state_init(&s);
	/* INIT: 00 00 seq 00 | 03 01 02 00 (stock 0x4ce13298..0x4ce132dc) */
	req(r, 1, 0x07, 0x11223344, 0x55667788, 0x99aabbcc);
	check("INIT seq 7", &s, r, 0x00070000, 0x00020103, 0, 0);
	if (s.seq != 7) { printf("FAIL seq not kept\n"); fails++; }
	req(r, 1, 0xfe, 0, 0, 0);
	check("INIT seq 0xfe", &s, r, 0x00fe0000, 0x00020103, 0, 0);
	/* default: fe 00 seq (0x4ce131cc..0x4ce131e0), cmd 0, 5, 6, 10, 0xff */
	req(r, 5, 9, 0, 0, 0);
	check("cmd 5 -> default", &s, r, 0x000900fe, 0, 0, 0);
	req(r, 6, 9, 0, 0, 0);
	check("cmd 6 -> default", &s, r, 0x000900fe, 0, 0, 0);
	req(r, 0, 3, 0, 0, 0);
	check("cmd 0 -> default", &s, r, 0x000300fe, 0, 0, 0);
	req(r, 10, 3, 0, 0, 0);
	check("cmd 10 -> default", &s, r, 0x000300fe, 0, 0, 0);
	req(r, 0xff, 3, 0, 0, 0);
	check("cmd 0xff -> default", &s, r, 0x000300fe, 0, 0, 0);
	/* QUERY_DRDI before any free: 0 */
	req(r, 2, 0x21, 0, 0, 0);
	check("QUERY_DRDI not freed", &s, r, 0x00210000, 0, 0, 0);
	/* MPU: per/sel > 2 -> fe; empty aligned range -> fe; else 0 */
	req(r, 3, 1, 0x00000003, 0x00010000, 0x00010000);
	check("MPU per=3", &s, r, 0x000100fe, 0, 0, 0);
	req(r, 3, 1, 0x00000300, 0x00010000, 0x00010000);
	check("MPU sel=3", &s, r, 0x000100fe, 0, 0, 0);
	req(r, 3, 2, 0x00000000, 0x00012345, 0x00000010);
	check("MPU inside one 64K page -> 0", &s, r, 0x00020000, 0, 0, 0);
	req(r, 3, 2, 0x00000000, 0x00010000, 0x00000000);
	check("MPU len 0 at 64K boundary -> fe", &s, r, 0x000200fe, 0, 0, 0);
	req(r, 3, 4, 0x00000102, 0x00010000, 0x00020000);
	check("MPU per=2 sel=1 128K -> 0", &s, r, 0x00040000, 0, 0, 0);
	/* STATIC_FREE: empty aligned range -> 0, not granted */
	req(r, 4, 5, 0x00012345, 0x00001000, 0);
	check("STATIC_FREE empty range", &s, r, 0x00050000, 0, 0, 0);
	if (s.drdi_freed) { printf("FAIL empty range granted\n"); fails++; }
	req(r, 2, 6, 0, 0, 0);
	check("QUERY_DRDI still not freed", &s, r, 0x00060000, 0, 0, 0);
	/* STATIC_FREE 0x10000+0x20000 -> granted, 0 */
	req(r, 4, 7, 0x00010000, 0x00020000, 0);
	check("STATIC_FREE 128K", &s, r, 0x00070000, 0, 0, 0);
	if (!s.drdi_freed) { printf("FAIL not granted\n"); fails++; }
	req(r, 4, 8, 0x00010000, 0x00020000, 0);
	check("STATIC_FREE again -> ff", &s, r, 0x000800ff, 0, 0, 0);
	req(r, 2, 9, 0, 0, 0);
	check("QUERY_DRDI after free -> ff", &s, r, 0x000900ff, 0, 0, 0);
	/* POS: alloc/dealloc fe, query ff with zero address/length */
	req(r, 7, 0x10, 0, 0, 0);
	check("DEALLOCATE_POS -> fe", &s, r, 0x001000fe, 0, 0, 0);
	req(r, 8, 0x11, 0, 0, 0);
	check("ALLOCATE_POS -> fe", &s, r, 0x001100fe, 0, 0, 0);
	req(r, 9, 0x12, 0xffffffff, 0xffffffff, 0xffffffff);
	check("QUERY_POS -> ff", &s, r, 0x001200ff, 0, 0, 0);
	/* request words beyond byte 1 never leak into the reply */
	amms_state_init(&s);
	req(r, 1, 0x33, 0xdeadbeef, 0xdeadbeef, 0xdeadbeef);
	check("INIT ignores payload", &s, r, 0x00330000, 0x00020103, 0, 0);

	printf("RESULT amms_test=%s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
	return fails ? 1 : 0;
}
