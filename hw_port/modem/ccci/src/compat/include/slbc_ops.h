/* SPDX-License-Identifier: GPL-2.0 */
/*
 * OUR shadow of the vendor slbc/slbc_ops.h (system-level cache sharing,
 * MT68xx/MT69xx only): only what port_kernel_interface.c uses.
 * Implemented as stubs in compat/ccci_stubs.c.
 */
#ifndef __CCCI_COMPAT_SLBC_OPS_H__
#define __CCCI_COMPAT_SLBC_OPS_H__
enum slc_ach_uid {
	ID_PD,
	ID_CPU,
	ID_GPU,
	ID_GPU_W,
	ID_OVL_R,
	ID_VDEC_FRAME,
	ID_VDEC_UBE,
	ID_SMMU,
	ID_MD,
	ID_ADSP,
	ID_MAX,
};
struct slbc_gid_data {
	unsigned int sign;
	unsigned int buffer_fd;
	unsigned int producer;
	unsigned int consumer;
	unsigned int height;
	unsigned int width;
	unsigned int dma_size;
	unsigned int bw;
	unsigned int fps;
	unsigned int flag;
};
int slbc_gid_request(enum slc_ach_uid uid, int *gid, struct slbc_gid_data *data);
int slbc_gid_release(enum slc_ach_uid uid, int gid);
int slbc_validate(enum slc_ach_uid uid, int gid);
int slbc_invalidate(enum slc_ach_uid uid, int gid);
#endif
