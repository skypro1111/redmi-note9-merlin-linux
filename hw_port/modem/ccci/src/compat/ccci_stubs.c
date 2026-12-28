// SPDX-License-Identifier: GPL-2.0
/*
 * Fake or reduced versions of vendor (MediaTek/Samsung) kernel APIs that the
 * CCCI stack calls and mainline 7.4 does not have, plus the two compat
 * services declared in ccci_compat.h. OUR code, not vendor code. Each entry
 * is listed in NOTES.md with the real function it replaces and what the
 * replacement means at run time.
 *
 * Nothing in this file touches modem hardware, loads firmware or powers
 * anything on.
 *
 * The file is built into its own module (ccci_compat_stubs.ko) so that
 * "nm ccci_compat_stubs.ko | grep ' T '" is the complete list of faked APIs.
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/debugfs.h>
#include <linux/slab.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/netdevice.h>
#include <linux/mutex.h>
#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <soc/mediatek/emi.h>
#include <soc/mediatek/smpu.h>
#include "slbc_ops.h"
#include "rps_perf.h"

/* ------------------------------------------------------------------------
 * compat service 1: proc_create() of the vendor code -> a debugfs file
 * ------------------------------------------------------------------------
 */
static struct dentry *ccci_compat_dbg_dir;
static DEFINE_MUTEX(ccci_compat_dbg_lock);

struct proc_dir_entry *ccci_compat_proc_create(const char *name, umode_t mode,
		struct proc_dir_entry *parent,
		const struct ccci_compat_proc_ops *ops)
{
	struct file_operations *fops;
	struct dentry *d;

	fops = kzalloc(sizeof(*fops), GFP_KERNEL);
	if (!fops)
		return NULL;
	fops->owner = THIS_MODULE;
	fops->open = ops->proc_open;
	fops->read = ops->proc_read;
	fops->write = ops->proc_write;
	fops->llseek = ops->proc_lseek;
	fops->release = ops->proc_release;
	fops->poll = ops->proc_poll;
	fops->unlocked_ioctl = ops->proc_ioctl;

	mutex_lock(&ccci_compat_dbg_lock);
	if (!ccci_compat_dbg_dir)
		ccci_compat_dbg_dir = debugfs_create_dir("ccci", NULL);
	mutex_unlock(&ccci_compat_dbg_lock);

	d = debugfs_create_file_unsafe(name, mode, ccci_compat_dbg_dir, NULL,
				       fops);
	if (IS_ERR_OR_NULL(d)) {
		kfree(fops);
		return NULL;
	}
	/* the vendor code only tests the result against NULL */
	return (struct proc_dir_entry *)d;
}
EXPORT_SYMBOL_GPL(ccci_compat_proc_create);

/* ------------------------------------------------------------------------
 * compat service 2: register_syscore_ops() with argument-less callbacks
 * ------------------------------------------------------------------------
 */
static int ccci_compat_syscore_suspend(void *data)
{
	struct ccci_compat_syscore_ops *ops = data;

	return ops->suspend ? ops->suspend() : 0;
}

static void ccci_compat_syscore_resume(void *data)
{
	struct ccci_compat_syscore_ops *ops = data;

	if (ops->resume)
		ops->resume();
}

static void ccci_compat_syscore_shutdown(void *data)
{
	struct ccci_compat_syscore_ops *ops = data;

	if (ops->shutdown)
		ops->shutdown();
}

/* the real struct syscore_ops of this kernel; the name is a macro here */
#undef syscore_ops
static const struct syscore_ops ccci_compat_syscore_tramp = {
	.suspend = ccci_compat_syscore_suspend,
	.resume = ccci_compat_syscore_resume,
	.shutdown = ccci_compat_syscore_shutdown,
};

void ccci_compat_register_syscore_ops(struct ccci_compat_syscore_ops *ops)
{
	ops->core.ops = &ccci_compat_syscore_tramp;
	ops->core.data = ops;
	register_syscore(&ops->core);
}
EXPORT_SYMBOL_GPL(ccci_compat_register_syscore_ops);

/* ------------------------------------------------------------------------
 * of_get_named_gpio(): removed from mainline.
 * Reduced reimplementation: returns the first argument cell of the GPIO
 * specifier (the pin number inside its controller), not a global GPIO
 * number. On MT6768 there is one pin controller, so the two are the same
 * number in the vendor kernel. Negative errno if the property is absent.
 * ------------------------------------------------------------------------
 */
int of_get_named_gpio(const struct device_node *np, const char *propname,
		      int index)
{
	struct of_phandle_args args;
	int ret;

	ret = of_parse_phandle_with_args(np, propname, "#gpio-cells", index,
					 &args);
	if (ret)
		return ret;
	of_node_put(args.np);
	if (args.args_count < 1)
		return -EINVAL;
	return args.args[0];
}
EXPORT_SYMBOL_GPL(of_get_named_gpio);

/*
 * gpio_get_value(number) of the legacy GPIO interface. Not available here.
 * Real: reads the pad input register. Used by one RPC request of
 * the modem (IPC_RPC_GET_GPIO_VAL_OP, port_rpc.c get_md_gpio_val).
 */
int ccci_compat_gpio_get_value(unsigned int gpio)
{
	/* mainline port: read the pad input level (DIN registers,
	 * 0x10005200 + (pin / 32) * 0x10, bit pin % 32; mainline
	 * pinctrl-mt6768.c), valid in any pin mode, e.g. the SIM hot-plug pins
	 * 46/47 in mode 1 (MD_INT). Read only. The pin number is the cell the
	 * modem got from IPC_RPC_GET_GPIO_NUM_OP (of_get_named_gpio above). */
	static void __iomem *din;
	int v;

	if (gpio > 179)
		return -EINVAL;
	if (!din)
		din = ioremap(0x10005200, 0x60);
	if (!din)
		return 0;
	v = (readl(din + (gpio / 32) * 0x10) >> (gpio % 32)) & 1;
	pr_info_ratelimited("ccci compat: gpio %u level %d\n", gpio, v);
	return v;
}
EXPORT_SYMBOL_GPL(ccci_compat_gpio_get_value);

/* ------------------------------------------------------------------------
 * EMI MPU (vendor drivers/memory/mediatek/emi*.c, smpu.c)
 * ------------------------------------------------------------------------
 */
int mtk_emimpu_md_handling_register(emimpu_md_handler md_handling_func)
{
	return 0;	/* accepted, never called: nobody reports violations */
}
EXPORT_SYMBOL_GPL(mtk_emimpu_md_handling_register);

void mtk_clear_md_violation(void)
{
}
EXPORT_SYMBOL_GPL(mtk_clear_md_violation);

void mtk_emidbg_dump(void)
{
}
EXPORT_SYMBOL_GPL(mtk_emidbg_dump);

int mtk_smpu_md_handling_register(smpu_md_handler md_handling_func)
{
	return 0;
}
EXPORT_SYMBOL_GPL(mtk_smpu_md_handling_register);

char *smpu_clear_md_violation(void)
{
	return NULL;
}
EXPORT_SYMBOL_GPL(smpu_clear_md_violation);

/* ------------------------------------------------------------------------
 * SLBC (cache sharing, not on MT6768): the vendor header has the same
 * weak defaults.
 * ------------------------------------------------------------------------
 */
int slbc_gid_request(enum slc_ach_uid uid, int *gid, struct slbc_gid_data *data)
{
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(slbc_gid_request);

int slbc_gid_release(enum slc_ach_uid uid, int gid)
{
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(slbc_gid_release);

int slbc_validate(enum slc_ach_uid uid, int gid)
{
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(slbc_validate);

int slbc_invalidate(enum slc_ach_uid uid, int gid)
{
	return -ENODEV;
}
EXPORT_SYMBOL_GPL(slbc_invalidate);

/* ------------------------------------------------------------------------
 * MediaTek RPS helper (vendor drivers/misc/mediatek/rps): sets the receive
 * packet steering CPU mask of a ccmni queue from the kernel.
 * ------------------------------------------------------------------------
 */
int set_rps_map(struct netdev_rx_queue *queue, unsigned long rps_value)
{
	return 0;	/* RPS mask stays what user space sets in sysfs */
}
EXPORT_SYMBOL_GPL(set_rps_map);

/* ------------------------------------------------------------------------
 * mrdump (vendor full-RAM-dump on kernel panic): the vendor code registers
 * its log buffers so that they land in the crash dump. There is no mrdump
 * here; accept and do nothing. Without this symbol ccci_md_all.ko does not
 * load (modpost listed it as undefined).
 * ------------------------------------------------------------------------
 */
int mrdump_mini_add_extra_file(unsigned long vaddr, unsigned long paddr,
			       unsigned long size, const char *name)
{
	return 0;
}
EXPORT_SYMBOL_GPL(mrdump_mini_add_extra_file);

/*
 * see ccci_compat.h: by default never trap to EL3 for the CCCI SIP calls.
 *
 * Real calls: the project TF-A builds tfa/out/mdpccif (v1) and
 * tfa/out/mdpccif2 (v2) handle 0x505 without printing and have the secure
 * PCCIF (AMMS) responder the modem needs. They are recognised by
 * SIP_SVC_CALL_COUNT (0x8200ff00): 0x500a = v1, 0x500b = v2; every older
 * project TF-A answers 9 there, from a path that prints nothing
 * (sip_smc_handler), so the probe itself is safe on any image. Nothing but
 * that probe is issued unless it answered 0x500a/0x500b:
 *   tfa_smc=1     forward the driver's 0x505 calls (sub 14/15 -> 0, the rest
 *                 SMC_UNK with a1..a3 = 0, exactly what the stub answers);
 *   tfa_poll_ms=N (v2 only, set before tfa_pccif) while the responder is
 *                 wanted, a kthread calls 0x505 op POLL every N ms, which
 *                 serves the modem's request from the SMC path. Run 12 (v1):
 *                 armed, INIT pending in RCHNUM for 40 s, the FIQ never came;
 *                 polling does not depend on FIQ delivery. The CCIF1_AP clock
 *                 is held on by this module while polling;
 *   tfa_pccif=1   request the responder (op ARM). On v2 this also runs the
 *                 FIQ self test (software-pend INTID 198, 1-of-N routing, then
 *                 routed to this CPU) and logs the GIC state, so the FIQ
 *                 fault can be located. TF-A enables the SPIs at the first
 *                 0x505 call that finds the CCIF1_AP clock on; needs
 *                 tfa_smc=1. At insmod it FAILS the load (-ENODEV) when the
 *                 probe did not answer a pccif build (or v1 with
 *                 tfa_poll_ms > 0); writing 0 stops polling and disarms;
 *   tfa_status    (read) responder state, counters, GIC snapshot and the last
 *                 requests/replies; on another TF-A just the probe result.
 *                 Any 0x505 call (a status read too) re-enables the SPIs after
 *                 a guard trip.
 */
#undef arm_smccc_smc
#define TFA_SIP_CALL_COUNT	0x8200ff00UL
#define TFA_PCCIF_CALLS_V1	0x500aUL
#define TFA_PCCIF_CALLS_V2	0x500bUL
#define TFA_CCCI_SIP64		0xc2000505UL
#define TFA_CCCI_SIP32		0x82000505UL
#define TFA_SUB_PCCIF		0x100UL
#define TFA_OP_STATUS		0
#define TFA_OP_ARM		1
#define TFA_OP_DISARM		2
#define TFA_OP_HIST		3
#define TFA_OP_COUNTERS		4
#define TFA_OP_POLL		5
#define TFA_OP_GICDIAG		6
#define TFA_OP_SELFTEST		7
#define TFA_OP_ROUTE		8
#define TFA_OP_COUNTERS2	9

static bool tfa_smc;
module_param(tfa_smc, bool, 0444);
MODULE_PARM_DESC(tfa_smc, "1: issue the driver's 0x505 SMCs if TF-A is a pccif build (SIP call count 0x500a/0x500b)");
static unsigned int tfa_poll_ms;
module_param(tfa_poll_ms, uint, 0444);
MODULE_PARM_DESC(tfa_poll_ms, "N > 0 (TF-A v2 only): serve the PCCIF from a kthread polling every N ms while armed");
static int tfa_state;		/* 0 not probed, 1 other TF-A, 2 pccif v1, 3 pccif v2 */
static unsigned long tfa_calls;
static bool tfa_pccif;
static DEFINE_MUTEX(tfa_lock);
static struct task_struct *tfa_poll_task;
static struct clk *tfa_ccif1_clk;

static void tfa_call(unsigned long a0, unsigned long a1, unsigned long a2,
		     unsigned long a3, struct arm_smccc_res *r)
{
	__arm_smccc_smc(a0, a1, a2, a3, 0, 0, 0, 0, r, NULL);
}

static void tfa_op(unsigned long op, unsigned long x3, struct arm_smccc_res *r)
{
	tfa_call(TFA_CCCI_SIP64, TFA_SUB_PCCIF, op, x3, r);
}

static int tfa_probe(void)
{
	struct arm_smccc_res r;

	if (READ_ONCE(tfa_state))
		return tfa_state;
	tfa_call(TFA_SIP_CALL_COUNT, 0, 0, 0, &r);
	tfa_calls = r.a0;
	WRITE_ONCE(tfa_state, r.a0 == TFA_PCCIF_CALLS_V2 ? 3 :
			      r.a0 == TFA_PCCIF_CALLS_V1 ? 2 : 1);
	pr_info("ccci compat: TF-A SIP call count 0x%lx: %s\n", r.a0,
		tfa_state == 3 ? "pccif v2 build (0x505 handled, PCCIF responder with poll + diagnostics)" :
		tfa_state == 2 ? "pccif v1 build (0x505 handled, PCCIF responder, FIQ only)" :
		"not a pccif build: no 0x505 SMC will be issued");
	return tfa_state;
}

/* one line, the fields of TF-A op GICDIAG (pccif2/mt_pccif.c) */
static int tfa_gicdiag_fmt(char *buf, size_t len, const struct arm_smccc_res *g)
{
	unsigned long s0 = g->a1 & 0xffffffff, s1 = g->a1 >> 32;

	return scnprintf(buf, len,
		"gicd_ctlr=%lx (grp0_en=%lu ds=%lu) cpu_igrpen0=%lu scr_el3_fiq=%lu pmr=%lx | 198: en=%lu pend=%lu act=%lu grp=%lu mod=%lu edge=%lu pol=%lu pri=%lx | 199: en=%lu pend=%lu act=%lu grp=%lu mod=%lu pol=%lu | irouter=%lx con=%lx hppir0=%lu rchnum=%lx",
		g->a0 & 0xffffffff, g->a0 & 1, (g->a0 >> 6) & 1, (g->a0 >> 32) & 0xff,
		(g->a0 >> 42) & 1, (g->a0 >> 48) & 0xff,
		s0 & 1, (s0 >> 1) & 1, (s0 >> 2) & 1, (s0 >> 3) & 1, (s0 >> 4) & 1,
		(s0 >> 5) & 1, (s0 >> 6) & 1, (s0 >> 8) & 0xff,
		s1 & 1, (s1 >> 1) & 1, (s1 >> 2) & 1, (s1 >> 3) & 1, (s1 >> 4) & 1,
		(s1 >> 6) & 1,
		g->a2 & 0xffffffff, g->a2 >> 32, g->a3 & 0xffffffff, g->a3 >> 32);
}

static void tfa_log_gic(const char *tag)
{
	struct arm_smccc_res g;
	char line[400];

	tfa_op(TFA_OP_GICDIAG, 0, &g);
	tfa_gicdiag_fmt(line, sizeof(line), &g);
	pr_info("ccci compat: PCCIF gic %s (cpu %d): %s\n", tag, raw_smp_processor_id(), line);
}

/* FIQs taken for INTID 198: op STATUS a2 >> 32 (op COUNTERS a1 low = INTID 199) */
static unsigned long tfa_irq0_count(void)
{
	struct arm_smccc_res s;

	tfa_op(TFA_OP_STATUS, 0, &s);
	return s.a2 >> 32;
}

/* software-pend INTID 198; returns 1 when the EL3 FIQ handler counted it */
static int tfa_fiq_try(const char *how)
{
	struct arm_smccc_res r;
	unsigned long before = tfa_irq0_count(), after;

	tfa_op(TFA_OP_SELFTEST, 1, &r);
	if (r.a0) {
		pr_info("ccci compat: PCCIF FIQ self test (%s) not run: TF-A answered 0x%lx (3 = clock gated or not armed)\n",
			how, r.a0);
		return -1;
	}
	msleep(20);
	after = tfa_irq0_count();
	if (after == before) {
		tfa_log_gic("after the software pend, not delivered");
		tfa_op(TFA_OP_SELFTEST, 0, &r);		/* clear the pend again */
	}
	pr_info("ccci compat: PCCIF FIQ self test (%s): irq0 %lu -> %lu: %s\n", how,
		before, after, after != before ? "DELIVERED to the EL3 handler" : "NOT delivered");
	return after != before;
}

/* v2: find out whether, and with which routing, the FIQ reaches EL3 */
static void tfa_fiq_selftest(void)
{
	struct arm_smccc_res r;
	int ok;

	struct arm_smccc_res g;

	tfa_log_gic("before the self test");
	tfa_op(TFA_OP_GICDIAG, 0, &g);
	/* a Group 0 interrupt with SCR_EL3.FIQ = 0 would land in Linux as an
	 * unhandled FIQ: pend nothing unless the whole path is set up */
	if (!(g.a0 & 1) || !((g.a0 >> 32) & 1) || !((g.a0 >> 42) & 1)) {
		pr_info("ccci compat: PCCIF FIQ self test skipped: grp0_en=%lu cpu_igrpen0=%lu scr_el3_fiq=%lu (all must be 1)\n",
			g.a0 & 1, (g.a0 >> 32) & 1, (g.a0 >> 42) & 1);
		return;
	}
	ok = tfa_fiq_try("1-of-N routing, as stock");
	if (ok != 0)
		return;
	preempt_disable();	/* route to the CPU that issues the SMC, and stay on it */
	tfa_op(TFA_OP_ROUTE, 1, &r);
	preempt_enable();
	ok = tfa_fiq_try("routed to one CPU");
	if (ok != 1) {
		tfa_op(TFA_OP_ROUTE, 0, &r);
		pr_info("ccci compat: PCCIF routing back to 1-of-N; the poll thread serves the requests\n");
	} else {
		pr_info("ccci compat: PCCIF keeps the fixed routing (1-of-N was not delivered)\n");
	}
}

static int tfa_poll_fn(void *unused)
{
	struct arm_smccc_res r;
	unsigned int logged = 0;
	unsigned long gated = 0, last_served = 0;

	while (!kthread_should_stop()) {
		tfa_op(TFA_OP_POLL, 0, &r);
		if (r.a0 == 0 && r.a2 != last_served) {
			last_served = r.a2;
			if (logged++ < 32)
				pr_info("ccci compat: PCCIF poll served a request (rchnum=%lx, served by poll %lu, all %lu)\n",
					r.a1, r.a2, r.a3);
		} else if (r.a0 == 3 && gated++ == 0) {
			pr_info("ccci compat: PCCIF poll: CCIF1_AP clock gated (first time)\n");
		}
		usleep_range(tfa_poll_ms * 1000, tfa_poll_ms * 1000 + 500);
	}
	return 0;
}

/* lock held */
static void tfa_poll_stop(void)
{
	if (tfa_poll_task) {
		kthread_stop(tfa_poll_task);
		tfa_poll_task = NULL;
		pr_info("ccci compat: PCCIF poll thread stopped\n");
	}
	if (tfa_ccif1_clk) {
		clk_disable_unprepare(tfa_ccif1_clk);
		clk_put(tfa_ccif1_clk);
		tfa_ccif1_clk = NULL;
	}
}

/* lock held */
static int tfa_poll_start(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "mediatek,ccci_ccif");
	struct clk *c = np ? of_clk_get_by_name(np, "infra-ccif1-ap") : ERR_PTR(-ENODEV);
	int ret;

	of_node_put(np);
	if (IS_ERR(c)) {
		pr_info("ccci compat: PCCIF poll refused: no infra-ccif1-ap clock (%ld)\n", PTR_ERR(c));
		return PTR_ERR(c);
	}
	ret = clk_prepare_enable(c);
	if (ret) {
		clk_put(c);
		return ret;
	}
	tfa_ccif1_clk = c;
	tfa_poll_task = kthread_run(tfa_poll_fn, NULL, "pccif_poll");
	if (IS_ERR(tfa_poll_task)) {
		ret = PTR_ERR(tfa_poll_task);
		tfa_poll_task = NULL;
		tfa_poll_stop();
		return ret;
	}
	pr_info("ccci compat: PCCIF poll thread every %u ms; CCIF1_AP clock held on\n", tfa_poll_ms);
	return 0;
}

static int tfa_pccif_set(const char *val, const struct kernel_param *kp)
{
	struct arm_smccc_res r;
	bool on;
	int ret = kstrtobool(val, &on), st;

	if (ret)
		return ret;
	if (on && !tfa_smc) {
		pr_info("ccci compat: tfa_pccif=1 refused: needs tfa_smc=1 (given before it)\n");
		return -EINVAL;
	}
	mutex_lock(&tfa_lock);
	st = tfa_probe();
	if (st < 2 || (on && tfa_poll_ms && st < 3)) {
		ret = on ? -ENODEV : 0;
		pr_info("ccci compat: tfa_pccif=%d refused: TF-A is %s\n", on,
			st < 2 ? "not a pccif build" : "pccif v1, which has no poll (tfa_poll_ms needs v2)");
		goto out;
	}
	if (!on) {
		tfa_poll_stop();
		if (st == 3)
			tfa_log_gic("at disarm");
	}
	tfa_op(on ? TFA_OP_ARM : TFA_OP_DISARM, 0, &r);
	if (on && r.a0 == 2 && st == 3 && tfa_poll_ms) {
		pr_info("ccci compat: PCCIF GIC config not usable (SPI 166/167 not Group 0 or GICD EnableGrp0 off): FIQ path stays off, poll only\n");
		r.a0 = 0;
	}
	if (r.a0) {
		ret = -EIO;
		pr_info("ccci compat: PCCIF %s refused: TF-A answered 0x%lx%s\n", on ? "arm" : "disarm", r.a0,
			r.a0 == 2 ? " (init failed or SPI 166/167 not Group 0: not safe to enable)" : "");
		goto out;
	}
	tfa_pccif = on;
	if (on && st == 3 && tfa_poll_ms) {
		ret = tfa_poll_start();
		if (ret) {
			tfa_op(TFA_OP_DISARM, 0, &r);
			tfa_pccif = false;
			goto out;
		}
	}
	tfa_op(TFA_OP_STATUS, 0, &r);
	pr_info("ccci compat: PCCIF responder %s (TF-A flags 0x%lx: want=%lu armed=%lu cfg=%lu route_any=%lu ccif1_clk=%lu)\n",
		on ? "arm requested (SPIs enabled by TF-A at the first 0x505 call with the CCIF1 clock on)" : "disarmed",
		r.a1 & 0xffffffff, r.a1 & 1, (r.a1 >> 1) & 1,
		(r.a1 >> 2) & 1, (r.a1 >> 3) & 1, (r.a1 >> 4) & 1);
	if (on && st == 3)
		tfa_fiq_selftest();
out:
	mutex_unlock(&tfa_lock);
	return ret;
}

static int tfa_pccif_get(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%d\n", tfa_pccif);
}

static const struct kernel_param_ops tfa_pccif_ops = {
	.set = tfa_pccif_set,
	.get = tfa_pccif_get,
};
module_param_cb(tfa_pccif, &tfa_pccif_ops, NULL, 0644);
MODULE_PARM_DESC(tfa_pccif, "1: arm the TF-A PCCIF (AMMS) responder; fails unless TF-A is a pccif build");

static int tfa_status_get(char *buf, const struct kernel_param *kp)
{
	static const char * const src[] = { "?", "fiq", "poll" };
	struct arm_smccc_res s, c, h, c2, g;
	unsigned long nh, i;
	char line[400];
	int n, st;

	mutex_lock(&tfa_lock);
	st = tfa_probe();
	if (st < 2) {
		n = sysfs_emit(buf, "tfa=other sip_call_count=0x%lx (no 0x505 handler, no PCCIF responder)\n",
			       tfa_calls);
		goto out;
	}
	tfa_op(TFA_OP_STATUS, 0, &s);
	tfa_op(TFA_OP_COUNTERS, 0, &c);
	nh = (s.a1 >> 24) & 0xff;
	n = sysfs_emit(buf,
		"tfa=pccif%s magic=%08lx want=%lu armed=%lu cfg=%lu route_any=%lu ccif1_clk=%lu amms_seq=%lu drdi_freed=%lu requests=%lu irq0=%lu irq1=%lu empty=%lu last_empty_rch=%lx gated_trips=%lu storm_trips=%lu other_g0=%lu arms=%lu unknown_sip=%lu last_unknown_fid=%lx\n",
		st == 3 ? "2" : "", s.a1 >> 32, s.a1 & 1, (s.a1 >> 1) & 1, (s.a1 >> 2) & 1, (s.a1 >> 3) & 1,
		(s.a1 >> 4) & 1, (s.a1 >> 8) & 0xff, (s.a1 >> 16) & 1,
		s.a2 & 0xffffffff, s.a2 >> 32, c.a1 & 0xffffffff, c.a1 >> 32, c.a0,
		c.a2 & 0xffff, (c.a2 >> 16) & 0xffff, (c.a2 >> 32) & 0xffff, c.a2 >> 48,
		c.a3 & 0xffffffff, c.a3 >> 32);
	if (st == 3) {
		tfa_op(TFA_OP_COUNTERS2, 0, &c2);
		n += sysfs_emit_at(buf, n, "polls=%lu served_by_poll=%lu served_by_fiq=%lu poll_ms=%u poll_thread=%d storm_latched=%lu\n",
				   c2.a1, c2.a2, c2.a3, tfa_poll_ms, tfa_poll_task != NULL, (s.a1 >> 5) & 1);
		tfa_op(TFA_OP_GICDIAG, 0, &g);
		tfa_gicdiag_fmt(line, sizeof(line), &g);
		n += sysfs_emit_at(buf, n, "gic (cpu %d): %s\n", raw_smp_processor_id(), line);
	}
	for (i = 0; i < nh && i < 16; i++) {
		tfa_op(TFA_OP_HIST, i, &h);
		if (h.a0 == SMCCC_RET_NOT_SUPPORTED)
			break;
		n += sysfs_emit_at(buf, n,
			"req[-%lu] cmd=%lu seq=%lu words=%08lx %08lx %08lx %08lx rep=%08lx %08lx rchnum=%lx busy=%lx via=%s",
			i, h.a1 & 0xff, (h.a1 >> 8) & 0xff, h.a1 & 0xffffffff, h.a1 >> 32,
			h.a2 & 0xffffffff, h.a2 >> 32, h.a3 & 0xffffffff, h.a3 >> 32,
			h.a0 & 0xffff, h.a0 >> 32, src[st == 3 ? min_t(unsigned long, (h.a0 >> 16) & 0xff, 2) : 1]);
		if (st == 3)	/* INTID 198 at the GIC just before the ack */
			n += sysfs_emit_at(buf, n, " line198: en=%lu pend=%lu act=%lu grp=%lu",
					   (h.a0 >> 24) & 1, (h.a0 >> 25) & 1, (h.a0 >> 26) & 1, (h.a0 >> 27) & 1);
		n += sysfs_emit_at(buf, n, "\n");
	}
out:
	mutex_unlock(&tfa_lock);
	return n;
}

static const struct kernel_param_ops tfa_status_ops = {
	.get = tfa_status_get,
};
module_param_cb(tfa_status, &tfa_status_ops, NULL, 0444);
MODULE_PARM_DESC(tfa_status, "TF-A PCCIF responder state (read; probes SIP call count first)");

void ccci_compat_smc(unsigned long a0, unsigned long a1, unsigned long a2,
		     unsigned long a3, unsigned long a4, unsigned long a5,
		     unsigned long a6, unsigned long a7, struct arm_smccc_res *res)
{
	static unsigned long seen[32];
	static int nseen;
	unsigned long key = (a0 << 8) ^ (a1 & 0xff);
	bool real = tfa_smc && (a0 == TFA_CCCI_SIP64 || a0 == TFA_CCCI_SIP32) &&
		    tfa_probe() >= 2;
	struct arm_smccc_res r = { SMCCC_RET_NOT_SUPPORTED, 0, 0, 0 };
	int i;

	if (real)
		__arm_smccc_smc(a0, a1, a2, a3, a4, a5, a6, a7, &r, NULL);
	for (i = 0; i < nseen; i++)
		if (seen[i] == key)
			break;
	if (i == nseen) {
		if (nseen < ARRAY_SIZE(seen))
			seen[nseen++] = key;
		if (real)
			pr_info("ccci compat: SMC 0x%lx sub %lu issued (pccif TF-A): a0=0x%lx a1=0x%lx\n",
				a0, a1, r.a0, r.a1);
		else
			pr_info("ccci compat: SMC 0x%lx sub %lu not issued (no TF-A handler; answered SMC_UNK)\n",
				a0, a1);
	}
	if (res)
		*res = r;
}
EXPORT_SYMBOL_GPL(ccci_compat_smc);

static void __exit ccci_compat_stubs_exit(void)
{
	struct arm_smccc_res r;

	mutex_lock(&tfa_lock);
	tfa_poll_stop();
	if (tfa_pccif && tfa_state >= 2)
		tfa_op(TFA_OP_DISARM, 0, &r);
	mutex_unlock(&tfa_lock);
}
module_exit(ccci_compat_stubs_exit);

MODULE_DESCRIPTION("stubs of vendor APIs for the out-of-tree CCCI build");
MODULE_LICENSE("GPL");
