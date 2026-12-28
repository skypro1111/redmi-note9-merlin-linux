/*
 * MT6768 secure PCCIF (AP_CCIF1, 0x1020b000) responder for the modem's AMMS
 * requests, as the stock ATF has it (ccif_irq0_handler on GIC INTID 198/199).
 * See hw_port/modem/tfa/FLASH_PLAN.md section 9.
 */
#ifndef MT_PCCIF_H
#define MT_PCCIF_H

#include <stdint.h>

/* MTK_SIP_KERNEL_CCCI_CONTROL as the out-of-tree CCCI driver issues it */
#define MTK_SIP_KERNEL_CCCI_CONTROL_AARCH32	0x82000505U
#define MTK_SIP_KERNEL_CCCI_CONTROL_AARCH64	0xC2000505U

/* sub ids (x1) the driver uses (modem_secure_base.h) */
#define CCCI_SUB_CCIF_CLK_REQUEST	14U
#define CCCI_SUB_CCIF_CLK_RELEASE	15U
/* project-private sub id: PCCIF responder control, x2 = op */
#define CCCI_SUB_PCCIF_CTRL		0x100U
#define PCCIF_OP_STATUS			0U	/* a1/a2/a3 = see mt_pccif.c */
#define PCCIF_OP_ARM			1U
#define PCCIF_OP_DISARM			2U
#define PCCIF_OP_HIST			3U	/* x3 = index, 0 = newest */
#define PCCIF_OP_COUNTERS		4U
#define PCCIF_ERR_CFG			2U	/* ARM refused: init failed or SPIs not Group 0 */
/* v2 (run 12: armed, but the FIQ never came) */
#define PCCIF_OP_POLL			5U	/* service RCHNUM from the SMC path; a1 = rch, a2 = req served by polls, a3 = all requests */
#define PCCIF_OP_GICDIAG		6U	/* GIC / CPU interface snapshot, see mt_pccif.c */
#define PCCIF_OP_SELFTEST		7U	/* x3 = 1: set INTID 198 pending (software), 0: clear it */
#define PCCIF_OP_ROUTE			8U	/* x3 = 0: 1-of-N (stock), 1: to the calling CPU */
#define PCCIF_OP_COUNTERS2		9U	/* a1 = polls, a2 = served by poll, a3 = served by FIQ */
#define PCCIF_ERR_GATED			3U	/* POLL/SELFTEST: CCIF1_AP clock gated (nothing read) */
#define PCCIF_ERR_STATE			4U	/* POLL/SELFTEST/ROUTE: not requested by the kernel (want=0) or cfg failed */
#define PCCIF_MAGIC			0x50434346U	/* "PCCF" */

void mt6768_pccif_init(void);
uintptr_t mt6768_ccci_sip_handler(uint64_t x1, uint64_t x2, uint64_t x3,
				  uint64_t x4, void *handle);
void mt6768_sip_unknown(uint32_t smc_fid);

#endif /* MT_PCCIF_H */
