// SPDX-License-Identifier: GPL-2.0
/*
 * mtk_pins: print mode, direction, level, input enable and pull of MT6768
 * pins. Read-only (/dev/mem on the GPIO and IOCFG blocks).
 *
 *   mtk_pins 9 11 12 17 159
 *   mtk_pins -k 25 26 27 28 31 8
 *
 * -k  also print what the kernel says about the pin
 *     (/sys/kernel/debug/pinctrl/<pin controller>/pins) and compare. Exit
 *     code: bit 0 set if mode or direction differ, bit 1 set if input enable
 *     or pull differ or the kernel line was not found. Kernel field layout
 *     (pinctrl-paris.c:603-622, :624-697, raw register fields): mode,
 *     direction (1 = output), output level, input level, drive (2 digits),
 *     schmitt, input enable, pull enabled, pull is up.
 *
 * The first version (mode, dir, dout, din only) ran on the phone. The input
 * enable and pull columns and -k are NOT TESTED ON HARDWARE.
 */
#include <glob.h>
#include <stdlib.h>
#include <string.h>

#include "mt6768_pinconf.h"

/* The 10 digits of the kernel's line for this pin, or NULL. */
static const char *kernel_line(unsigned int pin, char *out)
{
	char line[256], key[16], tag[16];
	glob_t g;
	size_t i;

	snprintf(key, sizeof(key), "pin %u (", pin);
	snprintf(tag, sizeof(tag), " %03u: ", pin);
	/* MTK_PINS_FILE: another file to read, for testing the parser */
	if (glob(getenv("MTK_PINS_FILE") ? getenv("MTK_PINS_FILE") :
		 "/sys/kernel/debug/pinctrl/*/pins", 0, NULL, &g))
		return NULL;
	for (i = 0; i < g.gl_pathc; i++) {
		FILE *f = fopen(g.gl_pathv[i], "r");

		if (!f)
			continue;
		while (fgets(line, sizeof(line), f)) {
			char *p;

			if (strncmp(line, key, strlen(key)))
				continue;
			p = strstr(line, tag);
			if (p && strspn(p + strlen(tag), "0123456789") >= 10) {
				memcpy(out, p + strlen(tag), 10);
				out[10] = 0;
				fclose(f);
				globfree(&g);
				return out;
			}
		}
		fclose(f);
	}
	globfree(&g);
	return NULL;
}

int main(int argc, char **argv)
{
	struct mt6768_io io;
	int i, kernel = 0, differ = 0;

	if (mt6768_io_open(&io, 0))
		return 2;
	for (i = 1; i < argc; i++) {
		struct mt6768_pinconf c;
		unsigned int pin, mode, dir;
		char k[16];

		if (!strcmp(argv[i], "-k")) {
			kernel = 1;
			continue;
		}
		pin = atoi(argv[i]);
		if (pin > 179)
			continue;
		mode = mtk_gpio_mode(io.gpio, pin);
		dir = mtk_gpio_dir(io.gpio, pin);
		mt6768_pinconf_get(&io, pin, &c);
		printf("GPIO%-3u mode %u  dir %s  dout %u  din %u  ies %d  pull %s",
		       pin, mode, dir ? "out" : "in ",
		       mtk_gpio_dout(io.gpio, pin), mtk_gpio_din(io.gpio, pin),
		       c.ies, mt6768_pull_name(c.pull));
		if (c.r1r0 >= 0)
			printf(" (r1r0 %d%d)", c.r1r0 >> 1, c.r1r0 & 1);
		if (kernel) {
			if (!kernel_line(pin, k)) {
				printf("  | kernel: no line (debugfs not mounted?)");
				differ |= 2;
			} else {
				int same_mode = k[0] - '0' == (int)mode &&
						k[1] - '0' == (int)dir;
				int same_conf = k[7] - '0' == c.ies &&
						k[8] - '0' == c.k_pullen &&
						k[9] - '0' == c.k_pullup;

				printf("  | kernel %s %s", k,
				       same_mode && same_conf ? "agrees" :
				       same_conf ? "DIFFERS in mode or direction" :
				       "DIFFERS in input enable or pull");
				differ |= (same_mode ? 0 : 1) | (same_conf ? 0 : 2);
			}
		}
		printf("\n");
	}
	return differ;
}
