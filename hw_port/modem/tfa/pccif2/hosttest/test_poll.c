/*
 * Host test of the v2 SMC paths of mt_pccif.c (the real file, stub headers):
 * POLL serves the run-11b INIT request exactly like the FIQ path would (ack,
 * reply in SRAM, TCHNUM 0), refuses before ARM and while the clock is gated,
 * does nothing on an empty RCHNUM; SELFTEST pends 198 only when armed; ROUTE
 * rewrites IROUTER; GICDIAG packs the fields as the kernel decodes them.
 */
#include <stdio.h>
#include <string.h>
#include "mt_pccif.h"
#include "tfa_stub.h"

#define N 64
static uintptr_t ka[N]; static uint64_t kv[N]; static int kn;
static int n_tch, n_ack; static uint32_t last_ack;
static uint64_t *slot(uintptr_t a) { int i; for (i = 0; i < kn; i++) if (ka[i] == a) return &kv[i]; ka[kn] = a; kv[kn] = 0; return &kv[kn++]; }
uint32_t mmio_read_32(uintptr_t a) { return (uint32_t)*slot(a); }
uint64_t mmio_read_64(uintptr_t a) { return *slot(a); }
uint8_t mmio_read_8(uintptr_t a) { return (uint8_t)*slot(a); }
void mmio_write_32(uintptr_t a, uint32_t v) {
	if (a == 0x1020b014UL) { n_ack++; last_ack = v; *slot(0x1020b010UL) &= ~v; return; }
	if (a == 0x1020b00cUL) n_tch++;
	*slot(a) = v; }
void mmio_write_64(uintptr_t a, uint64_t v) { *slot(a) = v; }
void mmio_setbits_32(uintptr_t a, uint32_t v) { *slot(a) |= v; }
void mmio_clrbits_32(uintptr_t a, uint32_t v) { *slot(a) &= ~(uint64_t)v; }
static unsigned grp[2] = { 0, 0 }, en[2], pend[2];
static interrupt_type_handler_t fiq; static uint32_t ack_id = 1023;
int32_t register_interrupt_type_handler(uint32_t t, interrupt_type_handler_t h, uint32_t f) { (void)t; (void)f; fiq = h; return 0; }
unsigned int plat_my_core_pos(void) { return 0; }
uint32_t plat_ic_acknowledge_interrupt(void) { return ack_id; }
void plat_ic_end_of_interrupt(uint32_t id) { (void)id; }
void gicv3_enable_interrupt(unsigned id, unsigned p) { (void)p; en[id - 198] = 1; }
void gicv3_disable_interrupt(unsigned id, unsigned p) { (void)p; en[id - 198] = 0; }
void gicv3_set_interrupt_group(unsigned id, unsigned p, unsigned g) { (void)p; grp[id - 198] = g; }
unsigned gicv3_get_interrupt_group(unsigned id, unsigned p) { (void)p; return grp[id - 198]; }
void gicv3_set_interrupt_priority(unsigned id, unsigned p, unsigned x) { (void)id; (void)p; (void)x; }
void gicv3_clear_interrupt_pending(unsigned id, unsigned p) { (void)p; pend[id - 198] = 0; }
void gicv3_set_interrupt_pending(unsigned id, unsigned p) { (void)p; pend[id - 198] = 1; }
u_register_t read_mpidr_el1(void) { return 0x81000300ULL; }
u_register_t read_scr_el3(void) { return 0x735; }
u_register_t read_icc_hppir0_el1(void) { return 1023; }
u_register_t read_icc_igrpen0_el1(void) { return 1; }
u_register_t read_icc_pmr_el1(void) { return 0xf0; }

static struct smc_ret r;
static void smc(uint64_t x1, uint64_t x2, uint64_t x3) { mt6768_ccci_sip_handler(x1, x2, x3, 0, &r); }
static int bad;
#define CHECK(c, m) do { if (c) printf("ok   %s\n", m); else { printf("FAIL %s\n", m); bad++; } } while (0)

int main(void)
{
	uint32_t init[4] = { 0x00300101, 0x1a400001, 0x00000002, 0x63156b44 };	/* run 11b pcd */
	int i;

	mt6768_pccif_init();
	CHECK(grp[0] == INTR_GROUP0 && grp[1] == INTR_GROUP0 && !en[0] && !en[1], "init: both Group 0, disabled");
	CHECK((*slot(0x0c000000UL) & 0x81) == 0x81 && fiq != NULL, "init: GICD_CTLR EnableGrp0 + E1NWF set (the run-12 cause), FIQ handler registered");
	*slot(0x10001094UL) = 0;			/* CCIF1_AP clock on */
	*slot(0x1020b010UL) = 1;			/* RCHNUM bit 0: request */
	for (i = 0; i < 4; i++) *slot(0x1020b100UL + 4 * i) = init[i];

	smc(0x100, PCCIF_OP_POLL, 0);
	CHECK(r.r[0] == PCCIF_ERR_STATE && n_ack == 0, "poll before ARM refused, nothing touched");
	smc(0x100, PCCIF_OP_SELFTEST, 1);
	CHECK(r.r[0] == PCCIF_ERR_STATE && !pend[0], "selftest before ARM refused");
	smc(0x100, PCCIF_OP_ARM, 0);
	CHECK(r.r[0] == 0 && en[0] && en[1], "ARM with the clock on enables both");

	*slot(0x10001094UL) = BIT(12);			/* gated */
	smc(0x100, PCCIF_OP_POLL, 0);
	CHECK(r.r[0] == PCCIF_ERR_GATED && n_ack == 0 && n_tch == 0, "poll while gated: nothing read or written");
	*slot(0x10001094UL) = 0;

	*slot(0x0c000200UL + (198 / 32) * 4) = 1U << (198 % 32);	/* GICD_ISPENDR: line pending at the GIC */
	smc(0x100, PCCIF_OP_POLL, 0);
	*slot(0x0c000200UL + (198 / 32) * 4) = 0;
	CHECK(r.r[0] == 0 && r.r[1] == 1 && r.r[2] == 1 && r.r[3] == 1, "poll serves the INIT: a1 = rch 1, a2 = served by poll 1, a3 = requests 1");
	CHECK(n_ack == 1 && last_ack == 1 && n_tch == 1 && *slot(0x1020b00cUL) == 0, "ack bit 0 once, TCHNUM 0 written once");
	CHECK(*slot(0x1020b100UL) == 0x00010000 && *slot(0x1020b104UL) == 0x00020103, "reply in SRAM: status 0, seq 1 in byte 2, bytes 4..6 = 03 01 02");
	smc(0x100, PCCIF_OP_POLL, 0);
	CHECK(r.r[0] == 0 && r.r[1] == 0 && n_ack == 1 && n_tch == 1 && r.r[3] == 1, "second poll: RCHNUM empty, nothing done");
	smc(0x100, PCCIF_OP_HIST, 0);
	CHECK(((r.r[0] >> 16) & 0xff) == 2 && (r.r[0] & 0xffff) == 1 && (uint32_t)r.r[1] == init[0], "history: src = poll, rch 1, request word 0");
	CHECK(((r.r[0] >> 24) & 0x7f) == 0x42, "history: line state of 198 before the ack (b1 pending, b6 polarity)");
	smc(0x100, PCCIF_OP_COUNTERS2, 0);
	CHECK(r.r[1] >= 3 && r.r[2] == 1 && r.r[3] == 0, "counters2: polls, 1 served by poll, 0 by FIQ");

	*slot(0x1020b010UL) = 0x4;			/* channel 2: ack only */
	smc(0x100, PCCIF_OP_POLL, 0);
	CHECK(n_ack == 2 && last_ack == 0x4 && n_tch == 1, "channel 2: acked, no reply");

	smc(0x100, PCCIF_OP_SELFTEST, 1);
	CHECK(r.r[0] == 0 && pend[0], "selftest pends 198 when armed");
	smc(0x100, PCCIF_OP_SELFTEST, 0);
	CHECK(r.r[0] == 0 && !pend[0], "selftest 0 clears it");

	smc(0x100, PCCIF_OP_ROUTE, 1);
	CHECK(r.r[0] == 0 && *slot(0x0c000000UL + 0x6000 + 198 * 8) == 0x300ULL && r.r[1] == 0 && en[0], "route to me: IROUTER = own affinity, still enabled");
	smc(0x100, PCCIF_OP_ROUTE, 0);
	CHECK(*slot(0x0c000000UL + 0x6000 + 198 * 8) == 0x80000000ULL && r.r[1] == 1, "route 1-of-N back");

	*slot(0x0c000000UL) = 0x57;			/* GICD_CTLR */
	*slot(0x1020b000UL) = 1;			/* CON */
	*slot(0x1020b010UL) = 1;
	smc(0x100, PCCIF_OP_GICDIAG, 0);
	CHECK((uint32_t)r.r[0] == 0x57 && ((r.r[0] >> 32) & 0xff) == 1 && ((r.r[0] >> 40) & 0xf) == 5 && ((r.r[0] >> 48) & 0xff) == 0xf0,
	      "gicdiag a0: CTLR | IGRPEN0 << 32 | SCR[3:0] << 40 | PMR << 48");
	CHECK((r.r[2] >> 32) == 1 && (uint32_t)r.r[2] == 0x80000000U && (r.r[3] >> 32) == 1 && (uint32_t)r.r[3] == 1023,
	      "gicdiag a2: IROUTER | CON << 32; a3: HPPIR0 | RCHNUM << 32");
	CHECK(((r.r[1] >> 6) & 1) == 1, "gicdiag a1: SYSIRQ polarity bit of 198 set by init");

	/* storm: 64 FIQs with RCHNUM empty disable the SPIs; POLL must not re-enable them, ARM does */
	*slot(0x1020b010UL) = 0;
	for (i = 0; i < 64; i++) { ack_id = 198; fiq(0, 0, NULL, NULL); }
	ack_id = 1023;
	CHECK(!en[0] && !en[1], "storm trip after 64 empty FIQs: disabled");
	for (i = 0; i < 5; i++) smc(0x100, PCCIF_OP_POLL, 0);
	CHECK(!en[0] && r.r[0] == 0, "polls keep serving but do not re-enable after a storm");
	smc(0x100, PCCIF_OP_ARM, 0);
	CHECK(r.r[0] == 0 && en[0], "ARM clears the storm latch and re-enables");
	/* a FIQ with a real request goes through the same path */
	*slot(0x1020b010UL) = 1; *slot(0x1020b100UL) = 0x00000502;	/* cmd 2 QUERY_DRDI_STATUS, seq 5 */
	ack_id = 198; fiq(0, 0, NULL, NULL); ack_id = 1023;
	smc(0x100, PCCIF_OP_COUNTERS2, 0);
	CHECK(r.r[3] == 1 && *slot(0x1020b100UL) == 0x00050000, "FIQ path serves cmd 2: status 0, seq 5, counted as FIQ");
	smc(0x100, PCCIF_OP_DISARM, 0);
	smc(0x100, PCCIF_OP_POLL, 0);
	CHECK(r.r[0] == PCCIF_ERR_STATE && !en[0], "after DISARM: disabled, poll refused");
	/* GIC unusable: ARM reports it, SPIs stay off, poll still works */
	*slot(0x0c000000UL) = 0x56;	/* EnableGrp0 cleared */
	smc(0x100, PCCIF_OP_ARM, 0);
	CHECK(r.r[0] == PCCIF_ERR_CFG && !en[0], "ARM with Group 0 off: answers 2, SPIs stay off");
	*slot(0x1020b010UL) = 1;
	smc(0x100, PCCIF_OP_POLL, 0);
	CHECK(r.r[0] == 0 && r.r[1] == 1 && !en[0], "poll-only still serves");
	smc(0x100, PCCIF_OP_SELFTEST, 1);
	CHECK(r.r[0] == PCCIF_ERR_STATE && !pend[0], "no self test without a usable GIC config");
	smc(0x100, PCCIF_OP_DISARM, 0);
	smc(14, 0, 0);
	CHECK(r.r[0] == 0 && r.r[1] == 0, "sub 14 -> 0");
	smc(9, 0, 0);
	CHECK(r.r[0] == SMC_UNK && r.r[1] == 0 && r.r[2] == 0 && r.r[3] == 0, "other sub -> SMC_UNK, a1..a3 = 0");
	printf("RESULT poll_test=%s (%d failures)\n", bad ? "FAIL" : "PASS", bad);
	return bad != 0;
}
