// SPDX-License-Identifier: GPL-2.0
/*
 * camreg_mem - read-only dump of camera register blocks through /dev/mem,
 * for the mainline system (the stock one has camreg_dump).
 *
 * Run it ONLY while the camera named on the command line is streaming:
 * with the CAM power domain or a clock gate off, the same reads hang the SoC.
 *
 * usage: camreg_mem <output dir> <name>=<base>:<len>[:skip,skip..] ...
 *   skip = offsets not to read (read-to-clear status); for the block named
 *   "seninf" they are matched on the low 12 bits.
 * Build: gcc -O1 -static -o camreg_mem camreg_mem.c
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	int fd, i;

	if (argc < 3) {
		fprintf(stderr, "usage: %s <dir> name=base:len[:skip,..] ...\n", argv[0]);
		return 2;
	}
	fd = open("/dev/mem", O_RDONLY | O_SYNC);
	if (fd < 0) { perror("/dev/mem"); return 1; }

	for (i = 2; i < argc; i++) {
		char name[32], path[256], *eq, *p;
		unsigned long base, len, off, skip[8];
		int nskip = 0, low12, k;
		volatile uint32_t *m;
		FILE *f;

		eq = strchr(argv[i], '=');
		if (!eq || eq - argv[i] >= (long)sizeof(name)) return 2;
		memcpy(name, argv[i], eq - argv[i]); name[eq - argv[i]] = 0;
		base = strtoul(eq + 1, &p, 0);
		if (*p != ':') return 2;
		len = strtoul(p + 1, &p, 0);
		while (*p == ':' || *p == ',') {
			if (nskip == 8) return 2;
			skip[nskip++] = strtoul(p + 1, &p, 0);
		}
		low12 = !strcmp(name, "seninf");

		m = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, base);
		if (m == MAP_FAILED) { perror(name); return 1; }
		snprintf(path, sizeof(path), "%s/%s.txt", argv[1], name);
		f = fopen(path, "w");
		if (!f) { perror(path); return 1; }
		for (off = 0; off < len; off += 4) {
			int s = 0;

			for (k = 0; k < nskip; k++)
				if ((low12 ? (off & 0xfff) : off) == skip[k])
					s = 1;
			if (s)
				fprintf(f, "%05lx skipped\n", off);
			else
				fprintf(f, "%05lx %08x\n", off, m[off / 4]);
		}
		fflush(f); fsync(fileno(f)); fclose(f);
		munmap((void *)m, len);
		printf("%s: %lu words\n", name, len / 4);
	}
	return 0;
}
