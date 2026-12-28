/* SPDX-License-Identifier: GPL-2.0 */
/*
 * OUR shadow of the vendor rps/rps_perf.h. Implemented as a stub in
 * compat/ccci_stubs.c.
 */
#ifndef __CCCI_COMPAT_RPS_PERF_H__
#define __CCCI_COMPAT_RPS_PERF_H__
struct netdev_rx_queue;
int set_rps_map(struct netdev_rx_queue *queue, unsigned long rps_value);
#endif
