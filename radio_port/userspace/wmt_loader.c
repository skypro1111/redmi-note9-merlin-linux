// SPDX-License-Identifier: GPL-2.0
/*
 * wmt_loader - stands in for Android's wmt_loader + wmt_launcher on a plain
 * Linux userspace. Derived from hataketsu/redmi9-lancelot-mainline
 * (userspace/wmt_loader.c); every ioctl number, struct and device name below
 * was checked against our own tree (connectivity/common, merlin 4.14).
 *
 * The kernel modules leave three things to userspace:
 *
 *  1. WMT init. Loading wmt_drv.ko only creates /dev/wmtdetect. /dev/stpwmt
 *     appears after COMBO_IOCTL_DO_MODULE_INIT.
 *  2. The host interface. wmt_core_stp_init() fails with "no hif info!"
 *     unless WMT_IOCTL_SET_STP_MODE was called; that ioctl is the only caller
 *     of wmt_lib_set_hif().
 *  3. The patch list. At power-on the driver asks a launcher daemon for it
 *     ("srh_rom_patch" / "srh_patch") and times out without one. Registering
 *     the list up front means it never has to ask, so no daemon is needed.
 *
 * Usage:
 *   wmt_loader              init WMT, set BTIF mode, register the patches
 *   wmt_loader --on         power CONNSYS on  (WMT_IOCTL_LPBK_POWER_CTRL 2)
 *   wmt_loader --off        power CONNSYS off (WMT_IOCTL_LPBK_POWER_CTRL 3)
 *   wmt_loader --wifi-on    write "1" to /dev/wmtWifi: probes wlan, wlan0 appears
 *   wmt_loader --wifi-off   write "0" to /dev/wmtWifi
 * Option for the first form:
 *   --keep-flag             register the patch addresses as they are in the
 *                           file headers, low byte included (see below)
 *
 * Build: gcc -O2 -static -o wmt_loader wmt_loader.c
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* common_detect/wmt_detect.h */
#define WMT_DETECT_IOC_MAGIC		'w'
#define COMBO_IOCTL_SET_CHIP_ID		_IOW(WMT_DETECT_IOC_MAGIC, 1, int)
#define COMBO_IOCTL_GET_SOC_CHIP_ID	_IOR(WMT_DETECT_IOC_MAGIC, 3, int)
#define COMBO_IOCTL_DO_MODULE_INIT	_IOR(WMT_DETECT_IOC_MAGIC, 4, int)

/* common_main/linux/wmt_dev.c */
#define WMT_IOC_MAGIC			0xa0
#define WMT_IOCTL_SET_STP_MODE		_IOW(WMT_IOC_MAGIC, 5, int)
#define WMT_IOCTL_LPBK_POWER_CTRL	_IOW(WMT_IOC_MAGIC, 7, int)
#define WMT_IOCTL_SET_LAUNCHER_KILL	_IOW(WMT_IOC_MAGIC, 13, int)
#define WMT_IOCTL_SET_PATCH_NUM		_IOW(WMT_IOC_MAGIC, 14, int)
#define WMT_IOCTL_SET_PATCH_INFO	_IOW(WMT_IOC_MAGIC, 15, char *)
#define WMT_IOCTL_SET_ROM_PATCH_INFO	_IOW(WMT_IOC_MAGIC, 31, char *)

/*
 * wmt_lib_set_hif(): bits 3:0 STP mode (STP_BTIF_FULL = 3), bits 7:4 FM mode
 * (WMT_FM_COMM = 2: FM shares the STP link), bits 31:8 baud rate (UART only).
 */
#define STP_MODE_ARG			(0x03 | (2 << 4))

/* common_main/core/include/wmt_lib.h */
struct wmt_rom_patch_info {
	uint32_t type;
	uint8_t addr[4];
	uint8_t name[256];
};

struct wmt_patch_info {
	uint32_t download_seq;
	uint8_t addr[4];
	uint8_t name[256];
};

/* common_main/include/wmt_exp.h, ENUM_WMTDRV_TYPE_T */
#define WMTDRV_TYPE_BT		0
#define WMTDRV_TYPE_WIFI	3
#define WMTDRV_TYPE_WMT		4

#define DEV_WMTDETECT	"/dev/wmtdetect"
#define DEV_STPWMT	"/dev/stpwmt"
#define DEV_WMTWIFI	"/dev/wmtWifi"
#define FW_DIR		"/lib/firmware"

/*
 * The load address sits at offset 0x18 of a patch header, little endian.
 * This phone's files (vendor V12.5.4.0) carry
 *   ram_mcu 0xf0000011, ram_bt 0xf0080011, ram_wifi 0xf0140011,
 *   patch_mcu 0x0001c011.
 * For the three ROM patches the kernel takes bytes 2..0 as the offset into
 * the consys EMI block and copies the file there itself. The low byte, 0x11 in
 * all four files, is a flag and not part of the address: kept, every image
 * lands 0x11 bytes off and the MCU never finds it. So it is cleared here. The
 * multi-patch address travels to the chip inside a WMT command; the kernel
 * side puts its low byte back by itself (port_addr0_pda in wmt_ic_soc.c).
 */
#define PATCH_ADDR_OFFSET	0x18

static const struct {
	uint32_t type;
	const char *name;
} rom_patches[] = {
	{ WMTDRV_TYPE_WMT,  "soc1_0_ram_mcu_1a_1_hdr.bin"  },
	{ WMTDRV_TYPE_BT,   "soc1_0_ram_bt_1a_1_hdr.bin"   },
	{ WMTDRV_TYPE_WIFI, "soc1_0_ram_wifi_1a_1_hdr.bin" },
};

static const char mcu_patch[] = "soc1_0_patch_mcu_1a_1_hdr.bin";

static int read_patch_addr(const char *name, uint8_t addr[4])
{
	char path[512];
	ssize_t n;
	int fd;

	snprintf(path, sizeof(path), "%s/%s", FW_DIR, name);
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "wmt_loader: %s: %s\n", path, strerror(errno));
		return -1;
	}
	n = pread(fd, addr, 4, PATCH_ADDR_OFFSET);
	close(fd);
	if (n != 4) {
		fprintf(stderr, "wmt_loader: %s: too short for a patch header\n", path);
		return -1;
	}
	return 0;
}

static int power_ctrl(int on)
{
	int fd = open(DEV_STPWMT, O_RDWR);
	int r;

	if (fd < 0) {
		fprintf(stderr, "wmt_loader: %s: %s\n", DEV_STPWMT, strerror(errno));
		return 20;
	}
	/* 2 = on, 3 = off, both unconditional (0/1 depend on always_pwr_on_flag) */
	r = ioctl(fd, WMT_IOCTL_LPBK_POWER_CTRL, on ? 2 : 3);
	if (r < 0)
		fprintf(stderr, "wmt_loader: CONNSYS power %s failed: %s\n",
			on ? "on" : "off", strerror(errno));
	else
		printf("wmt_loader: CONNSYS power %s requested, ioctl returned %d (see dmesg)\n",
		       on ? "on" : "off", r);
	close(fd);
	return r < 0 ? 21 : 0;
}

static int wifi_ctrl(int on)
{
	int fd = open(DEV_WMTWIFI, O_WRONLY);
	ssize_t n;

	if (fd < 0) {
		fprintf(stderr, "wmt_loader: %s: %s (is wmt_chrdev_wifi loaded?)\n",
			DEV_WMTWIFI, strerror(errno));
		return 30;
	}
	n = write(fd, on ? "1" : "0", 1);
	if (n != 1)
		fprintf(stderr, "wmt_loader: WiFi %s failed: %s\n",
			on ? "on" : "off", n < 0 ? strerror(errno) : "short write");
	else
		printf("wmt_loader: WiFi %s done\n", on ? "on" : "off");
	close(fd);
	return n == 1 ? 0 : 31;
}

int main(int argc, char **argv)
{
	int keep_flag = 0;
	int fd, stp, chipid, ret;
	size_t i;

	if (argc > 1) {
		if (!strcmp(argv[1], "--on"))
			return power_ctrl(1);
		if (!strcmp(argv[1], "--off"))
			return power_ctrl(0);
		if (!strcmp(argv[1], "--wifi-on"))
			return wifi_ctrl(1);
		if (!strcmp(argv[1], "--wifi-off"))
			return wifi_ctrl(0);
		if (!strcmp(argv[1], "--keep-flag")) {
			keep_flag = 1;
		} else {
			fprintf(stderr,
				"usage: %s [--keep-flag | --on | --off | --wifi-on | --wifi-off]\n",
				argv[0]);
			return 1;
		}
	}

	/* 1. WMT init */
	fd = open(DEV_WMTDETECT, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "wmt_loader: %s: %s (is wmt_drv loaded?)\n",
			DEV_WMTDETECT, strerror(errno));
		return 2;
	}
	chipid = ioctl(fd, COMBO_IOCTL_GET_SOC_CHIP_ID);
	if (chipid <= 0) {
		fprintf(stderr, "wmt_loader: no SoC chip id (%d): %s\n",
			chipid, strerror(errno));
		close(fd);
		return 3;
	}
	printf("wmt_loader: SoC chip id 0x%x\n", chipid);
	if (ioctl(fd, COMBO_IOCTL_SET_CHIP_ID, chipid) < 0) {
		fprintf(stderr, "wmt_loader: SET_CHIP_ID: %s\n", strerror(errno));
		close(fd);
		return 4;
	}
	ret = ioctl(fd, COMBO_IOCTL_DO_MODULE_INIT, chipid);
	if (ret < 0 && errno != EBUSY) {
		fprintf(stderr, "wmt_loader: DO_MODULE_INIT: %s\n", strerror(errno));
		close(fd);
		return 5;
	}
	printf("wmt_loader: WMT init %s\n", ret < 0 ? "was done already" : "done");
	close(fd);

	/* devtmpfs creates the node; give it a moment */
	for (i = 0; i < 50 && access(DEV_STPWMT, F_OK); i++)
		usleep(100 * 1000);
	stp = open(DEV_STPWMT, O_RDWR);
	if (stp < 0) {
		fprintf(stderr, "wmt_loader: %s: %s (see dmesg)\n",
			DEV_STPWMT, strerror(errno));
		return 6;
	}

	/* 2. host interface = BTIF */
	if (ioctl(stp, WMT_IOCTL_SET_STP_MODE, STP_MODE_ARG) < 0) {
		fprintf(stderr, "wmt_loader: SET_STP_MODE(0x%02x): %s\n",
			STP_MODE_ARG, strerror(errno));
		close(stp);
		return 7;
	}
	printf("wmt_loader: STP over BTIF, FM on the common link (0x%02x)\n",
	       STP_MODE_ARG);
	/* what wmt_launcher does right after: 0 = "launcher alive" */
	if (ioctl(stp, WMT_IOCTL_SET_LAUNCHER_KILL, 0) < 0)
		fprintf(stderr, "wmt_loader: SET_LAUNCHER_KILL(0): %s (carrying on)\n",
			strerror(errno));

	/* 3a. ROM patches: the kernel copies these into the EMI block itself */
	for (i = 0; i < sizeof(rom_patches) / sizeof(rom_patches[0]); i++) {
		struct wmt_rom_patch_info info;

		memset(&info, 0, sizeof(info));
		info.type = rom_patches[i].type;
		strncpy((char *)info.name, rom_patches[i].name, sizeof(info.name) - 1);
		if (read_patch_addr(rom_patches[i].name, info.addr) < 0) {
			close(stp);
			return 8;
		}
		if (!keep_flag)
			info.addr[0] = 0;
		if (ioctl(stp, WMT_IOCTL_SET_ROM_PATCH_INFO, &info) < 0) {
			fprintf(stderr, "wmt_loader: SET_ROM_PATCH_INFO(%s): %s\n",
				rom_patches[i].name, strerror(errno));
			close(stp);
			return 9;
		}
		printf("wmt_loader: rom patch type %u %-30s EMI offset 0x%06x\n",
		       info.type, rom_patches[i].name,
		       info.addr[2] << 16 | info.addr[1] << 8 | info.addr[0]);
	}

	/* 3b. the MCU patch, downloaded through the chip (PDA) */
	{
		struct wmt_patch_info pi;

		memset(&pi, 0, sizeof(pi));
		pi.download_seq = 1;
		strncpy((char *)pi.name, mcu_patch, sizeof(pi.name) - 1);
		if (read_patch_addr(mcu_patch, pi.addr) < 0) {
			close(stp);
			return 10;
		}
		if (!keep_flag)
			pi.addr[0] = 0;
		/* the count first: the driver commits once it has that many */
		if (ioctl(stp, WMT_IOCTL_SET_PATCH_NUM, 1) < 0) {
			fprintf(stderr, "wmt_loader: SET_PATCH_NUM: %s\n", strerror(errno));
			close(stp);
			return 11;
		}
		if (ioctl(stp, WMT_IOCTL_SET_PATCH_INFO, &pi) < 0) {
			fprintf(stderr, "wmt_loader: SET_PATCH_INFO(%s): %s\n",
				mcu_patch, strerror(errno));
			close(stp);
			return 12;
		}
		printf("wmt_loader: patch seq 1   %-30s address %02x %02x %02x %02x\n",
		       mcu_patch, pi.addr[0], pi.addr[1], pi.addr[2], pi.addr[3]);
	}

	close(stp);
	printf("wmt_loader: registered. Next: %s --on, then %s --wifi-on\n",
	       argv[0], argv[0]);
	return 0;
}
