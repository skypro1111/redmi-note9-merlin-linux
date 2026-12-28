/*
 * MT6768 secure PCCIF responder (project addition; see FLASH_PLAN.md section 9).
 *
 * The modem's secpccif_dev talks to EL3 over AP_CCIF1 (0x1020b000): it writes
 * a 16-byte AMMS request into the channel SRAM and raises channel 0/1, which
 * reaches the AP as GIC INTID 198 (channels 0/1) / 199 (channels 2/3). The
 * stock ATF takes both as Group 0 FIQs (request_fiq at 0x4ce01150, set up in
 * 0x4ce13dac), acks RCHNUM, reads 4 words, answers through
 * amms_build_reply()'s stock equivalent and rings TCHNUM channel 0. Without
 * an answer the modem asserted in secpccif_dev.c line 170 (run 11).
 *
 * v2 (run 12): armed, the modem's INIT pending in RCHNUM for 40 s, and the FIQ
 * never came (irq0 = 0). Cause, found in the source afterwards: this TF-A
 * never sets GICD_CTLR.EnableGrp0. gicv3_distif_init() clears it and ORs back
 * only the groups present in interrupt_props, and the mt6768 props macro is
 * empty; stock writes GICD_CTLR = 0xb7 (Grp0, Grp1NS, Grp1S, ARE_S, ARE_NS,
 * E1NWF). v2 sets EnableGrp0 and E1NWF in mt6768_pccif_init(). So v2 also serves the request from the SMC path
 * (op POLL, which the kernel calls every few ms while the responder is
 * wanted) and exposes the GIC state (op GICDIAG), a software-pend self test
 * of the FIQ path (op SELFTEST) and a choice of routing (op ROUTE) to find
 * out why. Both paths share pccif_handle_rch() under the same lock.
 *
 * Differences from stock, all deliberate:
 *  - the SPIs stay DISABLED until the kernel asks (0x505 sub 0x100 op ARM);
 *    an unarmed image behaves like tee1-mdmpu-mdaes;
 *  - the handler never touches 0x1020b000 while the CCIF1_AP clock is gated
 *    (infracfg_ao 0x94 bit 12) and disables the SPIs instead; 64 interrupts
 *    in a row with nothing to ack also disable them (no FIQ storm possible).
 *    Any later 0x505 call re-arms them if the kernel still wants them and the
 *    clock is on;
 *  - nothing here prints (the runtime console is the UART, whose clock Linux
 *    gates: a print would spin forever); state is read back through 0x505
 *    sub 0x100;
 *  - AMMS side effects of stock (EMI MPU changes, freeing memory to Linux,
 *    SPI 305) are not done; see amms_proto.h for each reply.
 */
#include <stdint.h>

#include <arch_helpers.h>
#include <bl31/interrupt_mgmt.h>
#include <common/interrupt_props.h>
#include <common/runtime_svc.h>
#include <drivers/arm/gicv3.h>
#include <lib/mmio.h>
#include <lib/spinlock.h>
#include <lib/utils_def.h>
#include <plat/common/platform.h>
#include <platform_def.h>
#include <smccc_helpers.h>

#include "amms_proto.h"
#include "mt_pccif.h"

#define PCCIF_BASE		0x1020B000UL
#define PCCIF_BUSY		(PCCIF_BASE + 0x04U)
#define PCCIF_TCHNUM		(PCCIF_BASE + 0x0cU)
#define PCCIF_RCHNUM		(PCCIF_BASE + 0x10U)
#define PCCIF_ACK		(PCCIF_BASE + 0x14U)
#define PCCIF_CHDATA		(PCCIF_BASE + 0x100U)

#define INFRA_CG3_STA		(INFRACFG_AO_BASE + 0x94U)	/* 1 = gated */
#define CG_CCIF1_AP		BIT(12)

#define PCCIF_IRQ0		198U	/* SPI 166: RCHNUM bits 0/1 */
#define PCCIF_IRQ1		199U	/* SPI 167: RCHNUM bits 2/3 */
#define PCCIF_STORM_LIMIT	64U
#define PCCIF_HIST_N		16U

struct pccif_hist {
	uint32_t req[4];
	uint32_t rep[4];
	uint32_t rch;
	uint32_t busy;
	uint32_t src;		/* 1 = FIQ, 2 = poll */
	uint32_t line;		/* pccif_irq_state(198) before the ack */
};

static spinlock_t pccif_lock;
static struct amms_state amms;
static struct pccif_hist hist[PCCIF_HIST_N];
static uint32_t hist_n;			/* entries ever written */
static uint32_t want_armed, armed, cfg_ok, route_any;
static uint32_t cnt_irq0, cnt_irq1, cnt_req, cnt_empty, empty_run, last_empty_rch;
static uint32_t cnt_gated, cnt_storm, cnt_other, cnt_arm;
static uint32_t cnt_unk_sip, last_unk_fid;
static uint32_t cnt_poll, cnt_req_poll, cnt_req_fiq;
static uint32_t storm_latched;	/* set by a storm trip, cleared only by ARM */

#define GICD_CTLR_G0		BIT(0)
#define GICD_CTLR_E1NWF		BIT(7)
#define GICD_CTLR_RWP		BIT(31)

static uint32_t pccif_irq_state(uint32_t id);

static int ccif1_clock_on(void)
{
	return (mmio_read_32(INFRA_CG3_STA) & CG_CCIF1_AP) == 0U;
}

static void pccif_set_enabled(uint32_t on)
{
	unsigned int pos = plat_my_core_pos();

	if (on != 0U) {
		gicv3_enable_interrupt(PCCIF_IRQ0, pos);
		gicv3_enable_interrupt(PCCIF_IRQ1, pos);
	} else {
		gicv3_disable_interrupt(PCCIF_IRQ0, pos);
		gicv3_disable_interrupt(PCCIF_IRQ1, pos);
	}
	armed = on;
}

/*
 * Both SPIs still Group 0 (G0S)? Distributor init resets SPIs to G1NS; it
 * runs before mt6768_pccif_init and PM only re-inits the redistributors, but
 * an SPI enabled while it is G1NS would reach Linux as an unhandled level IRQ.
 * Checked at init, at ARM and before every enable.
 */
static int pccif_groups_ok(void)
{
	unsigned int pos = plat_my_core_pos();

	return ((mmio_read_32(MT_GIC_BASE + GICD_CTLR) & GICD_CTLR_G0) != 0U) &&
	       (gicv3_get_interrupt_group(PCCIF_IRQ0, pos) == INTR_GROUP0) &&
	       (gicv3_get_interrupt_group(PCCIF_IRQ1, pos) == INTR_GROUP0);
}

/* lock held */
static void pccif_try_arm(void)
{
	if ((want_armed != 0U) && (armed == 0U) && (cfg_ok != 0U) &&
	    !pccif_groups_ok()) {
		cfg_ok = 0U;
	}
	if ((want_armed != 0U) && (armed == 0U) && (cfg_ok != 0U) &&
	    (storm_latched == 0U) && ccif1_clock_on()) {
		pccif_set_enabled(1U);
		cnt_arm++;
	}
}

static void pccif_handle_rch(uint32_t rch, uint32_t mask, uint32_t src);

/* lock held */
static void pccif_service(uint32_t intid)
{
	uint32_t mask = (intid == PCCIF_IRQ0) ? 0x3U : 0xcU;
	uint32_t rch, pend;

	if (intid == PCCIF_IRQ0) {
		cnt_irq0++;
	} else {
		cnt_irq1++;
	}

	if (!ccif1_clock_on()) {
		cnt_gated++;
		pccif_set_enabled(0U);
		return;
	}

	rch = mmio_read_32(PCCIF_RCHNUM);
	pend = rch & mask;
	if (pend == 0U) {
		cnt_empty++;
		last_empty_rch = rch;
		if (++empty_run >= PCCIF_STORM_LIMIT) {
			cnt_storm++;
			empty_run = 0U;
			storm_latched = 1U;	/* stays off until the next ARM */
			pccif_set_enabled(0U);
		}
		return;
	}
	empty_run = 0U;
	pccif_handle_rch(rch, mask, 1U);
}

/*
 * lock held, clock checked on: ack the pending channels of mask and, for
 * channels 0/1, answer the AMMS request (stock ccif_irq0_handler order)
 */
static void pccif_handle_rch(uint32_t rch, uint32_t mask, uint32_t src)
{
	uint32_t pend = rch & mask, i;
	struct pccif_hist *h;

	if (pend == 0U) {
		return;
	}
	if ((mask & 0x3U) != 0U) {
		hist[hist_n % PCCIF_HIST_N].line = pccif_irq_state(PCCIF_IRQ0);
	}
	/* stock: ack first (bit 0, then bit 1), then read the request */
	mmio_write_32(PCCIF_ACK, pend);
	dsb();
	if ((mask & 0x3U) == 0U) {
		return;		/* stock only acks channels 2/3 */
	}

	h = &hist[hist_n % PCCIF_HIST_N];
	for (i = 0U; i < 4U; i++) {
		h->req[i] = mmio_read_32(PCCIF_CHDATA + 4U * i);
	}
	(void)amms_build_reply(&amms, h->req, h->rep);
	for (i = 0U; i < 4U; i++) {
		mmio_write_32(PCCIF_CHDATA + 4U * i, h->rep[i]);
	}
	dsb();
	h->rch = rch;
	h->src = src;
	h->busy = mmio_read_32(PCCIF_BUSY);
	mmio_write_32(PCCIF_TCHNUM, 0U);	/* notify the modem, channel 0 */
	dsb();
	hist_n++;
	cnt_req++;
	if (src == 1U) {
		cnt_req_fiq++;
	} else {
		cnt_req_poll++;
	}
}

static uint64_t pccif_fiq_handler(uint32_t id, uint32_t flags, void *handle,
				  void *cookie)
{
	uint32_t intid = plat_ic_acknowledge_interrupt();

	(void)id;
	(void)flags;
	(void)handle;
	(void)cookie;

	if (intid >= 1020U) {
		return 0U;	/* spurious: no EOI */
	}

	spin_lock(&pccif_lock);
	if ((intid == PCCIF_IRQ0) || (intid == PCCIF_IRQ1)) {
		pccif_service(intid);
	} else {
		/* no other Group 0 interrupt is configured: keep it quiet */
		cnt_other++;
		gicv3_disable_interrupt(intid, plat_my_core_pos());
	}
	spin_unlock(&pccif_lock);

	plat_ic_end_of_interrupt(intid);
	return 0U;
}

void mt6768_pccif_init(void)
{
	unsigned int pos = plat_my_core_pos();
	uint32_t ids[2] = { PCCIF_IRQ0, PCCIF_IRQ1 };
	uint32_t flags = 0U;
	uint32_t i;

	amms_state_init(&amms);
	route_any = 1U;

	for (i = 0U; i < 2U; i++) {
		uint32_t id = ids[i];
		uintptr_t irouter = MT_GIC_BASE + GICD_IROUTER + (uintptr_t)id * 8U;

		gicv3_disable_interrupt(id, pos);
		/* SYSIRQ polarity: active-low like CCIF0 (stock 0x4ce13d44 sets it) */
		mmio_setbits_32(INT_POL_CTL0 + ((id - 32U) / 32U) * 4U,
				BIT(id % 32U));
		gicv3_set_interrupt_group(id, pos, INTR_GROUP0);
		gicv3_set_interrupt_priority(id, pos, GIC_HIGHEST_SEC_PRIORITY);
		/* level-sensitive */
		mmio_clrbits_32(MT_GIC_BASE + GICD_ICFGR + (id / 16U) * 4U,
				2U << ((id % 16U) * 2U));
		/* 1-of-N routing as stock (IROUTER = 0x80000000) */
		mmio_write_64(irouter, 1ULL << IROUTER_IRM_SHIFT);
		if ((mmio_read_64(irouter) & (1ULL << IROUTER_IRM_SHIFT)) == 0U) {
			u_register_t mpidr = read_mpidr_el1();

			mmio_write_64(irouter, (mpidr & 0xffffffULL) |
				      (((mpidr >> 32) & 0xffULL) << 32));
			route_any = 0U;
		}
		gicv3_clear_interrupt_pending(id, pos);
	}
	dsb();

	/*
	 * GICD_CTLR.EnableGrp0 (+ E1NWF), as stock's 0xb7: without it no Group 0
	 * interrupt is ever forwarded (run 12). No other Group 0 interrupt exists
	 * (all SPIs G1NS after distif init, SGI/PPI G1NS), and 198/199 stay
	 * disabled until ARM, so this enables nothing by itself.
	 */
	mmio_setbits_32(MT_GIC_BASE + GICD_CTLR, GICD_CTLR_G0 | GICD_CTLR_E1NWF);
	for (i = 0U; (i < 100000U) &&
	     ((mmio_read_32(MT_GIC_BASE + GICD_CTLR) & GICD_CTLR_RWP) != 0U); i++) {
	}

	set_interrupt_rm_flag(flags, NON_SECURE);
	if (register_interrupt_type_handler(INTR_TYPE_EL3, pccif_fiq_handler,
					    flags) == 0) {
		cfg_ok = pccif_groups_ok() ? 1U : 0U;
	}
}

/* lock held. Serve channels 0..3 from the SMC path (v2). */
static uint64_t pccif_poll(uint64_t *rch_out)
{
	uint32_t rch;

	cnt_poll++;
	if (want_armed == 0U) {
		return PCCIF_ERR_STATE;
	}
	if (!ccif1_clock_on()) {
		return PCCIF_ERR_GATED;
	}
	rch = mmio_read_32(PCCIF_RCHNUM);
	*rch_out = rch;
	pccif_handle_rch(rch, 0x3U, 2U);
	pccif_handle_rch(rch, 0xcU, 2U);
	return 0U;
}

static uint32_t gicd_bit(uintptr_t reg, uint32_t id)
{
	return (mmio_read_32(MT_GIC_BASE + reg + (id / 32U) * 4U) >> (id % 32U)) & 1U;
}

/* per-INTID state: b0 enabled, b1 pending, b2 active, b3 IGROUPR, b4 IGRPMODR,
 * b5 ICFGR edge, b6 SYSIRQ INT_POL bit, b8-15 priority */
static uint32_t pccif_irq_state(uint32_t id)
{
	uint32_t pri = mmio_read_8(MT_GIC_BASE + GICD_IPRIORITYR + id);
	uint32_t edge = (mmio_read_32(MT_GIC_BASE + GICD_ICFGR + (id / 16U) * 4U) >>
			 ((id % 16U) * 2U + 1U)) & 1U;
	uint32_t pol = (mmio_read_32(INT_POL_CTL0 + ((id - 32U) / 32U) * 4U) >>
			(id % 32U)) & 1U;

	return gicd_bit(GICD_ISENABLER, id) | (gicd_bit(GICD_ISPENDR, id) << 1) |
	       (gicd_bit(GICD_ISACTIVER, id) << 2) | (gicd_bit(GICD_IGROUPR, id) << 3) |
	       (gicd_bit(GICD_IGRPMODR, id) << 4) | (edge << 5) | (pol << 6) |
	       ((pri & 0xffU) << 8);
}

/*
 * a0 = GICD_CTLR | ICC_IGRPEN0_EL1 << 32 | SCR_EL3[3:0] << 40 | ICC_PMR_EL1 << 48
 *      (CPU interface values of the calling CPU; SCR_EL3 is the non-secure
 *      world's, bit 2 = FIQ to EL3)
 * a1 = state(198) | state(199) << 32
 * a2 = GICD_IROUTER(198)[31:0] | AP_CCIF1 CON << 32 (0xffffffff while gated)
 * a3 = ICC_HPPIR0_EL1 | RCHNUM << 32 (0xffffffff while the clock is gated)
 */
static uint64_t pccif_gicdiag(uint64_t *a1, uint64_t *a2, uint64_t *a3)
{
	uint64_t rch = 0xffffffffULL, con = 0xffffffffULL;

	if (ccif1_clock_on()) {
		rch = mmio_read_32(PCCIF_RCHNUM);
		con = mmio_read_32(PCCIF_BASE);
	}
	*a1 = pccif_irq_state(PCCIF_IRQ0) | ((uint64_t)pccif_irq_state(PCCIF_IRQ1) << 32);
	*a2 = (mmio_read_64(MT_GIC_BASE + GICD_IROUTER + (uintptr_t)PCCIF_IRQ0 * 8U) &
	       0xffffffffULL) | (con << 32);
	*a3 = (read_icc_hppir0_el1() & 0xffffffffULL) | (rch << 32);
	return (uint64_t)mmio_read_32(MT_GIC_BASE + GICD_CTLR) |
	       ((read_icc_igrpen0_el1() & 0xffULL) << 32) |
	       ((read_scr_el3() & 0xfULL) << 40) |
	       ((read_icc_pmr_el1() & 0xffULL) << 48);
}

/* software-pend INTID 198 to test FIQ delivery; the handler then finds
 * RCHNUM empty (counted in empty) or serves a real request */
static uint64_t pccif_selftest(uint64_t on)
{
	unsigned int pos = plat_my_core_pos();

	if ((want_armed == 0U) || (cfg_ok == 0U)) {
		return PCCIF_ERR_STATE;
	}
	if (on == 0U) {
		gicv3_clear_interrupt_pending(PCCIF_IRQ0, pos);
		return 0U;
	}
	if (!ccif1_clock_on() || (armed == 0U)) {
		return PCCIF_ERR_GATED;
	}
	empty_run = 0U;
	gicv3_set_interrupt_pending(PCCIF_IRQ0, pos);
	return 0U;
}

static uint64_t pccif_route(uint64_t to_me)
{
	uint32_t ids[2] = { PCCIF_IRQ0, PCCIF_IRQ1 };
	uint32_t was = armed, i;

	if (cfg_ok == 0U) {
		return PCCIF_ERR_STATE;
	}
	if (was != 0U) {
		pccif_set_enabled(0U);
	}
	for (i = 0U; i < 2U; i++) {
		uintptr_t irouter = MT_GIC_BASE + GICD_IROUTER + (uintptr_t)ids[i] * 8U;
		u_register_t mpidr = read_mpidr_el1();

		if (to_me == 0U) {
			mmio_write_64(irouter, 1ULL << IROUTER_IRM_SHIFT);
		} else {
			mmio_write_64(irouter, (mpidr & 0xffffffULL) |
				      (((mpidr >> 32) & 0xffULL) << 32));
		}
	}
	dsb();
	route_any = ((mmio_read_64(MT_GIC_BASE + GICD_IROUTER +
				   (uintptr_t)PCCIF_IRQ0 * 8U) >> IROUTER_IRM_SHIFT) & 1U);
	if (was != 0U) {
		pccif_set_enabled(1U);
	}
	return 0U;
}

void mt6768_sip_unknown(uint32_t smc_fid)
{
	cnt_unk_sip++;
	last_unk_fid = smc_fid;
}

uintptr_t mt6768_ccci_sip_handler(uint64_t x1, uint64_t x2, uint64_t x3,
				  uint64_t x4, void *handle)
{
	uint64_t ret = SMC_UNK, a1 = 0U, a2 = 0U, a3 = 0U;
	const struct pccif_hist *h;

	(void)x4;
	spin_lock(&pccif_lock);
	switch (x1) {
	case CCCI_SUB_CCIF_CLK_REQUEST:
	case CCCI_SUB_CCIF_CLK_RELEASE:
		/* stock has no 0x505 at all; these only bracket the boot */
		ret = 0U;
		break;
	case CCCI_SUB_PCCIF_CTRL:
		ret = 0U;
		switch (x2) {
		case PCCIF_OP_STATUS:
			a1 = ((uint64_t)PCCIF_MAGIC << 32) |
			     (want_armed & 1U) | ((armed & 1U) << 1) |
			     ((cfg_ok & 1U) << 2) | ((route_any & 1U) << 3) |
			     ((uint32_t)ccif1_clock_on() << 4) |
			     ((storm_latched & 1U) << 5) |
			     ((amms.seq & 0xffU) << 8) |
			     ((amms.drdi_freed & 1U) << 16) |
			     ((hist_n & 0xffU) << 24);
			a2 = ((uint64_t)cnt_irq0 << 32) | cnt_req;
			h = (hist_n != 0U) ? &hist[(hist_n - 1U) % PCCIF_HIST_N] : NULL;
			a3 = (h != NULL) ? (((uint64_t)h->req[0] << 32) | h->rep[0]) : 0U;
			break;
		case PCCIF_OP_ARM:
			/* the poll path needs no GIC: want is set either way */
			want_armed = 1U;
			storm_latched = 0U;
			if ((cfg_ok == 0U) || !pccif_groups_ok()) {
				cfg_ok = 0U;
				ret = PCCIF_ERR_CFG;	/* FIQ path off, poll only */
			}
			break;
		case PCCIF_OP_DISARM:
			want_armed = 0U;
			if (armed != 0U) {
				pccif_set_enabled(0U);
			}
			break;
		case PCCIF_OP_HIST:
			if ((x3 < PCCIF_HIST_N) && (x3 < hist_n)) {
				h = &hist[(hist_n - 1U - (uint32_t)x3) % PCCIF_HIST_N];
				a1 = ((uint64_t)h->req[1] << 32) | h->req[0];
				a2 = ((uint64_t)h->req[3] << 32) | h->req[2];
				a3 = ((uint64_t)h->rep[1] << 32) | h->rep[0];
				ret = ((uint64_t)h->busy << 32) | ((h->line & 0x7fU) << 24) |
				      ((h->src & 0xffU) << 16) | (h->rch & 0xffffU);
			} else {
				ret = SMC_UNK;
			}
			break;
		case PCCIF_OP_COUNTERS:
			a1 = ((uint64_t)cnt_empty << 32) | cnt_irq1;
			a2 = ((uint64_t)(cnt_arm & 0xffffU) << 48) |
			     ((uint64_t)(cnt_other & 0xffffU) << 32) |
			     ((cnt_storm & 0xffffU) << 16) | (cnt_gated & 0xffffU);
			a3 = ((uint64_t)last_unk_fid << 32) | cnt_unk_sip;
			ret = last_empty_rch;
			break;
		case PCCIF_OP_POLL:
			ret = pccif_poll(&a1);
			a2 = cnt_req_poll;
			a3 = cnt_req;
			break;
		case PCCIF_OP_GICDIAG:
			ret = pccif_gicdiag(&a1, &a2, &a3);
			break;
		case PCCIF_OP_SELFTEST:
			ret = pccif_selftest(x3);
			break;
		case PCCIF_OP_ROUTE:
			ret = pccif_route(x3);
			a1 = route_any;
			break;
		case PCCIF_OP_COUNTERS2:
			a1 = cnt_poll;
			a2 = cnt_req_poll;
			a3 = cnt_req_fiq;
			break;
		default:
			ret = SMC_UNK;
			break;
		}
		break;
	default:
		/* everything else: what the stub in ccci_compat_stubs answers */
		ret = SMC_UNK;
		break;
	}
	pccif_try_arm();
	spin_unlock(&pccif_lock);

	SMC_RET4(handle, ret, a1, a2, a3);
}
