// SPDX-License-Identifier: GPL-2.0
/*
 * mdsphpcm: holds the "Hostless_Speech" PCM of the mt6768-sound card running, so DAPM powers the
 * modem speech crossbar (PCM 2 <-> ADDA / I2S3) with no DMA at all. Run 21.
 *
 *   mdsphpcm <card> <device> <rate>     e.g. mdsphpcm 0 7 16000; runs until SIGTERM/SIGINT
 *
 * Sequence, as the vendor HAL: open playback and capture, hw_params (S16_LE, 2 channels, rate,
 * 20 ms periods x 4), sw_params (start_threshold = stop_threshold = boundary: never auto-start,
 * never stop on xrun), prepare, one buffer of silence written while PREPARED, START playback,
 * START capture, then nothing until a signal; close. The stream is never read, written, polled
 * or asked for its status while RUNNING: the hostless DAI has no memif behind it (mainline needs
 * patch 0003 for its pointer callback to be safe at all).
 * Prints "RUNNING" once both streams run (the caller waits for that line).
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
#include <sound/asound.h>

#define CH 2

static volatile sig_atomic_t stop;
static void on_sig(int s) { (void)s; stop = 1; }

static void set_mask(struct snd_pcm_hw_params *p, int n, unsigned int bit)
{
	struct snd_mask *m = &p->masks[n - SNDRV_PCM_HW_PARAM_FIRST_MASK];

	memset(m, 0, sizeof(*m));
	m->bits[bit >> 5] |= 1u << (bit & 31);
}

static void set_int(struct snd_pcm_hw_params *p, int n, unsigned int v)
{
	struct snd_interval *i = &p->intervals[n - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];

	memset(i, 0, sizeof(*i));
	i->min = i->max = v;
	i->integer = 1;
}

static int open_pcm(int card, int dev, int capture, unsigned int rate, unsigned long *buffer)
{
	struct snd_pcm_hw_params p;
	struct snd_pcm_sw_params sw;
	char path[64];
	unsigned long boundary;
	int n, f;

	snprintf(path, sizeof(path), "/dev/snd/pcmC%dD%d%c", card, dev, capture ? 'c' : 'p');
	f = open(path, O_RDWR | O_CLOEXEC);
	if (f < 0) {
		fprintf(stderr, "mdsphpcm: %s: %s\n", path, strerror(errno));
		return -1;
	}
	memset(&p, 0, sizeof(p));
	for (n = SNDRV_PCM_HW_PARAM_FIRST_MASK; n <= SNDRV_PCM_HW_PARAM_LAST_MASK; n++)
		memset(&p.masks[n - SNDRV_PCM_HW_PARAM_FIRST_MASK], 0xff, sizeof(struct snd_mask));
	for (n = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; n <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; n++)
		p.intervals[n - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].max = ~0u;
	p.rmask = ~0u;
	set_mask(&p, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	set_mask(&p, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
	set_mask(&p, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
	set_int(&p, SNDRV_PCM_HW_PARAM_CHANNELS, CH);
	set_int(&p, SNDRV_PCM_HW_PARAM_RATE, rate);
	set_int(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, rate / 50);
	set_int(&p, SNDRV_PCM_HW_PARAM_PERIODS, 4);
	if (ioctl(f, SNDRV_PCM_IOCTL_HW_PARAMS, &p) < 0) {
		fprintf(stderr, "mdsphpcm: %s hw_params: %s\n", path, strerror(errno));
		close(f);
		return -1;
	}
	*buffer = (unsigned long)(rate / 50) * 4;
	boundary = *buffer;
	while (boundary * 2 <= (~0ul >> 1) - *buffer)
		boundary *= 2;
	memset(&sw, 0, sizeof(sw));
	sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
	sw.period_step = 1;
	sw.avail_min = 1;
	sw.start_threshold = boundary;
	sw.stop_threshold = boundary;
	sw.boundary = boundary;
	if (ioctl(f, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0 || ioctl(f, SNDRV_PCM_IOCTL_PREPARE) < 0) {
		fprintf(stderr, "mdsphpcm: %s sw_params/prepare: %s\n", path, strerror(errno));
		close(f);
		return -1;
	}
	return f;
}

int main(int argc, char **argv)
{
	struct sigaction sa;
	unsigned long buffer = 0, cbuf = 0;
	struct snd_xferi x;
	int16_t *sil;
	int card, dev, fp, fc;
	unsigned int rate;

	if (argc != 4) {
		fprintf(stderr, "usage: mdsphpcm <card> <device> <rate>\n");
		return 2;
	}
	card = atoi(argv[1]);
	dev = atoi(argv[2]);
	rate = (unsigned int)atoi(argv[3]);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	setvbuf(stdout, NULL, _IOLBF, 0);

	fp = open_pcm(card, dev, 0, rate, &buffer);
	if (fp < 0)
		return 1;
	fc = open_pcm(card, dev, 1, rate, &cbuf);
	if (fc < 0) {
		close(fp);
		return 1;
	}
	sil = calloc(buffer * CH, sizeof(*sil));
	if (!sil)
		return 1;
	x.buf = sil;
	x.frames = buffer;
	x.result = 0;
	/* PREPARED: the write only moves the application pointer (no hw pointer read) */
	if (ioctl(fp, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) < 0)
		fprintf(stderr, "mdsphpcm: prefill: %s (continuing)\n", strerror(errno));
	if (ioctl(fp, SNDRV_PCM_IOCTL_START) < 0 || ioctl(fc, SNDRV_PCM_IOCTL_START) < 0) {
		fprintf(stderr, "mdsphpcm: start: %s\n", strerror(errno));
		close(fc);
		close(fp);
		return 1;
	}
	printf("RUNNING card %d device %d rate %u\n", card, dev, rate);
	while (!stop)
		pause();
	close(fc);
	close(fp);
	free(sil);
	printf("STOPPED\n");
	return 0;
}
