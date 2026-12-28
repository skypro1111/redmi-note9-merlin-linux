// SPDX-License-Identifier: MIT
/*
 * fp_id: find out which fingerprint sensor the Redmi Note 9 carries, by the
 * two ID reads the vendor kernel does in the normal world before it hands
 * the sensor to the TEE. Reads only; nothing is configured or captured.
 *
 * NOT TESTED ON HARDWARE. Needs dts/merlin-fp-spidev.dtbo (spi2 + spidev,
 * sensor rail vldo28 on).
 *
 * Vendor sources (Xiaomi kernel, drivers/input/fingerprint):
 *   Goodix: reset GPIO31 low 15 ms then high (goodix/gf_spi_tee.c:370-373),
 *     read 4 bytes at register 0x0000: message "F0 00 00", then message
 *     "F1" + 4 clocked bytes (gf_spi_tee.c:1837-1900, :2113);
 *     a Goodix sensor answers byte0 = 0x04 or 0x03 and byte3 = 0x25 (:2116)
 *   FPC: reset high 100 us, low 5 ms, high (fpc/fpc1022_tee.c:83-85,
 *     :212-223), read 2 bytes at register 252 in one message (:793-840);
 *     FPC1022 answers 0x10xx (:90-92, :856-857)
 *   SPI mode 0, MSB first (fpc1022_tee.c:167-190), 1 MHz (:196)
 *
 *   fp_id [-s /dev/spidev2.0] [-r reset-gpio] [-c /dev/gpiochipN]
 */

#include <errno.h>
#include <linux/spi/spidev.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "gpio_v2.h"

static int spi_fd;

static void msleep(double ms)
{
	struct timespec ts = { (time_t)(ms / 1e3),
			       (long)((ms - (long)(ms / 1e3) * 1e3) * 1e6) };

	nanosleep(&ts, NULL);
}

static int xfer(struct spi_ioc_transfer *x, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		x[i].speed_hz = 1000000;
		x[i].bits_per_word = 8;
	}
	return ioctl(spi_fd, SPI_IOC_MESSAGE(n), x) < 0 ? -errno : 0;
}

static int goodix_id(uint8_t *id)
{
	uint8_t a[3] = { 0xF0, 0x00, 0x00 }, tx[5] = { 0xF1 }, rx[5] = { 0 };
	struct spi_ioc_transfer x;
	int r;

	memset(&x, 0, sizeof(x));
	x.tx_buf = (unsigned long)a;
	x.len = 3;
	r = xfer(&x, 1);
	if (r)
		return r;
	memset(&x, 0, sizeof(x));
	x.tx_buf = (unsigned long)tx;
	x.rx_buf = (unsigned long)rx;
	x.len = 5;
	r = xfer(&x, 1);
	memcpy(id, rx + 1, 4);
	return r;
}

static int fpc_hwid(uint16_t *hwid)
{
	uint8_t reg = 252, tx[2] = { 0 }, rx[2] = { 0 };
	struct spi_ioc_transfer x[2];
	int r;

	memset(x, 0, sizeof(x));
	x[0].tx_buf = (unsigned long)&reg;
	x[0].len = 1;
	x[1].tx_buf = (unsigned long)tx;
	x[1].rx_buf = (unsigned long)rx;
	x[1].len = 2;
	r = xfer(x, 2);		/* one message: chip select stays low */
	*hwid = rx[0] << 8 | rx[1];
	return r;
}

int main(int argc, char **argv)
{
	const char *spi = "/dev/spidev2.0", *chip_path = NULL;
	int rst = 31, opt, chip, rst_fd, r, try;
	uint8_t mode = SPI_MODE_0, id[4];
	uint16_t hwid = 0;
	int goodix = 0, fpc = 0;

	while ((opt = getopt(argc, argv, "s:r:c:")) != -1) {
		if (opt == 's')
			spi = optarg;
		else if (opt == 'r')
			rst = atoi(optarg);
		else if (opt == 'c')
			chip_path = optarg;
		else
			return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	spi_fd = open(spi, O_RDWR | O_CLOEXEC);
	if (spi_fd < 0 || ioctl(spi_fd, SPI_IOC_WR_MODE, &mode) < 0) {
		perror(spi);
		return 2;
	}
	chip = gpio_chip_open(chip_path, 160);
	rst_fd = chip < 0 ? -1 : gpio_line_request(chip, rst, 1, 0, "fp-reset");
	if (rst_fd < 0) {
		fprintf(stderr, "reset GPIO%d: %s\n", rst, strerror(errno));
		return 2;
	}

	/* Goodix way: low 15 ms, high, then the ID read (twice, 60 ms apart) */
	msleep(15);
	gpio_line_set(rst_fd, 1);
	for (try = 0; try < 2 && !goodix; try++) {
		msleep(try ? 60 : 5);
		r = goodix_id(id);
		printf("Goodix read of register 0x0000: %02x %02x %02x %02x%s%s\n",
		       id[0], id[1], id[2], id[3], r ? "  SPI error: " : "",
		       r ? strerror(-r) : "");
		goodix = !r && (id[0] == 0x04 || id[0] == 0x03) && id[3] == 0x25;
	}

	/* FPC way: high 100 us, low 5 ms, high, then the hardware ID (twice) */
	gpio_line_set(rst_fd, 0);
	msleep(5);
	gpio_line_set(rst_fd, 1);
	for (try = 0; try < 2 && !fpc; try++) {
		msleep(try ? 20 : 2);
		r = fpc_hwid(&hwid);
		printf("FPC read of register 252 (hardware ID): 0x%04x%s%s\n",
		       hwid, r ? "  SPI error: " : "", r ? strerror(-r) : "");
		fpc = !r && (hwid & 0xff00) == 0x1000;
	}

	if (goodix && !fpc)
		printf("RESULT: Goodix sensor (the vendor driver's ID test passes)\n");
	else if (fpc && !goodix)
		printf("RESULT: FPC1022 (hardware ID 0x%04x)\n", hwid);
	else if (goodix && fpc)
		printf("RESULT: both tests pass, which cannot be: look at the raw bytes\n");
	else
		printf("RESULT: neither ID matches. All 00 or all ff: no answer (rail vldo28, reset, pins, or SPI not working). Other values: an unknown sensor.\n");
	return goodix != fpc ? 0 : 1;
}
