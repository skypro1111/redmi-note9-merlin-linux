/* SPDX-License-Identifier: GPL-2.0 */
/*
 * OUR shadow of the vendor <soc/mediatek/smpu.h>: only what CCCI uses.
 * Implemented as stubs in compat/ccci_stubs.c.
 */
#ifndef __CCCI_COMPAT_SOC_MEDIATEK_SMPU_H__
#define __CCCI_COMPAT_SOC_MEDIATEK_SMPU_H__
typedef void (*smpu_md_handler)(const char *vio_msg);
char *smpu_clear_md_violation(void);
int mtk_smpu_md_handling_register(smpu_md_handler md_handling_func);
#endif
