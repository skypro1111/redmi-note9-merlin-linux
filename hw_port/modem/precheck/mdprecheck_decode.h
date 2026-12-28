/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Decoding of raw EMI MPU region registers. Plain C with no kernel
 * dependency, so the same code is built into the module and into the host
 * test (tests/decode_test.c), which checks it against the stock LK log.
 *
 * Layout (TF-A plat/mediatek/mt6768/drivers/emi_mpu/emi_mpu.c:26-41):
 *   SA, EA   64 KiB units, relative to the DRAM base 0x40000000;
 *            the region is [base + SA*64K, base + (EA+1)*64K - 1]
 *   APC0     domains 0..7, three bits each, bit 31 = lock
 *   APC1     domains 8..15, three bits each
 * Permission codes (vendor emi/submodule/mpu_v1.h:23-29):
 *   0 no protection, 1 secure RW only, 2 secure RW + non-secure R,
 *   3 secure RW + non-secure W, 4 secure R + non-secure R, 5 forbidden,
 *   6 secure R + non-secure RW
 */
#ifndef MDPRECHECK_DECODE_H
#define MDPRECHECK_DECODE_H

#define MDP_DRAM_BASE		0x40000000ULL
#define MDP_ALIGN_BITS		16
#define MDP_REGIONS		32
#define MDP_GROUPS		2
#define MDP_DOMAINS		16
#define MDP_LOCK_BIT		0x80000000U

static inline unsigned long long mdp_region_start(unsigned int sa)
{
	return MDP_DRAM_BASE + ((unsigned long long)sa << MDP_ALIGN_BITS);
}

static inline unsigned long long mdp_region_end(unsigned int ea)
{
	return MDP_DRAM_BASE +
	       (((unsigned long long)ea + 1ULL) << MDP_ALIGN_BITS) - 1ULL;
}

static inline unsigned int mdp_domain_perm(unsigned int apc0,
					   unsigned int apc1,
					   unsigned int domain)
{
	unsigned int word = (domain < 8) ? apc0 : apc1;

	return (word >> (3 * (domain & 7))) & 7U;
}

static inline unsigned int mdp_region_locked(unsigned int apc0)
{
	return (apc0 & MDP_LOCK_BIT) ? 1U : 0U;
}

/*
 * Writes "p0-p1-...-p15" (31 characters and a NUL) into buf, the same form
 * stock LK prints ("A:<13>[0~15]4-4-5-...").
 */
static inline void mdp_domain_string(unsigned int apc0, unsigned int apc1,
				     char buf[32])
{
	unsigned int d;

	for (d = 0; d < MDP_DOMAINS; d++) {
		buf[2 * d] = (char)('0' + mdp_domain_perm(apc0, apc1, d));
		buf[2 * d + 1] = (d == MDP_DOMAINS - 1) ? '\0' : '-';
	}
}

#endif /* MDPRECHECK_DECODE_H */
