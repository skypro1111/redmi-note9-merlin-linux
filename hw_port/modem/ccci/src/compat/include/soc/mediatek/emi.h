/* SPDX-License-Identifier: GPL-2.0 */
/*
 * OUR shadow of the vendor <soc/mediatek/emi.h>: only what CCCI uses.
 * Implemented as stubs in compat/ccci_stubs.c.
 */
#ifndef __CCCI_COMPAT_SOC_MEDIATEK_EMI_H__
#define __CCCI_COMPAT_SOC_MEDIATEK_EMI_H__
typedef void (*emimpu_md_handler)(const char *vio_msg);
int mtk_emimpu_md_handling_register(emimpu_md_handler md_handling_func);
void mtk_clear_md_violation(void);
void mtk_emidbg_dump(void);
#endif
