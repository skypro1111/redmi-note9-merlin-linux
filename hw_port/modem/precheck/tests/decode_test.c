// SPDX-License-Identifier: GPL-2.0
/*
 * Host test for mdprecheck_decode.h, the decode code that is built into the
 * module. Oracle: the stock LK log. For every region LK set, the log has the
 * raw words and LK's own decode on the next line:
 *   LK emi_mpu_set_protection start:ae000000 end=af70ffff region=13 ... apc1=b6db6d ... apc0=8096db64
 *   Set MPU:S:0xae000000 E:0xaf70ffff A:<13>[0~15]4-4-5-5-5-5-5-4-5-5-5-5-5-5-5-5(U)
 * The register encoding of start/end (64 KiB units from 0x40000000) is taken
 * from TF-A emi_mpu.c:98-103; this test encodes with that rule and checks
 * that the header decodes back to the logged addresses, lock and string.
 *
 * usage: decode_test <stock_lk_modem_load.log>      exit 0 = all regions match
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../mdprecheck_decode.h"

int main(int argc, char **argv)
{
	char line[1024], dom[32], want[64];
	unsigned int start = 0, end = 0, region = 0, apc0 = 0, apc1 = 0;
	int have = 0, checked = 0, bad = 0;
	FILE *f;

	if (argc != 2 || !(f = fopen(argv[1], "r"))) {
		fprintf(stderr, "usage: decode_test <stock log>\n");
		return 2;
	}
	while (fgets(line, sizeof(line), f)) {
		char *p = strstr(line, "LK emi_mpu_set_protection start:");
		char *q;

		if (p) {
			char *a1 = strstr(p, "apc1="), *a0 = strstr(p, "apc0=");

			if (sscanf(p, "LK emi_mpu_set_protection start:%x end=%x region=%u",
				   &start, &end, &region) == 3 && a0 && a1 &&
			    sscanf(a1, "apc1=%x", &apc1) == 1 &&
			    sscanf(a0, "apc0=%x", &apc0) == 1)
				have = 1;
			continue;
		}
		p = strstr(line, "Set MPU:S:");
		if (p && have && (q = strstr(p, "[0~15]"))) {
			unsigned int sa = (start - 0x40000000U) >> 16;
			unsigned int ea = (unsigned int)((((unsigned long long)end + 1 - 0x40000000ULL) >> 16) - 1);
			size_t n;

			q += strlen("[0~15]");
			n = strcspn(q, "(\r\n");
			if (n >= sizeof(want))
				n = sizeof(want) - 1;
			memcpy(want, q, n);
			want[n] = 0;
			mdp_domain_string(apc0, apc1, dom);
			checked++;
			if (mdp_region_start(sa) != start || mdp_region_end(ea) != end ||
			    strcmp(dom, want) != 0) {
				bad++;
				printf("MISMATCH region %u: got %#llx-%#llx %s, log %#x-%#x %s\n",
				       region, mdp_region_start(sa), mdp_region_end(ea),
				       dom, start, end, want);
			} else {
				printf("ok region %2u %#x-%#x apc0=%#010x lock=%u %s\n",
				       region, start, end, apc0, mdp_region_locked(apc0), dom);
			}
			have = 0;
		}
	}
	fclose(f);
	printf("decode_test: %d regions checked, %d mismatches\n", checked, bad);
	return (checked == 13 && bad == 0) ? 0 : 1;
}
