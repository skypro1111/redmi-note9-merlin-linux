// SPDX-License-Identifier: MIT
/*
 * nfc_chipcheck: talk to the NXP NFC controller of the Redmi Note 9 directly
 * (GPIO character device + i2c-dev), without the kernel NFC stack, and say
 * whether a real chip answers.
 *
 * NOT TESTED ON HARDWARE.
 *
 * The I2C driver of this phone reports no NACK, so "the transfer worked"
 * proves nothing. This check relies on two things a missing chip cannot fake:
 *   1. the chip's interrupt line (a separate wire): low with nothing to read,
 *      high after a command, low again once the answer has been read;
 *   2. the content of the answer: an NCI CORE_RESET response.
 *
 * The kernel driver must not hold the chip while this runs:
 *   echo 3-0028 > /sys/bus/i2c/drivers/nxp-nci_i2c/unbind
 * (bus 3 by the i2c3 alias of the device tree; test/nfc_test.sh looks the
 * device up, unbinds it and binds it again after a clean pass).
 * Exit code: 0 pass, 1 fail, 2 could not run, 3 pass with a doubt.
 *
 * Sources of the values (vendor = Xiaomi kernel, drivers/nfc/pn553-19a.c):
 *   bus 3, address 0x28, IRQ GPIO9, VEN GPIO159, firmware GPIO17:
 *     stock device tree, node i2c3@1100f000/nxp@28
 *   VEN low 10 ms, VEN high 10 ms before the first transfer:
 *     pn553-19a.c:546-547 and :569-570 (the NFC_SET_PWR ioctl path)
 *   CORE_RESET 20 00 01 00 (keep configuration), 30 ms to the answer,
 *   chip type in the last four bytes of the CORE_INIT response:
 *     pn553-19a.c:804-807, :870, :908-917 (nfcc_hw_check, compiled out
 *     with #if 0 in this vendor tree, used here as documentation)
 *   chip type table: pn553-19a.h:47-55
 */

#include <errno.h>
#include <linux/i2c-dev.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "gpio_v2.h"

static int i2c_fd, ven_fd, fw_fd, irq_fd;

static double now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void msleep(double ms)
{
	struct timespec ts = { (time_t)(ms / 1e3),
			       (long)((ms - (long)(ms / 1e3) * 1e3) * 1e6) };

	nanosleep(&ts, NULL);
}

/* Wait until the IRQ line has the wanted level. Returns ms waited or -1. */
static double wait_irq(int level, double timeout_ms)
{
	double t0 = now_ms();

	while (now_ms() - t0 < timeout_ms) {
		if (gpio_line_get(irq_fd) == level)
			return now_ms() - t0;
		msleep(0.5);
	}
	return gpio_line_get(irq_fd) == level ? timeout_ms : -1;
}

static void hexdump(const char *what, const uint8_t *b, int n)
{
	int i;

	printf("%s", what);
	for (i = 0; i < n; i++)
		printf(" %02x", b[i]);
	printf("\n");
}

static int i2c_write_retry(const uint8_t *b, int n)
{
	int r = write(i2c_fd, b, n);

	if (r != n) {
		/* known: one 2 s timeout after a transfer to an absent chip */
		printf("  i2c write: %s, once more\n", strerror(errno));
		r = write(i2c_fd, b, n);
	}
	return r == n ? 0 : -1;
}

/* Read one NCI frame (3 byte header, then the payload). Returns its length. */
static int nci_read(uint8_t *f)
{
	int r = read(i2c_fd, f, 3);

	if (r != 3) {
		printf("  i2c read (header): %s, once more\n", strerror(errno));
		r = read(i2c_fd, f, 3);
		if (r != 3)
			return -1;
	}
	if (f[2]) {
		r = read(i2c_fd, f + 3, f[2]);
		if (r != f[2]) {
			printf("  i2c read (payload): %s\n", strerror(errno));
			return -1;
		}
	}
	return 3 + f[2];
}

/*
 * Send a command and collect the frames that follow it. A command lost
 * because the chip was in standby (it answers the first write with a NACK
 * that this bus cannot show) is sent a second time.
 * Returns the number of frames read; frames[i] holds them, lens[i] the sizes.
 */
static int nci_cmd(const char *name, const uint8_t *cmd, int n,
		   uint8_t frames[][260], int *lens, int max, double more_ms)
{
	int count = 0, attempt;
	double w;

	for (attempt = 0; attempt < 2; attempt++) {
		if (gpio_line_get(irq_fd) != 0)
			printf("  note: IRQ is already high before %s\n", name);
		hexdump(attempt ? "  > (again)" : "  >", cmd, n);
		if (i2c_write_retry(cmd, n) < 0) {
			printf("  i2c write failed: %s\n", strerror(errno));
			return -1;
		}
		w = wait_irq(1, 200);
		if (w >= 0)
			break;
		printf("  no IRQ within 200 ms after %s\n", name);
	}
	if (w < 0)
		return 0;
	printf("  IRQ rose %.1f ms after the write\n", w);

	while (count < max) {
		lens[count] = nci_read(frames[count]);
		if (lens[count] < 0)
			return -1;
		hexdump("  <", frames[count], lens[count]);
		count++;
		/*
		 * The line drops once the frame is read. If it does, wait for
		 * a further frame; if it stays high, the next one is ready.
		 */
		if (wait_irq(0, 5) >= 0 && wait_irq(1, more_ms) < 0)
			break;
	}
	printf("  IRQ after the last read: %d (expected 0)\n",
	       gpio_line_get(irq_fd));
	return count;
}

static const char *chip_name(uint8_t t)
{
	switch (t) {	/* pn553-19a.h:47-55 */
	case 0x48: return "NQ210";
	case 0x58: return "NQ220";
	case 0x40: return "NQ310";
	case 0x51: return "NQ330";
	case 0x18: return "PN66T";
	case 0xA4: return "SN100T";
	default: return "not in the vendor driver's table";
	}
}

static void show_info(const uint8_t *i)
{
	printf("  NXP info bytes: chip type 0x%02x (%s), ROM 0x%02x, firmware %02x.%02x\n",
	       i[0], chip_name(i[0]), i[1], i[2], i[3]);
}

int main(int argc, char **argv)
{
	int bus = 3, addr = 0x28, ven = 159, fw = 17, irq = 9, opt, chip, n, i;
	const char *chip_path = NULL;
	uint8_t fr[4][260];
	int len[4];
	uint8_t reset_cmd[] = { 0x20, 0x00, 0x01, 0x00 };
	uint8_t init_v1[] = { 0x20, 0x01, 0x00 };
	uint8_t init_v2[] = { 0x20, 0x01, 0x02, 0x00, 0x00 };
	int nci_ver = 0, got_rsp = 0, irq_idle, irq_followed = 1;
	char dev[32];
	double w;

	while ((opt = getopt(argc, argv, "b:a:c:e:f:i:h")) != -1) {
		switch (opt) {
		case 'b': bus = atoi(optarg); break;
		case 'a': addr = strtol(optarg, NULL, 0); break;
		case 'c': chip_path = optarg; break;
		case 'e': ven = atoi(optarg); break;
		case 'f': fw = atoi(optarg); break;
		case 'i': irq = atoi(optarg); break;
		default:
			fprintf(stderr,
				"usage: %s [-b i2c-bus] [-a addr] [-c /dev/gpiochipN] [-e ven] [-f fw] [-i irq]\n"
				"defaults: -b 3 -a 0x28 -e 159 -f 17 -i 9\n",
				argv[0]);
			return 2;
		}
	}

	setvbuf(stdout, NULL, _IOLBF, 0);

	snprintf(dev, sizeof(dev), "/dev/i2c-%d", bus);
	i2c_fd = open(dev, O_RDWR | O_CLOEXEC);
	if (i2c_fd < 0 || ioctl(i2c_fd, I2C_SLAVE_FORCE, addr) < 0) {
		perror(dev);
		return 2;
	}

	chip = gpio_chip_open(chip_path, 160);
	if (chip < 0) {
		fprintf(stderr, "no GPIO chip with 160+ lines; give one with -c\n");
		return 2;
	}
	ven_fd = gpio_line_request(chip, ven, 1, 0, "nfc-ven");
	fw_fd = gpio_line_request(chip, fw, 1, 0, "nfc-fw");
	irq_fd = gpio_line_request(chip, irq, 0, 0, "nfc-irq");
	if (ven_fd < 0 || fw_fd < 0 || irq_fd < 0) {
		fprintf(stderr,
			"GPIO request failed (%s). Is the kernel driver still bound?\n"
			"  echo %d-%04x > /sys/bus/i2c/drivers/nxp-nci_i2c/unbind\n",
			strerror(errno), bus, addr);
		return 2;
	}

	printf("1. power cycle (VEN GPIO%d low 10 ms, then high)\n", ven);
	msleep(10);
	irq_idle = gpio_line_get(irq_fd);
	printf("  IRQ (GPIO%d) with the chip off: %d (expected 0)\n", irq, irq_idle);
	gpio_line_set(ven_fd, 1);
	w = wait_irq(1, 150);
	if (w >= 0) {
		printf("  the chip raised IRQ by itself %.1f ms after VEN high (NCI 2.0 chips announce their reset)\n", w);
		n = nci_read(fr[0]);
		if (n > 0) {
			hexdump("  <", fr[0], n);
			if (fr[0][0] == 0x60 && fr[0][1] == 0x00 && n >= 12)
				show_info(fr[0] + n - 4);
		}
		if (wait_irq(0, 50) < 0)
			printf("  IRQ stays high after the read\n");
	} else {
		printf("  no frame by itself within 150 ms (normal for NCI 1.0 chips)\n");
	}

	printf("2. CORE_RESET\n");
	n = nci_cmd("CORE_RESET", reset_cmd, sizeof(reset_cmd), fr, len, 4, 150);
	if (n < 0) {
		printf("FAIL: I2C error\n");
		goto fail;
	}
	if (n == 0) {
		printf("FAIL: no interrupt after CORE_RESET: no chip at this address, chip not powered, wrong pins, or the bus is dead\n");
		goto fail;
	}
	if (gpio_line_get(irq_fd) != 0)
		irq_followed = 0;
	for (i = 0; i < n; i++) {
		uint8_t *f = fr[i];

		if (f[0] == 0x40 && f[1] == 0x00 && f[2] >= 1 && f[3] == 0x00) {
			got_rsp = 1;
			if (f[2] >= 3) {
				nci_ver = f[4];
				printf("  CORE_RESET response, NCI 1.x form: version %x.%x, configuration status %02x\n",
				       f[4] >> 4, f[4] & 15, f[5]);
			} else {
				printf("  CORE_RESET response, NCI 2.x form (status only)\n");
			}
		} else if (f[0] == 0x60 && f[1] == 0x00 && f[2] >= 5) {
			nci_ver = f[5];
			printf("  CORE_RESET notification: reason %02x, configuration status %02x, NCI version %x.%x, manufacturer %02x\n",
			       f[3], f[4], f[5] >> 4, f[5] & 15, f[6]);
			if (f[7] >= 4 && len[i] >= 12)
				show_info(f + len[i] - 4);
		} else {
			printf("  frame %d is not a CORE_RESET answer\n", i);
		}
	}
	if (!got_rsp) {
		printf("FAIL: the interrupt line moved but the bytes read are not an NCI CORE_RESET response (40 00 .. 00): I2C data path broken?\n");
		goto fail;
	}

	printf("3. CORE_INIT (%s form)\n", (nci_ver & 0x20) ? "NCI 2.x" : "NCI 1.x");
	if (nci_ver & 0x20)
		n = nci_cmd("CORE_INIT", init_v2, sizeof(init_v2), fr, len, 2, 50);
	else
		n = nci_cmd("CORE_INIT", init_v1, sizeof(init_v1), fr, len, 2, 50);
	if (n > 0 && fr[0][0] == 0x40 && fr[0][1] == 0x01 && fr[0][3] == 0x00) {
		printf("  CORE_INIT response, status OK, %d bytes\n", len[0]);
		if (!(nci_ver & 0x20) && len[0] >= 8)
			show_info(fr[0] + len[0] - 4);
	} else {
		printf("  no valid CORE_INIT response (not counted as a failure)\n");
	}

	gpio_line_set(ven_fd, 0);
	if (irq_idle != 0 || !irq_followed) {
		printf("PASS WITH A DOUBT: the chip answered CORE_RESET (NCI version %x.%x), but the IRQ line did not behave as expected (see above)\n",
		       nci_ver >> 4, nci_ver & 15);
		return 3;	/* do not start the kernel driver on this */
	}
	printf("PASS: the chip answered CORE_RESET (NCI version %x.%x) and the IRQ line followed every step\n",
	       nci_ver >> 4, nci_ver & 15);
	return 0;

fail:
	gpio_line_set(ven_fd, 0);
	return 1;
}
