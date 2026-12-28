/* SPDX-License-Identifier: GPL-2.0 */
/*
 * md1_pwr_seq.h - MD1 power domain (modem MTCMOS) on and off, OUR code.
 *
 * Why it exists: the vendor CCCI code switches the modem domain either with
 * the clock "scp-sys-md1-main" (CONFIG_COMMON_CLK_PG_LEGACY*, a vendor clock
 * driver mainline does not have) or with pm_runtime on the mddriver device.
 * For generation 93 md_cd_get_modem_hw_info() returns before
 * pm_runtime_enable(), so pm_runtime_get_sync() in md_cd_power_on() would
 * fail with -EACCES and the start would abort. The mainline power domain
 * driver also lacks one step of this domain (MD_SRAM_ISO_CON, 0x10006394).
 * So md_sys1_platform.c calls ccci_compat_md1_mtcmos() instead (two edits,
 * marked "mainline port"), and the sequence is this file.
 *
 * One header, two users:
 *   - compat/ccci_md1_pwr.c   in ccci_compat_stubs.ko (FSM power on/off)
 *   - stage_b/mdstageb.c       emergency power-off that does not need the
 *                              FSM (stageb.sh stop), and the state print
 *   - stage_b/tests/pwr_test.c host test against a register model
 *
 * Sources:
 *   [VK] vendor kernel drivers/clk/mediatek/clk-mt6768-pg.c
 *        on:  :997-1032 (power), :925-944 (bus protection release),
 *             order pwr then bus protection :3061-3063
 *        off: :899-922 (bus protection), :963-995 (power), order :3127-3129
 *   [LK] this phone's lk.img, power-down at 0x16002-0x160c2
 *        (../../../stage_a/mdstagea_seq.h has the same off steps P1-P12)
 *
 * Writes allowed (checked by m1_wr() on every write, also on the phone):
 *   infracfg_ao 0x2a0/0x2a4 (bus protection set/clear) only 0x80 or 0x18,
 *   infracfg_ao 0x2a8/0x2ac only 0x40,
 *   SPM 0x320 MD1_PWR_CON: only bits 0-4 and 8 may change,
 *   SPM 0x394 MD_SRAM_ISO_CON: only bit 0 may change,
 *   SPM 0x398 MD_EXTRA_PWR_CON: only bit 0 may change.
 * Nothing else: no remap register, no lock, no modem register block.
 */
#ifndef MD1_PWR_SEQ_H
#define MD1_PWR_SEQ_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
typedef uint32_t u32;
#endif

enum m1_blk { M1_INFRA = 0, M1_SPM = 1 };	/* 0x10001000, 0x10006000 */

#define M1_PROT_STA1		0x228
#define M1_PROT_STA1_1		0x258
#define M1_PROT_SET		0x2a0
#define M1_PROT_CLR		0x2a4
#define M1_PROT_1_SET		0x2a8
#define M1_PROT_1_CLR		0x2ac
#define M1_STEP1		0x00000080U	/* [VK] :245 */
#define M1_STEP2		0x00000018U	/* [VK] :247 */
#define M1_STEP2_1		0x00000040U	/* [VK] :251 */

#define M1_POWERON_CONFIG_EN	0x000
#define M1_PWR_STATUS		0x180
#define M1_PWR_STATUS_2ND	0x184
#define M1_PWR_CON		0x320
#define M1_SRAM_ISO_CON		0x394
#define M1_EXTRA_PWR_CON	0x398
#define M1_RST_B		0x001U
#define M1_ISO			0x002U
#define M1_ON			0x004U
#define M1_ON_2ND		0x008U
#define M1_CLK_DIS		0x010U
#define M1_SRAM_PDN		0x100U
#define M1_KEY			0x11fU		/* the bits this file changes */
#define M1_STA			0x001U		/* bit 0 of PWR_STATUS(_2ND) */
#define M1_CON_RUNNING		0x00dU		/* on, reset released (also the boot state) */
#define M1_CON_OFF		0x112U		/* off, isolated, in reset */

#define M1_POLL_US		50
#define M1_POLL_TRIES		2000		/* 100 ms per wait */

struct m1_ops {
	u32 (*rd)(void *ctx, int blk, unsigned int offs);
	void (*wr)(void *ctx, int blk, unsigned int offs, u32 val);
	void (*delay_us)(void *ctx, unsigned int us);
	void (*say)(void *ctx, const char *fmt, ...)
		__attribute__((format(printf, 2, 3)));
};

struct m1_run {
	const struct m1_ops *ops;
	void *ctx;
	unsigned int writes;
	int fault;
	const char *step;
	const char *why;
};

static inline u32 m1_rd(struct m1_run *r, int blk, unsigned int offs)
{
	return r->ops->rd(r->ctx, blk, offs);
}

static inline int m1_write_allowed(int blk, unsigned int offs, u32 cur, u32 val)
{
	if (blk == M1_INFRA) {
		if (offs == M1_PROT_SET || offs == M1_PROT_CLR)
			return val == M1_STEP1 || val == M1_STEP2;
		if (offs == M1_PROT_1_SET || offs == M1_PROT_1_CLR)
			return val == M1_STEP2_1;
		return 0;
	}
	if (blk == M1_SPM) {
		if (offs == M1_PWR_CON)
			return !((val ^ cur) & ~M1_KEY);
		if (offs == M1_SRAM_ISO_CON || offs == M1_EXTRA_PWR_CON)
			return !((val ^ cur) & ~1U);
	}
	return 0;
}

static inline int m1_wr(struct m1_run *r, int blk, unsigned int offs, u32 cur, u32 val)
{
	if (r->fault)
		return -1;
	if (!m1_write_allowed(blk, offs, cur, val)) {
		r->fault = 1;
		r->ops->say(r->ctx, "FAULT blocked write blk=%d offs=0x%03x val=0x%08x cur=0x%08x\n",
			    blk, offs, val, cur);
		return -1;
	}
	r->writes++;
	r->ops->say(r->ctx, "WRITE n=%u addr=0x%08x val=0x%08x\n", r->writes,
		    (blk == M1_INFRA ? 0x10001000U : 0x10006000U) + offs, val);
	r->ops->wr(r->ctx, blk, offs, val);
	return 0;
}

static inline int m1_wait(struct m1_run *r, int blk, unsigned int offs, u32 mask, u32 want)
{
	unsigned int i;

	for (i = 0; i < M1_POLL_TRIES; i++) {
		if ((m1_rd(r, blk, offs) & mask) == want)
			return 0;
		r->ops->delay_us(r->ctx, M1_POLL_US);
	}
	return (m1_rd(r, blk, offs) & mask) == want ? 0 : -1;
}

static inline int m1_fail(struct m1_run *r, const char *step, const char *why)
{
	r->step = step;
	r->why = why;
	return -1;
}

/* read-modify-write of MD1_PWR_CON with read-back of the bits written */
static inline int m1_con(struct m1_run *r, u32 set, u32 clr, const char *step)
{
	u32 v = m1_rd(r, M1_SPM, M1_PWR_CON);
	u32 want = (v | set) & ~clr;

	if (m1_wr(r, M1_SPM, M1_PWR_CON, v, want))
		return m1_fail(r, step, "write blocked");
	v = m1_rd(r, M1_SPM, M1_PWR_CON);
	if ((v & M1_KEY) != (want & M1_KEY))
		return m1_fail(r, step, "MD1_PWR_CON did not take the value");
	return 0;
}

static inline int m1_bit0(struct m1_run *r, unsigned int offs, int on, const char *step)
{
	u32 v = m1_rd(r, M1_SPM, offs);

	if (m1_wr(r, M1_SPM, offs, v, on ? (v | 1U) : (v & ~1U)))
		return m1_fail(r, step, "write blocked");
	return 0;
}

static inline int m1_is_off(struct m1_run *r)
{
	return (m1_rd(r, M1_SPM, M1_PWR_CON) & M1_KEY) == M1_CON_OFF &&
	       !(m1_rd(r, M1_SPM, M1_PWR_STATUS) & M1_STA) &&
	       !(m1_rd(r, M1_SPM, M1_PWR_STATUS_2ND) & M1_STA);
}

static inline void m1_state(struct m1_run *r, const char *phase)
{
	r->ops->say(r->ctx,
		"STATE phase=%s MD1_PWR_CON=0x%08x PWR_STATUS=%u/%u SRAM_ISO=0x%x EXTRA=0x%x PROT_STA1=0x%08x PROT_STA1_1=0x%08x\n",
		phase, m1_rd(r, M1_SPM, M1_PWR_CON),
		m1_rd(r, M1_SPM, M1_PWR_STATUS) & M1_STA,
		m1_rd(r, M1_SPM, M1_PWR_STATUS_2ND) & M1_STA,
		m1_rd(r, M1_SPM, M1_SRAM_ISO_CON), m1_rd(r, M1_SPM, M1_EXTRA_PWR_CON),
		m1_rd(r, M1_INFRA, M1_PROT_STA1), m1_rd(r, M1_INFRA, M1_PROT_STA1_1));
}

/*
 * Power off from any state (running modem, boot state, half way).
 * Bus protection first; if an acknowledge does not come, the power-off goes
 * on anyway (a hung modem bus is the case this exists for), and says so.
 */
static inline int m1_off(struct m1_run *r)
{
	u32 sta;
	int ret = 0;

	r->writes = 0;
	r->fault = 0;
	r->step = "-";
	r->why = "-";
	if (!(m1_rd(r, M1_SPM, M1_POWERON_CONFIG_EN) & 1U))
		return m1_fail(r, "guard", "POWERON_CONFIG_EN bit 0 clear: SPM writes not enabled");
	if (m1_is_off(r)) {
		r->ops->say(r->ctx, "NOTE md1 off: already off, nothing written\n");
		return 0;
	}
	/* P1..P3 bus protection, [VK] :899-922 */
	sta = m1_rd(r, M1_INFRA, M1_PROT_STA1);
	if ((sta & M1_STEP1) != M1_STEP1) {
		if (m1_wr(r, M1_INFRA, M1_PROT_SET, 0, M1_STEP1))
			return m1_fail(r, "P1", "write blocked");
		if (m1_wait(r, M1_INFRA, M1_PROT_STA1, M1_STEP1, M1_STEP1)) {
			r->ops->say(r->ctx, "WARN P1: no bus protection acknowledge, going on\n");
			ret = 1;
		}
	}
	if ((m1_rd(r, M1_INFRA, M1_PROT_STA1) & M1_STEP2) != M1_STEP2) {
		if (m1_wr(r, M1_INFRA, M1_PROT_SET, 0, M1_STEP2))
			return m1_fail(r, "P2", "write blocked");
		if (m1_wait(r, M1_INFRA, M1_PROT_STA1, M1_STEP2, M1_STEP2)) {
			r->ops->say(r->ctx, "WARN P2: no bus protection acknowledge, going on\n");
			ret = 1;
		}
	}
	if ((m1_rd(r, M1_INFRA, M1_PROT_STA1_1) & M1_STEP2_1) != M1_STEP2_1) {
		if (m1_wr(r, M1_INFRA, M1_PROT_1_SET, 0, M1_STEP2_1))
			return m1_fail(r, "P3", "write blocked");
		if (m1_wait(r, M1_INFRA, M1_PROT_STA1_1, M1_STEP2_1, M1_STEP2_1)) {
			r->ops->say(r->ctx, "WARN P3: no bus protection acknowledge, going on\n");
			ret = 1;
		}
	}
	/* P4..P12, [VK] :965-993, [LK] 0x16064-0x160be, P12 as in stage A */
	if (m1_bit0(r, M1_EXTRA_PWR_CON, 1, "P4") ||
	    m1_con(r, M1_CLK_DIS, 0, "P5") ||
	    m1_con(r, M1_ISO, 0, "P6") ||
	    m1_bit0(r, M1_SRAM_ISO_CON, 0, "P7") ||
	    m1_con(r, M1_SRAM_PDN, 0, "P8") ||
	    m1_con(r, 0, M1_ON, "P9") ||
	    m1_con(r, 0, M1_ON_2ND, "P10"))
		return -1;
	if (m1_wait(r, M1_SPM, M1_PWR_STATUS, M1_STA, 0) ||
	    m1_wait(r, M1_SPM, M1_PWR_STATUS_2ND, M1_STA, 0))
		return m1_fail(r, "P11", "PWR_STATUS still shows MD1 on (isolated, power bits cleared)");
	if (m1_con(r, 0, M1_RST_B, "P12"))
		return -1;
	return ret;
}

/*
 * Power on, [VK] :997-1032 then :925-944. Starts only from the state
 * m1_off() leaves (refuses otherwise, so that a running modem is never
 * reset by accident). Ends with the domain on, reset released, bus open;
 * the core still waits for the boot slave enable (0x20000024), which this
 * file never writes.
 */
static inline int m1_on(struct m1_run *r)
{
	r->writes = 0;
	r->fault = 0;
	r->step = "-";
	r->why = "-";
	if (!(m1_rd(r, M1_SPM, M1_POWERON_CONFIG_EN) & 1U))
		return m1_fail(r, "guard", "POWERON_CONFIG_EN bit 0 clear: SPM writes not enabled");
	if (!m1_is_off(r))
		return m1_fail(r, "guard", "domain is not off the way m1_off() leaves it");
	if (m1_con(r, 0, M1_RST_B, "N1") ||		/* already 0 after m1_off */
	    m1_con(r, M1_ON, 0, "N2") ||
	    m1_con(r, M1_ON_2ND, 0, "N3"))
		return -1;
	if (m1_wait(r, M1_SPM, M1_PWR_STATUS, M1_STA, M1_STA) ||
	    m1_wait(r, M1_SPM, M1_PWR_STATUS_2ND, M1_STA, M1_STA))
		return m1_fail(r, "N4", "PWR_STATUS does not show MD1 on; run m1_off");
	if (m1_con(r, 0, M1_SRAM_PDN, "N5") ||
	    m1_bit0(r, M1_SRAM_ISO_CON, 1, "N6") ||
	    m1_con(r, 0, M1_ISO, "N7") ||
	    m1_con(r, 0, M1_CLK_DIS, "N8") ||
	    m1_con(r, M1_RST_B, 0, "N9") ||
	    m1_bit0(r, M1_EXTRA_PWR_CON, 0, "N10"))
		return -1;
	/* bus protection release, vendor order, no acknowledge wait ([VK] :928-943) */
	if (m1_wr(r, M1_INFRA, M1_PROT_CLR, 0, M1_STEP2) ||
	    m1_wr(r, M1_INFRA, M1_PROT_1_CLR, 0, M1_STEP2_1) ||
	    m1_wr(r, M1_INFRA, M1_PROT_CLR, 0, M1_STEP1))
		return m1_fail(r, "N11", "write blocked");
	return 0;
}

#endif
