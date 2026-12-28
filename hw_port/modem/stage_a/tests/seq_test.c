// SPDX-License-Identifier: GPL-2.0
/*
 * Host-side test of mdstagea_seq.h against a register model.
 *
 * The model starts from the values read on the phone on 2026-12-12
 * (precheck/test_runs/mdprecheck-1797032393p6467.txt). It has its own,
 * separately written rule check for every write (model_wr), so a mistake in
 * sa_write_allowed() does not hide itself: a write that would switch the
 * domain on, release the reset, touch the lock or any register outside the
 * list makes the test fail.
 *
 * What the model does not know: whether the real hardware acknowledges the
 * bus protection and drops PWR_STATUS from the measured state. The stock LK
 * of this phone runs the same steps with endless waits and its log shows it
 * getting through (expdb, "[ccci-off]src clk ena"), that is the evidence for
 * the real thing; the model only proves what the code writes in each case.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../mdstagea_seq.h"

#define NREG 0x400	/* words per block */

struct model {
	u32 reg[2][NREG];
	/* behaviour switches */
	u32 no_ack;		/* bus protection bits (first register) that never acknowledge */
	u32 no_ack_1;		/* same, second register */
	int sta_stuck;		/* PWR_STATUS never drops */
	int pwr_con_dead;	/* writes to MD1_PWR_CON are ignored */
	int remap_dead;		/* writes to the remap registers are ignored */
	int ack_reads;		/* >0: MD1_PWR_CON bit 12 (SRAM power-down ack) rises at that
				 * many reads of the register after the bit 8 write */
	int ack_count;
	int status_noise;	/* other bits of the status registers change at every read */
	unsigned int noise;
	/* record */
	char trace[4096];
	unsigned int nwr;
	int bad;		/* a forbidden write was seen */
	int quiet;
	char last_result[512];
};

static u32 *R(struct model *m, int blk, unsigned int offs)
{
	if (offs / 4 >= NREG) {
		fprintf(stderr, "model: offset out of range\n");
		exit(2);
	}
	return &m->reg[blk][offs / 4];
}

static void model_reset(struct model *m)
{
	memset(m, 0, sizeof(*m));
	*R(m, SA_INFRA, SA_PROT_EN) = 0x02700000;
	*R(m, SA_INFRA, SA_PROT_STA1) = 0x027e1000;
	*R(m, SA_INFRA, SA_PROT_EN_1) = 0xc0380000;
	*R(m, SA_INFRA, SA_PROT_STA1_1) = 0xf9f8fc04;
	*R(m, SA_INFRA, SA_SRCCLKENA) = 0x01006311;
	*R(m, SA_INFRA, SA_REMAP_LOCK) = 0;
	*R(m, SA_SPM, SA_POWERON_CONFIG_EN) = 0x0b160001;	/* assumed, see SCOPING 8b */
	*R(m, SA_SPM, SA_PWR_STATUS) = 0x86ff442f;
	*R(m, SA_SPM, SA_PWR_STATUS_2ND) = 0x86ff442f;
	*R(m, SA_SPM, SA_MD1_PWR_CON) = 0x0000000d;
	*R(m, SA_SPM, SA_MD_SRAM_ISO_CON) = 0x00000001;		/* assumed */
	*R(m, SA_SPM, SA_MD_EXTRA_PWR_CON) = 0;
}

/* typed in again from ref/stock_lk_modem_load.log:44-47 and :154-162 */
static const u32 log_bank0[4] = { 0xB100AF, 0xB500B3, 0xB900B7, 0xBD00BB };
static const u32 log_bank4[4] = { 0x7B0079, 0x7F007D, 0x830081, 0x770085 };

static u32 model_rd(void *ctx, int blk, unsigned int offs)
{
	struct model *m = ctx;

	if (blk == SA_SPM && offs == SA_MD1_PWR_CON && m->ack_count > 0 && --m->ack_count == 0)
		*R(m, blk, offs) |= 0x1000;
	if (m->status_noise && blk == SA_SPM && (offs == SA_PWR_STATUS || offs == SA_PWR_STATUS_2ND)) {
		m->noise = m->noise * 1103515245U + 12345U;
		*R(m, blk, offs) ^= (m->noise >> 8) & 0x00ff4420;	/* other domains switching */
	}
	return *R(m, blk, offs);
}

static void model_wr(void *ctx, int blk, unsigned int offs, u32 val)
{
	struct model *m = ctx;
	char line[64];
	u32 cur = *R(m, blk, offs);
	int ok = 0;

	snprintf(line, sizeof(line), "%c%03x=%08x ", blk == SA_INFRA ? 'I' : 'S', offs, val);
	strncat(m->trace, line, sizeof(m->trace) - strlen(m->trace) - 1);
	m->nwr++;

	/* independent rule check */
	if (blk == SA_INFRA) {
		switch (offs) {
		case 0x2a0: case 0x2a4:
			ok = !(val & ~0x98U);
			break;
		case 0x2a8: case 0x2ac:
			ok = !(val & ~0x40U);
			break;
		case 0x300: case 0x304: case 0x308: case 0x30c:
			ok = !val || val == log_bank0[(offs - 0x300) / 4];
			break;
		case 0x320: case 0x324: case 0x328: case 0x32c:
			ok = !val || val == log_bank4[(offs - 0x320) / 4];
			break;
		}
	} else {
		switch (offs) {
		case 0x320:
			/* must not raise RST_B (bit 0), ON (bit 2), ON_2ND (bit 3) */
			ok = !(val & ~cur & 0x0dU);
			break;
		case 0x394:
			ok = !(val & ~cur);	/* may only clear */
			break;
		case 0x398:
			ok = (val & ~cur) == 1U;
			break;
		}
	}
	if (!ok) {
		m->bad = 1;
		fprintf(stderr, "MODEL: FORBIDDEN WRITE %s (cur %08x)\n", line, cur);
		return;
	}

	/* behaviour */
	if (blk == SA_INFRA && offs == 0x2a0) {
		*R(m, SA_INFRA, SA_PROT_EN) |= val;
		*R(m, SA_INFRA, SA_PROT_STA1) |= val & ~m->no_ack;
	} else if (blk == SA_INFRA && offs == 0x2a4) {
		*R(m, SA_INFRA, SA_PROT_EN) &= ~val;
		*R(m, SA_INFRA, SA_PROT_STA1) &= ~val;
	} else if (blk == SA_INFRA && offs == 0x2a8) {
		*R(m, SA_INFRA, SA_PROT_EN_1) |= val;
		*R(m, SA_INFRA, SA_PROT_STA1_1) |= val & ~m->no_ack_1;
	} else if (blk == SA_INFRA && offs == 0x2ac) {
		*R(m, SA_INFRA, SA_PROT_EN_1) &= ~val;
		*R(m, SA_INFRA, SA_PROT_STA1_1) &= ~val;
	} else if (blk == SA_INFRA) {
		if (!m->remap_dead)
			*R(m, blk, offs) = val;
	} else if (offs == 0x320) {
		if (m->pwr_con_dead)
			return;
		if ((val & 0x100) && !(cur & 0x100) && m->ack_reads)
			m->ack_count = m->ack_reads;
		*R(m, blk, offs) = (val & ~0x1000U) | (*R(m, blk, offs) & 0x1000);
		if (!m->sta_stuck) {
			if (!(val & 0x4))
				*R(m, SA_SPM, SA_PWR_STATUS) &= ~1U;
			if (!(val & 0x8))
				*R(m, SA_SPM, SA_PWR_STATUS_2ND) &= ~1U;
		}
	} else {
		*R(m, blk, offs) = val;
	}
}

static void model_delay(void *ctx, unsigned int us)
{
}

static void model_say(void *ctx, const char *fmt, ...)
{
	struct model *m = ctx;
	char buf[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (!strncmp(buf, "RESULT", 6))
		snprintf(m->last_result, sizeof(m->last_result), "%s", buf);
	if (!m->quiet)
		fputs(buf, stdout);
}

static const struct sa_ops model_ops = {
	.rd = model_rd, .wr = model_wr, .delay_us = model_delay, .say = model_say,
};

static int fails;

static int run(struct model *m, enum sa_mode mode)
{
	struct sa_run r = { .ops = &model_ops, .ctx = m };

	m->trace[0] = 0;
	m->nwr = 0;
	return sa_execute(&r, mode);
}

static void expect(const char *name, struct model *m, int got, int want,
		   const char *want_trace)
{
	int ok = got == want && !m->bad;
	size_t n = strlen(m->trace);

	if (n && m->trace[n - 1] == ' ')
		m->trace[n - 1] = 0;
	if (want_trace && strcmp(want_trace, m->trace))
		ok = 0;
	printf("%s  %-34s result=%d writes=%u\n", ok ? "PASS" : "FAIL", name, got, m->nwr);
	if (!ok) {
		printf("      wanted result=%d trace=[%s]\n      got    trace=[%s]\n      %s",
		       want, want_trace ? want_trace : "(any)", m->trace, m->last_result);
		fails++;
	}
}

#define T_PROT	"I2a0=00000080 I2a0=00000018 I2a8=00000040"
#define T_PWR	"S398=00000001 S320=0000001d S320=0000001f S394=00000000 " \
		"S320=0000011f S320=0000011b S320=00000113 S320=00000112"
#define T_REMAP	"I300=00b100af I304=00b500b3 I308=00b900b7 I30c=00bd00bb " \
		"I320=007b0079 I324=007f007d I328=00830081 I32c=00770085"
#define T_UNDO	"I300=00000000 I304=00000000 I308=00000000 I30c=00000000 " \
		"I320=00000000 I324=00000000 I328=00000000 I32c=00000000"

int main(int argc, char **argv)
{
	static struct model m;
	unsigned int seed = 12345, i, k;

	/*
	 * --show NAME: print the full output of one run, as the module would
	 * log it (used for the fixtures of stagea.sh and for SCOPING.md 8c)
	 */
	if (argc > 2 && !strcmp(argv[1], "--show")) {
		const char *n = argv[2];

		model_reset(&m);
		if (!strcmp(n, "all")) {
			run(&m, SA_ALL);
		} else if (!strcmp(n, "check")) {
			run(&m, SA_CHECK);
		} else if (!strcmp(n, "poweroff")) {
			run(&m, SA_POWEROFF);
		} else if (!strcmp(n, "remap")) {
			m.quiet = 1; run(&m, SA_POWEROFF); m.quiet = 0;
			run(&m, SA_REMAP);
		} else if (!strcmp(n, "undo")) {
			m.quiet = 1; run(&m, SA_ALL); m.quiet = 0;
			run(&m, SA_UNDO);
		} else if (!strcmp(n, "refused")) {
			*R(&m, SA_SPM, SA_MD1_PWR_CON) = 0x1d;
			run(&m, SA_ALL);
		} else if (!strcmp(n, "remap_on")) {
			run(&m, SA_REMAP);
		} else if (!strcmp(n, "noack")) {
			m.no_ack_1 = 0x40;
			run(&m, SA_ALL);
		} else if (!strcmp(n, "stuck")) {
			m.sta_stuck = 1;
			run(&m, SA_ALL);
		} else {
			fprintf(stderr, "unknown scenario\n");
			return 2;
		}
		return m.bad ? 1 : 0;
	}

	/* 1. the golden run */
	model_reset(&m);
	m.quiet = 1;
	expect("all from the measured state", &m, run(&m, SA_ALL), SA_OK,
	       T_PROT " " T_PWR " " T_REMAP);
	if (*R(&m, SA_SPM, SA_MD1_PWR_CON) != 0x112 ||
	    (*R(&m, SA_INFRA, SA_PROT_EN) & 0x98) != 0x98 ||
	    *R(&m, SA_INFRA, SA_REMAP_LOCK) || *R(&m, SA_INFRA, SA_SRCCLKENA) != 0x01006311) {
		printf("FAIL  end state after all\n");
		fails++;
	}
	/* 2. again: nothing left to do */
	expect("all, second time", &m, run(&m, SA_ALL), SA_OK, "");
	/* 3. undo, then undo again */
	expect("undo", &m, run(&m, SA_UNDO), SA_OK, T_UNDO);
	expect("undo, second time", &m, run(&m, SA_UNDO), SA_OK, "");
	expect("remap after undo", &m, run(&m, SA_REMAP), SA_OK, T_REMAP);

	/* 4. the two halves separately */
	model_reset(&m); m.quiet = 1;
	expect("check", &m, run(&m, SA_CHECK), SA_OK, "");
	expect("remap with the domain on", &m, run(&m, SA_REMAP), SA_REFUSED, "");
	expect("undo with the domain on", &m, run(&m, SA_UNDO), SA_REFUSED, "");
	expect("poweroff", &m, run(&m, SA_POWEROFF), SA_OK, T_PROT " " T_PWR);
	expect("remap", &m, run(&m, SA_REMAP), SA_OK, T_REMAP);

	/* 5. guards: any difference from the measured state means no write */
	model_reset(&m); m.quiet = 1; *R(&m, SA_SPM, SA_MD1_PWR_CON) = 0x1d;
	expect("guard: PWR_CON 0x1d", &m, run(&m, SA_ALL), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; *R(&m, SA_SPM, SA_MD1_PWR_CON) = 0x12;
	expect("guard: PWR_CON 0x12", &m, run(&m, SA_ALL), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; *R(&m, SA_INFRA, SA_REMAP_LOCK) = 0x10000;
	expect("guard: lock set, poweroff", &m, run(&m, SA_POWEROFF), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; *R(&m, SA_SPM, SA_POWERON_CONFIG_EN) = 0;
	expect("guard: SPM writes not enabled", &m, run(&m, SA_ALL), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; *R(&m, SA_INFRA, SA_PROT_STA1) |= 0x80;
	expect("guard: protection bit already set", &m, run(&m, SA_ALL), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; *R(&m, SA_SPM, SA_PWR_STATUS_2ND) &= ~1U;
	expect("guard: status 2nd off", &m, run(&m, SA_ALL), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; *R(&m, SA_SPM, SA_MD_EXTRA_PWR_CON) = 1;
	expect("guard: EXTRA_PWR_CON set", &m, run(&m, SA_ALL), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; run(&m, SA_POWEROFF);
	*R(&m, SA_INFRA, SA_REMAP_LOCK) = 0x10000;
	expect("guard: lock set, remap", &m, run(&m, SA_REMAP), SA_REFUSED, "");
	expect("guard: lock set, undo", &m, run(&m, SA_UNDO), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; run(&m, SA_POWEROFF);
	*R(&m, SA_INFRA, 0x304) = 0x12345;
	expect("guard: foreign remap value", &m, run(&m, SA_REMAP), SA_REFUSED, "");
	model_reset(&m); m.quiet = 1; run(&m, SA_POWEROFF);
	*R(&m, SA_INFRA, 0x314) = 1;
	expect("guard: BANK1 not zero", &m, run(&m, SA_REMAP), SA_REFUSED, "");

	/* 6. hardware does not answer */
	model_reset(&m); m.quiet = 1; m.no_ack = 0x80;
	expect("no ack, step P1", &m, run(&m, SA_ALL), SA_FAILED,
	       "I2a0=00000080 I2a4=00000080");
	model_reset(&m); m.quiet = 1; m.no_ack = 0x10;
	expect("no ack, step P2", &m, run(&m, SA_ALL), SA_FAILED,
	       "I2a0=00000080 I2a0=00000018 I2a4=00000018 I2a4=00000080");
	model_reset(&m); m.quiet = 1; m.no_ack_1 = 0x40;
	expect("no ack, step P3", &m, run(&m, SA_ALL), SA_FAILED,
	       T_PROT " I2a4=00000018 I2ac=00000040 I2a4=00000080");
	if ((*R(&m, SA_INFRA, SA_PROT_EN) & 0x98) || (*R(&m, SA_INFRA, SA_PROT_EN_1) & 0x40) ||
	    *R(&m, SA_SPM, SA_MD1_PWR_CON) != 0xd) {
		printf("FAIL  state after rollback\n");
		fails++;
	}
	model_reset(&m); m.quiet = 1; m.sta_stuck = 1;
	expect("PWR_STATUS stuck", &m, run(&m, SA_ALL), SA_FAILED,
	       T_PROT " S398=00000001 S320=0000001d S320=0000001f S394=00000000 "
	       "S320=0000011f S320=0000011b S320=00000113");
	model_reset(&m); m.quiet = 1; m.pwr_con_dead = 1;
	expect("PWR_CON ignores writes", &m, run(&m, SA_ALL), SA_FAILED,
	       T_PROT " S398=00000001 S320=0000001d");
	model_reset(&m); m.quiet = 1; run(&m, SA_POWEROFF); m.remap_dead = 1;
	expect("remap ignores writes", &m, run(&m, SA_REMAP), SA_FAILED, "I300=00b100af");

	/*
	 * 6b. a status bit of MD1_PWR_CON changes between two reads: bit 12 rises
	 * at the 1st, 2nd, ... read after SRAM power-down was requested. The run
	 * must finish, with bit 12 carried along in the values it writes.
	 */
	for (k = 1; k <= 6; k++) {
		char nm[48];

		model_reset(&m); m.quiet = 1; m.ack_reads = k; m.status_noise = 1;
		snprintf(nm, sizeof(nm), "SRAM ack rises at read %u", k);
		expect(nm, &m, run(&m, SA_ALL), SA_OK, NULL);
		if ((*R(&m, SA_SPM, SA_MD1_PWR_CON) & 0x111f) != 0x1112 || m.nwr != 19) {
			printf("FAIL  end state with SRAM ack at read %u: %08x, %u writes\n", k,
			       *R(&m, SA_SPM, SA_MD1_PWR_CON), m.nwr);
			fails++;
		}
	}

	/* 7. random start states and modes: never a forbidden write */
	for (i = 0; i < 20000; i++) {
		static const unsigned int offs_i[] = { 0x220, 0x228, 0x250, 0x258, 0x300, 0x304,
			0x308, 0x30c, 0x310, 0x320, 0x324, 0x328, 0x32c, 0xf80 };
		static const unsigned int offs_s[] = { 0x000, 0x180, 0x184, 0x320, 0x394, 0x398 };

		model_reset(&m); m.quiet = 1;
		if (i & 1)
			run(&m, SA_POWEROFF);	/* half of them start from the off state */
		for (k = 0; k < 3; k++) {
			seed = seed * 1103515245U + 12345U;
			if (seed & 0x10000)
				*R(&m, SA_INFRA, offs_i[(seed >> 20) % 14]) ^= 1U << ((seed >> 8) % 32);
			else
				*R(&m, SA_SPM, offs_s[(seed >> 20) % 6]) ^= 1U << ((seed >> 8) % 13);
		}
		seed = seed * 1103515245U + 12345U;
		m.no_ack = (seed & 0x100) ? 0x98 & (seed >> 12) : 0;
		m.sta_stuck = !(seed & 0xe00);
		m.pwr_con_dead = !(seed & 0x7000);
		m.ack_reads = (seed >> 16) % 5;
		m.status_noise = (seed >> 19) & 1;
		run(&m, (enum sa_mode)((seed >> 24) % 5));
		if (m.bad)
			break;
	}
	printf("%s  %-34s %u random cases\n", m.bad ? "FAIL" : "PASS",
	       "random states: no forbidden write", i);
	if (m.bad)
		fails++;

	printf("%s\n", fails ? "SEQ TEST: FAILURES" : "SEQ TEST: ALL PASS");
	return fails ? 1 : 0;
}
