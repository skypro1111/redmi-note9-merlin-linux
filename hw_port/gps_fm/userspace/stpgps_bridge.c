// SPDX-License-Identifier: GPL-2.0
/*
 * stpgps_bridge: bring-up and bridge tool for the GPS part of the MediaTek combo chip
 * (MT6631 behind the MT6768 connsys block), on top of gps_drv.ko (/dev/stpgps).
 *
 * What /dev/stpgps is (vendor connectivity/gps/stp_chrdev_gps.c):
 *   open()   switches the GPS function on through WMT (GPS_open, line 1014: VCN28, the LNA
 *            enable pin, WMT "function on"), close() switches it off (GPS_close, line 1083)
 *   read()/write()  the raw byte stream of STP channel 2 (GPS_TASK_INDX) to and from the GPS
 *            core. The kernel does not look into it.
 *   poll()   added by our port (kernel/fixups/port74_gps_fm.py); the vendor driver has none
 *   ioctl()  plain small numbers, no _IO() encoding (lines 58-72)
 *
 * The chip does NOT send NMEA. On stock the stream is the private protocol between MediaTek's
 * positioning library (libmnl, inside the mnld daemon) and the GPS core; the position is
 * computed on the host. So this tool does not make a fix by itself. It gives:
 *
 *   info                 open the device (GPS on), print the driver's ioctl answers
 *   fwtick [-n N]        ask the GPS firmware for its tick counter N times, 1 s apart, through
 *                        WMT (ioctl 17, GPS_fwctl): the first proof that needs no sky and no
 *                        MediaTek library. Uses GPS_FWCTL_OPCODE_LOG_CFG with "log off", the
 *                        command of GPS_fwlog_ctrl_inner() (stp_chrdev_gps.c:487-545). Reply:
 *                        byte 0 firmware status (0 = ok), byte 1 the opcode
 *                        (stp_chrdev_gps.c:582-583), bytes 2-5 the firmware tick (535-540).
 *   fwctl HEX...         any other GPS firmware control command (first byte = opcode, gps.h:53-62)
 *   listen [-t S] [-o F] GPS on, hexdump whatever the core sends for S seconds (default 10);
 *                        frames of the form AA F0 ... AA 0F are also shown decoded (see below)
 *   send [-t S] HEX...   write raw bytes, then listen
 *   frame [-t S] TYPE HEX...   build one AA F0 frame of message TYPE (hex, e.g. fe08) and send it
 *   pty [-l LINK]        GPS on; a pseudo-terminal that carries the raw stream both ways, for a
 *                        host-side engine that wants a serial port instead of /dev/stpgps
 *   nmea-pty [-l LINK]   no chip access: copies NMEA sentences with a valid checksum from stdin
 *                        to a pseudo-terminal for gpsd. Glue for whichever host engine produces
 *                        the sentences (default LINK /run/stpgps/nmea)
 *
 * The AA F0 framing in "listen"/"frame" is NOT from MediaTek source. It is the layout published
 * by the opengps-mtk project for an older chip (MT6755 + MT6625L), worked out from mnld traffic:
 *   AA F0 | len:u16le (low 12 bits = type+payload+cksum bytes) | type:u16le | payload |
 *   cksum:u16le (sum of the bytes from len to the end of payload) | AA 0F
 *   inside a frame AA is sent as DE DF and DE as DE E0; chip->host payload is ror3(b ^ 0xCA)
 * Whether the MT6631 core uses it is not known: "listen" shows the raw bytes first for that
 * reason, and "frame" is an experiment, not a proof.
 *
 * Build: gcc -O2 -Wall -static -o stpgps_bridge stpgps_bridge.c
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define DEV_STPGPS "/dev/stpgps"

/* stp_chrdev_gps.c:58-72 */
#define COMBO_IOC_GPS_IC_HW_VERSION	7
#define COMBO_IOC_GPS_IC_FW_VERSION	8
#define COMBO_IOC_RTC_FLAG		10
#define COMBO_IOC_CO_CLOCK_FLAG		11
#define COMBO_IOC_WMT_STATUS		13
#define COMBO_IOC_GET_GPS_LNA_PIN	16
#define COMBO_IOC_GPS_FWCTL		17

/* gps.h:53-62 */
#define GPS_FWCTL_OPCODE_LOG_CFG	6

/* stp_chrdev_gps.c:377-386 */
struct gps_fwctl_data {
	uint32_t size;
	uint32_t tx_len;
	uint32_t rx_max;
	uint32_t pad;
	uint64_t p_tx_buf;
	uint64_t p_rx_buf;
	uint64_t p_rx_len;
	uint64_t p_reserved;
};
#define GPS_FWCTL_BUF_MAX 128	/* stp_chrdev_gps.c:388 */

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void hexdump(FILE *f, const char *tag, const uint8_t *b, int n)
{
	for (int o = 0; o < n; o += 16) {
		fprintf(f, "%s%04x ", tag, o);
		for (int i = 0; i < 16; i++)
			fprintf(f, o + i < n ? " %02x" : "   ", o + i < n ? b[o + i] : 0);
		fprintf(f, "  ");
		for (int i = 0; i < 16 && o + i < n; i++)
			fputc(isprint(b[o + i]) ? b[o + i] : '.', f);
		fputc('\n', f);
	}
}

/* "aa f0 01", "aaf001" or several arguments -> bytes */
static int parse_hex(int argc, char **argv, uint8_t *out, int max)
{
	int n = 0, hi = -1;

	for (int a = 0; a < argc; a++)
		for (const char *p = argv[a]; *p; p++) {
			int v;

			if (isspace((unsigned char)*p) || *p == ':' || *p == ',')
				continue;
			if (!isxdigit((unsigned char)*p)) {
				fprintf(stderr, "not hex: '%s'\n", argv[a]);
				return -1;
			}
			v = isdigit((unsigned char)*p) ? *p - '0' : tolower((unsigned char)*p) - 'a' + 10;
			if (hi < 0) {
				hi = v;
			} else {
				if (n >= max) {
					fprintf(stderr, "more than %d bytes\n", max);
					return -1;
				}
				out[n++] = hi << 4 | v;
				hi = -1;
			}
		}
	if (hi >= 0) {
		fprintf(stderr, "odd number of hex digits\n");
		return -1;
	}
	return n;
}

static int gps_open(int flags)
{
	int fd = open(DEV_STPGPS, O_RDWR | O_NOCTTY | flags);

	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", DEV_STPGPS, strerror(errno));
		if (errno == ENOENT)
			fprintf(stderr, "  gps_drv.ko is not loaded (modprobe gps_drv, after connsys-up)\n");
		else if (errno == ENODEV)
			fprintf(stderr, "  WMT could not switch the GPS function on, or STP is not ready: "
				"is the chip powered (wmt_loader --on)? is WMT_SOC.cfg in /lib/firmware? see dmesg\n");
		else if (errno == EPERM)
			fprintf(stderr, "  a whole-chip reset is in progress, try again\n");
		return -1;
	}
	fprintf(stderr, "%s open: GPS function is on (closing switches it off)\n", DEV_STPGPS);
	return fd;
}

/* ---------------------------------------------------------------- info --- */

static int cmd_info(void)
{
	int fd = gps_open(0);
	uint32_t v;
	int r;

	if (fd < 0)
		return 1;
	/* both come from WMT's cached chip information, not from the GPS core */
	v = 0;
	r = ioctl(fd, COMBO_IOC_GPS_IC_HW_VERSION, &v);
	printf("connsys HW version   : %s0x%04x   (this phone's WMT log: 0x8a00)\n", r < 0 ? "ioctl failed, " : "", v);
	v = 0;
	r = ioctl(fd, COMBO_IOC_GPS_IC_FW_VERSION, &v);
	printf("connsys FW version   : %s0x%04x\n", r < 0 ? "ioctl failed, " : "", v);
	r = ioctl(fd, COMBO_IOC_CO_CLOCK_FLAG, 0);
	printf("co-clock flag        : %d   (WMT_SOC.cfg co_clock_flag; this phone: 1 = GPS runs on the shared 26 MHz)\n", r);
	r = ioctl(fd, COMBO_IOC_RTC_FLAG, 0);
	printf("RTC low-power flag   : %d\n", r);
	v = 0xffffffff;
	r = ioctl(fd, COMBO_IOC_GET_GPS_LNA_PIN, &v);
	if (v == 0xffffffff)
		printf("GPS LNA pin          : not known to WMT: the consys node has no gps_lna pinctrl states, "
		       "the LNA is NOT enabled (apply dts/mt6768-xiaomi-merlin-gps-fm.dtso)\n");
	else
		printf("GPS LNA pin          : GPIO%u   (stock: 94)\n", v);
	r = ioctl(fd, COMBO_IOC_WMT_STATUS, 0);
	printf("WMT status           : %d   (0 = normal)\n", r);
	close(fd);
	return 0;
}

/* --------------------------------------------------------------- fwctl --- */

/* One GPS firmware control command through WMT. Returns the reply length, or -1. */
static int fwctl(int fd, const uint8_t *tx, int tx_len, uint8_t *rx, int rx_max)
{
	struct gps_fwctl_data d;
	uint32_t rx_len = 0;

	memset(&d, 0, sizeof(d));
	d.size = sizeof(d);
	d.tx_len = tx_len;
	d.rx_max = rx_max;
	d.p_tx_buf = (uintptr_t)tx;
	d.p_rx_buf = (uintptr_t)rx;
	d.p_rx_len = (uintptr_t)&rx_len;
	if (ioctl(fd, COMBO_IOC_GPS_FWCTL, &d) < 0) {
		/* the driver answers EFAULT for "unknown ioctl" and for "no (valid) reply" alike */
		fprintf(stderr, "GPS_FWCTL ioctl: %s (no reply from the GPS firmware, or the driver was "
			"built without GPS_FWCTL_IOCTL_SUPPORT; dmesg has a GPS_fwctl line)\n", strerror(errno));
		return -1;
	}
	return rx_len > (uint32_t)rx_max ? rx_max : (int)rx_len;
}

static int cmd_fwtick(int count)
{
	int fd = gps_open(0), ok = 0;
	uint32_t prev = 0;

	if (fd < 0)
		return 1;
	for (int i = 0; i < count && !stop; i++) {
		uint8_t tx[17] = { GPS_FWCTL_OPCODE_LOG_CFG, 0 /* log off */ }, rx[GPS_FWCTL_BUF_MAX];
		struct timespec rt;
		uint32_t ms = (uint32_t)(now() * 1000), tick;
		int n;

		/* layout of GPS_fwlog_ctrl_inner(): [5..8] local ms, [9..12] utc usec, [13..16] utc sec */
		clock_gettime(CLOCK_REALTIME, &rt);
		memcpy(tx + 5, &ms, 4);
		uint32_t us = rt.tv_nsec / 1000, s = rt.tv_sec;
		memcpy(tx + 9, &us, 4);
		memcpy(tx + 13, &s, 4);
		n = fwctl(fd, tx, sizeof(tx), rx, sizeof(rx));
		if (n < 0)
			break;
		hexdump(stdout, "reply ", rx, n);
		if (n >= 6 && rx[0] == 0 && rx[1] == GPS_FWCTL_OPCODE_LOG_CFG) {
			memcpy(&tick, rx + 2, 4);
			printf("GPS firmware answered: status 0, opcode 6, fw_tick %u%s\n", tick,
			       i && tick != prev ? " (advanced)" : "");
			if (i && tick != prev)
				ok = 1;
			if (count == 1)
				ok = 1;
			prev = tick;
		} else {
			printf("unexpected reply (want >= 6 bytes: 00 06 tick[4])\n");
		}
		if (i + 1 < count)
			sleep(1);
	}
	close(fd);
	printf(ok ? "PASS: the GPS firmware in the connsys MCU is alive\n" : "FAIL\n");
	return ok ? 0 : 1;
}

static int cmd_fwctl(int argc, char **argv)
{
	uint8_t tx[GPS_FWCTL_BUF_MAX], rx[GPS_FWCTL_BUF_MAX];
	int n = parse_hex(argc, argv, tx, sizeof(tx)), fd, r;

	if (n <= 0)
		return 2;
	fd = gps_open(0);
	if (fd < 0)
		return 1;
	r = fwctl(fd, tx, n, rx, sizeof(rx));
	if (r >= 0) {
		printf("reply, %d bytes (byte 0 = firmware status, 0 is ok; byte 1 = opcode):\n", r);
		hexdump(stdout, "  ", rx, r);
	}
	close(fd);
	return r < 0;
}

/* ------------------------------------------------- AA F0 frames (assumed) --- */

static int frame_encode(uint16_t type, const uint8_t *pl, int n, uint8_t *out)
{
	uint8_t body[4 + 4096 + 2];
	int len = 2 + n + 2, o = 0, b = 0;
	unsigned sum = 0;

	body[b++] = len & 0xff;
	body[b++] = (len >> 8) & 0x0f;
	body[b++] = type & 0xff;
	body[b++] = type >> 8;
	memcpy(body + b, pl, n);
	b += n;
	for (int i = 0; i < b; i++)
		sum += body[i];
	body[b++] = sum & 0xff;
	body[b++] = (sum >> 8) & 0xff;
	out[o++] = 0xaa;
	out[o++] = 0xf0;
	for (int i = 0; i < b; i++) {
		if (body[i] == 0xaa) {
			out[o++] = 0xde;
			out[o++] = 0xdf;
		} else if (body[i] == 0xde) {
			out[o++] = 0xde;
			out[o++] = 0xe0;
		} else {
			out[o++] = body[i];
		}
	}
	out[o++] = 0xaa;
	out[o++] = 0x0f;
	return o;
}

/* Looks for complete frames in the stream seen so far and prints them. */
static uint8_t acc[65536];
static int acc_len;

static void frames_feed(const uint8_t *b, int n)
{
	if (n > (int)sizeof(acc) - acc_len)
		acc_len = 0;
	memcpy(acc + acc_len, b, n);
	acc_len += n;
	for (;;) {
		uint8_t *s = memmem(acc, acc_len, "\xaa\xf0", 2), *e, u[8192];
		int ul = 0, len, used;
		unsigned sum = 0;

		if (!s)
			break;
		e = memmem(s + 2, acc + acc_len - (s + 2), "\xaa\x0f", 2);
		if (!e)
			break;
		for (uint8_t *p = s + 2; p < e && ul < (int)sizeof(u); p++) {
			if (*p == 0xde && p + 1 < e && (p[1] == 0xdf || p[1] == 0xe0))
				u[ul++] = *++p == 0xdf ? 0xaa : 0xde;
			else
				u[ul++] = *p;
		}
		used = e + 2 - acc;
		if (ul >= 6) {
			len = (u[0] | u[1] << 8) & 0x0fff;
			for (int i = 0; i < ul - 2; i++)
				sum += u[i];
			printf("  frame type %02x%02x seq %d, %d payload bytes, length %s, checksum %s\n",
			       u[3], u[2], u[1] >> 4, ul - 6, ul == 2 + len ? "ok" : "BAD",
			       (sum & 0xffff) == (unsigned)(u[ul - 2] | u[ul - 1] << 8) ? "ok" : "BAD");
			if (ul > 6) {
				uint8_t d[8192];

				hexdump(stdout, "    as sent     ", u + 4, ul - 6);
				for (int i = 0; i < ul - 6; i++) {
					uint8_t c = u[4 + i] ^ 0xca;

					d[i] = (c >> 3) | (c << 5);
				}
				hexdump(stdout, "    ror3(^0xCA) ", d, ul - 6);
			}
		}
		memmove(acc, acc + used, acc_len - used);
		acc_len -= used;
	}
}

static int write_retry(int fd, const uint8_t *b, int n)
{
	/* One write() becomes one STP packet, and the packet header has 12 bits for the length
	 * (stp_core.c, full-set branch of mtk_wcn_stp_send_data) while GPS_write accepts up to
	 * 16384 bytes: anything over 4095 bytes in one call would go out with a wrong length.
	 * So at most 4095 bytes per call. ENOSPC: no room in the STP window right now
	 * (GPS_write, stp_chrdev_gps.c:263). */
	for (int i = 0; i < 400 && n > 0;) {
		ssize_t w = write(fd, b, n > 4095 ? 4095 : n);

		if (w > 0) {
			b += w;
			n -= w;
			continue;
		}
		if (w < 0 && errno != ENOSPC && errno != EAGAIN && errno != EINTR)
			break;
		i++;
		usleep(5000);
	}
	if (n == 0)
		return 0;
	fprintf(stderr, "write %s: %s\n", DEV_STPGPS, strerror(errno));
	return -1;
}

static int listen_loop(int fd, double secs, FILE *raw)
{
	double t0 = now();
	long total = 0;

	while (!stop && now() - t0 < secs) {
		struct pollfd p = { .fd = fd, .events = POLLIN };
		uint8_t b[4096];
		ssize_t r;

		poll(&p, 1, 100);
		r = read(fd, b, sizeof(b));
		if (r < 0 && (errno == EAGAIN || errno == EINTR)) {
			/* a driver without poll() says "readable" at once: do not spin */
			if (p.revents & POLLIN)
				usleep(20000);
			continue;
		}
		if (r < 0) {
			fprintf(stderr, "read %s: %s%s\n", DEV_STPGPS, strerror(errno),
				errno == EIO ? " (whole-chip reset)" : "");
			return -1;
		}
		if (r == 0) {
			usleep(20000);
			continue;
		}
		total += r;
		printf("%8.3f s  %zd bytes from the GPS core\n", now() - t0, r);
		hexdump(stdout, "  ", b, r);
		if (raw) {
			fwrite(b, 1, r, raw);
			fflush(raw);
		}
		frames_feed(b, r);
		fflush(stdout);
	}
	printf("%ld bytes received in %.1f s\n", total, now() - t0);
	return total > 0 ? 0 : 1;
}

static int cmd_listen(int argc, char **argv, int mode /* 0 listen, 1 send, 2 frame */)
{
	double secs = 10;
	const char *out = NULL;
	FILE *raw = NULL;
	uint8_t tx[4096], fr[8300];
	const uint8_t *out_buf = tx;
	int opt, n = 0, fd, r;

	optind = 1;
	while ((opt = getopt(argc, argv, "+t:o:")) != -1) {
		if (opt == 't')
			secs = atof(optarg);
		else if (opt == 'o')
			out = optarg;
		else
			return 2;
	}
	argc -= optind;
	argv += optind;
	if (mode == 1) {
		n = parse_hex(argc, argv, tx, sizeof(tx));
		if (n <= 0)
			return 2;
	} else if (mode == 2) {
		unsigned type;

		if (argc < 1 || sscanf(argv[0], "%x", &type) != 1 || type > 0xffff)
			return 2;
		/* the length field has 12 bits: type + payload + checksum <= 4095 */
		n = argc > 1 ? parse_hex(argc - 1, argv + 1, tx, 4000) : 0;
		if (n < 0)
			return 2;
		n = frame_encode(type, tx, n, fr);
		out_buf = fr;
	}
	if (out && !(raw = fopen(out, "wb"))) {
		perror(out);
		return 1;
	}
	fd = gps_open(O_NONBLOCK);
	if (fd < 0)
		return 1;
	if (n) {
		hexdump(stdout, "sent ", out_buf, n);
		if (write_retry(fd, out_buf, n)) {
			close(fd);
			return 1;
		}
	}
	r = listen_loop(fd, secs, raw);
	close(fd);
	if (raw)
		fclose(raw);
	return r;
}

/* ----------------------------------------------------------------- ptys --- */

static int pty_make(const char *link)
{
	int m = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
	struct termios t;
	char dir[256], *s;

	if (m < 0 || grantpt(m) || unlockpt(m)) {
		perror("pty");
		return -1;
	}
	/* raw: no echo, no line editing; the slave side is opened once here so that the master
	 * never sees a hangup between two readers */
	s = ptsname(m);
	int sl = open(s, O_RDWR | O_NOCTTY);
	if (sl >= 0 && !tcgetattr(sl, &t)) {
		cfmakeraw(&t);
		tcsetattr(sl, TCSANOW, &t);
	}
	chmod(s, 0666);
	snprintf(dir, sizeof(dir), "%s", link);
	if (strrchr(dir, '/')) {
		*strrchr(dir, '/') = 0;
		mkdir(dir, 0755);
	}
	unlink(link);
	if (symlink(s, link))
		fprintf(stderr, "symlink %s: %s\n", link, strerror(errno));
	fprintf(stderr, "pseudo-terminal %s -> %s\n", link, s);
	return m;
}

static int cmd_pty(int argc, char **argv)
{
	const char *link = "/run/stpgps/raw";
	int opt, fd, m;

	optind = 1;
	while ((opt = getopt(argc, argv, "l:")) != -1) {
		if (opt == 'l')
			link = optarg;
		else
			return 2;
	}
	fd = gps_open(O_NONBLOCK);
	if (fd < 0)
		return 1;
	m = pty_make(link);
	if (m < 0)
		return 1;
	while (!stop) {
		uint8_t b[4096];
		ssize_t r;
		int idle = 1;

		r = read(fd, b, sizeof(b));
		if (r > 0) {
			idle = 0;
			if (write(m, b, r) < 0 && errno != EAGAIN)	/* nobody reads: drop */
				perror("pty write");
		} else if (r < 0 && errno != EAGAIN && errno != EINTR) {
			perror("read " DEV_STPGPS);
			break;
		}
		r = read(m, b, sizeof(b));
		if (r > 0) {
			idle = 0;
			if (write_retry(fd, b, r))
				break;
		}
		if (idle) {
			/* the pty master reports POLLHUP for as long as nobody has the other end
			 * open, so only the GPS side is waited on, briefly */
			struct pollfd p = { .fd = fd, .events = POLLIN };

			poll(&p, 1, 10);
		}
	}
	unlink(link);
	close(m);
	close(fd);
	fprintf(stderr, "closed: GPS function is off\n");
	return 0;
}

static int nmea_ok(const char *l)
{
	const char *star = strrchr(l, '*');
	unsigned sum = 0, want;

	if ((l[0] != '$' && l[0] != '!') || !star || sscanf(star + 1, "%2x", &want) != 1)
		return 0;
	for (const char *p = l + 1; p < star; p++)
		sum ^= (unsigned char)*p;
	return sum == want;
}

static int cmd_nmea_pty(int argc, char **argv)
{
	const char *link = "/run/stpgps/nmea";
	char line[512];
	long good = 0, bad = 0;
	int opt, m;

	optind = 1;
	while ((opt = getopt(argc, argv, "l:")) != -1) {
		if (opt == 'l')
			link = optarg;
		else
			return 2;
	}
	m = pty_make(link);
	if (m < 0)
		return 1;
	while (!stop && fgets(line, sizeof(line), stdin)) {
		size_t n = strcspn(line, "\r\n");

		line[n] = 0;
		if (!nmea_ok(line)) {
			bad++;
			continue;
		}
		good++;
		line[n++] = '\r';
		line[n++] = '\n';
		if (write(m, line, n) < 0 && errno != EAGAIN)
			perror("pty write");
	}
	fprintf(stderr, "%ld sentences passed on, %ld lines dropped\n", good, bad);
	unlink(link);
	return 0;
}

static void usage(const char *a0)
{
	fprintf(stderr,
		"usage: %s info\n"
		"       %s fwtick [-n count]\n"
		"       %s fwctl HEX...\n"
		"       %s listen [-t secs] [-o rawfile]\n"
		"       %s send [-t secs] [-o rawfile] HEX...\n"
		"       %s frame [-t secs] [-o rawfile] TYPE [HEX...]\n"
		"       %s pty [-l link]\n"
		"       %s nmea-pty [-l link]  < sentences\n", a0, a0, a0, a0, a0, a0, a0, a0);
}

int main(int argc, char **argv)
{
	const char *c = argc > 1 ? argv[1] : "";

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	if (!strcmp(c, "info"))
		return cmd_info();
	if (!strcmp(c, "fwtick")) {
		int n = 3;

		if (argc > 3 && !strcmp(argv[2], "-n"))
			n = atoi(argv[3]);
		return cmd_fwtick(n > 0 ? n : 1);
	}
	if (!strcmp(c, "fwctl"))
		return cmd_fwctl(argc - 2, argv + 2);
	if (!strcmp(c, "listen"))
		return cmd_listen(argc - 1, argv + 1, 0);
	if (!strcmp(c, "send"))
		return cmd_listen(argc - 1, argv + 1, 1);
	if (!strcmp(c, "frame"))
		return cmd_listen(argc - 1, argv + 1, 2);
	if (!strcmp(c, "pty"))
		return cmd_pty(argc - 1, argv + 1);
	if (!strcmp(c, "nmea-pty"))
		return cmd_nmea_pty(argc - 1, argv + 1);
	usage(argv[0]);
	return 2;
}
