// SPDX-License-Identifier: MIT
/*
 * irtx_measure: measure what the IR LED pin of the Redmi Note 9 (GPIO12)
 * really outputs, on the phone itself, by sampling the pad level in the GPIO
 * input register while the PWM drives the pin.
 *
 * NOT TESTED ON HARDWARE. It rests on one assumption: that the input
 * register shows the pad level while the pin is in PWM mode. That needs the
 * pin's input buffer on (dts/merlin-ir-pwm.dtso adds input-enable; the stock
 * pin table has it on). If the pin never changes here although the LED is
 * seen blinking, that assumption is wrong and this tool says nothing.
 *
 *   irtx_measure [-p pin] [-t milliseconds] [-v]
 * Start it, then send within the window, for example:
 *   irtx_measure -t 3000 & sleep 0.5; ir-ctl -d /dev/lirc1 -S nec:0x408; wait
 *
 * Output: the carrier frequency and duty cycle (median over all carrier
 * periods) and the list of pulses and spaces in microseconds, to compare
 * with what was sent. Timing comes from this process's own clock readings:
 * a preempted sampler shows up as a low sample rate and odd single values,
 * so judge by the medians and repeat when in doubt.
 */

#define _GNU_SOURCE
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mtk_gpio_mem.h"

#define MAX_EDGES 400000

static uint64_t now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static int cmp_u32(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
	unsigned int pin = 12, ms = 1000, level, first_level, v, verbose = 0;
	volatile uint32_t *g, *din;
	uint64_t *t, t0, tend, samples = 0, n = 0, i;
	uint32_t *per, *high, np = 0, nh = 0;
	struct sched_param sp = { .sched_priority = 50 };
	uint64_t gap_ns, burst_start = 0, last_fall = 0;
	double period_ns, f;
	int opt, shown = 0;

	while ((opt = getopt(argc, argv, "p:t:v")) != -1) {
		if (opt == 'p')
			pin = atoi(optarg);
		else if (opt == 't')
			ms = atoi(optarg);
		else if (opt == 'v')
			verbose = 1;
		else
			return 2;
	}

	g = mtk_gpio_map();
	t = malloc(MAX_EDGES * sizeof(*t));
	per = malloc(MAX_EDGES / 2 * sizeof(*per));
	high = malloc(MAX_EDGES / 2 * sizeof(*high));
	if (!g || !t || !per || !high)
		return 2;
	memset(t, 0, MAX_EDGES * sizeof(*t));	/* touch the pages now */

	printf("GPIO%u: mode %u (1 = PWM0 on GPIO12), dir %s, level now %u\n", pin,
	       mtk_gpio_mode(g, pin), mtk_gpio_dir(g, pin) ? "out" : "in",
	       mtk_gpio_din(g, pin));

	/* best effort: fewer gaps in the sampling */
	sched_setscheduler(0, SCHED_FIFO, &sp);

	din = &g[(0x200 + 0x10 * (pin / 32)) / 4];
	level = first_level = (*din >> (pin % 32)) & 1;
	t0 = now_ns();
	tend = t0 + (uint64_t)ms * 1000000ull;
	for (;;) {
		uint64_t now = now_ns();

		if (now >= tend)
			break;
		v = (*din >> (pin % 32)) & 1;
		samples++;
		if (v != level) {
			level = v;
			if (n < MAX_EDGES)
				t[n++] = now;
		}
	}

	printf("%llu samples in %u ms (%.0f kHz sampling), %llu edges\n",
	       (unsigned long long)samples, ms, samples / (double)ms,
	       (unsigned long long)n);
	if (samples / (double)ms < 300)
		printf("WARNING: sampling slower than 300 kHz, a 38 kHz carrier cannot be resolved\n");
	/* make t[0], t[2], ... the rising edges */
	if (first_level && n) {
		printf("note: the pin was high when sampling started\n");
		memmove(t, t + 1, (n - 1) * sizeof(*t));
		n--;
	}
	if (n < 4) {
		printf("NO SIGNAL: the pin did not toggle. Nothing was sent in the window, or the input register does not follow the pad in PWM mode (then this tool cannot be used).\n");
		return 1;
	}

	/*
	 * Carrier: time between rising edges, and high time, wherever the
	 * rising-to-rising distance is below 100 us (10 kHz).
	 */
	for (i = 0; i + 2 < n; i += 2) {
		uint64_t p = t[i + 2] - t[i];

		if (p < 100000) {
			per[np++] = p;
			high[nh++] = t[i + 1] - t[i];
		}
	}
	if (np < 8) {
		printf("NO CARRIER: %llu edges but no run of periods under 100 us. The pin toggles far slower than 30-56 kHz: wrong PWM clock?\n",
		       (unsigned long long)n);
		for (i = 0; i + 1 < n && i < 20; i++)
			printf("  edge %llu -> %llu: %llu us\n",
			       (unsigned long long)i, (unsigned long long)i + 1,
			       (unsigned long long)(t[i + 1] - t[i]) / 1000);
		return 1;
	}
	qsort(per, np, sizeof(*per), cmp_u32);
	qsort(high, nh, sizeof(*high), cmp_u32);
	period_ns = per[np / 2];
	f = 1e9 / period_ns;
	printf("CARRIER: %.0f Hz (median period %.2f us over %u periods; 10%%..90%%: %.2f..%.2f us), duty %.0f%%\n",
	       f, period_ns / 1e3, np, per[np / 10] / 1e3, per[np * 9 / 10] / 1e3,
	       100.0 * high[nh / 2] / period_ns);

	/*
	 * Envelope: a low time above 2.5 carrier periods ends a pulse. The
	 * pulse is counted like rc-core does: whole carrier periods, so its
	 * end is the last rising edge plus one period.
	 */
	gap_ns = (uint64_t)(2.5 * period_ns);
	printf("PULSES and spaces in us (first 80%s):\n", verbose ? "" : ", -v for all");
	burst_start = t[0];
	for (i = 1; i < n; i += 2) {	/* i: falling edge, i + 1: next rising */
		last_fall = t[i];
		if (i + 1 >= n || t[i + 1] - t[i] > gap_ns) {
			uint64_t last_rise = t[i - 1];
			uint64_t pulse = last_rise - burst_start + (uint64_t)period_ns;

			if (verbose || shown < 80) {
				printf("  +%llu", (unsigned long long)pulse / 1000);
				if (i + 1 < n)
					printf(" -%llu",
					       (unsigned long long)(t[i + 1] - last_rise -
								    (uint64_t)period_ns) / 1000);
				printf("\n");
			}
			shown++;
			if (i + 1 < n)
				burst_start = t[i + 1];
		}
	}
	printf("%d pulses, signal length %.1f ms\n", shown,
	       (last_fall - t[0]) / 1e6);
	return 0;
}
