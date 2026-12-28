// SPDX-License-Identifier: GPL-2.0
/*
 * mdctl - what the vendor modem init daemon (ccci_mdinit) does on
 * /dev/ccci_monitor, for stage B. Built static for aarch64 by build.sh.
 *
 *   mdctl hold [--start]  open the monitor and KEEP IT OPEN, like ccci_mdinit.
 *                         With --start: CCCI_IOC_DO_START_MD first (the CCCI
 *                         state machine powers the modem on and releases it:
 *                         STARTS MODEM FIRMWARE; refused unless
 *                         /run/modem-consent exists). Then once a second
 *                         CCCI_IOC_GET_MD_STATE -> stdout and STATE_FILE.
 *                         SIGTERM/SIGINT: close the monitor and exit. The
 *                         kernel's close handler forces a modem stop
 *                         (ccci_fsm_monitor.c dev_char_close -> force_md_stop),
 *                         so killing the holder IS the stop.
 *   mdctl hold --start --ccb
 *                         as --start, plus the CCB control init of stock
 *                         ccci_mdinit (libccci_util ccci_ccb_init_users) before
 *                         the boot data: writes the 64-byte DL/UL headers of
 *                         CCB users DHL/MDM/META into the CCB ctrl region
 *                         (shared memory only, no register).
 *   mdctl hold --start [--ccb] --assert-after N
 *                         diagnostics: if the modem is still BOOTING (no READY)
 *                         N seconds after the start, ask the modem to assert
 *                         (CCCI_IOC_FORCE_MD_ASSERT, the vendor "force assert"
 *                         used by AT/mdlogger tools: CCIF AP_MD_SEQ_ERROR). The
 *                         modem then writes its exception record (task, file,
 *                         line) to shared memory and the kernel's EE dumper
 *                         prints it. Once only.
 *   mdctl state           print STATE_FILE (never opens the monitor: every
 *                         close of the monitor forces a stop, run 1 sent 43)
 *
 * The kernel accepts the start call only from a task whose name begins with
 * "ccci_mdinit" (ccci_fsm_ioctl.c:634-650), so the holder renames itself for
 * that call. Ioctl numbers: ccci/src/eccci/inc/ccci_core.h:100-129.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CCCI_IOC_MAGIC		'C'
#define CCCI_IOC_GET_MD_STATE	_IOR(CCCI_IOC_MAGIC, 1, unsigned int)
#define CCCI_IOC_DO_START_MD	_IO(CCCI_IOC_MAGIC, 13)
#define CCCI_IOC_FORCE_MD_ASSERT _IO(CCCI_IOC_MAGIC, 4)		/* 0x4304 */
#define CCCI_IOC_RELOAD_MD_TYPE	_IO(CCCI_IOC_MAGIC, 25)		/* 0x4319, arg: &unsigned int */
#define CCCI_IOC_SET_BOOT_DATA	_IOW(CCCI_IOC_MAGIC, 47, unsigned int[16])	/* 0x4040432F */
/* what stock ccci_mdinit sends before DO_START_MD on this phone (disassembly,
 * see NOTES.md "ccci_mdinit"): md type 12 = ro.vendor.mtk_md1_support, so
 * the runtime data carries the RAT capability (wmid 0x3f) instead of 0;
 * boot data [0] mdlog 0x000F0000 (ro.vendor.md_log_memdump_wait=15 << 16),
 * [1] SBP 0, [2] dump flag 0xFFFFFFFF (= "invalid", keep the kernel default),
 * rest 0 (empty RAT string: kernel default capability) */
/* CCB control (ccci_core.h:72-91,250-264; port_smem.c:430-560, mmap :620) */
#define CCCI_IOC_GET_CCB_CONFIG_LENGTH	0x8004433F
#define CCCI_IOC_GET_CCB_CONFIG		0xC0184340
#define CCCI_IOC_CCB_CTRL_INFO		0xC0104347
#define CCB_CTRL_DEV			"/dev/ccci_ccb_ctrl"
struct ccb_cfg { uint32_t user_id; uint8_t core_id; uint32_t dl_page, ul_page, dl_buff, ul_buff; };
struct ccb_ci { uint32_t user_id, ctrl_offset, ctrl_addr, ctrl_length; };
_Static_assert(sizeof(struct ccb_cfg) == 24, "ccci_ccb_config layout");
_Static_assert(sizeof(struct ccb_ci) == 16, "ccb_ctrl_info layout");
#define MD_TYPE_DEFAULT		12
#define MONITOR			"/dev/ccci_monitor"
#define CONSENT			"/run/modem-consent"
#define STATE_FILE		"/run/mdctl.state"

static volatile sig_atomic_t quit;

static void on_sig(int s)
{
	(void)s;
	quit = 1;
}

static const char *state_name(unsigned int s)
{
	/* include/mt-plat/mtk_ccci_common.h:314-319 */
	static const char * const n[] = { "INVALID", "BOOTING", "READY", "EXCEPTION" };

	return s < 4 ? n[s] : "UNKNOWN";
}

static void put_state(const char *line)
{
	FILE *f = fopen(STATE_FILE ".tmp", "w");

	if (!f)
		return;
	fputs(line, f);
	fclose(f);
	rename(STATE_FILE ".tmp", STATE_FILE);
}

/* stock ccci_ccb_init_users(0): users rel 0..2 (DHL, MDM, META); for each
 * matching config entry one 64-byte slot at base + ctrl_offset * 0x40:
 * +0x14 dl_page +0x18 dl_buff +0x1c 0xEEFF0011, +0x34 ul_page +0x38 ul_buff
 * +0x3c 0xEEFF0011, rest 0. The mapping is uncached (Device): volatile u32
 * stores only, no memset. Return values are logged, never fatal (stock
 * ignores them too). */
static void ccb_init(void)
{
	for (unsigned int rel = 0; rel < 3; rel++) {
		struct ccb_cfg c[64];
		struct ccb_ci ci = { rel, 0, 0, 0 };
		volatile uint32_t *b, *p;
		uint32_t n = 0, k, slots = 0;
		int fd, r;

		fd = open(CCB_CTRL_DEV, O_RDWR | O_CLOEXEC);
		if (fd < 0) {
			printf("CCB user%u open %s: %s\n", rel, CCB_CTRL_DEV, strerror(errno));
			continue;
		}
		r = ioctl(fd, CCCI_IOC_GET_CCB_CONFIG_LENGTH, &n);
		if (r || !n || n > 64) {
			printf("CCB user%u config_length rc=%d n=%u: skip\n", rel, r, n);
			close(fd);
			continue;
		}
		for (k = 0; k < n; k++) {
			memset(&c[k], 0, sizeof(c[k]));
			c[k].user_id = k;
			if (ioctl(fd, CCCI_IOC_GET_CCB_CONFIG, &c[k]))
				c[k].user_id = 0xffffffff;
		}
		r = ioctl(fd, CCCI_IOC_CCB_CTRL_INFO, &ci);
		if (r || !ci.ctrl_length || !ci.ctrl_addr || ci.ctrl_length > 0x10000 ||
		    (uint64_t)ci.ctrl_offset * 0x40 >= ci.ctrl_length) {
			printf("CCB user%u ctrl_info rc=%d addr=0x%x off=%u len=%u: skip\n", rel, r,
			       ci.ctrl_addr, ci.ctrl_offset, ci.ctrl_length);
			close(fd);
			continue;
		}
		b = mmap(NULL, ci.ctrl_length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (b == MAP_FAILED) {
			printf("CCB user%u mmap len=%u: %s\n", rel, ci.ctrl_length, strerror(errno));
			close(fd);
			continue;
		}
		p = b + ci.ctrl_offset * 16;
		for (k = 0; k < n; k++) {
			if (c[k].user_id != rel)
				continue;
			if ((size_t)((p - b) + 16) * 4 > ci.ctrl_length)
				break;
			for (int i = 0; i < 16; i++)
				p[i] = 0;
			p[5] = c[k].dl_page; p[6] = c[k].dl_buff; p[7] = 0xEEFF0011;
			p[13] = c[k].ul_page; p[14] = c[k].ul_buff; p[15] = 0xEEFF0011;
			p += 16;
			slots++;
		}
		printf("CCB user%u ctrl_offset=%u ctrl_length=%u configs=%u slots_written=%u\n",
		       rel, ci.ctrl_offset, ci.ctrl_length, n, slots);
		munmap((void *)b, ci.ctrl_length);
		close(fd);
	}
}

static int hold(int do_start, int do_ccb, long assert_after)
{
	struct sigaction sa;
	struct stat st;
	unsigned int v;
	char line[160];
	long t = 0;
	int fd, r;

	if (do_start && (stat(CONSENT, &st) || !S_ISREG(st.st_mode))) {
		printf("RESULT start=refused why=%s missing\n", CONSENT);
		return 3;
	}
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	fd = open(MONITOR, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		printf("RESULT hold=failed why=open %s: %s\n", MONITOR, strerror(errno));
		return 1;
	}
	printf("HOLD monitor open pid=%d\n", (int)getpid());
	if (do_start) {
		unsigned int md_type = MD_TYPE_DEFAULT;
		unsigned int bd[16] = { 0x000F0000, 0, 0xFFFFFFFF };

		if (do_ccb)
			ccb_init();

		r = ioctl(fd, CCCI_IOC_RELOAD_MD_TYPE, &md_type);
		printf("BOOTCFG reload_md_type=%u rc=%d%s%s\n", md_type, r,
		       r ? " " : "", r ? strerror(errno) : "");
		r = ioctl(fd, CCCI_IOC_SET_BOOT_DATA, bd);
		printf("BOOTCFG set_boot_data=0x%08x,0x%x,0x%08x,0... rc=%d%s%s\n",
		       bd[0], bd[1], bd[2], r, r ? " " : "", r ? strerror(errno) : "");
		prctl(PR_SET_NAME, "ccci_mdinit", 0, 0, 0);
		r = ioctl(fd, CCCI_IOC_DO_START_MD, 0);
		prctl(PR_SET_NAME, "mdctl", 0, 0, 0);
		printf("RESULT start=%s%s\n", r ? "failed why=" : "sent", r ? strerror(errno) : "");
		fflush(stdout);
		/* a failed start still keeps the monitor: the caller stops us */
	}
	while (!quit) {
		v = 0;
		r = ioctl(fd, CCCI_IOC_GET_MD_STATE, &v);
		if (r)
			snprintf(line, sizeof(line), "t=%ld state=failed why=%s\n", t, strerror(errno));
		else
			snprintf(line, sizeof(line), "t=%ld state=%u %s\n", t, v, state_name(v));
		if (assert_after > 0 && t == assert_after && !r && v == 1) {
			int ar = ioctl(fd, CCCI_IOC_FORCE_MD_ASSERT, 0);

			printf("ASSERT t=%ld modem still BOOTING: force assert rc=%d%s%s\n", t, ar,
			       ar ? " " : "", ar ? strerror(errno) : "");
			fflush(stdout);
		}
		put_state(line);
		fputs(line, stdout);
		fflush(stdout);
		sleep(1);
		t++;
	}
	put_state("state=none (holder exited, monitor closed: stop forced)\n");
	printf("HOLD closing the monitor (the kernel forces a modem stop)\n");
	close(fd);
	return 0;
}

int main(int argc, char **argv)
{
	char buf[160];
	FILE *f;

	if (argc >= 2 && !strcmp(argv[1], "hold")) {
		int start = 0, ccb = 0, i, bad = 0;
		long aa = 0;
		char *e;

		for (i = 2; i < argc; i++) {
			if (!strcmp(argv[i], "--start"))
				start = 1;
			else if (!strcmp(argv[i], "--ccb"))
				ccb = 1;
			else if (!strcmp(argv[i], "--assert-after") && i + 1 < argc) {
				aa = strtol(argv[++i], &e, 10);
				if (*e || aa < 1 || aa > 600)
					bad = 1;
			} else
				bad = 1;
		}
		if ((ccb || aa) && !start)
			bad = 1;
		if (!bad)
			return hold(start, ccb, aa);
	}
	if (argc == 2 && !strcmp(argv[1], "state")) {
		f = fopen(STATE_FILE, "r");
		if (!f) {
			printf("state=none (no holder has run)\n");
			return 1;
		}
		if (fgets(buf, sizeof(buf), f))
			fputs(buf, stdout);
		fclose(f);
		return 0;
	}
	fprintf(stderr, "usage: mdctl hold [--start [--ccb] [--assert-after N]] | mdctl state\n");
	return 2;
}
