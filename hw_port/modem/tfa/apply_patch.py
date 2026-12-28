#!/usr/bin/env python3
# Makes the modem EMI MPU change in a copy of the mt6768-mainline TF-A tree.
# usage: apply_patch.py <tfa tree>   (edits three files in place; fails if the tree is not the expected one)
import sys
root = sys.argv[1] + "/plat/mediatek/mt6768/"

def edit(path, old, new):
    s = open(root + path).read()
    if s.count(old) != 1:
        sys.exit("unexpected source in %s: anchor found %d times" % (path, s.count(old)))
    open(root + path, "w").write(s.replace(old, new))

# 1. emi_mpu.c: the fixed regions and the init function
edit("drivers/emi_mpu/emi_mpu.c", '''static spinlock_t emi_mpu_lock;
''', '''static spinlock_t emi_mpu_lock;

/*
 * Fixed regions that keep the modem (MD1) out of the AP's memory, written
 * once at boot.
 *
 * On this SoC memory that no region covers is open to every bus master, so a
 * running modem could reach any DRAM its address remap points at. The stock
 * boot loader set regions for the modem at every boot; here BL31 does it, so
 * that it does not depend on the kernel.
 *
 * Three regions cover all DRAM except the two blocks the kernel reserves for
 * the modem (its own memory at 0xae000000, 128 MiB, and the memory it shares
 * with the AP at 0x76000000, 64 MiB). In them MD1 (D1) and MD_HW (D7) are
 * forbidden; every other domain keeps "no protection", which is what it has
 * without a region, so nothing that works today changes. The two blocks stay
 * uncovered: open to the modem and, as today, to everybody else.
 *
 * The three regions do not overlap each other. They do overlap the inherited
 * region 8 and the two connectivity pools (26, 29), which have lower numbers
 * and keep their effect; for D1 and D7 the result is "forbidden" whichever
 * region the hardware prefers.
 *
 * Nothing else writes these regions: the SiP call only accepts 26 and 29, the
 * device APC gives the non-secure AP read-only access to the MPU and the modem
 * none. So the hardware lock bit (31) is left clear, as the SiP handler does:
 * it would add no protection, and whether it survives a watchdog reset on
 * this SoC is not known.
 *
 * The addresses must match the kernel's reserved-memory nodes.
 */
#define EMI_MPU_DRAM_END	ULL(0x140000000)	/* 4 GiB of DRAM */
#define EMI_MPU_MD_BLOCK_START	ULL(0xae000000)
#define EMI_MPU_MD_BLOCK_END	ULL(0xb6000000)
#define EMI_MPU_MD_SHARE_START	ULL(0x76000000)
#define EMI_MPU_MD_SHARE_END	ULL(0x7a000000)

/* D1, D7: forbidden; all others: no protection */
#define EMI_MPU_NOMD_APC0	U(0x00a00028)
#define EMI_MPU_NOMD_APC1	U(0x00000000)

struct emi_mpu_fixed {
	uint32_t region;
	uint64_t start;
	uint64_t end;		/* exclusive */
};

static const struct emi_mpu_fixed emi_mpu_fixed[] = {
	{ 28U, EMI_MPU_DRAM_BASE, EMI_MPU_MD_SHARE_START },
	{ 30U, EMI_MPU_MD_SHARE_END, EMI_MPU_MD_BLOCK_START },
	{ 31U, EMI_MPU_MD_BLOCK_END, EMI_MPU_DRAM_END },
};

void mt6768_emi_mpu_init(void)
{
	uint32_t done = 0U;
	size_t i;

	for (i = 0U; i < ARRAY_SIZE(emi_mpu_fixed); i++) {
		const struct emi_mpu_fixed *f = &emi_mpu_fixed[i];
		uint32_t sa = (uint32_t)((f->start - EMI_MPU_DRAM_BASE) >>
					 EMI_MPU_ALIGN_BITS);
		uint32_t ea = (uint32_t)((f->end - EMI_MPU_DRAM_BASE) >>
					 EMI_MPU_ALIGN_BITS) - 1U;

		mmio_write_32(EMI_MPU_SA(f->region), sa);
		mmio_write_32(EMI_MPU_EA(f->region), ea);
		mmio_write_32(EMI_MPU_APC(f->region, 1), EMI_MPU_NOMD_APC1);
		mmio_write_32(EMI_MPU_APC(f->region, 0),
			      EMI_MPU_NOMD_APC0);
		/* Never stop the boot here: report, the kernel checks by reading. */
		if ((mmio_read_32(EMI_MPU_SA(f->region)) != sa) ||
		    (mmio_read_32(EMI_MPU_EA(f->region)) != ea) ||
		    (mmio_read_32(EMI_MPU_APC(f->region, 1)) !=
		     EMI_MPU_NOMD_APC1) ||
		    ((mmio_read_32(EMI_MPU_APC(f->region, 0)) &
		      ~EMI_MPU_LOCK) != EMI_MPU_NOMD_APC0)) {
			ERROR("EMI MPU: modem region %u readback failed\\n",
			      f->region);
			continue;
		}
		done++;
	}
	NOTICE("EMI MPU: %u of %u modem regions set\\n", done,
	       (uint32_t)ARRAY_SIZE(emi_mpu_fixed));
}
''')

# 2. emi_mpu.h: the prototype
edit("drivers/emi_mpu/emi_mpu.h", '''#endif /* EMI_MPU_H */''', '''void mt6768_emi_mpu_init(void);

#endif /* EMI_MPU_H */''')

# 3. bl31_plat_setup.c: call it once, last
edit("bl31_plat_setup.c", '''#include <devapc.h>
''', '''#include <devapc.h>
#include <emi_mpu.h>
''')
edit("bl31_plat_setup.c", '''	sspm_disable();
	devapc_init();
}''', '''	sspm_disable();
	devapc_init();
	mt6768_emi_mpu_init();
}''')
print("patched")
