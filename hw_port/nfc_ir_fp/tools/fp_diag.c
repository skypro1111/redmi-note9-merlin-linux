// SPDX-License-Identifier: GPL-2.0
/*
 * fp_diag: why does the fingerprint reader of the Redmi Note 9 give no
 * answer? Electrical checks around the reader, step by step, each with a
 * verdict. Run through test/fp_diag.sh, which finds the paths.
 *
 * NOT TESTED ON HARDWARE. Needs a boot with dts/merlin-fp-diag.dtbo.
 *
 * Steps (-t pads,power,id):
 *   pads   do the SPI2 controller's CS, clock and MOSI reach GPIO25/27/26,
 *          and does GPIO31 (reset) follow? Sampled in the GPIO input
 *          register while a slow transfer runs.
 *   power  rail off, rail on, reset, in the vendor order; watch the reader's
 *          interrupt line (GPIO8) for a sign of life.
 *   id     both ID reads (Goodix, FPC) in SPI modes 0 and 3 at 100 kHz and
 *          1 MHz, first with MISO (GPIO28) pulled down, then pulled up. A
 *          line nobody drives reads 00 with the pull-down and ff with the
 *          pull-up; a reader that answers reads the same both times.
 *
 * Vendor sources (Xiaomi kernel, drivers/input/fingerprint):
 *   rail: regulator "vldo28", 2.8 V, enabled in gf_probe
 *         (goodix/gf_spi_tee.c:2060-2069), then 10 ms (:2087)
 *   Goodix reset: low 15 ms, high (:370-373), ID read 1 ms later (:2112-2113):
 *         message "F0 00 00", message "F1" + 4 bytes (:1837-1900);
 *         Goodix if byte0 is 04 or 03 and byte3 is 25 (:2116)
 *   FPC reset: high 100 us, low 5 ms, high 100 us (fpc/fpc1022_tee.c:83-85,
 *         :212-223); hardware ID: "FC" + 2 bytes in one message (:793-840);
 *         FPC1022 if 0x10xx (:90-92, :856-857)
 *   SPI mode 0, 8 bits, 1 MHz (gf_spi_tee.c:2041-2043, fpc1022_tee.c:196)
 *
 * The pins are never requested through the GPIO character device, except
 * the reset pin: a request switches a pin to GPIO mode and nothing switches
 * it back. Levels are read in the GPIO input register (/dev/mem, read only).
 * Pull changes on GPIO28 and GPIO8 are written to the pin controller's
 * registers through /dev/mem and put back at exit; -n forbids them.
 *
 * Exit code: 0 a reader was identified, 1 not identified, 2 could not run.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <linux/spi/spidev.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>

#include "gpio_v2.h"
#include "mt6768_pinconf.h"

#define PIN_CS		25
#define PIN_MOSI	26
#define PIN_CLK		27
#define PIN_MISO	28
#define PIN_RST		31
#define PIN_IRQ		8

static struct mt6768_io io;
static int spi_fd = -1, rst_fd = -1;
static const char *rail_state, *reg_dir;
static int may_pull = 1, saved_miso = -1, saved_irq = -1;
static int spi_errors;

static uint64_t now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static void msleep(double ms)
{
	struct timespec ts = { (time_t)(ms / 1e3),
			       (long)((ms - (long)(ms / 1e3) * 1e3) * 1e6) };

	nanosleep(&ts, NULL);
}

static unsigned int din(unsigned int pin)
{
	return mtk_gpio_din(io.gpio, pin);
}

static void restore_pulls(void)
{
	if (saved_miso >= 0)
		mt6768_pull_set(&io, PIN_MISO, saved_miso);
	if (saved_irq >= 0)
		mt6768_pull_set(&io, PIN_IRQ, saved_irq);
	saved_miso = saved_irq = -1;
}

static void on_signal(int sig)
{
	restore_pulls();
	_exit(2);
}

/* Set a pull and remember the first state for the restore. 0 on success. */
static int set_pull(unsigned int pin, int pull)
{
	struct mt6768_pinconf c;
	int *saved = pin == PIN_MISO ? &saved_miso : &saved_irq;

	if (!may_pull)
		return -1;
	mt6768_pinconf_get(&io, pin, &c);
	if (c.pull > PULL_DOWN)
		return -1;
	if (*saved < 0)
		*saved = c.pull;
	if (mt6768_pull_set(&io, pin, pull)) {
		printf("  pull of GPIO%u could not be set (read-back differs)\n", pin);
		return -1;
	}
	msleep(2);
	return 0;
}

static const char *pull_now(unsigned int pin)
{
	struct mt6768_pinconf c;

	mt6768_pinconf_get(&io, pin, &c);
	return mt6768_pull_name(c.pull);
}

/* ---- rail --------------------------------------------------------- */

static int read_word(const char *dir, const char *file, char *buf, size_t n)
{
	char path[256];
	FILE *f;

	buf[0] = 0;
	if (!dir)
		return -1;
	snprintf(path, sizeof(path), "%s/%s", dir, file);
	f = fopen(path, "r");
	if (!f)
		return -1;
	if (!fgets(buf, n, f))
		buf[0] = 0;
	fclose(f);
	buf[strcspn(buf, "\n")] = 0;
	return 0;
}

static int rail_set(int on)
{
	FILE *f;

	if (!rail_state)
		return -1;
	f = fopen(rail_state, "w");
	if (!f)
		return -1;
	fputs(on ? "enabled" : "disabled", f);
	return fclose(f) ? -1 : 0;
}

/* The PMIC's own status bit of the rail: "on", "off", or "" if unknown. */
static const char *rail_status(void)
{
	static char s[32];

	read_word(reg_dir, "status", s, sizeof(s));
	return s;
}

/* ---- SPI ---------------------------------------------------------- */

static int spi_mode(uint8_t mode)
{
	return ioctl(spi_fd, SPI_IOC_WR_MODE, &mode) < 0 ? -errno : 0;
}

static int xfer(struct spi_ioc_transfer *x, int n, uint32_t hz)
{
	int i;

	for (i = 0; i < n; i++) {
		x[i].speed_hz = hz;
		x[i].bits_per_word = 8;
	}
	if (ioctl(spi_fd, SPI_IOC_MESSAGE(n), x) < 0) {
		spi_errors++;
		return -errno;
	}
	return 0;
}

/* id[0]: MISO during the F1 command byte, id[1..4]: the four ID bytes */
static int goodix_id(uint8_t *id, uint32_t hz)
{
	uint8_t a[3] = { 0xF0, 0x00, 0x00 }, tx[5] = { 0xF1 }, rx[5] = { 0 };
	struct spi_ioc_transfer x;
	int r;

	memset(&x, 0, sizeof(x));
	x.tx_buf = (unsigned long)a;
	x.len = 3;
	r = xfer(&x, 1, hz);
	if (r)
		return r;
	memset(&x, 0, sizeof(x));
	x.tx_buf = (unsigned long)tx;
	x.rx_buf = (unsigned long)rx;
	x.len = 5;
	r = xfer(&x, 1, hz);
	memcpy(id, rx, 5);
	return r;
}

/* FPC register read: command byte, then n bytes, chip select low throughout */
static int fpc_read(uint8_t reg, uint8_t *val, int n, uint32_t hz)
{
	uint8_t tx[4] = { 0 }, rx[4] = { 0 };
	struct spi_ioc_transfer x[2];
	int r;

	memset(x, 0, sizeof(x));
	x[0].tx_buf = (unsigned long)&reg;
	x[0].len = 1;
	x[1].tx_buf = (unsigned long)tx;
	x[1].rx_buf = (unsigned long)rx;
	x[1].len = n;
	r = xfer(x, 2, hz);
	memcpy(val, rx, n);
	return r;
}

/* ---- step: pads --------------------------------------------------- */

static int step_pads(void)
{
	static const unsigned int pins[4] = { PIN_CS, PIN_CLK, PIN_MOSI, PIN_MISO };
	enum { NBYTES = 32 };
	uint32_t hz = 20000;
	uint8_t tx[NBYTES], rx[NBYTES];
	struct spi_ioc_transfer x;
	uint64_t t_end, t_low = 0, t_fall = 0, samples = 0, miso_hi = 0, cs_low_n = 0;
	unsigned int edges[4] = { 0 }, last[4], i, v, rst_lo, rst_hi;
	volatile uint32_t *reg = &io.gpio[0x200 / 4];	/* pins 0..31 */
	struct mt6768_pinconf c;
	struct sched_param rt = { .sched_priority = 50 }, normal = { 0 };
	int status = 0, ok = 1, rst_ok;
	pid_t pid;
	double f;

	printf("STEP pads: do the controller's signals reach the pads?\n");

	/* reset pin follows */
	gpio_line_set(rst_fd, 0);
	msleep(2);
	rst_lo = din(PIN_RST);
	gpio_line_set(rst_fd, 1);
	msleep(2);
	rst_hi = din(PIN_RST);
	rst_ok = rst_lo == 0 && rst_hi == 1;
	gpio_line_set(rst_fd, 0);
	mt6768_pinconf_get(&io, PIN_RST, &c);
	printf("  reset GPIO%d: reads %u when driven low, %u when driven high: %s\n",
	       PIN_RST, rst_lo, rst_hi,
	       rst_ok ? "PASS" : c.ies == 0 ?
	       "cannot tell (input buffer of the pin is off)" :
	       "FAIL (the pin does not follow: wrong mode or direction)");

	for (i = 0; i < 4; i++) {
		mt6768_pinconf_get(&io, pins[i], &c);
		if (c.ies != 1)
			printf("  note: input buffer of GPIO%u is off, its level cannot be sampled\n",
			       pins[i]);
	}

	memset(tx, 0x55, sizeof(tx));
	spi_mode(SPI_MODE_0);
again:
	/* best effort: fewer gaps in the sampling (the child inherits it) */
	sched_setscheduler(0, SCHED_FIFO, &rt);
	pid = fork();
	if (pid < 0)
		return 2;
	if (!pid) {
		msleep(20);
		memset(&x, 0, sizeof(x));
		x.tx_buf = (unsigned long)tx;
		x.rx_buf = (unsigned long)rx;
		x.len = NBYTES;
		x.speed_hz = hz;
		x.bits_per_word = 8;
		_exit(ioctl(spi_fd, SPI_IOC_MESSAGE(1), &x) < 0 ? errno & 0x7f : 0);
	}

	v = *reg;
	for (i = 0; i < 4; i++)
		last[i] = (v >> pins[i]) & 1;
	t_end = now_ns() + (hz == 20000 ? 120 : 60) * 1000000ull;
	for (;;) {
		uint64_t now = now_ns();

		if (now >= t_end)
			break;
		v = *reg;
		samples++;
		for (i = 0; i < 4; i++) {
			unsigned int b = (v >> pins[i]) & 1;

			if (b == last[i])
				continue;
			last[i] = b;
			edges[i]++;
			if (i == 0 && !b)
				t_fall = now;
			if (i == 0 && b && t_fall)
				t_low += now - t_fall;
		}
		if (!last[0]) {
			cs_low_n++;
			miso_hi += last[3];
		}
	}
	waitpid(pid, &status, 0);
	sched_setscheduler(0, SCHED_OTHER, &normal);
	if (WEXITSTATUS(status) && hz == 20000) {
		printf("  transfer at 20 kHz refused (%s), trying 100 kHz\n",
		       strerror(WEXITSTATUS(status)));
		hz = 100000;
		memset(edges, 0, sizeof(edges));
		t_low = t_fall = samples = miso_hi = cs_low_n = 0;
		goto again;
	}
	if (WEXITSTATUS(status)) {
		printf("  SPI ERROR: the transfer failed: %s\n", strerror(WEXITSTATUS(status)));
		printf("STEP pads: FAIL (the SPI controller does not complete a transfer: its clock or interrupt, not the reader)\n");
		return 1;
	}

	f = t_low ? edges[1] / 2.0 / (t_low / 1e9) : 0;
	printf("  %u bytes of 0x55 at %u Hz, %llu samples (%.0f kHz sampling)\n",
	       NBYTES, hz, (unsigned long long)samples,
	       samples / (hz == 20000 ? 120.0 : 60.0));
	printf("  CS   GPIO%d: %u edges, low for %.2f ms   (expected 2 edges, about %.1f ms)\n",
	       PIN_CS, edges[0], t_low / 1e6, NBYTES * 8 * 1e3 / hz);
	printf("  CLK  GPIO%d: %u edges, about %.0f Hz     (expected %d edges, %u Hz)\n",
	       PIN_CLK, edges[1], f, NBYTES * 16, hz);
	printf("  MOSI GPIO%d: %u edges                   (expected about %d)\n",
	       PIN_MOSI, edges[2], NBYTES * 8);
	printf("  MISO GPIO%d: high in %.0f%% of the samples while CS was low, %u edges (pull now: %s)\n",
	       PIN_MISO, cs_low_n ? 100.0 * miso_hi / cs_low_n : 0, edges[3],
	       pull_now(PIN_MISO));

	if (edges[0] != 2 || t_low < NBYTES * 8 * 0.8e9 / hz) {
		printf("  CS does not go low for the transfer\n");
		ok = 0;
	}
	if (edges[1] < NBYTES * 16 * 9 / 10 || edges[1] > NBYTES * 16 * 11 / 10) {
		printf("  clock edges are not what was sent\n");
		ok = 0;
	}
	if (edges[2] < NBYTES * 8 * 8 / 10) {
		printf("  MOSI does not carry the data\n");
		ok = 0;
	}
	if (ok && rst_ok)
		printf("STEP pads: PASS (function 2 of GPIO25/26/27 is SPI2 and the controller drives them; reset follows)\n");
	else if (ok)
		printf("STEP pads: PASS for SPI, reset pin see above\n");
	else
		printf("STEP pads: FAIL (CS, clock or MOSI do not reach the pads: pinmux or pad selection. If the input buffers are off, this step proves nothing; see the pin table)\n");
	return ok ? 0 : 1;
}

/* ---- step: power -------------------------------------------------- */

/* Release reset and watch the interrupt line for `ms` milliseconds. */
static void release_reset_watch_irq(int ms)
{
	unsigned int startv = din(PIN_IRQ), lastv = startv, edges = 0;
	uint64_t t0, t_end, first = 0;

	gpio_line_set(rst_fd, 1);
	t0 = now_ns();
	t_end = t0 + (uint64_t)ms * 1000000ull;

	while (now_ns() < t_end) {
		unsigned int v = din(PIN_IRQ);

		if (v != lastv) {
			lastv = v;
			edges++;
			if (v && !first)
				first = now_ns() - t0;
		}
	}
	printf("  interrupt GPIO%d (pull %s): %u with reset low, %u %d ms after reset went high, %u edges",
	       PIN_IRQ, pull_now(PIN_IRQ), startv, lastv, ms, edges);
	if (first)
		printf(", first rise %.2f ms after reset went high", first / 1e6);
	printf("\n");
	if (first || (startv == 0 && lastv == 1))
		printf("  INFO: the interrupt line rose after reset: something on it is alive (FPC readers raise it after a reset; recalled from the FPC1020 family, not verified for this part)\n");
	else if (lastv == 1)
		printf("  INFO: the interrupt line is high all the time: driven or pulled up from outside\n");
	else
		printf("  INFO: the interrupt line stays low: no sign of life (not a proof: not every reader raises it)\n");
}

static int step_power(void)
{
	int ok = 1, stays_on = 0, blind = 0;

	printf("STEP power: rail and reset in the vendor order\n");
	set_pull(PIN_IRQ, PULL_DOWN);
	set_pull(PIN_MISO, PULL_DOWN);
	gpio_line_set(rst_fd, 0);

	if (rail_state) {
		if (rail_set(0)) {
			printf("  cannot write %s: %s\n", rail_state, strerror(errno));
			ok = 0;
		}
		msleep(300);
		printf("  rail off for 300 ms: PMIC status \"%s\" (expected off); MISO %u, interrupt %u (expected 0 0)\n",
		       rail_status(), din(PIN_MISO), din(PIN_IRQ));
		if (!*rail_status())
			blind = 1;
		else if (strcmp(rail_status(), "off"))
			ok = 0, stays_on = !strcmp(rail_status(), "on");
		rail_set(1);
		msleep(10);		/* gf_probe: mdelay(10) */
		printf("  rail on, 10 ms: PMIC status \"%s\" (expected on); MISO %u, interrupt %u\n",
		       rail_status(), din(PIN_MISO), din(PIN_IRQ));
		if (*rail_status() && strcmp(rail_status(), "on"))
			ok = 0;
	} else {
		printf("  no switchable rail in this device tree (no regulator-output node): reset only; PMIC status \"%s\"\n",
		       rail_status());
	}

	msleep(15);			/* gf_hw_power_enable: reset low 15 ms */
	release_reset_watch_irq(100);

	if (!rail_state)
		printf("STEP power: SKIPPED the rail part (reset done)\n");
	else if (blind)
		printf("STEP power: SKIPPED the verdict (the rail was switched, but the PMIC status cannot be read: no -G regulator directory)\n");
	else if (ok)
		printf("STEP power: PASS (the PMIC switches vldo28 off and on; whether the reader hangs on that rail is what the next step shows)\n");
	else if (stays_on)
		printf("STEP power: FAIL (vldo28 stays on while Linux has it disabled: the reader was powered all the time and got no power cycle. Linux clears enable bit EN_0, PMIC register 0x1d32 bit 0; the status bit also follows the second enable EN_1, register 0x1d40 bit 0, which a boot stage may have set: read both)\n");
	else
		printf("STEP power: FAIL (the PMIC status of vldo28 does not follow the switch: the rail does not come on, see the regulator lines above)\n");
	return ok && !blind ? 0 : 1;
}

/* ---- step: id ----------------------------------------------------- */

enum { SEEN_00 = 1, SEEN_FF = 2, SEEN_OTHER = 4 };
enum { GOODIX, FPC_HWID, FPC_HWID_ONE, FPC_IRQ };

/* FPC hardware ID as one 3-byte transfer: chip select cannot rise inside it */
static int fpc_hwid_one(uint8_t *val, uint32_t hz)
{
	uint8_t tx[3] = { 252, 0, 0 }, rx[3] = { 0 };
	struct spi_ioc_transfer x;
	int r;

	memset(&x, 0, sizeof(x));
	x.tx_buf = (unsigned long)tx;
	x.rx_buf = (unsigned long)rx;
	x.len = 3;
	r = xfer(&x, 1, hz);
	val[0] = rx[1];
	val[1] = rx[2];
	return r;
}

static int classify(const uint8_t *b, int n)
{
	int i, r = 0;

	for (i = 0; i < n; i++)
		r |= b[i] == 0x00 ? SEEN_00 : b[i] == 0xff ? SEEN_FF : SEEN_OTHER;
	return r;
}

struct rd {
	int err;		/* 0 or a negative errno of the transfer */
	uint8_t b[8];
	unsigned int cs_low;	/* samples taken while CS was low */
	unsigned int miso_hi;	/* of those, MISO pad high */
	unsigned int cs_falls;	/* times CS was seen going low */
};

/*
 * One ID read, done by a child process, while this process samples the pads:
 * what does the MISO pad itself show while CS is low? Compared with the
 * bytes the controller returns, this tells a silent line from a controller
 * that is not listening to the pad.
 */
static void sampled_read(int kind, uint32_t hz, struct rd *o)
{
	struct sched_param rt = { .sched_priority = 50 }, normal = { 0 };
	volatile uint32_t *reg = &io.gpio[0x200 / 4];
	struct { int err; uint8_t b[8]; } m;
	uint64_t t_end;
	unsigned int cs_last = 1;
	int p[2], status;
	pid_t pid;

	memset(o, 0, sizeof(*o));
	memset(&m, 0, sizeof(m));
	if (pipe(p) < 0) {
		o->err = -errno;
		return;
	}
	sched_setscheduler(0, SCHED_FIFO, &rt);
	pid = fork();
	if (!pid) {
		close(p[0]);
		msleep(3);
		if (kind == GOODIX)
			m.err = goodix_id(m.b, hz);
		else if (kind == FPC_HWID_ONE)
			m.err = fpc_hwid_one(m.b, hz);
		else
			m.err = fpc_read(kind == FPC_HWID ? 252 : 24, m.b,
					 kind == FPC_HWID ? 2 : 1, hz);
		if (write(p[1], &m, sizeof(m)) != sizeof(m))
			_exit(1);
		_exit(0);
	}
	close(p[1]);
	/* 3 ms wait, at most 9 bytes on the wire, 10 ms of margin */
	t_end = now_ns() + 13000000ull + 9 * 8 * 1000000000ull / hz;
	while (pid > 0 && now_ns() < t_end) {
		uint32_t v = *reg;

		if (!((v >> PIN_CS) & 1)) {
			o->cs_low++;
			o->miso_hi += (v >> PIN_MISO) & 1;
			o->cs_falls += cs_last;
			cs_last = 0;
		} else {
			cs_last = 1;
		}
	}
	if (pid > 0)
		waitpid(pid, &status, 0);
	sched_setscheduler(0, SCHED_OTHER, &normal);
	if (pid < 0 || read(p[0], &m, sizeof(m)) != sizeof(m))
		m.err = -EIO;
	close(p[0]);
	o->err = m.err;
	memcpy(o->b, m.b, sizeof(o->b));
	if (o->err)
		spi_errors++;
}

static void print_pad(const struct rd *o)
{
	if (o->cs_low)
		printf("  [CS went low %u time%s; MISO pad high in %u%% of %u samples while CS low; idle after: %u]",
		       o->cs_falls, o->cs_falls == 1 ? "" : "s",
		       100 * o->miso_hi / o->cs_low, o->cs_low, din(PIN_MISO));
	else
		printf("  [CS was never seen low; MISO idle: %u]", din(PIN_MISO));
}

static int goodix_found, fpc_found, fpc_cs_split;
static uint16_t fpc_hwid;
/* over all reads of a pass: samples with CS low, and MISO pad high in them */
static unsigned int pad_low_n, pad_hi_n;

/* One pass over both readers, both modes, both clocks. Returns SEEN_* bits. */
static int id_pass(const char *pull)
{
	static const uint32_t speeds[2] = { 100000, 1000000 };
	int seen = 0, m, s, r;
	struct rd o;

	pad_low_n = pad_hi_n = 0;
	printf("  -- MISO pull %s, idle level %u\n", pull, din(PIN_MISO));

	gpio_line_set(rst_fd, 0);
	msleep(15);
	gpio_line_set(rst_fd, 1);
	msleep(5);
	for (m = 0; m < 4; m += 3) {
		for (s = 0; s < 2; s++) {
			printf("  Goodix  mode %d %7u Hz: ", m, speeds[s]);
			r = spi_mode(m);
			if (r) {
				printf("the controller refuses this mode: %s\n", strerror(-r));
				continue;
			}
			sampled_read(GOODIX, speeds[s], &o);
			if (o.err) {
				printf("SPI ERROR: %s\n", strerror(-o.err));
				continue;
			}
			printf("%02x %02x %02x %02x (during the command byte: %02x)",
			       o.b[1], o.b[2], o.b[3], o.b[4], o.b[0]);
			print_pad(&o);
			if ((o.b[1] == 0x04 || o.b[1] == 0x03) && o.b[4] == 0x25) {
				printf("  <- Goodix ID");
				goodix_found++;
			}
			printf("\n");
			seen |= classify(o.b + 1, 4);
			pad_low_n += o.cs_low;
			pad_hi_n += o.miso_hi;
		}
	}
	spi_mode(SPI_MODE_0);

	/*
	 * Like the vendor kernel: the FPC commands are only sent to a reader
	 * that did not answer as a Goodix.
	 */
	if (goodix_found)
		return seen;
	gpio_line_set(rst_fd, 0);
	msleep(5);
	gpio_line_set(rst_fd, 1);
	msleep(2);
	for (m = 0; m < 4; m += 3) {
		for (s = 0; s < 2; s++) {
			printf("  FPC     mode %d %7u Hz: ", m, speeds[s]);
			r = spi_mode(m);
			if (r) {
				printf("the controller refuses this mode: %s\n", strerror(-r));
				continue;
			}
			sampled_read(FPC_HWID, speeds[s], &o);
			if (o.err) {
				printf("SPI ERROR: %s\n", strerror(-o.err));
				continue;
			}
			printf("%02x %02x", o.b[0], o.b[1]);
			print_pad(&o);
			if (o.cs_falls > 1) {
				/* the reader saw two commands, not one: this read says nothing */
				printf("  <- INVALID: CS rose between command and data");
				fpc_cs_split++;
			} else if (o.b[0] == 0x10) {
				printf("  <- FPC1022 hardware ID");
				fpc_found++;
				fpc_hwid = o.b[0] << 8 | o.b[1];
			}
			printf("\n");
			if (o.cs_falls <= 1) {
				seen |= classify(o.b, 2);
				pad_low_n += o.cs_low;
				pad_hi_n += o.miso_hi;
			}

			/* the same read as one transfer */
			printf("  FPC 1x  mode %d %7u Hz: ", m, speeds[s]);
			sampled_read(FPC_HWID_ONE, speeds[s], &o);
			if (o.err) {
				printf("SPI ERROR: %s\n", strerror(-o.err));
				continue;
			}
			printf("%02x %02x", o.b[0], o.b[1]);
			print_pad(&o);
			if (o.b[0] == 0x10) {
				printf("  <- FPC1022 hardware ID");
				fpc_found++;
				fpc_hwid = o.b[0] << 8 | o.b[1];
			}
			printf("\n");
			seen |= classify(o.b, 2);
			pad_low_n += o.cs_low;
			pad_hi_n += o.miso_hi;
		}
	}
	if (fpc_cs_split)
		printf("  note: the controller lifts CS between the two transfers of the vendor-style FPC read; only the \"FPC 1x\" lines count\n");
	spi_mode(SPI_MODE_0);
	/* FPC102x interrupt register, read without clear */
	sampled_read(FPC_IRQ, 100000, &o);
	if (!o.err)
		printf("  FPC interrupt register (0x18): %02x  (an FPC reader shows ff after a reset; family behaviour, not verified)\n", o.b[0]);
	return seen;
}

static int step_id(void)
{
	int down = 0, up = 0, as_is = 0;
	unsigned int down_pad = 0, down_n = 0;

	printf("STEP id: ID reads, MISO pulled down, then pulled up\n");
	gpio_line_set(rst_fd, 1);
	if (!set_pull(PIN_MISO, PULL_DOWN)) {
		down = id_pass("down");
		down_n = pad_low_n;
		down_pad = pad_low_n ? 100 * pad_hi_n / pad_low_n : 0;
		set_pull(PIN_MISO, PULL_UP);
		up = id_pass("up");
		restore_pulls();
	} else {
		printf("  the pull of MISO cannot be changed from here (-n, or the decode disagrees with the kernel): one pass with the pull as configured\n");
		as_is = id_pass(pull_now(PIN_MISO));
	}
	spi_mode(SPI_MODE_0);

	if (goodix_found || fpc_found) {
		if (goodix_found && fpc_found)
			printf("STEP id: both ID tests matched, which cannot be: look at the bytes\n");
		else if (goodix_found)
			printf("STEP id: PASS, Goodix reader (ID 04/03 .. .. 25 as the vendor driver wants)\n");
		else
			printf("STEP id: PASS, FPC1022 (hardware ID 0x%04x)\n", fpc_hwid);
		return goodix_found && fpc_found;
	}
	if (spi_errors && !(down | up | as_is)) {
		printf("STEP id: FAIL, every transfer ended in an SPI error: the controller, not the reader\n");
		return 1;
	}
	if (as_is) {
		printf("STEP id: FAIL, no ID. Without the pull test nothing more can be said: %s\n",
		       as_is == SEEN_FF ? "all ff" : as_is == SEEN_00 ? "all 00" : "mixed bytes");
		return 1;
	}
	if (down == SEEN_00 && up == SEEN_FF)
		printf("STEP id: FAIL, NOBODY DRIVES MISO: the bytes follow the pad's pull (00 pulled down, ff pulled up). The reader is silent: not powered, not connected, held in reset, or dead\n");
	else if (down == SEEN_FF && up == SEEN_FF && !down_n)
		printf("STEP id: FAIL, ff with both pulls, and the pads could not be sampled during the reads: MISO held high, or the controller not listening to the pad; cannot tell which\n");
	else if (down == SEEN_FF && up == SEEN_FF && down_pad < 20)
		printf("STEP id: FAIL, THE CONTROLLER DOES NOT LISTEN TO THE MISO PAD: it returns ff while the pad itself was low in %u%% of the samples with CS low and the pull-down on. Pad selection or pinmux of MISO, not the reader\n",
		       100 - down_pad);
	else if (down == SEEN_FF && up == SEEN_FF)
		printf("STEP id: FAIL, MISO IS HELD HIGH against the pull-down while CS is low (pad high in %u%% of the samples): something drives or pulls it up harder than the pad. If the idle level printed beside the reads is 0, it is something that CS selects\n",
		       down_pad);
	else if (down == SEEN_00 && up == SEEN_00)
		printf("STEP id: FAIL, MISO IS HELD LOW against the pull-up: a reader in reset or without supply clamping the line, or a short\n");
	else
		printf("STEP id: FAIL, no known ID, but the line is not simply following the pull (pull-down pass: %s%s%s, pull-up pass: %s%s%s): something answers; unknown reader, wrong mode, or a marginal connection. Look at the bytes\n",
		       down & SEEN_00 ? "00 " : "", down & SEEN_FF ? "ff " : "",
		       down & SEEN_OTHER ? "other" : "",
		       up & SEEN_00 ? "00 " : "", up & SEEN_FF ? "ff " : "",
		       up & SEEN_OTHER ? "other" : "");
	return 1;
}

int main(int argc, char **argv)
{
	const char *spi = "/dev/spidev2.0", *chip_path = NULL, *steps = "pads,power,id";
	int opt, chip;

	while ((opt = getopt(argc, argv, "s:c:R:G:t:n")) != -1) {
		switch (opt) {
		case 's': spi = optarg; break;
		case 'c': chip_path = optarg; break;
		case 'R': rail_state = optarg; break;
		case 'G': reg_dir = optarg; break;
		case 't': steps = optarg; break;
		case 'n': may_pull = 0; break;
		default:
			fprintf(stderr,
				"usage: %s [-s /dev/spidevB.C] [-c /dev/gpiochipN] [-R rail state file] [-G regulator sysfs dir] [-t pads,power,id] [-n]\n",
				argv[0]);
			return 2;
		}
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	if (mt6768_io_open(&io, may_pull)) {
		if (!may_pull || mt6768_io_open(&io, 0))
			return 2;
		may_pull = 0;
	}
	spi_fd = open(spi, O_RDWR | O_CLOEXEC);
	if (spi_fd < 0 || spi_mode(SPI_MODE_0)) {
		perror(spi);
		return 2;
	}
	chip = gpio_chip_open(chip_path, 160);
	rst_fd = chip < 0 ? -1 : gpio_line_request(chip, PIN_RST, 1, 0, "fp-reset");
	if (rst_fd < 0) {
		fprintf(stderr, "reset GPIO%d: %s\n", PIN_RST, strerror(errno));
		return 2;
	}
	atexit(restore_pulls);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);

	if (strstr(steps, "pads"))
		step_pads();
	if (strstr(steps, "power"))
		step_power();
	else
		gpio_line_set(rst_fd, 1);
	if (strstr(steps, "id"))
		step_id();

	/* leave the reader as the vendor driver does: rail on, reset released */
	gpio_line_set(rst_fd, 1);
	restore_pulls();
	return (goodix_found || fpc_found) && !(goodix_found && fpc_found) ? 0 : 1;
}
