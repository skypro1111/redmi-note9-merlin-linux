/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Force-included (-include) into every file of the out-of-tree CCCI build.
 * Bridges the Samsung/MediaTek 6.6 vendor tree to mainline 7.4.
 * Everything here is OUR code, not vendor code. See NOTES.md, "Stubs".
 *
 * Two kinds of things live here:
 *  1. kernel API renames between 6.6 and 7.4 that can be expressed as a
 *     macro or inline, so that the vendor file needs no edit;
 *  2. redirections of two kernel structures whose layout changed
 *     (struct proc_ops, struct syscore_ops) to compat versions that are
 *     served by compat/ccci_stubs.c.
 */
#ifndef __CCCI_COMPAT_H__
#define __CCCI_COMPAT_H__

#ifndef __ASSEMBLY__
#include <linux/version.h>
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/proc_fs.h>
#include <linux/syscore_ops.h>
#include <linux/poll.h>
#include <linux/fs.h>

/* ---- 1. renames ------------------------------------------------------ */

/* strncpy() was removed from the kernel. Same semantics as the C one. */
static inline char *ccci_compat_strncpy(char *dst, const char *src, size_t n)
{
	size_t i;

	for (i = 0; i < n && src[i]; i++)
		dst[i] = src[i];
	for (; i < n; i++)
		dst[i] = '\0';
	return dst;
}
#define strncpy(d, s, n) ccci_compat_strncpy(d, s, n)

/* in_irq() was removed in favour of in_hardirq() */
#include <linux/preempt.h>
#ifndef in_irq
#define in_irq() in_hardirq()
#endif

/* timer API renames (6.15, 6.16) */
#define from_timer(var, callback_timer, timer_fieldname) \
	timer_container_of(var, callback_timer, timer_fieldname)
#define del_timer(t)		timer_delete(t)
#define del_timer_sync(t)	timer_delete_sync(t)

/*
 * hrtimer_init() was replaced by hrtimer_setup(), which takes the callback.
 * The vendor code does hrtimer_init() and then assigns timer->function.
 * Give hrtimer_setup() a callback that does nothing; the vendor assignment
 * that follows overwrites it.
 */
static inline enum hrtimer_restart ccci_compat_hrtimer_nop(struct hrtimer *t)
{
	return HRTIMER_NORESTART;
}
#define hrtimer_init(timer, clock, mode) \
	hrtimer_setup(timer, ccci_compat_hrtimer_nop, clock, mode)

/* ---- 2. struct proc_ops ---------------------------------------------- */
/*
 * In this kernel procfs entries read and write through kernel buffers and
 * own the poll wait queue (->proc_read_buf, ->proc_write_buf, ->proc_poll
 * without a poll table). The vendor code has four debug files written for
 * the old interface (user pointers, own wait queues): ccci_log, ccci_dump,
 * ccci_sib, ccci_lp_mem. Instead of rewriting them, their struct proc_ops is
 * redirected to the structure below and proc_create() to a function in
 * ccci_stubs.c that creates the file in debugfs (directory "ccci") with a
 * plain struct file_operations. Result: the four files are under
 * /sys/kernel/debug/ccci/ and not under /proc.
 */
struct ccci_compat_proc_ops {
	int	(*proc_open)(struct inode *, struct file *);
	ssize_t	(*proc_read)(struct file *, char __user *, size_t, loff_t *);
	ssize_t	(*proc_write)(struct file *, const char __user *, size_t,
			      loff_t *);
	loff_t	(*proc_lseek)(struct file *, loff_t, int);
	int	(*proc_release)(struct inode *, struct file *);
	__poll_t (*proc_poll)(struct file *, struct poll_table_struct *);
	long	(*proc_ioctl)(struct file *, unsigned int, unsigned long);
};
struct proc_dir_entry *ccci_compat_proc_create(const char *name, umode_t mode,
		struct proc_dir_entry *parent,
		const struct ccci_compat_proc_ops *ops);
#define proc_ops ccci_compat_proc_ops
#define proc_create(name, mode, parent, ops) \
	ccci_compat_proc_create(name, mode, parent, ops)

/* ---- 3. struct syscore_ops ------------------------------------------- */
/*
 * 7.x: the callbacks take a data pointer and registration goes through
 * struct syscore. The vendor callbacks take no argument. Redirect to a
 * compat structure; ccci_stubs.c registers a trampoline.
 */
struct ccci_compat_syscore_ops {
	int (*suspend)(void);
	void (*resume)(void);
	void (*shutdown)(void);
	struct syscore core;	/* filled by ccci_compat_register_syscore_ops */
};
void ccci_compat_register_syscore_ops(struct ccci_compat_syscore_ops *ops);
#define syscore_ops ccci_compat_syscore_ops
#define register_syscore_ops(ops) ccci_compat_register_syscore_ops(ops)

/* ---- 4. modem power domain and register dump (compat/ccci_md1_pwr.c) -- */
int ccci_compat_md1_mtcmos(int on);
bool ccci_compat_md_reg_dump_allowed(void);

/*
 * Secure calls. Every SMC in this driver is MTK_SIP_KERNEL_CCCI_CONTROL
 * (0x505, plus the ARCH32/64 aliases). The project TF-A (f4a1e29 +
 * modem regions) has no handler: mediatek_plat_sip_handler() prints
 * ERROR("unhandled SMC") on its runtime console, UART0, whose putc polls
 * UARTLSR without a timeout. With console=tty0 UART0 is unused, 8250_mtk
 * runtime-suspends it and gates its clocks, so EL3 never returns: run 2
 * (2026-12-12) hung CPU 7 at the first one (CCIF_CLK_REQUEST in
 * fsm_routine_start), RCU stall, NMI unanswered, watchdog reset.
 * ccci_compat_smc() issues nothing and answers what that TF-A answers:
 * a0 = SMC_UNK (-1). Log once per (function, sub id).
 */
#include <linux/arm-smccc.h>
#include <linux/delay.h>
void ccci_compat_smc(unsigned long a0, unsigned long a1, unsigned long a2,
		     unsigned long a3, unsigned long a4, unsigned long a5,
		     unsigned long a6, unsigned long a7, struct arm_smccc_res *res);
#undef arm_smccc_smc
#define arm_smccc_smc(...) ccci_compat_smc(__VA_ARGS__)

/* power-on trace: one kernel log line per step, so a hang shows the last
 * step reached (journald on another CPU still collects it) */
#define CCCI_PSTEP_NODELAY(n, fmt, ...) \
	pr_info("ccci step %02d " fmt "\n", (n), ##__VA_ARGS__)
/* 5 ms after each line so the log reader on another CPU (stageb.sh writes
 * and fsyncs every step line) gets it before a hang; every call site runs
 * in the ccci_fsm kthread with no spinlock held */
#define CCCI_PSTEP(n, fmt, ...) do { \
	CCCI_PSTEP_NODELAY(n, fmt, ##__VA_ARGS__); \
	msleep(5); \
} while (0)

#endif /* __ASSEMBLY__ */
#endif
