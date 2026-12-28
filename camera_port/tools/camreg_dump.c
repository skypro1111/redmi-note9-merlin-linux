// SPDX-License-Identifier: GPL-2.0
/*
 * camreg_dump - read-only dump of the camera register blocks on stock Android
 * (MT6768, downstream 4.14), through the mmap that /dev/camera-isp offers to
 * the camera HAL (cameraisp/src/mt6768/camera_isp.c, ISP_mmap).
 *
 * Run it ONLY while a camera is streaming: then the HAL already holds the
 * device open, our open/close just moves a user count and the blocks are
 * clocked. With the camera closed the same reads can hang the SoC.
 *
 * Read-to-clear interrupt status registers are skipped (printed as
 * "skipped"), so the running preview does not lose interrupts.
 *
 * Usage: camreg_dump <output dir>      -> one <name>.txt per block
 * Build: gcc -O1 -static -o camreg_dump camreg_dump.c
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

struct block {
	const char *name;
	unsigned long base;
	unsigned long len;
	/* offsets to leave alone; for seninf matched on the low 12 bits */
	unsigned int skip[4];
	int skip_low12;
};

static const struct block blocks[] = {
	/* most valuable and surely clocked first; every file is synced when done */
	{ "seninf",  0x1a040000, 0x8000, { 0xa14, 0xd18 }, 1 },
	{ "mipi_rx", 0x11c10000, 0x6000, { 0 }, 0 },
	{ "cam_a",   0x1a004000, 0x1000, { 0x24, 0x34 }, 0 },
	{ "uni_a",   0x1a003000, 0x1000, { 0x24 }, 0 },
	{ "cam_b",   0x1a005000, 0x1000, { 0x24, 0x34 }, 0 },
	{ "camsv0",  0x1a050000, 0x1000, { 0x1c }, 0 },
	{ "camsv1",  0x1a051000, 0x1000, { 0x1c }, 0 },
	{ "camsv2",  0x1a052000, 0x1000, { 0x1c }, 0 },
	{ "camsv3",  0x1a053000, 0x1000, { 0x1c }, 0 },
	{ "camsv4",  0x1a054000, 0x1000, { 0x1c }, 0 },
	{ "camsv5",  0x1a055000, 0x1000, { 0x1c }, 0 },
};

static int skipped(const struct block *b, unsigned long off)
{
	unsigned int i;

	for (i = 0; i < 4 && b->skip[i]; i++)
		if ((b->skip_low12 ? (off & 0xfff) : off) == b->skip[i])
			return 1;
	return 0;
}

int main(int argc, char **argv)
{
	unsigned int i, pass;
	int fd;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <output dir>\n", argv[0]);
		return 1;
	}
	fd = open("/dev/camera-isp", O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "/dev/camera-isp: %s\n", strerror(errno));
		return 2;
	}
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
			const struct block *b = &blocks[i];
			volatile uint32_t *reg;
			unsigned long off;
			char path[512];
			FILE *f;

			reg = mmap(NULL, b->len, PROT_READ, MAP_SHARED, fd, b->base);
			if (reg == MAP_FAILED) {
				fprintf(stderr, "%s: mmap: %s\n", b->name, strerror(errno));
				continue;
			}
			snprintf(path, sizeof(path), "%s/%s.pass%u.txt", argv[1], b->name, pass);
			f = fopen(path, "w");
			if (!f) {
				fprintf(stderr, "%s: %s\n", path, strerror(errno));
				munmap((void *)reg, b->len);
				continue;
			}
			for (off = 0; off < b->len; off += 4) {
				if (skipped(b, off))
					fprintf(f, "%08lx: skipped\n", b->base + off);
				else
					fprintf(f, "%08lx: %08x\n", b->base + off, reg[off / 4]);
			}
			fflush(f);
			fsync(fileno(f));
			fclose(f);
			munmap((void *)reg, b->len);
			printf("pass %u: %s done\n", pass, b->name);
			fflush(stdout);
		}
		usleep(300 * 1000);
	}
	close(fd);
	return 0;
}
