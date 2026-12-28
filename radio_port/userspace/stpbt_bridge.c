// SPDX-License-Identifier: GPL-2.0
/*
 * stpbt_bridge: makes the MediaTek combo-chip Bluetooth usable by the normal Linux Bluetooth
 * stack (BlueZ).
 *
 * The vendor driver (bt_drv.ko) gives a character device, /dev/stpbt, that carries raw HCI
 * packets in H4 framing (one type byte, then the packet). Android talks to it from a vendor
 * library. Linux wants an "hci0" device instead. The kernel's virtual HCI driver (/dev/vhci,
 * CONFIG_BT_HCIVHCI) creates one whose traffic passes through a user program: this one.
 *
 *     BlueZ <-> hci0 <-> /dev/vhci <-> stpbt_bridge <-> /dev/stpbt <-> bt_drv / WMT / chip
 *
 * Opening /dev/stpbt switches the Bluetooth function of the chip on (the WiFi stack and
 * `wmt_loader --on` must already be up). Before the controller is handed to BlueZ, the bridge
 * sends the vendor setup commands Android sends, with the values from the phone's own
 * calibration file (/data/nvram/APCFG/APRDEB/BT_Addr): address, radio, TX power offset.
 *
 *   stpbt_bridge [-n nvram_file] [-v]
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DEV_STPBT "/dev/stpbt"
#define DEV_VHCI  "/dev/vhci"
#define NVRAM_DEFAULT "/data/nvram/APCFG/APRDEB/BT_Addr"

#define H4_CMD 0x01
#define H4_ACL 0x02
#define H4_SCO 0x03
#define H4_EVT 0x04
#define H4_ISO 0x05
#define H4_VENDOR 0xff /* vhci control packet */

static int verbose;
static volatile sig_atomic_t stop;

static void on_signal(int sig) { (void)sig; stop = 1; }

static void hexline(const char *tag, const uint8_t *b, int n)
{
	if (!verbose)
		return;
	fprintf(stderr, "%s", tag);
	for (int i = 0; i < n && i < 48; i++)
		fprintf(stderr, " %02x", b[i]);
	fprintf(stderr, n > 48 ? " ...(%d)\n" : "\n", n);
}

/* Bytes of an H4 packet known so far -> total packet length, 0 if the header is incomplete,
 * -1 if the type byte is not a packet the chip can send. */
static int h4_total(const uint8_t *b, int have)
{
	if (have < 1)
		return 0;
	switch (b[0]) {
	case H4_EVT: return have < 3 ? 0 : 3 + b[2];
	case H4_ACL: return have < 5 ? 0 : 5 + (b[3] | b[4] << 8);
	case H4_SCO: return have < 4 ? 0 : 4 + b[3];
	case H4_ISO: return have < 5 ? 0 : 5 + ((b[3] | b[4] << 8) & 0x3fff);
	default: return -1;
	}
}

static int write_all(int fd, const uint8_t *b, int n)
{
	/* both devices take one whole packet per write */
	for (;;) {
		ssize_t w = write(fd, b, n);
		if (w == n)
			return 0;
		if (w < 0 && (errno == EINTR || errno == EAGAIN)) {
			usleep(2000);
			continue;
		}
		return -1;
	}
}

/* Reassembly buffer for the byte stream read from /dev/stpbt. */
static uint8_t rx[8192];
static int rx_len;

/* Reads from stpbt and returns one complete packet in *pkt (valid until the next call), its
 * length as the result; 0 when no complete packet is available yet, -1 on error. */
static int stpbt_next(int fd, int may_read, const uint8_t **pkt)
{
	static int consumed;

	if (consumed) {
		memmove(rx, rx + consumed, rx_len - consumed);
		rx_len -= consumed;
		consumed = 0;
	}
	for (;;) {
		int total = h4_total(rx, rx_len);

		if (total < 0) {
			fprintf(stderr, "stpbt: unexpected packet type 0x%02x, dropping %d bytes\n", rx[0], rx_len);
			rx_len = 0;
			total = 0;
		}
		if (total > (int)sizeof(rx)) {
			fprintf(stderr, "stpbt: packet of %d bytes does not fit, dropping\n", total);
			rx_len = 0;
			total = 0;
		}
		if (total && rx_len >= total) {
			*pkt = rx;
			consumed = total;
			return total;
		}
		if (!may_read)
			return 0;
		/* the driver hands out at most 2048 bytes a read and complains about larger requests */
		size_t want = sizeof(rx) - rx_len;
		ssize_t r = read(fd, rx + rx_len, want > 2047 ? 2047 : want);
		if (r < 0) {
			if (errno == EINTR || errno == EAGAIN)
				return 0;
			perror("read " DEV_STPBT);
			return -1;
		}
		if (r == 0)
			return 0;
		rx_len += r;
		may_read = 0; /* one read per call; the caller polls again */
	}
}

/* Sends one HCI command and waits for its Command Complete. Returns the status byte, or -1. */
static int hci_cmd(int fd, uint16_t opcode, const uint8_t *param, int plen, const char *name)
{
	uint8_t cmd[4 + 255];
	const uint8_t *pkt;
	struct timespec t0, t;

	cmd[0] = H4_CMD;
	cmd[1] = opcode & 0xff;
	cmd[2] = opcode >> 8;
	cmd[3] = plen;
	memcpy(cmd + 4, param, plen);
	hexline("init tx:", cmd, 4 + plen);
	if (write_all(fd, cmd, 4 + plen)) {
		perror("write " DEV_STPBT);
		return -1;
	}
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		struct pollfd p = { .fd = fd, .events = POLLIN };
		int n = stpbt_next(fd, 0, &pkt);

		if (n == 0) {
			clock_gettime(CLOCK_MONOTONIC, &t);
			if (t.tv_sec - t0.tv_sec >= 3) {
				fprintf(stderr, "%s (0x%04x): no answer in 3 s\n", name, opcode);
				return -1;
			}
			if (poll(&p, 1, 500) > 0)
				n = stpbt_next(fd, 1, &pkt);
		}
		if (n < 0)
			return -1;
		if (n == 0)
			continue;
		hexline("init rx:", pkt, n);
		/* Command Complete: 04 0e len ncmd op_lo op_hi status */
		if (n >= 7 && pkt[0] == H4_EVT && pkt[1] == 0x0e && pkt[4] == (opcode & 0xff) && pkt[5] == (opcode >> 8)) {
			fprintf(stderr, "%s (0x%04x): status 0x%02x\n", name, opcode, pkt[6]);
			return pkt[6];
		}
		/* Command Status with an error ends the wait too */
		if (n >= 7 && pkt[0] == H4_EVT && pkt[1] == 0x0f && pkt[5] == (opcode & 0xff) && pkt[6] == (opcode >> 8) && pkt[3]) {
			fprintf(stderr, "%s (0x%04x): command status 0x%02x\n", name, opcode, pkt[3]);
			return pkt[3];
		}
	}
}

/* Layout of the calibration file, as in MediaTek's ap_nvram_btradio_struct. */
struct bt_nvram {
	uint8_t addr[6];
	uint8_t voice[2];
	uint8_t codec[4];
	uint8_t radio[6];
	uint8_t sleep[7];
	uint8_t ftr[2];
	uint8_t tx_pw_offset[3];
	uint8_t coex[6];
};

static void vendor_setup(int fd, const char *nvram_path)
{
	struct bt_nvram nv;
	uint8_t a[6];
	int f = open(nvram_path, O_RDONLY);

	if (f < 0 || read(f, &nv, sizeof(nv)) != sizeof(nv)) {
		fprintf(stderr, "%s: not readable, the controller keeps its default address and radio settings\n", nvram_path);
		if (f >= 0)
			close(f);
		return;
	}
	close(f);
	if (!memcmp(nv.addr, "\0\0\0\0\0\0", 6) || !memcmp(nv.addr, "\xff\xff\xff\xff\xff\xff", 6)) {
		fprintf(stderr, "%s: no address in the file, keeping the controller's default\n", nvram_path);
	} else {
		for (int i = 0; i < 6; i++)
			a[i] = nv.addr[5 - i]; /* file: most significant byte first; HCI: least first */
		hci_cmd(fd, 0xfc1a, a, 6, "set address");
	}
	hci_cmd(fd, 0xfc79, nv.radio, 6, "set radio");
	hci_cmd(fd, 0xfc93, nv.tx_pw_offset, 3, "set TX power offset");
}

int main(int argc, char **argv)
{
	const char *nvram = NVRAM_DEFAULT;
	static uint8_t buf[4096];
	const uint8_t *pkt;
	int opt, bt, vh, n;

	while ((opt = getopt(argc, argv, "n:v")) != -1) {
		if (opt == 'n')
			nvram = optarg;
		else if (opt == 'v')
			verbose = 1;
		else {
			fprintf(stderr, "usage: %s [-n nvram_file] [-v]\n", argv[0]);
			return 2;
		}
	}
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	bt = open(DEV_STPBT, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (bt < 0) {
		perror("open " DEV_STPBT " (is bt_drv loaded and the chip powered on?)");
		return 1;
	}
	fprintf(stderr, "%s open: Bluetooth function is on\n", DEV_STPBT);
	vendor_setup(bt, nvram);

	vh = open(DEV_VHCI, O_RDWR);
	if (vh < 0) {
		perror("open " DEV_VHCI " (kernel needs CONFIG_BT_HCIVHCI)");
		return 1;
	}
	/* ask vhci for a primary (BR/EDR + LE) controller; it answers ff 00 <index lo> <index hi> */
	buf[0] = H4_VENDOR;
	buf[1] = 0x00;
	if (write(vh, buf, 2) != 2) {
		perror("vhci: create controller");
		return 1;
	}
	n = read(vh, buf, sizeof(buf));
	if (n >= 4 && buf[0] == H4_VENDOR)
		fprintf(stderr, "created hci%d\n", buf[2] | buf[3] << 8);
	else
		fprintf(stderr, "vhci: unexpected answer to the create request (%d bytes)\n", n);

	while (!stop) {
		struct pollfd p[2] = { { .fd = bt, .events = POLLIN }, { .fd = vh, .events = POLLIN } };

		if (poll(p, 2, 1000) < 0) {
			if (errno == EINTR)
				continue;
			perror("poll");
			break;
		}
		if (p[1].revents & POLLIN) {
			n = read(vh, buf, sizeof(buf));
			if (n < 0 && errno != EINTR && errno != EAGAIN) {
				perror("read " DEV_VHCI);
				break;
			}
			if (n > 0 && buf[0] != H4_VENDOR) {
				hexline("host->chip:", buf, n);
				if (write_all(bt, buf, n)) {
					perror("write " DEV_STPBT);
					break;
				}
			}
		}
		if (p[0].revents & (POLLIN | POLLERR | POLLHUP)) {
			int may_read = 1;

			while ((n = stpbt_next(bt, may_read, &pkt)) > 0) {
				may_read = 0;
				hexline("chip->host:", pkt, n);
				if (write_all(vh, pkt, n)) {
					perror("write " DEV_VHCI);
					stop = 1;
					break;
				}
			}
			if (n < 0)
				break;
		}
		if ((p[1].revents & (POLLERR | POLLHUP)))
			break;
	}
	fprintf(stderr, "stopping: closing %s switches the Bluetooth function off\n", DEV_STPBT);
	close(vh);
	close(bt);
	return 0;
}
