// SPDX-License-Identifier: GPL-2.0
/*
 * mdpccif: Linux-side responder for the modem's secure PCCIF (AMMS) requests,
 * a fallback to the TF-A responder (stageb PCCIF=linux, with tfa_pccif=0).
 *
 * AP_CCIF1 (0x1020b000) is NO_SEC for the AP in our devapc table, so the
 * non-secure kernel may serve it. A kthread polls RCHNUM every poll_ms ms and
 * answers like the stock ATF ccif_irq0_handler and our TF-A pccif2 POLL op:
 * ack the pending channels (bits 0/1; 2/3 only acked), read 4 words of the
 * channel SRAM (+0x100), write the AMMS reply (amms_proto.h, the same file the
 * TF-A builds, host-tested against the stock disassembly), TCHNUM = 0.
 * Stock AMMS side effects (EMI MPU programming, freeing memory) are not done.
 *
 * The infra-ccif1-ap clock (from the mediatek,ccci_ccif node) is held on while
 * loaded, so the block is never touched gated. Writes go only to AP_CCIF1
 * ACK (+0x14), CHDATA (+0x100..+0x10c) and TCHNUM (+0x0c). Nothing else.
 *
 * Params: poll_ms (default 2), status (read: counters and the last 16
 * requests/replies). rmmod stops the thread and releases the clock.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/sysfs.h>
#include "amms_proto.h"

#define PFX		"mdpccif: "
#define PCCIF_PA	0x1020b000UL
#define P_BUSY		0x04
#define P_TCHNUM	0x0c
#define P_RCHNUM	0x10
#define P_ACK		0x14
#define P_CHDATA	0x100
#define HIST_N		16

static unsigned int poll_ms = 2;
module_param(poll_ms, uint, 0444);
MODULE_PARM_DESC(poll_ms, "poll period in ms (1..99)");

struct hist {
	u32 req[4], rep[4], rch, busy;
};

static void __iomem *pc;
static struct clk *clk;
static struct task_struct *task;
static DEFINE_MUTEX(lock);
static struct amms_state amms;
static struct hist hist[HIST_N];
static unsigned long hist_n, polls, served, acked_hi;

/* lock held */
static void serve(u32 rch)
{
	struct hist *h;
	u32 pend = rch & 0xf;
	int i;

	if (!pend)
		return;
	writel(pend, pc + P_ACK);	/* stock: ack first */
	if (!(pend & 0x3)) {
		acked_hi++;
		return;
	}
	h = &hist[hist_n % HIST_N];
	for (i = 0; i < 4; i++)
		h->req[i] = readl(pc + P_CHDATA + 4 * i);
	amms_build_reply(&amms, h->req, h->rep);
	for (i = 0; i < 4; i++)
		writel(h->rep[i], pc + P_CHDATA + 4 * i);
	h->rch = rch;
	h->busy = readl(pc + P_BUSY);
	writel(0, pc + P_TCHNUM);	/* notify the modem, channel 0 */
	hist_n++;
	served++;
	if (served <= 32)
		pr_info(PFX "served cmd=%u seq=%u req=%08x %08x %08x %08x rep=%08x %08x rchnum=%x\n",
			h->req[0] & 0xff, (h->req[0] >> 8) & 0xff, h->req[0], h->req[1],
			h->req[2], h->req[3], h->rep[0], h->rep[1], rch);
}

static int poll_fn(void *unused)
{
	while (!kthread_should_stop()) {
		mutex_lock(&lock);
		polls++;
		serve(readl(pc + P_RCHNUM));
		mutex_unlock(&lock);
		usleep_range(poll_ms * 1000, poll_ms * 1000 + 500);
	}
	return 0;
}

static int status_get(char *buf, const struct kernel_param *kp)
{
	unsigned long i;
	int n;

	if (!pc)
		return sysfs_emit(buf, "mdpccif not running\n");
	mutex_lock(&lock);
	n = sysfs_emit(buf, "mdpccif poll_ms=%u polls=%lu served=%lu acked_ch23=%lu amms_seq=%u drdi_freed=%u rchnum_now=%x\n",
		       poll_ms, polls, served, acked_hi, amms.seq & 0xff, amms.drdi_freed,
		       readl(pc + P_RCHNUM));
	for (i = 0; i < hist_n && i < HIST_N; i++) {
		const struct hist *h = &hist[(hist_n - 1 - i) % HIST_N];

		n += sysfs_emit_at(buf, n, "req[-%lu] cmd=%u seq=%u words=%08x %08x %08x %08x rep=%08x %08x rchnum=%x busy=%x via=linux\n",
				   i, h->req[0] & 0xff, (h->req[0] >> 8) & 0xff, h->req[0],
				   h->req[1], h->req[2], h->req[3], h->rep[0], h->rep[1],
				   h->rch, h->busy);
	}
	mutex_unlock(&lock);
	return n;
}

static const struct kernel_param_ops status_ops = { .get = status_get };
module_param_cb(status, &status_ops, NULL, 0444);
MODULE_PARM_DESC(status, "counters and the last 16 requests/replies (read)");

static int __init mdpccif_init(void)
{
	struct device_node *np;
	int ret;

	if (poll_ms < 1 || poll_ms > 99)
		return -EINVAL;
	np = of_find_compatible_node(NULL, NULL, "mediatek,ccci_ccif");
	clk = np ? of_clk_get_by_name(np, "infra-ccif1-ap") : ERR_PTR(-ENODEV);
	of_node_put(np);
	if (IS_ERR(clk)) {
		pr_err(PFX "RESULT refused: no infra-ccif1-ap clock (%ld)\n", PTR_ERR(clk));
		return PTR_ERR(clk);
	}
	ret = clk_prepare_enable(clk);
	if (ret)
		goto put;
	pc = ioremap(PCCIF_PA, 0x200);
	if (!pc) {
		ret = -ENOMEM;
		goto off;
	}
	amms_state_init(&amms);
	pr_info(PFX "AP_CCIF1 busy=%x tch=%x rch=%x at load; polling every %u ms\n",
		readl(pc + P_BUSY), readl(pc + P_TCHNUM), readl(pc + P_RCHNUM), poll_ms);
	task = kthread_run(poll_fn, NULL, "mdpccif");
	if (IS_ERR(task)) {
		ret = PTR_ERR(task);
		goto unmap;
	}
	return 0;
unmap:
	iounmap(pc);
	pc = NULL;
off:
	clk_disable_unprepare(clk);
put:
	clk_put(clk);
	return ret;
}

static void __exit mdpccif_exit(void)
{
	kthread_stop(task);
	pr_info(PFX "stopped: polls=%lu served=%lu acked_ch23=%lu\n", polls, served, acked_hi);
	iounmap(pc);
	pc = NULL;
	clk_disable_unprepare(clk);
	clk_put(clk);
}

module_init(mdpccif_init);
module_exit(mdpccif_exit);
MODULE_DESCRIPTION("Linux-side AMMS responder on the modem's secure PCCIF (AP_CCIF1)");
MODULE_LICENSE("GPL");
