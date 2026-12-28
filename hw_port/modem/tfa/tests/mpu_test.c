// Host test of the TF-A EMI MPU driver (the real source file, compiled here
// against a register model). Built twice: with the unchanged file and with
// the patched one (-DPATCHED). Nothing here touches hardware.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int t_errors, t_notices, t_lock_depth; char t_last[256];

#define NREG 0x400
static uint32_t reg[NREG];
enum { LOCK_STICKY, LOCK_NONE, LOCK_RAZ };	/* what bit 31 of APC0 does */
static int lock_mode = LOCK_STICKY;
static uintptr_t dead[8]; static int ndead;	/* writes that do not stick */
struct wr { uintptr_t a; uint32_t v; };
static struct wr wlog[256]; static int nw;
static int bad_access;

#define BASE 0x10226000U
static int idx(uintptr_t a) {
	if (a < BASE || a >= BASE + 0x1000 || (a & 3)) { bad_access++; return 0; }
	return (int)((a - BASE) / 4);
}
#define R_SA(r)   (BASE + 0x100 + 4 * (r))
#define R_EA(r)   (BASE + 0x200 + 4 * (r))
#define R_APC(r, g) (BASE + 0x300 + 4 * (r) + 0x100 * (g))
uint32_t mmio_read_32(uintptr_t a) {
	uint32_t v = reg[idx(a)];
	if (lock_mode == LOCK_RAZ && a >= R_APC(0, 0) && a < R_APC(32, 0)) v &= 0x7fffffffU;
	return v;
}
void mmio_write_32(uintptr_t a, uint32_t v) {
	int i, r = -1;
	if (nw < 256) { wlog[nw].a = a; wlog[nw].v = v; } nw++;
	for (i = 0; i < ndead; i++) if (dead[i] == a) return;
	if (a >= R_SA(0) && a < R_SA(32)) r = (a - R_SA(0)) / 4;
	else if (a >= R_EA(0) && a < R_EA(32)) r = (a - R_EA(0)) / 4;
	else if (a >= R_APC(0, 0) && a < R_APC(32, 0)) r = (a - R_APC(0, 0)) / 4;
	else if (a >= R_APC(0, 1) && a < R_APC(32, 1)) r = (a - R_APC(0, 1)) / 4;
	if (lock_mode == LOCK_STICKY && r >= 0 && (reg[idx(R_APC(r, 0))] & 0x80000000U)) return;
	reg[idx(a)] = v;
}

#include "emi_mpu.c"	/* the driver under test (-I picks base or patched) */

/* --- the checker's own idea of the rules, written without the driver's macros --- */
enum { LOW_WINS, HIGH_WINS, LOW_WINS_UNUSED_COUNT };
#define NBLK 0x10000	/* 64 KiB blocks in 0x40000000..0x13fffffff */
static int region_perm(int r, int dom) {
	uint32_t w = reg[idx(R_APC(r, dom / 8))];
	return (w >> (3 * (dom % 8))) & 7;
}
static int eff_perm(int order, int dom, uint32_t blk) {
	int r, best = -1;
	for (r = 0; r < 32; r++) {
		uint32_t sa = reg[idx(R_SA(r))], ea = reg[idx(R_EA(r))];
		bool used = ((reg[idx(R_APC(r, 0))] & 0x7fffffffU) | reg[idx(R_APC(r, 1))]) != 0;
		if (blk < sa || blk > ea) continue;
		if (!used && order != LOW_WINS_UNUSED_COUNT) continue;
		if (best < 0 || order == HIGH_WINS) best = r;
	}
	return best < 0 ? 0 : region_perm(best, dom);
}
static bool in_holes(uint32_t blk) {	/* the kernel's two reserved blocks (stage_a/mdresv.dtso) */
	uint64_t a = 0x40000000ULL + ((uint64_t)blk << 16);
	return (a >= 0xae000000ULL && a < 0xb6000000ULL) || (a >= 0x76000000ULL && a < 0x7a000000ULL);
}
static int fails, passes;
static void check(const char *name, bool ok, const char *detail) {
	printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", name, detail[0] ? ": " : "", detail);
	if (ok) passes++; else fails++;
}
static void baseline(void) {	/* what BL31 finds: precheck/test_runs/mdprecheck-1797032393p6467.txt, r=8; 26 and 29 are set later by the WiFi shim */
	memset(reg, 0, sizeof(reg)); nw = 0; ndead = 0; t_errors = t_notices = 0; bad_access = 0; t_last[0] = 0;
	reg[idx(R_SA(8))] = 0x3ff0; reg[idx(R_EA(8))] = 0x3ffb;
	reg[idx(R_APC(8, 0))] = 0x00b6db6d; reg[idx(R_APC(8, 1))] = 0x00b6db69;
	memset(emi_mpu_pools, 0, sizeof(emi_mpu_pools));
	emi_mpu_pools[0].region = 26; emi_mpu_pools[0].size = 0x400000;
	emi_mpu_pools[1].region = 29; emi_mpu_pools[1].size = 0x410000;
}
#ifdef PATCHED
#define INIT() mt6768_emi_mpu_init()
#else
#define INIT() do { } while (0)
#endif
/* the WiFi shim's calls, /src/port/shim/port_emimpu.c:115-126 */
static long shim_set(uint32_t region, uint64_t base, uint64_t size) {
	uint32_t first = base >> 16, last = (base + size - 1) >> 16, apc0 = 0x00b6da28;
	long r = (long)mt6768_emi_mpu_sip_handler(0, region << 24 | first, 1U << 24 | last, 0x00b6db6d);
	if (r) return r;
	if (region == 29) apc0 |= 0x80000000U;
	return (long)mt6768_emi_mpu_sip_handler(0, region << 24 | first, last, apc0);
}
static void dump_state(const char *tag) {
	int r;
	for (r = 0; r < 32; r++) if (reg[idx(R_SA(r))] | reg[idx(R_EA(r))] | reg[idx(R_APC(r, 0))] | reg[idx(R_APC(r, 1))])
		printf("STATE %s r=%d sa=0x%08x ea=0x%08x apc0=0x%08x apc1=0x%08x\n", tag, r,
		       reg[idx(R_SA(r))], reg[idx(R_EA(r))], reg[idx(R_APC(r, 0))], reg[idx(R_APC(r, 1))]);
}
static uint8_t before[3][16][NBLK];
static void snap(void) { for (int o = 0; o < 3; o++) for (int d = 0; d < 16; d++) for (uint32_t b = 0; b < NBLK; b++) before[o][d][b] = eff_perm(o, d, b); }

/* the map after init (and after the shim): modem confined, nobody else loses anything */
static void check_map(const char *tag) {
	static const char *on[] = { "lower-number-wins", "higher-number-wins", "lower-wins-unused-count" };
	char name[128], det[160];
	for (int o = 0; o < 3; o++) {
		long md_leak = 0, md_hole_closed = 0, lost = 0, changed = 0; uint32_t first_leak = 0, first_lost = 0; int lost_dom = -1;
		for (uint32_t b = 0; b < NBLK; b++) for (int d = 0; d < 16; d++) {
			int p = eff_perm(o, d, b), q = before[o][d][b];
			if (d == 1 || d == 7) {
				if (!in_holes(b) && p != 5) { if (!md_leak) first_leak = b; md_leak++; }
				if (in_holes(b) && p != 0) md_hole_closed++;
			} else {
				if (p != q) changed++;
				if (p != q && p != 0) { if (!lost) { first_lost = b; lost_dom = d; } lost++; }	/* any change that is not "to no protection" */
			}
		}
#ifdef PATCHED
		snprintf(name, sizeof(name), "%s %s: modem domains 1 and 7 forbidden outside the two blocks", tag, on[o]);
		snprintf(det, sizeof(det), "%ld block-domains reachable, first block 0x%x", md_leak, first_leak);
		if (o == LOW_WINS_UNUSED_COUNT)	/* known residual: the unused regions sit on block 0 */
			check(name, md_leak == 2 && first_leak == 0, md_leak ? "only block 0 (0x40000000-0x4000ffff), as on stock" : "");
		else check(name, md_leak == 0, md_leak ? det : "");
		snprintf(name, sizeof(name), "%s %s: the two blocks stay open to the modem", tag, on[o]);
		check(name, md_hole_closed == 0, "");
#endif
		snprintf(name, sizeof(name), "%s %s: no other domain is restricted more than before", tag, on[o]);
		snprintf(det, sizeof(det), "%ld, first block 0x%x domain %d", lost, first_lost, lost_dom);
		check(name, lost == 0, lost ? det : "");
		printf("INFO %s %s: block-domains (not modem) whose permission changed at all: %ld\n", tag, on[o], changed);
	}
}

int main(void) {
	char det[200]; long r1, r2;
	/* 1. init on the phone's state */
	for (lock_mode = LOCK_STICKY; lock_mode <= LOCK_RAZ; lock_mode++) {
		const char *ln = lock_mode == LOCK_STICKY ? "lock-works" : lock_mode == LOCK_NONE ? "lock-bit-plain" : "lock-bit-reads-0";
		char tag[64];
		baseline(); snap(); INIT();
#ifdef PATCHED
		static const struct wr want[] = {
			{ R_SA(28), 0x0000 }, { R_EA(28), 0x35ff }, { R_APC(28, 1), 0 }, { R_APC(28, 0), 0x00a00028 },
			{ R_SA(30), 0x3a00 }, { R_EA(30), 0x6dff }, { R_APC(30, 1), 0 }, { R_APC(30, 0), 0x00a00028 },
			{ R_SA(31), 0x7600 }, { R_EA(31), 0xffff }, { R_APC(31, 1), 0 }, { R_APC(31, 0), 0x00a00028 },
		};
		bool same = nw == 12; for (int i = 0; same && i < 12; i++) same = wlog[i].a == want[i].a && wlog[i].v == want[i].v;
		snprintf(tag, sizeof(tag), "init %s", ln);
		snprintf(det, sizeof(det), "%d writes", nw);
		check(tag, same && t_errors == 0 && t_notices == 1 && !strcmp(t_last, "EMI MPU: 3 of 3 modem regions set\n") && !bad_access, det);
		if (lock_mode == LOCK_STICKY) { for (int i = 0; i < nw; i++) printf("WRITE %02d addr=0x%08lx val=0x%08x\n", i + 1, (unsigned long)wlog[i].a, wlog[i].v); dump_state("after-init"); }
#else
		snprintf(tag, sizeof(tag), "boot %s", ln);
		check(tag, nw == 0, "unchanged driver writes nothing at boot");
#endif
		snprintf(tag, sizeof(tag), "map-after-init %s", ln); check_map(tag);
		/* 2. the WiFi shim's two regions, same addresses as on the phone */
		nw = 0;
		r1 = shim_set(26, 0xbe000000ULL, 0x400000); r2 = shim_set(29, 0xbf000000ULL, 0x410000);
		snprintf(tag, sizeof(tag), "wifi-sip %s", ln);
		snprintf(det, sizeof(det), "rc %ld %ld, %d writes", r1, r2, nw);
		check(tag, r1 == 0 && r2 == 0 && nw == 12 &&
		      reg[idx(R_SA(26))] == 0x7e00 && reg[idx(R_EA(26))] == 0x7e3f && reg[idx(R_APC(26, 0))] == 0x00b6da28 && reg[idx(R_APC(26, 1))] == 0x00b6db6d &&
		      reg[idx(R_SA(29))] == 0x7f00 && reg[idx(R_EA(29))] == 0x7f40 && reg[idx(R_APC(29, 0))] == 0x00b6da28 && reg[idx(R_APC(29, 1))] == 0x00b6db6d, det);
		if (lock_mode == LOCK_STICKY) dump_state("after-wifi");
		/* WiFi's masters (AP 0, CONN 2) reach the pools under every order */
		bool open = true;
		for (int o = 0; o < 3; o++) for (uint32_t b = 0x7e00; b <= 0x7f40; b++) { if (b > 0x7e3f && b < 0x7f00) continue; if (eff_perm(o, 0, b) || eff_perm(o, 2, b)) open = false; }
		snprintf(tag, sizeof(tag), "wifi-pools-open-for-AP-and-CONN %s", ln); check(tag, open, "");
#ifdef PATCHED
		bool closed = true;
		for (int o = 0; o < 3; o++) for (uint32_t b = 0x7e00; b <= 0x7f40; b++) { if (b > 0x7e3f && b < 0x7f00) continue; if (eff_perm(o, 1, b) != 5 || eff_perm(o, 7, b) != 5) closed = false; }
		snprintf(tag, sizeof(tag), "wifi-pools-closed-for-modem %s", ln); check(tag, closed, "");
		/* 3. the SiP call cannot touch the new regions */
		uint32_t s28 = reg[idx(R_SA(28))], a31 = reg[idx(R_APC(31, 0))]; nw = 0; long rc = 0; int denied = 0;
		for (int r = 0; r < 32; r++) { if (r == 26 || r == 29) continue;
			rc = (long)mt6768_emi_mpu_sip_handler(0, (uint32_t)r << 24 | 0x4000, 1U << 24 | 0x403f, 0); if (rc == MTK_SIP_E_PERMISSION_DENY) denied++;
			rc = (long)mt6768_emi_mpu_sip_handler(0, (uint32_t)r << 24 | 0x4000, 0x403f, 0); if (rc == MTK_SIP_E_PERMISSION_DENY) denied++; }
		snprintf(tag, sizeof(tag), "sip-cannot-change-other-regions %s", ln);
		check(tag, denied == 60 && nw == 0 && reg[idx(R_SA(28))] == s28 && reg[idx(R_APC(31, 0))] == a31, "");
		/* 4. the read call shows them (what the kernel driver will check) */
		snprintf(tag, sizeof(tag), "sip-read-shows-regions %s", ln);
		check(tag, mt6768_emi_mpu_sip_handler(2, 0, 31, 0) == 0x7600 && mt6768_emi_mpu_sip_handler(2, 1, 31, 0) == 0xffff &&
		      (mt6768_emi_mpu_sip_handler(2, 2, 31, 0) & 0x7fffffff) == 0x00a00028 && mt6768_emi_mpu_sip_handler(2, 2, 31, 1) == 0 &&
		      mt6768_emi_mpu_sip_handler(2, 0, 30, 0) == 0x3a00 && mt6768_emi_mpu_sip_handler(2, 1, 28, 0) == 0x35ff, "");
		/* 5. a second pass over a state that already holds the values (reset that keeps the registers) */
		nw = 0; t_errors = t_notices = 0; INIT();
		snprintf(tag, sizeof(tag), "init-again-same-values %s", ln);
		check(tag, t_errors == 0 && !strcmp(t_last, "EMI MPU: 3 of 3 modem regions set\n"), "");
#endif
	}
#ifdef PATCHED
	/* 6. faults: nothing here may stop the boot; the result must say what failed */
	lock_mode = LOCK_STICKY;
	static const uintptr_t dd[] = { R_SA(28), R_EA(30), R_APC(31, 1), R_APC(31, 0), R_APC(28, 0) };
	for (unsigned i = 0; i < 5; i++) {
		baseline(); dead[0] = dd[i]; ndead = 1; INIT();
		bool zero_ok = dd[i] == R_SA(28) || dd[i] == R_APC(31, 1);	/* a dead register that already reads the wanted value 0 is not a fault */
		snprintf(det, sizeof(det), "dead register 0x%08lx: errors %d, message %s", (unsigned long)dd[i], t_errors, t_last);
		det[strcspn(det, "\n")] = 0;
		check("init-with-dead-register", zero_ok ? t_errors == 0 : (t_errors == 1 && !strcmp(t_last, "EMI MPU: 2 of 3 modem regions set\n")) && nw == 12, det);
	}
	/* regions found locked with other values (an older layout that survived a reset) */
	baseline(); reg[idx(R_SA(31))] = 0x7000; reg[idx(R_EA(31))] = 0xffff; reg[idx(R_APC(31, 0))] = 0x80a00028; INIT();
	check("init-over-locked-region-with-other-values", t_errors == 1 && !strcmp(t_last, "EMI MPU: 2 of 3 modem regions set\n") && reg[idx(R_SA(31))] == 0x7000, "reported, boot goes on");
	/* WiFi after such a fault still works */
	r1 = shim_set(26, 0xbe000000ULL, 0x400000); r2 = shim_set(29, 0xbf000000ULL, 0x410000);
	check("wifi-sip-after-init-fault", r1 == 0 && r2 == 0, "");
#endif
	/* pools at every address the SiP call could be asked for: run_tests.sh compares these lines between the unchanged and the patched driver */
	lock_mode = LOCK_STICKY;
	for (uint64_t a = 0x40000000ULL; a + 0x1000000 <= 0xc0000000ULL; a += 0x1000000) {
		baseline(); INIT(); r1 = shim_set(26, a, 0x400000);
		baseline(); INIT(); r2 = shim_set(29, a, 0x410000);
		printf("POOL addr=0x%09llx r26=%ld r29=%ld\n", (unsigned long long)a, r1, r2);
	}
	check("no-access-outside-the-MPU-block", bad_access == 0 && t_lock_depth == 0, "");
	printf("%s (%d passed, %d failed)\n", fails ? "TFA MPU TESTS: FAILED" : "TFA MPU TESTS: ALL PASS", passes, fails);
	return fails ? 1 : 0;
}
