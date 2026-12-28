/* SPDX-License-Identifier: MIT */
/*
 * Minimal helpers for the GPIO character device (uAPI v2), so that the test
 * tools need no library. A line stays requested (and an output keeps its
 * level) only while the returned file descriptor is open.
 */
#ifndef GPIO_V2_H
#define GPIO_V2_H

#include <fcntl.h>
#include <linux/gpio.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/*
 * Open the GPIO chip of the SoC pin controller: the first /dev/gpiochipN
 * with at least `min_lines` lines (the MT6768 pin controller has 180), or
 * the path given in `path` if it is not NULL.
 */
static inline int gpio_chip_open(const char *path, unsigned int min_lines)
{
	struct gpiochip_info info;
	char name[32];
	int fd, i;

	if (path)
		return open(path, O_RDWR | O_CLOEXEC);

	for (i = 0; i < 16; i++) {
		snprintf(name, sizeof(name), "/dev/gpiochip%d", i);
		fd = open(name, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		memset(&info, 0, sizeof(info));
		if (!ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &info) &&
		    info.lines >= min_lines) {
			fprintf(stderr, "gpio: using %s (%s, %u lines)\n",
				name, info.label, info.lines);
			return fd;
		}
		close(fd);
	}
	return -1;
}

/* Request one line. out: 0 input, 1 output with initial value `val`. */
static inline int gpio_line_request(int chip, unsigned int offset, int out,
				    int val, const char *consumer)
{
	struct gpio_v2_line_request req;

	memset(&req, 0, sizeof(req));
	req.offsets[0] = offset;
	req.num_lines = 1;
	strncpy(req.consumer, consumer, sizeof(req.consumer) - 1);
	if (out) {
		req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
		req.config.num_attrs = 1;
		req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
		req.config.attrs[0].attr.values = val ? 1 : 0;
		req.config.attrs[0].mask = 1;
	} else {
		req.config.flags = GPIO_V2_LINE_FLAG_INPUT;
	}
	if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req) < 0)
		return -1;
	return req.fd;
}

static inline int gpio_line_set(int line, int val)
{
	struct gpio_v2_line_values v = { .bits = val ? 1 : 0, .mask = 1 };

	return ioctl(line, GPIO_V2_LINE_SET_VALUES_IOCTL, &v);
}

static inline int gpio_line_get(int line)
{
	struct gpio_v2_line_values v = { .bits = 0, .mask = 1 };

	if (ioctl(line, GPIO_V2_LINE_GET_VALUES_IOCTL, &v) < 0)
		return -1;
	return v.bits & 1;
}

#endif
