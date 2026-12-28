// SPDX-License-Identifier: GPL-2.0
/*
 * usbhost-reg: read single registers of the two chips on i2c7 that make USB host mode on the
 * Redmi Note 9 (merlin): the SMB1351 charger (0x55, its boost supplies VBUS) and the WUSB3801
 * Type-C controller (0x60).
 *
 * Why not i2cget/i2cset: on this kernel one transfer to an address where no chip answers can
 * leave an I2C bus dead until reboot (hw_port/TEST_LOG.md, i2c2), and i2c7 carries the charger.
 * This tool therefore talks to exactly two addresses, both of which the kernel has a bound
 * driver for, and refuses everything else. It also refuses the registers that clear on read
 * (the kernel drivers own those) and writes only one bit: OTG enable.
 *
 *   usbhost-reg smb r <reg>        read one SMB1351 register, prints 0xNN
 *   usbhost-reg cc r <reg>         read one WUSB3801 register
 *   usbhost-reg otg 0|1            clear/set SMB1351 CMD_CHG_REG bit 0 (OTG_EN), reads it back
 *   usbhost-reg id                 identity and known-content check of both chips
 *   usbhost-reg dump               the registers that matter, decoded (read-only)
 *
 * Exit status: 0 ok, 1 check failed, 2 usage or refused, 3 I/O error.
 *
 * Register sources (vendor kernel, /k/kernel):
 *   SMB1351  drivers/power/supply/mediatek/charger/smb1351-charger.c ("smb:N")
 *   WUSB3801 drivers/misc/mediatek/typec/tcpc/inc/wusb3801.h ("wh:N"), tcpc_wusb3801.c ("wc:N")
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>

#define BUS		7	/* i2c7 = i2c@11004000, alias in the device tree */
#define ADDR_SMB	0x55	/* stock tree: smb1351-charger@55 on i2c7 */
#define ADDR_CC		0x60	/* stock tree: usb_type_c@60 on i2c7 */

/* SMB1351 */
#define SMB_VFLOAT		0x03	/* smb: VFLOAT_REG, bits 5:0, 3.5 V + 20 mV * n */
#define SMB_OTG_USBIN_AICL	0x09
#define SMB_OTG_TLIM		0x0a	/* smb:137; bits 3:2 = OTG current limit (smb:2706-2720) */
#define SMB_OTG_POWER_OPT	0x14	/* smb:208 */
#define SMB_VERSION		0x2e	/* smb:225 */
#define SMB_CMD_INPUT_LIMIT	0x31	/* smb:233 */
#define SMB_CMD_CHG		0x32	/* smb:247 */
#define SMB_CMD_OTG_EN		0x01	/* smb:254 */
#define SMB_CMD_CHG_EN		0x02	/* smb:251 */
#define SMB_STATUS_1		0x37	/* smb:272; bit 0 = input present (smb:274) */
#define SMB_STATUS_4		0x3a	/* smb:286; bit 7 = OTG active (smb:287) */
#define SMB_STATUS_5		0x3b
#define SMB_REVISION		0x3f
#define SMB_IRQ_FIRST		0x40	/* 0x40..0x47 clear on read */
#define SMB_IRQ_LAST		0x47
#define SMB_MAX			0x4f

/* WUSB3801 */
#define CC_ID			0x01	/* wh:47; bits 2:0 vendor = 6 (wh:93, wc:860) */
#define CC_CTRL0		0x02	/* wh:48 */
#define CC_INT			0x03	/* wh:49; clears on read */
#define CC_STAT			0x04	/* wh:50 */
#define CC_CTRL1		0x05
#define CC_TEST01		0x07	/* wh:53; bits 7,5 = sub id (wh:171, wc:866-868) */
#define CC_MAX			0x18	/* wh:70 */

static int fd = -1;

static int bound(int addr)
{
	char p[64];
	struct stat st;

	/* the kernel made this client from the device tree and a driver holds it */
	snprintf(p, sizeof(p), "/sys/bus/i2c/devices/%d-%04x/driver", BUS, addr);
	return stat(p, &st) == 0;
}

static int sel(int addr)
{
	char dev[32];

	if (addr != ADDR_SMB && addr != ADDR_CC) {
		fprintf(stderr, "refused: address 0x%02x is not one of this tool's two chips\n", addr);
		exit(2);
	}
	if (!bound(addr)) {
		fprintf(stderr, "refused: no kernel driver is bound to %d-%04x, so nothing says a chip answers there\n",
			BUS, addr);
		exit(2);
	}
	if (fd < 0) {
		snprintf(dev, sizeof(dev), "/dev/i2c-%d", BUS);
		fd = open(dev, O_RDWR);
		if (fd < 0) {
			fprintf(stderr, "%s: %s\n", dev, strerror(errno));
			exit(3);
		}
	}
	/* FORCE: the address belongs to a kernel driver; single-register reads do not disturb it */
	if (ioctl(fd, I2C_SLAVE_FORCE, addr) < 0) {
		fprintf(stderr, "I2C_SLAVE_FORCE 0x%02x: %s\n", addr, strerror(errno));
		exit(3);
	}
	return 0;
}

static int smbus(int rw, int reg, union i2c_smbus_data *d)
{
	struct i2c_smbus_ioctl_data a = {
		.read_write = rw, .command = reg, .size = I2C_SMBUS_BYTE_DATA, .data = d,
	};

	return ioctl(fd, I2C_SMBUS, &a);
}

static int rd(int addr, int reg)
{
	union i2c_smbus_data d;

	if (addr == ADDR_CC && (reg == CC_INT || reg > CC_MAX || reg < CC_ID)) {
		fprintf(stderr, "refused: WUSB3801 register 0x%02x (0x03 clears the interrupt on read)\n", reg);
		exit(2);
	}
	if (addr == ADDR_SMB && ((reg >= SMB_IRQ_FIRST && reg <= SMB_IRQ_LAST) || reg > SMB_MAX || reg < 0)) {
		fprintf(stderr, "refused: SMB1351 register 0x%02x (0x40-0x47 clear on read)\n", reg);
		exit(2);
	}
	sel(addr);
	if (smbus(I2C_SMBUS_READ, reg, &d) < 0) {
		fprintf(stderr, "read 0x%02x reg 0x%02x: %s\n", addr, reg, strerror(errno));
		exit(3);
	}
	return d.byte;
}

static void wr_otg(int on)
{
	union i2c_smbus_data d;
	int v = rd(ADDR_SMB, SMB_CMD_CHG);

	/* same single-bit update as the vendor's smb1351_enable_otg (smb:2686-2704) */
	d.byte = on ? (v | SMB_CMD_OTG_EN) : (v & ~SMB_CMD_OTG_EN);
	if (smbus(I2C_SMBUS_WRITE, SMB_CMD_CHG, &d) < 0) {
		fprintf(stderr, "write CMD_CHG_REG: %s\n", strerror(errno));
		exit(3);
	}
	v = rd(ADDR_SMB, SMB_CMD_CHG);
	printf("0x%02x\n", v);
	if (!!(v & SMB_CMD_OTG_EN) != !!on) {
		fprintf(stderr, "OTG_EN did not read back as %d\n", on);
		exit(1);
	}
}

static long sysfs_long(const char *path)
{
	FILE *f = fopen(path, "r");
	long v = -1;

	if (!f)
		return -1;
	if (fscanf(f, "%ld", &v) != 1)
		v = -1;
	fclose(f);
	return v;
}

/* Identity. The I2C driver of this kernel reports no NACK, so only content proves a chip. */
static int do_id(void)
{
	int fails = 0, v, sub, n;
	long uv;

	v = rd(ADDR_CC, CC_ID);
	sub = rd(ADDR_CC, CC_TEST01);
	if ((v & 0x07) == 0x06)
		printf("ok    WUSB3801 at 0x60: ID 0x%02x (vendor 6, version %d), sub id 0x%02x%s\n",
		       v, v >> 3, sub & 0xa0, (sub & 0xa0) == 0xa0 ? "" : " (the vendor's orientation patch chip, wc:295)");
	else {
		printf("FAIL  0x60 register 1 reads 0x%02x: vendor bits are not 6, this is not a WUSB3801 (or nothing answers)\n", v);
		fails++;
	}

	/* SMB1351 has no ID register the vendor checks; compare a register we know the value of */
	v = rd(ADDR_SMB, SMB_VFLOAT);
	uv = sysfs_long("/sys/class/power_supply/smb1351-usb/constant_charge_voltage");
	n = v & 0x3f;
	if (uv > 0 && 3500000 + 20000L * n == uv)
		printf("ok    SMB1351 at 0x55: float register 0x%02x = %ld uV, as the driver set it; revision 0x%02x, version 0x%02x\n",
		       v, uv, rd(ADDR_SMB, SMB_REVISION), rd(ADDR_SMB, SMB_VERSION));
	else if (uv <= 0) {
		printf("FAIL  cannot read the charger's float voltage from sysfs to compare with register 3 (0x%02x)\n", v);
		fails++;
	} else {
		printf("FAIL  SMB1351 float register 0x%02x = %ld uV, sysfs says %ld uV: the chip at 0x55 does not hold what was written\n",
		       v, 3500000 + 20000L * n, uv);
		fails++;
	}
	return fails ? 1 : 0;
}

static void do_dump(void)
{
	static const char *const partner[] = {
		"none", "sink (a device: we are the host)", "source (computer or charger)",
		"audio accessory", "debug accessory", "?", "?", "?" };
	static const char *const role[] = { "sink only", "source only", "dual role", "?" };
	static const char *const try[] = { "none", "sink", "source", "?" };
	int v;

	v = rd(ADDR_CC, CC_CTRL0);
	printf("wusb3801 CTRL0 0x02 = 0x%02x  role %s, try %s, source current code %d, int mask %d\n",
	       v, role[(v >> 1) & 3], try[(v >> 5) & 3], (v >> 3) & 3, v & 1);
	v = rd(ADDR_CC, CC_STAT);
	printf("wusb3801 STAT  0x04 = 0x%02x  partner %s, vbus detected %d, cc %d, sink current code %d\n",
	       v, partner[(v >> 2) & 7], v >> 7, v & 3, (v >> 5) & 3);
	v = rd(ADDR_SMB, SMB_CMD_CHG);
	printf("smb1351 CMD_CHG   0x32 = 0x%02x  OTG_EN %d, CHG_EN %d\n", v, v & 1, (v >> 1) & 1);
	v = rd(ADDR_SMB, SMB_STATUS_4);
	printf("smb1351 STATUS_4  0x3a = 0x%02x  OTG active %d, charge state %d\n", v, v >> 7, (v >> 1) & 3);
	v = rd(ADDR_SMB, SMB_STATUS_1);
	printf("smb1351 STATUS_1  0x37 = 0x%02x  input present %d\n", v, v & 1);
	v = rd(ADDR_SMB, SMB_OTG_TLIM);
	printf("smb1351 OTG_TLIM  0x0a = 0x%02x  OTG current limit code %d (vendor: 0 = \"1.8 A\", 3 = 1 A)\n",
	       v, (v >> 2) & 3);
	printf("smb1351 0x09 = 0x%02x  0x14 = 0x%02x  0x31 = 0x%02x  0x3b = 0x%02x\n",
	       rd(ADDR_SMB, SMB_OTG_USBIN_AICL), rd(ADDR_SMB, SMB_OTG_POWER_OPT),
	       rd(ADDR_SMB, SMB_CMD_INPUT_LIMIT), rd(ADDR_SMB, SMB_STATUS_5));
}

int main(int argc, char **argv)
{
	if (argc == 4 && !strcmp(argv[2], "r") && (!strcmp(argv[1], "smb") || !strcmp(argv[1], "cc"))) {
		printf("0x%02x\n", rd(argv[1][0] == 's' ? ADDR_SMB : ADDR_CC, (int)strtol(argv[3], NULL, 0)));
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "otg") && (!strcmp(argv[2], "0") || !strcmp(argv[2], "1"))) {
		wr_otg(argv[2][0] == '1');
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "id"))
		return do_id();
	if (argc == 2 && !strcmp(argv[1], "dump")) {
		do_dump();
		return 0;
	}
	fprintf(stderr, "usage: usbhost-reg smb|cc r <reg> | otg 0|1 | id | dump\n");
	return 2;
}
