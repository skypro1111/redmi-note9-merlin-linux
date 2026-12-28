/* SPDX-License-Identifier: GPL-2.0 */
/*
 * mdstagea_seq.h - the whole register sequence of stage A, behind an ops
 * table, so that the same code runs in the kernel module (mdstagea.c) and
 * against a register model on the build host (tests/seq_test.c).
 *
 * Stage A, as far as it goes without the user's consent:
 *   poweroff  switch the MD1 power domain off (bus protection first), leave
 *             the modem isolated and in reset
 *   remap     program the modem address remap BANK0 and BANK4 to the stock
 *             values, read them back; the lock bit is not touched
 *   undo      write the eight remap registers back to 0
 *   check     read and print only
 *
 * What this file can never do (enforced by sa_wr() below, on every write,
 * also on the phone): switch the domain on, release the modem reset, set the
 * remap lock, write any register outside the list in sa_write_allowed().
 * It contains no code for: the modem's own register block (0x2000_0000,
 * boot slave enable 0x20000024, modem watchdog 0x200F0100), CCIF, the PMIC,
 * the modem clock setting in topckgen, MD_SRCCLKENA, the EMI MPU set call,
 * loading an image. All of that is stage B.
 *
 * Sources of the sequence (three, compared in SCOPING.md section 8b):
 *   [LK]  this phone's stock lk.img, function at file offset 0x15fec
 *         (power-down branch 0x16002-0x160c2), called from md_power_down
 *         at 0x16308. Disassembly: ../ref/lk_md1_mtcmos.dis,
 *         ../ref/lk_md_power_down.dis
 *   [VK]  vendor kernel drivers/clk/mediatek/clk-mt6768-pg.c:896-923 (bus
 *         protection) and :963-995 (power), register names :171-225,
 *         masks :245-252, :360, :388
 *   [ML]  mainline drivers/pmdomain/mediatek/mt6768-pm-domains.h:35-51 and
 *         mtk-pm-domains.c scpsys_power_off_internal()
 */
#ifndef MDSTAGEA_SEQ_H
#define MDSTAGEA_SEQ_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
typedef uint32_t u32;
#endif

enum sa_blk { SA_INFRA = 0, SA_SPM = 1 };	/* 0x10001000, 0x10006000 */

/* infracfg_ao, [VK] :213-225 */
#define SA_PROT_EN		0x220
#define SA_PROT_STA1		0x228
#define SA_PROT_EN_1		0x250
#define SA_PROT_STA1_1		0x258
#define SA_PROT_SET		0x2a0
#define SA_PROT_CLR		0x2a4
#define SA_PROT_1_SET		0x2a8
#define SA_PROT_1_CLR		0x2ac
#define SA_MD1_STEP1		0x00000080U	/* bit 7,    [VK] :245 */
#define SA_MD1_STEP2		0x00000018U	/* bits 3,4, [VK] :247 */
#define SA_MD1_STEP2_1		0x00000040U	/* bit 6,    [VK] :251 */
/* remap: stock lk.img 0x1C2BC-0x1C39A (BANK0), 0x1D0A0-0x1D1AA (BANK4) */
#define SA_BANK0_MAP0		0x300
#define SA_BANK1_MAP0		0x310
#define SA_BANK4_MAP0		0x320
#define SA_SRCCLKENA		0xf0c		/* read only here */
#define SA_REMAP_LOCK		0xf80		/* read only here */
#define SA_REMAP_LOCK_BIT	0x00010000U

/* SPM, [VK] :182-208 */
#define SA_POWERON_CONFIG_EN	0x000		/* read only here */
#define SA_PWR_STATUS		0x180
#define SA_PWR_STATUS_2ND	0x184
#define SA_MD1_PWR_CON		0x320
#define SA_MD_SRAM_ISO_CON	0x394
#define SA_MD_EXTRA_PWR_CON	0x398
#define SA_PWR_RST_B		0x001U
#define SA_PWR_ISO		0x002U
#define SA_PWR_ON		0x004U
#define SA_PWR_ON_2ND		0x008U
#define SA_PWR_CLK_DIS		0x010U
#define SA_MD1_SRAM_PDN		0x100U
#define SA_MD1_STA		0x001U		/* bit 0 of PWR_STATUS */
/* the bits that tell on from off; bit 12 (SRAM power-down ack) is ignored */
#define SA_PWR_CON_KEY		0x11fU
#define SA_PWR_CON_ON		0x00dU		/* measured on the phone */
#define SA_PWR_CON_OFF		0x112U		/* after poweroff */

/* stock values, ref/stock_lk_modem_load.log:44-47 and :154-162 */
static const u32 sa_bank0_stock[4] = {
	0x00b100af, 0x00b500b3, 0x00b900b7, 0x00bd00bb,
};
static const u32 sa_bank4_stock[4] = {
	0x007b0079, 0x007f007d, 0x00830081, 0x00770085,
};

#define SA_POLL_US		50
#define SA_POLL_TRIES		2000		/* 100 ms per wait */

enum sa_mode { SA_CHECK, SA_POWEROFF, SA_REMAP, SA_ALL, SA_UNDO };

enum sa_result {
	SA_OK = 0,		/* done, or nothing to do */
	SA_REFUSED = 1,		/* guard said no, nothing was written */
	SA_FAILED = 2,		/* stopped part of the way, see step= */
	SA_FAULT = 3,		/* a write was blocked by sa_wr(): a bug */
};

struct sa_ops {
	u32 (*rd)(void *ctx, int blk, unsigned int offs);
	void (*wr)(void *ctx, int blk, unsigned int offs, u32 val);
	void (*delay_us)(void *ctx, unsigned int us);
	void (*say)(void *ctx, const char *fmt, ...)
		__attribute__((format(printf, 2, 3)));
};

struct sa_run {
	const struct sa_ops *ops;
	void *ctx;
	unsigned int writes;
	int fault;
	const char *step;	/* where it stopped */
	const char *why;
};

static inline u32 sa_rd(struct sa_run *r, int blk, unsigned int offs)
{
	return r->ops->rd(r->ctx, blk, offs);
}

/*
 * The only allowed writes. cur is the register's value read just before.
 * Anything else, including any value that would set PWR_ON, PWR_ON_2ND or
 * PWR_RST_B, is refused here.
 */
static inline int sa_write_allowed(int blk, unsigned int offs, u32 cur, u32 val)
{
	if (blk == SA_INFRA) {
		if (offs == SA_PROT_SET || offs == SA_PROT_CLR)
			return val == SA_MD1_STEP1 || val == SA_MD1_STEP2;
		if (offs == SA_PROT_1_SET || offs == SA_PROT_1_CLR)
			return val == SA_MD1_STEP2_1;
		if (offs >= SA_BANK0_MAP0 && offs <= SA_BANK0_MAP0 + 0xc && !(offs & 3))
			return val == 0 || val == sa_bank0_stock[(offs - SA_BANK0_MAP0) / 4];
		if (offs >= SA_BANK4_MAP0 && offs <= SA_BANK4_MAP0 + 0xc && !(offs & 3))
			return val == 0 || val == sa_bank4_stock[(offs - SA_BANK4_MAP0) / 4];
		return 0;
	}
	if (blk == SA_SPM) {
		u32 up = SA_PWR_RST_B | SA_PWR_ON | SA_PWR_ON_2ND;

		if (offs == SA_MD1_PWR_CON)
			return !(val & up & ~cur) &&	/* never sets one of them */
			       !((val ^ cur) & ~(u32)SA_PWR_CON_KEY);
		if (offs == SA_MD_SRAM_ISO_CON)
			return val == (cur & ~1U);
		if (offs == SA_MD_EXTRA_PWR_CON)
			return val == (cur | 1U);
		return 0;
	}
	return 0;
}

/*
 * cur: for the SPM registers, the value the caller read and built val from.
 * It is not read again here: a status bit of MD1_PWR_CON (bit 12, the SRAM
 * power-down acknowledge) may change between two reads, and the rule must
 * judge the same value the caller used. For infracfg_ao cur is not used (0).
 */
static inline int sa_wr(struct sa_run *r, int blk, unsigned int offs, u32 cur, u32 val)
{
	if (r->fault)
		return -1;
	if (!sa_write_allowed(blk, offs, cur, val)) {
		r->fault = 1;
		r->ops->say(r->ctx, "FAULT blocked write blk=%d offs=0x%03x val=0x%08x cur=0x%08x\n",
			    blk, offs, val, cur);
		return -1;
	}
	r->writes++;
	r->ops->say(r->ctx, "WRITE n=%u addr=0x%08x val=0x%08x\n", r->writes,
		    (blk == SA_INFRA ? 0x10001000U : 0x10006000U) + offs, val);
	r->ops->wr(r->ctx, blk, offs, val);
	return 0;
}

/* wait until (reg & mask) == want; 0 = reached */
static inline int sa_wait(struct sa_run *r, int blk, unsigned int offs,
			  u32 mask, u32 want)
{
	unsigned int i;

	for (i = 0; i < SA_POLL_TRIES; i++) {
		if ((sa_rd(r, blk, offs) & mask) == want)
			return 0;
		r->ops->delay_us(r->ctx, SA_POLL_US);
	}
	return (sa_rd(r, blk, offs) & mask) == want ? 0 : -1;
}

struct sa_snap {
	u32 prot_en, prot_sta1, prot_en_1, prot_sta1_1;
	u32 bank0[4], bank1[4], bank4[4];
	u32 srcclkena, lock;
	u32 cfg_en, pwr_sta, pwr_sta2, pwr_con, sram_iso, extra;
};

static inline void sa_snapshot(struct sa_run *r, struct sa_snap *s, const char *phase)
{
	static const char * const bn[3] = { "MD1_BANK0_MAP", "MD1_BANK1_MAP", "MD1_BANK4_MAP" };
	u32 *bank[3];
	int b, i;

	bank[0] = s->bank0; bank[1] = s->bank1; bank[2] = s->bank4;
#define SA_SNAP(blk, base, field, nm, offs) do { \
	s->field = sa_rd(r, blk, offs); \
	r->ops->say(r->ctx, "REG phase=%s name=%s addr=0x%08x val=0x%08x\n", \
		    phase, nm, (base) + (offs), s->field); } while (0)
	SA_SNAP(SA_INFRA, 0x10001000U, prot_en, "TOPAXI_PROTECTEN", SA_PROT_EN);
	SA_SNAP(SA_INFRA, 0x10001000U, prot_sta1, "TOPAXI_PROTECTSTA1", SA_PROT_STA1);
	SA_SNAP(SA_INFRA, 0x10001000U, prot_en_1, "TOPAXI_PROTECTEN_1", SA_PROT_EN_1);
	SA_SNAP(SA_INFRA, 0x10001000U, prot_sta1_1, "TOPAXI_PROTECTSTA1_1", SA_PROT_STA1_1);
	for (b = 0; b < 3; b++)
		for (i = 0; i < 4; i++) {
			unsigned int offs = SA_BANK0_MAP0 + b * 0x10 + i * 4;

			bank[b][i] = sa_rd(r, SA_INFRA, offs);
			r->ops->say(r->ctx, "REG phase=%s name=%s%d addr=0x%08x val=0x%08x\n",
				    phase, bn[b], i, 0x10001000U + offs, bank[b][i]);
		}
	SA_SNAP(SA_INFRA, 0x10001000U, srcclkena, "MD_SRCCLKENA", SA_SRCCLKENA);
	SA_SNAP(SA_INFRA, 0x10001000U, lock, "MD_HW_REMAP_LOCK", SA_REMAP_LOCK);
	SA_SNAP(SA_SPM, 0x10006000U, cfg_en, "POWERON_CONFIG_EN", SA_POWERON_CONFIG_EN);
	SA_SNAP(SA_SPM, 0x10006000U, pwr_sta, "PWR_STATUS", SA_PWR_STATUS);
	SA_SNAP(SA_SPM, 0x10006000U, pwr_sta2, "PWR_STATUS_2ND", SA_PWR_STATUS_2ND);
	SA_SNAP(SA_SPM, 0x10006000U, pwr_con, "MD1_PWR_CON", SA_MD1_PWR_CON);
	SA_SNAP(SA_SPM, 0x10006000U, sram_iso, "MD_SRAM_ISO_CON", SA_MD_SRAM_ISO_CON);
	SA_SNAP(SA_SPM, 0x10006000U, extra, "MD_EXTRA_PWR_CON", SA_MD_EXTRA_PWR_CON);
#undef SA_SNAP
}

/* the domain is off the way sa_poweroff() leaves it */
static inline int sa_is_off(const struct sa_snap *s)
{
	return (s->pwr_con & SA_PWR_CON_KEY) == SA_PWR_CON_OFF &&
	       !(s->pwr_sta & SA_MD1_STA) && !(s->pwr_sta2 & SA_MD1_STA) &&
	       (s->prot_sta1 & (SA_MD1_STEP1 | SA_MD1_STEP2)) == (SA_MD1_STEP1 | SA_MD1_STEP2) &&
	       (s->prot_sta1_1 & SA_MD1_STEP2_1) == SA_MD1_STEP2_1 &&
	       (s->extra & 1U);
}

/* NULL = the state is the one measured on the phone; otherwise the reason */
static inline const char *sa_guard_poweroff(const struct sa_snap *s)
{
	if (!(s->cfg_en & 1U))
		return "POWERON_CONFIG_EN bit 0 is clear (SPM register writes not enabled)";
	if (s->lock & SA_REMAP_LOCK_BIT)
		return "remap lock bit is set";
	if (s->pwr_con != SA_PWR_CON_ON)
		return "MD1_PWR_CON is not 0x0000000d";
	if (!(s->pwr_sta & SA_MD1_STA) || !(s->pwr_sta2 & SA_MD1_STA))
		return "PWR_STATUS does not show MD1 on";
	if (s->extra & 1U)
		return "MD_EXTRA_PWR_CON bit 0 is already set";
	if ((s->prot_en | s->prot_sta1) & (SA_MD1_STEP1 | SA_MD1_STEP2))
		return "MD1 bus protection (bits 3,4,7) is already set";
	if ((s->prot_en_1 | s->prot_sta1_1) & SA_MD1_STEP2_1)
		return "MD1 bus protection (bit 6 of the second register) is already set";
	return (const char *)0;
}

static inline const char *sa_guard_remap(const struct sa_snap *s, int undo)
{
	int i;

	if (s->lock & SA_REMAP_LOCK_BIT)
		return "remap lock bit is set";
	if (!sa_is_off(s))
		return "the modem domain is not off the way mode=poweroff leaves it";
	for (i = 0; i < 4; i++) {
		if (s->bank1[i])
			return "a BANK1 register is not 0";
		if (undo)
			continue;
		if (s->bank0[i] && s->bank0[i] != sa_bank0_stock[i])
			return "a BANK0 register holds a value that is neither 0 nor stock";
		if (s->bank4[i] && s->bank4[i] != sa_bank4_stock[i])
			return "a BANK4 register holds a value that is neither 0 nor stock";
	}
	return (const char *)0;
}

static inline int sa_fail(struct sa_run *r, const char *step, const char *why)
{
	r->step = step;
	r->why = why;
	return r->fault ? SA_FAULT : SA_FAILED;
}

/* release in the vendor order, [VK] :926-940; only what this run set */
static inline void sa_prot_rollback(struct sa_run *r, int n_set)
{
	if (n_set >= 2)
		sa_wr(r, SA_INFRA, SA_PROT_CLR, 0, SA_MD1_STEP2);
	if (n_set >= 3)
		sa_wr(r, SA_INFRA, SA_PROT_1_CLR, 0, SA_MD1_STEP2_1);
	if (n_set >= 1)
		sa_wr(r, SA_INFRA, SA_PROT_CLR, 0, SA_MD1_STEP1);
}

static inline int sa_pwr_step(struct sa_run *r, u32 set, u32 clr, const char *step)
{
	u32 v = sa_rd(r, SA_SPM, SA_MD1_PWR_CON);
	u32 want = (v | set) & ~clr;

	if (sa_wr(r, SA_SPM, SA_MD1_PWR_CON, v, want))
		return sa_fail(r, step, "write blocked");
	v = sa_rd(r, SA_SPM, SA_MD1_PWR_CON);
	if ((v & SA_PWR_CON_KEY) != (want & SA_PWR_CON_KEY))
		return sa_fail(r, step, "MD1_PWR_CON did not take the value");
	return SA_OK;
}

static inline int sa_poweroff(struct sa_run *r, const struct sa_snap *s)
{
	const char *g;
	u32 v;
	int ret;

	if (sa_is_off(s)) {
		r->ops->say(r->ctx, "NOTE poweroff: the domain is already off, nothing written\n");
		return SA_OK;
	}
	g = sa_guard_poweroff(s);
	if (g) {
		r->step = "guard_poweroff";
		r->why = g;
		return SA_REFUSED;
	}

	/* P1  bus protection step 1: [LK] 0x16002-0x1601a, [VK] :899-904 */
	if (sa_wr(r, SA_INFRA, SA_PROT_SET, 0, SA_MD1_STEP1))
		return sa_fail(r, "P1", "write blocked");
	if (sa_wait(r, SA_INFRA, SA_PROT_STA1, SA_MD1_STEP1, SA_MD1_STEP1)) {
		sa_prot_rollback(r, 1);
		return sa_fail(r, "P1", "no acknowledge for bus protection bit 7, released again");
	}
	/* P2  step 2, first register: [LK] 0x1601c-0x16038, [VK] :908-913 */
	if (sa_wr(r, SA_INFRA, SA_PROT_SET, 0, SA_MD1_STEP2))
		return sa_fail(r, "P2", "write blocked");
	if (sa_wait(r, SA_INFRA, SA_PROT_STA1, SA_MD1_STEP2, SA_MD1_STEP2)) {
		sa_prot_rollback(r, 2);
		return sa_fail(r, "P2", "no acknowledge for bus protection bits 3,4, released again");
	}
	/* P3  step 2, second register: [LK] 0x1603a-0x16052, [VK] :917-922 */
	if (sa_wr(r, SA_INFRA, SA_PROT_1_SET, 0, SA_MD1_STEP2_1))
		return sa_fail(r, "P3", "write blocked");
	if (sa_wait(r, SA_INFRA, SA_PROT_STA1_1, SA_MD1_STEP2_1, SA_MD1_STEP2_1)) {
		sa_prot_rollback(r, 3);
		return sa_fail(r, "P3", "no acknowledge for bus protection bit 6, released again");
	}

	/* P4  MD_EXTRA_PWR_CON[0] = 1: [LK] 0x16064-0x16082, [VK] :965-966 */
	v = sa_rd(r, SA_SPM, SA_MD_EXTRA_PWR_CON);
	if (sa_wr(r, SA_SPM, SA_MD_EXTRA_PWR_CON, v, v | 1U))
		return sa_fail(r, "P4", "write blocked");
	/* P5  PWR_CLK_DIS = 1: [LK] 0x16084-0x1608a, [VK] :968-969 */
	ret = sa_pwr_step(r, SA_PWR_CLK_DIS, 0, "P5");
	if (ret)
		return ret;
	/* P6  PWR_ISO = 1: [LK] 0x1608c-0x16092, [VK] :971-972 */
	ret = sa_pwr_step(r, SA_PWR_ISO, 0, "P6");
	if (ret)
		return ret;
	/* P7  MD_SRAM_ISO_CON[0] = 0: [LK] 0x16094-0x1609a, [VK] :974-975 */
	v = sa_rd(r, SA_SPM, SA_MD_SRAM_ISO_CON);
	if (sa_wr(r, SA_SPM, SA_MD_SRAM_ISO_CON, v, v & ~1U))
		return sa_fail(r, "P7", "write blocked");
	/* P8  SRAM_PDN = 1: [LK] 0x1609c-0x160a2, [VK] :977 */
	ret = sa_pwr_step(r, SA_MD1_SRAM_PDN, 0, "P8");
	if (ret)
		return ret;
	/* P9  PWR_ON = 0: [LK] 0x160a4-0x160aa, [VK] :981 */
	ret = sa_pwr_step(r, 0, SA_PWR_ON, "P9");
	if (ret)
		return ret;
	/* P10 PWR_ON_2ND = 0: [LK] 0x160ac-0x160b2, [VK] :983 */
	ret = sa_pwr_step(r, 0, SA_PWR_ON_2ND, "P10");
	if (ret)
		return ret;
	/* P11 wait for both status bits to drop: [LK] 0x160b4-0x160be, [VK] :986-993 */
	if (sa_wait(r, SA_SPM, SA_PWR_STATUS, SA_MD1_STA, 0) ||
	    sa_wait(r, SA_SPM, SA_PWR_STATUS_2ND, SA_MD1_STA, 0))
		return sa_fail(r, "P11", "PWR_STATUS still shows MD1 on (domain is isolated, power bits are cleared)");
	/*
	 * P12 PWR_RST_B = 0. Not in [LK] of this phone and not in [VK], which
	 * leave the bit at 1 on a powered-off domain. MT6765 LK does it
	 * (spm_md_mtcmos.c:91) and so does mainline (scpsys_ctl_pwrseq_off).
	 * The vendor power-on starts by clearing it anyway ([VK] :1000).
	 */
	ret = sa_pwr_step(r, 0, SA_PWR_RST_B, "P12");
	if (ret)
		return ret;
	return SA_OK;
}

static inline int sa_remap(struct sa_run *r, const struct sa_snap *s, int undo)
{
	const char *g = sa_guard_remap(s, undo);
	unsigned int offs;
	u32 want, old;
	int i, b;

	if (g) {
		r->step = undo ? "guard_undo" : "guard_remap";
		r->why = g;
		return SA_REFUSED;
	}
	for (b = 0; b < 2; b++) {
		for (i = 0; i < 4; i++) {
			offs = (b ? SA_BANK4_MAP0 : SA_BANK0_MAP0) + i * 4;
			want = undo ? 0 : (b ? sa_bank4_stock[i] : sa_bank0_stock[i]);
			old = b ? s->bank4[i] : s->bank0[i];
			if (old == want)
				continue;
			if (sa_wr(r, SA_INFRA, offs, 0, want))
				return sa_fail(r, b ? "R4" : "R0", "write blocked");
			if (sa_rd(r, SA_INFRA, offs) != want)
				return sa_fail(r, b ? "R4" : "R0",
					       "a remap register did not take the value; run mode=undo, or reboot");
		}
	}
	if (sa_rd(r, SA_INFRA, SA_REMAP_LOCK) & SA_REMAP_LOCK_BIT)
		return sa_fail(r, "RL", "remap lock bit is set after the writes (not by this code)");
	return SA_OK;
}

/* one run; prints a state before, the writes, a state after, one RESULT line */
static inline int sa_execute(struct sa_run *r, enum sa_mode mode)
{
	static const char * const rn[] = { "ok", "refused", "failed", "fault" };
	struct sa_snap s;
	const char *g;
	int ret = SA_OK;

	r->writes = 0;
	r->fault = 0;
	r->step = "-";
	r->why = "-";
	sa_snapshot(r, &s, "before");
	g = sa_guard_poweroff(&s);
	r->ops->say(r->ctx, "GUARD poweroff=%s (%s)\n",
		    sa_is_off(&s) ? "done" : g ? "no" : "yes",
		    sa_is_off(&s) ? "the domain is already off" : g ? g : "state is the measured one");
	g = sa_guard_remap(&s, 0);
	r->ops->say(r->ctx, "GUARD remap=%s (%s)\n", g ? "no" : "yes",
		    g ? g : "lock clear, domain off");

	if (mode == SA_POWEROFF || mode == SA_ALL)
		ret = sa_poweroff(r, &s);
	if (ret == SA_OK && mode == SA_ALL)
		sa_snapshot(r, &s, "middle");
	if (ret == SA_OK && (mode == SA_REMAP || mode == SA_ALL))
		ret = sa_remap(r, &s, 0);
	if (mode == SA_UNDO)
		ret = sa_remap(r, &s, 1);
	if (r->fault)
		ret = SA_FAULT;
	if (mode != SA_CHECK)
		sa_snapshot(r, &s, "after");
	r->ops->say(r->ctx, "RESULT result=%s writes=%u step=%s why=%s\n",
		    rn[ret], r->writes, r->step, r->why);
	return ret;
}

#endif /* MDSTAGEA_SEQ_H */
