/* SPDX-License-Identifier: GPL-2.0 */
/*
 * port_compat74.h - what changed between 6.18 (lancelot port) and the
 * mt6768-mainline "cleanup" branch (7.4-rc, linux-next based).
 * Force-included after port_compat.h (see Kbuild).
 */
#ifndef _PORT_COMPAT74_H
#define _PORT_COMPAT74_H
#ifdef __KERNEL__

#include <linux/types.h>
#include <linux/string.h>
#include <linux/ktime.h>
#include <linux/alarmtimer.h>
#include <linux/dma-mapping.h>
#include <linux/trace_printk.h>

/* strncpy() is gone from the kernel; the vendor code relies on its padding. */
static inline char *port_strncpy(char *dst, const char *src, size_t n)
{
	size_t i;

	for (i = 0; i < n && src[i]; i++)
		dst[i] = src[i];
	for (; i < n; i++)
		dst[i] = '\0';
	return dst;
}
#define strncpy(d, s, n)	port_strncpy((d), (s), (n))

#define alarm_start_relative(alarm, kt)	alarm_start_timer((alarm), (kt), true)

static inline struct timespec port_ktime_to_timespec(ktime_t kt)
{
	struct timespec64 t64 = ktime_to_timespec64(kt);
	struct timespec ts = { .tv_sec = t64.tv_sec, .tv_nsec = t64.tv_nsec };

	return ts;
}
#define ktime_to_timespec(kt)	port_ktime_to_timespec(kt)

/* dma_alloc_coherent() has zeroed its memory since v5.0 */
#define dma_zalloc_coherent(d, s, h, f)	dma_alloc_coherent((d), (s), (h), (f))

/*
 * btif called the arm64-internal cache helpers on its vFIFO. That buffer comes
 * from dma_alloc_coherent(), which on arm64 is an uncached mapping for a
 * non-coherent device, so there is nothing to flush or invalidate.
 */
#define __dma_flush_area(p, n)		do { (void)(p); (void)(n); } while (0)
#define __dma_unmap_area(p, n, dir)	do { (void)(p); (void)(n); } while (0)

/*
 * procfs now hands ->proc_read_buf()/->proc_write_buf() a KERNEL buffer and
 * does the user copy itself. The vendor handlers are kept as they are, only
 * their copies are switched to these.
 */
/*
 * @room is the handler's own count argument, i.e. the size of the buffer procfs
 * allocated. Several vendor read handlers copy their whole reply without
 * looking at it; that used to fault in userspace and would now overrun a
 * kernel allocation. Such a read fails (the handlers return -EFAULT) instead.
 */
static inline unsigned long port_proc_copy_to(void *to, const void *from,
					      unsigned long n,
					      unsigned long room)
{
	if (n > room)
		return n;
	memcpy(to, from, n);
	return 0;
}

static inline unsigned long port_proc_copy_from(void *to, const void *from,
						unsigned long n)
{
	memcpy(to, from, n);
	return 0;
}

/* XO_WCN control, implemented in the shim (CLK_BUF_CONN == 1 downstream) */
void connectivity_export_clk_buf_ctrl(int id, bool onoff);

/* EMI MPU regions for the CONN domain, implemented in the shim */
int port_emimpu_set(unsigned int region, phys_addr_t base, size_t size);

#endif /* __KERNEL__ */
#endif /* _PORT_COMPAT74_H */
