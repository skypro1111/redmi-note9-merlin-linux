// SPDX-License-Identifier: GPL-2.0
/*
 * Host test of ../../ccci/src/compat/md1_pwr_seq.h against a register model
 * of the MD1 domain: status bits follow PWR_ON/PWR_ON_2ND, bus protection
 * status follows the enable bits (or never acknowledges, to test that path).
 * Expected: off from the boot state, on from off, off from on, refusals.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "md1_pwr_seq.h"

struct model {
	u32 infra[0x400], spm[0x400];
	int no_ack;		/* bus protection never acknowledges */
	int stuck_on;		/* PWR_STATUS stays 1 */
	int quiet;
};

static u32 rd(void *c, int blk, unsigned int o)
{
	struct model *m = c;

	if (blk == M1_INFRA) {
		if (o == M1_PROT_STA1)
			return m->no_ack ? 0 : m->infra[0x220 / 4];
		if (o == M1_PROT_STA1_1)
			return m->no_ack ? 0 : m->infra[0x250 / 4];
		return m->infra[o / 4];
	}
	if (o == M1_PWR_STATUS || o == M1_PWR_STATUS_2ND) {
		u32 con = m->spm[M1_PWR_CON / 4];
		u32 bit = o == M1_PWR_STATUS ? M1_ON : M1_ON_2ND;

		return (m->stuck_on || (con & bit)) ? 1 : 0;
	}
	return m->spm[o / 4];
}

static void wr(void *c, int blk, unsigned int o, u32 v)
{
	struct model *m = c;

	if (blk == M1_INFRA) {
		if (o == M1_PROT_SET) m->infra[0x220 / 4] |= v;
		else if (o == M1_PROT_CLR) m->infra[0x220 / 4] &= ~v;
		else if (o == M1_PROT_1_SET) m->infra[0x250 / 4] |= v;
		else if (o == M1_PROT_1_CLR) m->infra[0x250 / 4] &= ~v;
		else m->infra[o / 4] = v;
		return;
	}
	m->spm[o / 4] = v;
}

static void dl(void *c, unsigned int us) { (void)c; (void)us; }

static void say(void *c, const char *fmt, ...)
{
	struct model *m = c;
	va_list ap;

	if (m->quiet)
		return;
	va_start(ap, fmt);
	printf("    ");
	vprintf(fmt, ap);
	va_end(ap);
}

static const struct m1_ops ops = { rd, wr, dl, say };

static int check(const char *name, int got, int want)
{
	printf("%-52s %s\n", name, got == want ? "ok" : "WRONG");
	return got != want;
}

static void boot_state(struct model *m)
{
	memset(m, 0, sizeof(*m));
	m->spm[0] = 1;				/* POWERON_CONFIG_EN */
	m->spm[M1_PWR_CON / 4] = M1_CON_RUNNING;	/* measured on the phone */
	m->quiet = 1;
}

int main(void)
{
	struct model m;
	struct m1_run r = { .ops = &ops, .ctx = &m };
	int bad = 0;

	boot_state(&m);
	m.quiet = 0;
	printf("--- off from the boot state (0x0000000d)\n");
	bad += check("m1_off returns 0", m1_off(&r), 0);
	bad += check("MD1_PWR_CON = 0x112 after off", (int)(m.spm[M1_PWR_CON / 4] & M1_KEY), M1_CON_OFF);
	bad += check("EXTRA_PWR_CON bit 0 set", (int)(m.spm[M1_EXTRA_PWR_CON / 4] & 1), 1);
	bad += check("bus protection bits 7,3,4 set", (int)(m.infra[0x220 / 4] & 0x98), 0x98);
	bad += check("bus protection bit 6 (second register) set", (int)(m.infra[0x250 / 4] & 0x40), 0x40);
	m.quiet = 1;
	bad += check("m1_off again: nothing written", (m1_off(&r), (int)r.writes), 0);
	bad += check("m1_on from off returns 0", m1_on(&r), 0);
	bad += check("MD1_PWR_CON = 0x0d after on", (int)(m.spm[M1_PWR_CON / 4] & M1_KEY), M1_CON_RUNNING);
	bad += check("SRAM_ISO bit 0 set after on", (int)(m.spm[M1_SRAM_ISO_CON / 4] & 1), 1);
	bad += check("EXTRA_PWR_CON bit 0 clear after on", (int)(m.spm[M1_EXTRA_PWR_CON / 4] & 1), 0);
	bad += check("bus protection released after on", (int)((m.infra[0x220 / 4] & 0x98) | (m.infra[0x250 / 4] & 0x40)), 0);
	bad += check("m1_on while on is refused", m1_on(&r), -1);
	bad += check("m1_off from on returns 0", m1_off(&r), 0);
	/* bus protection that never acknowledges: the off still completes */
	boot_state(&m);
	m.no_ack = 1;
	bad += check("off without bus acknowledge returns 1 (warning)", m1_off(&r), 1);
	bad += check("... and the domain is off", (int)(m.spm[M1_PWR_CON / 4] & M1_KEY), M1_CON_OFF);
	/* status that never drops */
	boot_state(&m);
	m.stuck_on = 1;
	bad += check("off with stuck PWR_STATUS fails at P11", (m1_off(&r), strcmp(r.step, "P11")), 0);
	/* SPM writes not enabled */
	boot_state(&m);
	m.spm[0] = 0;
	bad += check("POWERON_CONFIG_EN clear: refused, 0 writes", (m1_off(&r), (int)r.writes), 0);
	/* the write filter */
	bad += check("filter: PWR_CON bit 5 change refused", m1_write_allowed(M1_SPM, M1_PWR_CON, 0x0d, 0x2d), 0);
	bad += check("filter: remap register refused", m1_write_allowed(M1_INFRA, 0x300, 0, 0xaf), 0);
	bad += check("filter: SRCCLKENA refused", m1_write_allowed(M1_INFRA, 0xf0c, 0, 0x21), 0);
	bad += check("filter: bus protection other bit refused", m1_write_allowed(M1_INFRA, M1_PROT_SET, 0, 0x1), 0);
	printf("RESULT pwr_test=%s bad=%d\n", bad ? "FAIL" : "PASS", bad);
	return bad ? 1 : 0;
}
