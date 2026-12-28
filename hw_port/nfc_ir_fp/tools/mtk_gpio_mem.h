/* SPDX-License-Identifier: MIT */
/*
 * Read-only view of the MT6768 GPIO registers through /dev/mem, for the test
 * tools. Nothing is ever written.
 *
 * Register layout from the mainline driver of the running kernel,
 * drivers/pinctrl/mediatek/pinctrl-mt6768.c:19-33 (base 0x10005000):
 *   mode  0x300 + 0x10 * (pin / 8),  4 bits per pin
 *   dir   0x000 + 0x10 * (pin / 32), 1 bit per pin (1 = output)
 *   dout  0x100 + 0x10 * (pin / 32)
 *   din   0x200 + 0x10 * (pin / 32)
 * The pin controller node has no clock and the kernel reads these registers
 * at any time without enabling one, so reading them here is taken to be safe
 * (unlike the I2C or PWM blocks, which must never be read this way).
 */
#ifndef MTK_GPIO_MEM_H
#define MTK_GPIO_MEM_H

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

#define MT6768_GPIO_BASE	0x10005000UL

static inline volatile uint32_t *mtk_gpio_map(void)
{
	int fd = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
	void *p;

	if (fd < 0) {
		perror("/dev/mem");
		return NULL;
	}
	p = mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, fd, MT6768_GPIO_BASE);
	close(fd);
	if (p == MAP_FAILED) {
		perror("mmap of the GPIO registers");
		return NULL;
	}
	return p;
}

static inline unsigned int mtk_gpio_mode(volatile uint32_t *g, unsigned int pin)
{
	return (g[(0x300 + 0x10 * (pin / 8)) / 4] >> (4 * (pin % 8))) & 0xf;
}

static inline unsigned int mtk_gpio_bit(volatile uint32_t *g, unsigned int reg,
					unsigned int pin)
{
	return (g[(reg + 0x10 * (pin / 32)) / 4] >> (pin % 32)) & 1;
}

#define mtk_gpio_dir(g, pin)	mtk_gpio_bit(g, 0x000, pin)
#define mtk_gpio_dout(g, pin)	mtk_gpio_bit(g, 0x100, pin)
#define mtk_gpio_din(g, pin)	mtk_gpio_bit(g, 0x200, pin)

#endif
