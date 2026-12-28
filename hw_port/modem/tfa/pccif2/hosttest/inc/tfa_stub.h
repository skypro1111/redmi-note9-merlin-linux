/* host-test stand-ins for the TF-A APIs mt_pccif.c uses (fake MMIO, fake GIC) */
#ifndef TFA_STUB_H
#define TFA_STUB_H
#include <stdint.h>
#include <stddef.h>
typedef uint64_t u_register_t;
typedef struct { volatile uint32_t lock; } spinlock_t;
#define BIT(n) (1U << (n))
#define INFRACFG_AO_BASE 0x10001000UL
#define MT_GIC_BASE 0x0c000000UL
#define INT_POL_CTL0 0x0c53a650UL
#define GICD_CTLR 0x0000U
#define GICD_IGROUPR 0x0080U
#define GICD_ISENABLER 0x0100U
#define GICD_ISPENDR 0x0200U
#define GICD_ISACTIVER 0x0300U
#define GICD_IPRIORITYR 0x0400U
#define GICD_ICFGR 0x0c00U
#define GICD_IGRPMODR 0x0d00U
#define GICD_IROUTER 0x6000U
#define IROUTER_IRM_SHIFT 31
#define GIC_HIGHEST_SEC_PRIORITY 0x00U
#define INTR_GROUP0 2U
#define INTR_TYPE_EL3 2U
#define NON_SECURE 1U
#define SMC_UNK 0xffffffffffffffffULL
#define set_interrupt_rm_flag(f, s) ((f) |= (1U << (s)))
typedef uint64_t (*interrupt_type_handler_t)(uint32_t, uint32_t, void *, void *);
int32_t register_interrupt_type_handler(uint32_t type, interrupt_type_handler_t h, uint32_t flags);
uint32_t mmio_read_32(uintptr_t a);
uint64_t mmio_read_64(uintptr_t a);
uint8_t mmio_read_8(uintptr_t a);
void mmio_write_32(uintptr_t a, uint32_t v);
void mmio_write_64(uintptr_t a, uint64_t v);
void mmio_setbits_32(uintptr_t a, uint32_t v);
void mmio_clrbits_32(uintptr_t a, uint32_t v);
static inline void dsb(void) {}
static inline void spin_lock(spinlock_t *l) { l->lock = 1; }
static inline void spin_unlock(spinlock_t *l) { l->lock = 0; }
unsigned int plat_my_core_pos(void);
uint32_t plat_ic_acknowledge_interrupt(void);
void plat_ic_end_of_interrupt(uint32_t id);
void gicv3_enable_interrupt(unsigned int id, unsigned int p);
void gicv3_disable_interrupt(unsigned int id, unsigned int p);
void gicv3_set_interrupt_group(unsigned int id, unsigned int p, unsigned int g);
unsigned int gicv3_get_interrupt_group(unsigned int id, unsigned int p);
void gicv3_set_interrupt_priority(unsigned int id, unsigned int p, unsigned int pri);
void gicv3_clear_interrupt_pending(unsigned int id, unsigned int p);
void gicv3_set_interrupt_pending(unsigned int id, unsigned int p);
u_register_t read_mpidr_el1(void);
u_register_t read_scr_el3(void);
u_register_t read_icc_hppir0_el1(void);
u_register_t read_icc_igrpen0_el1(void);
u_register_t read_icc_pmr_el1(void);
struct smc_ret { uint64_t r[4]; };
#define SMC_RET4(h, a0, a1, a2, a3) do { struct smc_ret *_r = (struct smc_ret *)(h); \
	_r->r[0] = (a0); _r->r[1] = (a1); _r->r[2] = (a2); _r->r[3] = (a3); return (uintptr_t)(h); } while (0)
#endif
