/* SPDX-License-Identifier: GPL-2.0 */
/*
 * MT6768 pin configuration from user space through /dev/mem: input enable
 * and pull of any pin (read), pull of two allowed pins (write).
 *
 * The register fields are generated from the kernel source the phone runs
 * (mt6768_pinconf_tab.h, scripts/gen_pinconf.py), and the decode follows
 * drivers/pinctrl/mediatek/pinctrl-mtk-common-v2.c:
 *   field lookup         mtk_hw_pin_field_lookup()
 *   PU/PD pins           mtk_pinconf_bias_get_pu_pd() / _set_pu_pd()
 *   PUPD/R1/R0 pins      mtk_pinconf_bias_get_pupd_r1_r0()
 *
 * The pin controller node has no clock and the kernel reads and writes
 * these registers at any time, so access from here is taken to be safe.
 * Reading the GPIO block this way has been done on the phone (the IR
 * measurement); the IOCFG blocks at 0x10002000 have NOT been read this way
 * before the first run of fp_diag.sh.
 */
#ifndef MT6768_PINCONF_H
#define MT6768_PINCONF_H

#include "mtk_gpio_mem.h"
#include "mt6768_pinconf_tab.h"

#define MT6768_IOCFG_BASE	0x10002000UL
#define MT6768_NFIELDS(t)	(sizeof(t) / sizeof((t)[0]))

struct mt6768_io {
	volatile uint32_t *gpio;	/* 0x10005000 */
	volatile uint32_t *iocfg;	/* 0x10002000 .. 0x10002fff */
	int writable;
};

static inline int mt6768_io_open(struct mt6768_io *io, int writable)
{
	int fd = open("/dev/mem", (writable ? O_RDWR : O_RDONLY) | O_SYNC | O_CLOEXEC);
	void *p;

	io->gpio = mtk_gpio_map();
	io->iocfg = NULL;
	io->writable = 0;
	if (!io->gpio || fd < 0)
		return -1;
	p = mmap(NULL, 0x1000, PROT_READ | (writable ? PROT_WRITE : 0),
		 MAP_SHARED, fd, MT6768_IOCFG_BASE);
	close(fd);
	if (p == MAP_FAILED) {
		perror("mmap of the IOCFG registers");
		return -1;
	}
	io->iocfg = p;
	io->writable = writable;
	return 0;
}

/* Pointer to the register of `pin` in a field table, and its bit. */
static inline volatile uint32_t *mt6768_field_reg(const struct mt6768_io *io,
		const struct mt6768_field *t, unsigned int n, unsigned int pin,
		unsigned int *bit, uint32_t *mask)
{
	unsigned int i;

	for (i = 0; i < n; i++) {
		unsigned int bits, off;

		if (pin < t[i].s || pin > t[i].e)
			continue;
		bits = t[i].fixed ? t[i].bit :
				    t[i].bit + (pin - t[i].s) * t[i].width;
		off = t[i].addr + t[i].step * (bits / 32);
		*bit = bits % 32;
		*mask = (1u << t[i].width) - 1;
		if (t[i].base == 0)
			return &io->gpio[off / 4];
		return &io->iocfg[(mt6768_bases[t[i].base] - MT6768_IOCFG_BASE +
				   off) / 4];
	}
	return NULL;
}

/* Value of a field, or -1 if the pin has no such field. */
static inline int mt6768_field_get(const struct mt6768_io *io,
		const struct mt6768_field *t, unsigned int n, unsigned int pin)
{
	unsigned int bit;
	uint32_t mask;
	volatile uint32_t *r = mt6768_field_reg(io, t, n, pin, &bit, &mask);

	return r ? (int)((*r >> bit) & mask) : -1;
}

enum { PULL_NONE, PULL_UP, PULL_DOWN, PULL_INVALID, PULL_UNKNOWN };

struct mt6768_pinconf {
	int ies;	/* input buffer: 1 on, 0 off, -1 no field */
	int pull;	/* PULL_* */
	int r1r0;	/* PUPD type pins: resistor select, else -1 */
	int k_pullen;	/* the two digits the kernel prints in its "pins" file */
	int k_pullup;
};

static inline void mt6768_pinconf_get(const struct mt6768_io *io,
				      unsigned int pin, struct mt6768_pinconf *c)
{
	int pu = mt6768_field_get(io, mt6768_pu, MT6768_NFIELDS(mt6768_pu), pin);
	int pd = mt6768_field_get(io, mt6768_pd, MT6768_NFIELDS(mt6768_pd), pin);

	c->ies = mt6768_field_get(io, mt6768_ies, MT6768_NFIELDS(mt6768_ies), pin);
	c->r1r0 = -1;
	c->k_pullen = c->k_pullup = 0;
	c->pull = PULL_UNKNOWN;

	if (pu >= 0 && pd >= 0) {
		if (!pu && !pd) {
			c->pull = PULL_NONE;
		} else if (pu && !pd) {
			c->pull = PULL_UP;
			c->k_pullen = c->k_pullup = 1;
		} else if (!pu && pd) {
			c->pull = PULL_DOWN;
			c->k_pullen = 1;
		} else {
			c->pull = PULL_INVALID;	/* both set */
		}
		return;
	}

	pd = mt6768_field_get(io, mt6768_pupd, MT6768_NFIELDS(mt6768_pupd), pin);
	if (pd >= 0) {
		int r0 = mt6768_field_get(io, mt6768_r0, MT6768_NFIELDS(mt6768_r0), pin);
		int r1 = mt6768_field_get(io, mt6768_r1, MT6768_NFIELDS(mt6768_r1), pin);

		if (r0 < 0 || r1 < 0)
			return;
		c->r1r0 = r1 << 1 | r0;
		c->k_pullup = !pd;
		c->k_pullen = c->r1r0 != 0;
		c->pull = !c->r1r0 ? PULL_NONE : pd ? PULL_DOWN : PULL_UP;
	}
}

static inline const char *mt6768_pull_name(int pull)
{
	static const char * const n[] = { "none", "up", "down",
					  "INVALID (up and down)", "?" };

	return n[pull];
}

/*
 * Set the pull of a pin. Only the two pins the fingerprint diagnosis needs
 * (GPIO28 = SPI2 MISO, GPIO8 = reader interrupt), both of the PU/PD type.
 * Written like the kernel does (read, change one bit, write) and read back.
 * Returns 0 if the read-back shows the wanted state.
 */
static inline int mt6768_pull_set(const struct mt6768_io *io, unsigned int pin,
				  int pull)
{
	unsigned int bu = 0, bd = 0;
	uint32_t mu, md;
	volatile uint32_t *ru, *rd;
	struct mt6768_pinconf c;

	if (!io->writable || (pin != 28 && pin != 8) || pull > PULL_DOWN)
		return -1;
	ru = mt6768_field_reg(io, mt6768_pu, MT6768_NFIELDS(mt6768_pu), pin, &bu, &mu);
	rd = mt6768_field_reg(io, mt6768_pd, MT6768_NFIELDS(mt6768_pd), pin, &bd, &md);
	if (!ru || !rd)
		return -1;
	/* never both at once: clear first, then set */
	if (pull != PULL_UP)
		*ru &= ~(1u << bu);
	if (pull != PULL_DOWN)
		*rd &= ~(1u << bd);
	if (pull == PULL_UP)
		*ru |= 1u << bu;
	if (pull == PULL_DOWN)
		*rd |= 1u << bd;
	mt6768_pinconf_get(io, pin, &c);
	return c.pull == pull ? 0 : -1;
}

#endif
