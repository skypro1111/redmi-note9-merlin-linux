// SPDX-License-Identifier: GPL-2.0
/*
 * fmtool: command-line control of the MT6631 FM receiver through fmradio_drv.ko (/dev/fm).
 * Ioctl numbers and structures are those of the vendor driver (connectivity/fmradio/inc/
 * fm_ioctl.h, fm_main.h, fm_interface.h). Frequencies are in units of 10 kHz inside the driver
 * (fm_config.h:39-40: 8750..10800); this tool takes MHz.
 *
 *   fmtool probe [MHz]                  power up, print chip id / ROM / patch versions and the
 *                                       RSSI, power down. The first proof: the driver itself
 *                                       reads FM register 0x62 at power-up and wants 0x6631
 *                                       (mt6631_fm_lib.c:1113-1123)
 *   fmtool scan [-s] [from to]          power up, measure RSSI on every 100 kHz step
 *                                       (default 87.5..108.0), list the strongest, power down
 *   fmtool play [-s] [-v vol] MHz       power up, tune, unmute and stay until Ctrl-C, printing
 *                                       the RSSI every 2 s. The sound leaves the chip as I2S
 *                                       into the SoC ("CONNSYS_I2S"), see NOTES.md
 *   -s  short (built-in) antenna and its LNA switch instead of the wired headset
 *
 * The power state lives in the driver, not in this process, but the driver powers the chip
 * down when the last user closes /dev/fm (fm_ops_release), so "play" must keep running.
 *
 * Build: gcc -O2 -Wall -static -o fmtool fmtool.c
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define DEV_FM "/dev/fm"

/* fm_main.h:78-85 */
struct fm_tune_parm {
	uint8_t err;
	uint8_t band;
	uint8_t space;
	uint8_t hilo;
	uint8_t deemphasis;
	uint16_t freq;
};

/* fm_main.h:312-316 */
struct fm_softmute_tune_t {
	int32_t rssi;
	uint16_t freq;
	int32_t valid;
};

/* fm_interface.h:57-63 */
struct fm_hw_info {
	int32_t chip_id;
	int32_t eco_ver;
	int32_t rom_ver;
	int32_t patch_ver;
	int32_t reserve;
};

/* fm_ioctl.h; the argument type in the vendor macros is a pointer, so the size field is 8 */
#define FM_IOC_MAGIC		0xf5
#define FM_IOCTL_POWERUP	_IOWR(FM_IOC_MAGIC, 0, void *)
#define FM_IOCTL_POWERDOWN	_IOWR(FM_IOC_MAGIC, 1, void *)
#define FM_IOCTL_TUNE		_IOWR(FM_IOC_MAGIC, 2, void *)
#define FM_IOCTL_SETVOL		_IOWR(FM_IOC_MAGIC, 4, void *)
#define FM_IOCTL_MUTE		_IOWR(FM_IOC_MAGIC, 6, void *)
#define FM_IOCTL_GETRSSI	_IOWR(FM_IOC_MAGIC, 7, void *)
#define FM_IOCTL_ANA_SWITCH	_IOWR(FM_IOC_MAGIC, 30, void *)
#define FM_IOCTL_GET_HW_INFO	_IOWR(FM_IOC_MAGIC, 40, void *)
#define FM_IOCTL_SOFT_MUTE_TUNE	_IOWR(FM_IOC_MAGIC, 63, void *)
/* these two are declared with int32_t, not a pointer (fm_ioctl.h:87-88) */
#define FM_IOCTL_PRE_SEARCH	_IOWR(FM_IOC_MAGIC, 45, int32_t)
#define FM_IOCTL_RESTORE_SEARCH	_IOWR(FM_IOC_MAGIC, 46, int32_t)

#define FM_BAND_UE	1	/* fm_config.h:25, 87.5..108 MHz */
#define FM_SPACE_100K	1	/* fm_config.h:47 */
#define FM_ANA_LONG	0	/* fm_interface.h:47 */
#define FM_ANA_SHORT	1

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static int fm_open(void)
{
	int fd = open(DEV_FM, O_RDWR);

	if (fd < 0)
		fprintf(stderr, "open %s: %s%s\n", DEV_FM, strerror(errno),
			errno == ENOENT ? " (modprobe fmradio_drv, after connsys-up)" : "");
	return fd;
}

static int used_short;

static int powerup(int fd, int freq, int short_ant)
{
	struct fm_tune_parm p = { .band = FM_BAND_UE, .space = FM_SPACE_100K, .freq = freq };
	struct fm_hw_info hw;
	int32_t ana = short_ant ? FM_ANA_SHORT : FM_ANA_LONG;

	if (ioctl(fd, FM_IOCTL_POWERUP, &p) < 0) {
		fprintf(stderr, "FM_IOCTL_POWERUP: %s (see dmesg: WMT function on, chip id, patch files "
			"mt6631_fm_v1_patch.bin / mt6631_fm_v1_coeff.bin in /lib/firmware)\n", strerror(errno));
		return -1;
	}
	memset(&hw, 0, sizeof(hw));
	if (ioctl(fd, FM_IOCTL_GET_HW_INFO, &hw) < 0)
		fprintf(stderr, "FM_IOCTL_GET_HW_INFO: %s\n", strerror(errno));
	else
		printf("chip id 0x%04x (read from FM register 0x62), eco 0x%x, ROM v%d, patch 0x%x\n",
		       hw.chip_id, hw.eco_ver, hw.rom_ver, hw.patch_ver);
	if (ioctl(fd, FM_IOCTL_ANA_SWITCH, &ana) < 0)
		fprintf(stderr, "FM_IOCTL_ANA_SWITCH(%s): %s\n", short_ant ? "short" : "long", strerror(errno));
	else
		printf("antenna: %s\n", short_ant ? "short (built-in, LNA switch on)" : "long (wired headset)");
	used_short = short_ant;
	if (hw.chip_id != 0x6631) {
		fprintf(stderr, "chip id is not 0x6631\n");
		return -1;
	}
	return 0;
}

static void powerdown(int fd)
{
	int32_t type = 0;	/* FM_RX */
	int32_t ana = FM_ANA_LONG;

	/* the driver switches the short-antenna LNA (GPIO73) off only when the antenna is set
	 * back to "long" (mt6631_SetAntennaType, mt6631_fm_lib.c:278-294), not at power-down */
	if (used_short && ioctl(fd, FM_IOCTL_ANA_SWITCH, &ana) < 0)
		fprintf(stderr, "FM_IOCTL_ANA_SWITCH(long): %s\n", strerror(errno));
	used_short = 0;
	if (ioctl(fd, FM_IOCTL_POWERDOWN, &type) < 0)
		fprintf(stderr, "FM_IOCTL_POWERDOWN: %s\n", strerror(errno));
}

static int rssi(int fd, int *out)
{
	int32_t r = 0;

	if (ioctl(fd, FM_IOCTL_GETRSSI, &r) < 0) {
		fprintf(stderr, "FM_IOCTL_GETRSSI: %s\n", strerror(errno));
		return -1;
	}
	*out = r;
	return 0;
}

static int mhz_to_freq(const char *s)
{
	double m = atof(s);
	int f = (int)(m * 100 + 0.5);

	if (f < 8750 || f > 10800) {
		fprintf(stderr, "%s: want 87.5 .. 108.0 MHz\n", s);
		return -1;
	}
	return f;
}

static int cmd_probe(int argc, char **argv)
{
	int freq = argc > 0 ? mhz_to_freq(argv[0]) : 10000, fd, r, ok;

	if (freq < 0)
		return 2;
	fd = fm_open();
	if (fd < 0)
		return 1;
	ok = !powerup(fd, freq, 0);
	if (ok && !rssi(fd, &r))
		printf("RSSI at %.1f MHz: %d dBm\n", freq / 100.0, r);
	powerdown(fd);
	close(fd);
	printf(ok ? "PASS: the FM part of the MT6631 answers\n" : "FAIL\n");
	return !ok;
}

/* FM_IOCTL_SOFT_MUTE_TUNE returns the chip's 10-bit signed RSSI reading as it is
 * (mt6631_soft_mute_tune, mt6631_fm_lib.c:1913/1935); FM_IOCTL_GETRSSI converts it,
 * mt6631_GetCurRSSI, mt6631_fm_lib.c:1642: dBm = (reading * 6) >> 4. The same here. */
static int raw_to_dbm(int raw)
{
	return (raw * 6) >> 4;
}

static int cmp_int(const void *a, const void *b)
{
	return *(const int *)a - *(const int *)b;
}

static int cmd_scan(int argc, char **argv)
{
	int short_ant = 0, lo = 8750, hi = 10800, fd, n = 0;
	struct { int f, r, v; } res[256];
	int sorted[256];

	if (argc > 0 && !strcmp(argv[0], "-s")) {
		short_ant = 1;
		argc--;
		argv++;
	}
	if (argc >= 2) {
		lo = mhz_to_freq(argv[0]);
		hi = mhz_to_freq(argv[1]);
		if (lo < 0 || hi < lo)
			return 2;
	}
	fd = fm_open();
	if (fd < 0)
		return 1;
	if (powerup(fd, lo, short_ant)) {
		close(fd);
		return 1;
	}
	/* what the stock FM application does around a scan: ramp down and stop the audio
	 * output (mt6631_pre_search / mt6631_restore_search, mt6631_fm_lib.c:1850-1870) */
	if (ioctl(fd, FM_IOCTL_PRE_SEARCH, 0) < 0)
		fprintf(stderr, "FM_IOCTL_PRE_SEARCH: %s\n", strerror(errno));
	for (int f = lo; f <= hi && !stop && n < 256; f += 10) {
		struct fm_softmute_tune_t t = { .freq = f };

		if (ioctl(fd, FM_IOCTL_SOFT_MUTE_TUNE, &t) < 0) {
			fprintf(stderr, "FM_IOCTL_SOFT_MUTE_TUNE(%.1f): %s\n", f / 100.0, strerror(errno));
			break;
		}
		res[n].f = f;
		res[n].r = t.rssi;
		res[n].v = t.valid;
		n++;
		printf("%6.1f MHz  %4d dBm (reading %d) %s\n", f / 100.0, raw_to_dbm(t.rssi), t.rssi,
		       t.valid ? "station" : "");
		fflush(stdout);
	}
	if (ioctl(fd, FM_IOCTL_RESTORE_SEARCH, 0) < 0)
		fprintf(stderr, "FM_IOCTL_RESTORE_SEARCH: %s\n", strerror(errno));
	powerdown(fd);
	close(fd);
	if (n) {
		int best = 0, worst = 0, st = 0, strong = 0, median;

		for (int i = 0; i < n; i++) {
			if (res[i].r > res[best].r)
				best = i;
			if (res[i].r < res[worst].r)
				worst = i;
			st += res[i].v;
			sorted[i] = res[i].r;
		}
		qsort(sorted, n, sizeof(sorted[0]), cmp_int);
		median = sorted[n / 2];
		/* 27 reading units = 10 dB above the middle of the band */
		for (int i = 0; i < n; i++)
			strong += res[i].r >= median + 27;
		printf("%d steps; strongest %.1f MHz (%d dBm), weakest %.1f MHz (%d dBm), median %d dBm; "
		       "%d marked as stations by the driver, %d at least 10 dB above the median\n",
		       n, res[best].f / 100.0, raw_to_dbm(res[best].r), res[worst].f / 100.0,
		       raw_to_dbm(res[worst].r), raw_to_dbm(median), st, strong);
		/* the same number on every step means the tuner is not really measuring */
		if (res[best].r == res[worst].r) {
			printf("FAIL: the same RSSI on every frequency\n");
			return 1;
		}
		printf("PASS: the tuner measures (RSSI differs across the band)\n");
		/* "station" is the driver's own verdict, the one the stock scan uses: RSSI, PAMD, ATDC,
		 * MR, PRX and soft-mute gain against the thresholds of fm_cust.cfg
		 * (mt6631_soft_mute_tune, mt6631_fm_lib.c:1923-1933). The level count is information:
		 * without an antenna a spur or a strong station leaking in can stand 10 dB out. */
		if (st) {
			printf("PASS: reception: %d station(s) by the driver's own test\n", st);
			return 0;
		}
		printf("NO STATION: no step passed the driver's station test (no antenna connected, "
		       "or its switch is off)\n");
		return 3;
	}
	return 1;
}

static int cmd_play(int argc, char **argv)
{
	int short_ant = 0, vol = 15, opt, freq, fd, r;
	struct fm_tune_parm p;
	uint32_t v;

	optind = 1;
	while ((opt = getopt(argc, argv, "sv:")) != -1) {
		if (opt == 's')
			short_ant = 1;
		else if (opt == 'v')
			vol = atoi(optarg);
		else
			return 2;
	}
	if (optind >= argc)
		return 2;
	freq = mhz_to_freq(argv[optind]);
	if (freq < 0)
		return 2;
	fd = fm_open();
	if (fd < 0)
		return 1;
	if (powerup(fd, freq, short_ant)) {
		close(fd);
		return 1;
	}
	/* the antenna switch retunes nothing: tune again on the chosen antenna */
	memset(&p, 0, sizeof(p));
	p.band = FM_BAND_UE;
	p.space = FM_SPACE_100K;
	p.freq = freq;
	if (ioctl(fd, FM_IOCTL_TUNE, &p) < 0)
		fprintf(stderr, "FM_IOCTL_TUNE: %s\n", strerror(errno));
	v = vol < 0 ? 0 : vol > 15 ? 15 : vol;	/* 16 steps: mt6631_vol_tbl, mt6631_fm_lib.c:1652 */
	if (ioctl(fd, FM_IOCTL_SETVOL, &v) < 0)
		fprintf(stderr, "FM_IOCTL_SETVOL: %s\n", strerror(errno));
	v = 0;
	if (ioctl(fd, FM_IOCTL_MUTE, &v) < 0)
		fprintf(stderr, "FM_IOCTL_MUTE(0): %s\n", strerror(errno));
	printf("tuned to %.1f MHz, unmuted. Ctrl-C to stop.\n", freq / 100.0);
	while (!stop) {
		if (!rssi(fd, &r))
			printf("RSSI %d dBm\n", r);
		fflush(stdout);
		sleep(2);
	}
	powerdown(fd);
	close(fd);
	return 0;
}

int main(int argc, char **argv)
{
	const char *c = argc > 1 ? argv[1] : "";

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	if (!strcmp(c, "probe"))
		return cmd_probe(argc - 2, argv + 2);
	if (!strcmp(c, "scan"))
		return cmd_scan(argc - 2, argv + 2);
	if (!strcmp(c, "play"))
		return cmd_play(argc - 1, argv + 1);
	fprintf(stderr, "usage: %s probe [MHz] | scan [-s] [fromMHz toMHz] | play [-s] [-v 0..15] MHz\n", argv[0]);
	return 2;
}
