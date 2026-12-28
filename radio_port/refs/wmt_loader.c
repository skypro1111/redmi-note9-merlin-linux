// SPDX-License-Identifier: GPL-2.0
/*
 * wmt_loader - ban thay the toi thieu cho `wmt_loader` + `wmt_launcher`
 *              cua MediaTek/Android, cho ban forward-port gen4m len 6.18.
 *
 * BA VIEC BAT BUOC ma kernel KHONG tu lam, deu doc ra tu ma nguon:
 *
 * 1) KHOI TAO WMT
 *    wmt_drv.ko khi insmod CHI tao /dev/wmtdetect
 *    (common_detect/wmt_detect.c :: wmt_detect_driver_init).
 *    WMT_init() - cai tao /dev/stpwmt - do userspace kich hoat bang
 *    ioctl(COMBO_IOCTL_DO_MODULE_INIT).
 *
 * 2) CAU HINH HIF  <-- day la cho lam that bai lan chay dau
 *    wmt_core.c :: wmt_core_stp_init() kiem
 *        if (!(pctx->wmtInfoBit & WMT_OP_HIF_BIT)) -> "no hif info!"
 *    Bit do CHI duoc dat qua op WMT_OPID_HIF_CONF, va op do CHI duoc phat
 *    tu ioctl(WMT_IOCTL_SET_STP_MODE) trong wmt_dev.c:839 - la loi goi DUY
 *    NHAT cua wmt_lib_set_hif() trong toan bo cay nguon (kiem bang grep).
 *    Log cua kernel goi no la "luncher set STP mode success!".
 *    Tuc: KHONG phai duong probe SDIO dat bit nay - ma la userspace.
 *    Viec hif_sdio_init() that bai voi -EBUSY la VO HAI: khi hifType la
 *    BTIF thi wmt_core_stp_init() khong dung nhanh SDIO nao ca.
 *
 * 3) THONG TIN PATCH
 *    Luc bat nguon, wmt_ic_soc.c hoi userspace bang lenh uplink
 *    "srh_rom_patch" / "srh_patch" neu chua co san thong tin patch, va CHO
 *    (wmt_ctrl_ul_cmd co timeout). Khong ai tra loi -> bat nguon that bai.
 *    Chuong trinh nay NAP SAN nen kernel khong bao gio phai hoi
 *    => khong can daemon nao chay nen.
 *
 * Bien dich:  aarch64-linux-gnu-gcc -O2 -static -o wmt_loader wmt_loader.c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

/* ---- common_detect/wmt_detect.h ---- */
#define WMT_DETECT_IOC_MAGIC		'w'
#define COMBO_IOCTL_SET_CHIP_ID		_IOW(WMT_DETECT_IOC_MAGIC, 1, int)
#define COMBO_IOCTL_GET_SOC_CHIP_ID	_IOR(WMT_DETECT_IOC_MAGIC, 3, int)
#define COMBO_IOCTL_DO_MODULE_INIT	_IOR(WMT_DETECT_IOC_MAGIC, 4, int)

/* ---- common_main/linux/wmt_dev.c ---- */
#define WMT_IOC_MAGIC			0xa0
#define WMT_IOCTL_SET_STP_MODE		_IOW(WMT_IOC_MAGIC,  5, int)
/*
 * v5: bat CONNSYS tu userspace.
 *
 * KHONG dung duoc WMT_IOCTL_FUNC_ONOFF_CTRL (so 6): than no nam trong
 * `#if WMT_DBG_SUPPORT`, ma connectivity/common/Makefile:185 dat
 * `-D WMT_DBG_SUPPORT=0`.  Ioctl do tra 0 va khong lam gi.
 * (Dau hieu doc lap: /proc/driver khong co `wmt_dbg`.)
 *
 * WMT_IOCTL_LPBK_POWER_CTRL (so 7) nam NGOAI khoi #if do (wmt_dev.c:888)
 * va `arg = 2` goi thang mtk_wcn_wmt_func_on(WMTDRV_TYPE_LPBK) khong kem
 * dieu kien nao.  Do la duong bat CONNSYS con song.
 *   arg 0 = off (chi khi always_pwr_on_flag)
 *   arg 1 = on  (chi khi always_pwr_on_flag)
 *   arg 2 = ON  vo dieu kien   <-- dung cai nay
 *   arg 3 = OFF vo dieu kien
 */
#define WMT_IOCTL_LPBK_POWER_CTRL	_IOW(WMT_IOC_MAGIC,  7, int)
#define WMT_IOCTL_SET_PATCH_NUM		_IOW(WMT_IOC_MAGIC, 14, int)
#define WMT_IOCTL_SET_PATCH_INFO	_IOW(WMT_IOC_MAGIC, 15, char *)
#define WMT_IOCTL_SET_ROM_PATCH_INFO	_IOW(WMT_IOC_MAGIC, 31, char *)
/* v6: ioctl 13 = launcher-alive. wmt_launcher goi LUON ngay sau
 * SET_STP_MODE voi arg 0, va arg 1 luc thoat. Ta chua bao gio goi. */
#define WMT_IOCTL_LAUNCHER_STATE	_IOW(WMT_IOC_MAGIC, 13, int)

/* ---- common_main/linux/include/wmt_dev.h ---- */
#define STP_BTIF_FULL	0x03
/* ---- common_main/core/include/wmt_core.h :: ENUM_WMT_FM_T ---- */
#define WMT_FM_COMM	2

/*
 * wmt_lib.c :: wmt_lib_set_hif() giai ma tham so nhu sau:
 *   bit [3:0] = che do STP  (STP_BTIF_FULL = 3)
 *   bit [7:4] = che do FM   (phai la 1 hoac 2, khac di thi tra -2)
 *   bit [31:8]= baudrate, chi dung cho UART
 * Binary wmt_launcher cua Android trong vendor.img xac nhan
 * "-3: BTIF mode (common interface: BTIF)" va
 * "Stp Mode is not set, common interface use default: BTIF Mode".
 * MT6768 co FM (MT6631) nam trong CONNSYS -> di chung duong STP = FM_COMM.
 */
#define STP_MODE_ARG	(STP_BTIF_FULL | (WMT_FM_COMM << 4))	/* = 0x23 */

/* ---- common_main/core/include/wmt_lib.h ---- */
struct wmt_rom_patch_info {
	uint32_t type;
	uint8_t  addRess[4];
	uint8_t  patchName[256];
};
typedef struct {
	uint32_t dowloadSeq;
	uint8_t  addRess[4];
	uint8_t  patchName[256];
} WMT_PATCH_INFO;

/* ---- common_main/include/wmt_exp.h :: ENUM_WMTDRV_TYPE_T ---- */
#define WMTDRV_TYPE_BT		0
#define WMTDRV_TYPE_WIFI	3
#define WMTDRV_TYPE_WMT		4

#define DEV_WMTDETECT	"/dev/wmtdetect"
#define DEV_STPWMT	"/dev/stpwmt"
#define FW_DIR		"/lib/firmware"

/*
 * 4 byte dia chi nam o offset 0x18 cua header patch (ngay sau
 * ucDateTime[16] + ucPLat[4] + u2HwVer + u2SwVer).
 * Kernel dung chung nhu sau:
 *   - ROM patch (wmt_ic_soc.c):
 *       patchEmiOffset = (a[2]<<16) | (a[1]<<8) | a[0];
 *     -> voi bo firmware cua may nay cho ra cac offset EMI TACH BIET:
 *          ram_mcu  0x000011
 *          ram_bt   0x080011
 *          ram_wifi 0x140011
 *     Neu truyen 0 het thi ca ba de len nhau tai offset 0 -> hong.
 *   - Multi-patch qua PDA:
 *       WMT_PATCH_PDA_CFG_CMD[5..8] = a[0..3]  (dia chi tai, LSB truoc)
 * Doc thang tu file, giong het cach wmt_launcher lam
 * ("read patch info:0x%02x,0x%02x,0x%02x,0x%02x").
 */
#define PATCH_ADDR_OFFSET	0x18

static int read_patch_addr(const char *name, uint8_t addr[4])
{
	char path[512];
	int fd;
	ssize_t n;

	snprintf(path, sizeof(path), "%s/%s", FW_DIR, name);
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "wmt_loader: khong mo duoc %s: %s\n",
			path, strerror(errno));
		return -1;
	}
	if (lseek(fd, PATCH_ADDR_OFFSET, SEEK_SET) < 0) {
		close(fd);
		return -1;
	}
	n = read(fd, addr, 4);
	close(fd);
	if (n != 4) {
		fprintf(stderr, "wmt_loader: %s qua ngan, khong doc duoc dia chi\n", path);
		return -1;
	}
	return 0;
}

static const struct {
	uint32_t type;
	const char *name;
} rom_patches[] = {
	{ WMTDRV_TYPE_WMT,  "soc1_0_ram_mcu_1a_1_hdr.bin"  },
	{ WMTDRV_TYPE_BT,   "soc1_0_ram_bt_1a_1_hdr.bin"   },
	{ WMTDRV_TYPE_WIFI, "soc1_0_ram_wifi_1a_1_hdr.bin" },
};

/* Multi-patch tai qua PDA (mt6768 co pda_dl_patch_flag = 1) */
static const char *mcu_patch = "soc1_0_patch_mcu_1a_1_hdr.bin";

/* Tra major cua mot char device theo ten trong /proc/devices, -1 neu khong co. */
static int major_by_name(const char *name)
{
	FILE *f = fopen("/proc/devices", "r");
	char line[256], nm[128];
	int maj, found = -1, in_char = 0;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "Character devices:", 18)) { in_char = 1; continue; }
		if (!strncmp(line, "Block devices:", 14)) break;
		if (in_char && sscanf(line, "%d %127s", &maj, nm) == 2 &&
		    !strcmp(nm, name)) { found = maj; break; }
	}
	fclose(f);
	return found;
}

/*
 * Bat/tat CONNSYS qua /dev/stpwmt.  Tra 0 neu thanh cong.
 * Sau khi bat, xem dmesg: mong doi 0x18002600 -> 0x1D1E.
 */
static int power_ctrl(int on)
{
	int stp, r;
	int arg = on ? 2 : 3;

	if (access(DEV_STPWMT, F_OK) != 0) {
		int m = major_by_name("stpwmt");

		if (m <= 0)
			m = major_by_name("mtk_stp_wmt");
		if (m > 0)
			(void)mknod(DEV_STPWMT, S_IFCHR | 0600, makedev(m, 0));
	}
	stp = open(DEV_STPWMT, O_RDWR);
	if (stp < 0) {
		fprintf(stderr, "wmt_loader: mo %s loi: %s\n",
			DEV_STPWMT, strerror(errno));
		return 10;
	}
	printf("wmt_loader: LPBK_POWER_CTRL arg=%d (%s CONNSYS)...\n",
	       arg, on ? "BAT" : "TAT");
	fflush(stdout);
	r = ioctl(stp, WMT_IOCTL_LPBK_POWER_CTRL, arg);
	if (r < 0) {
		fprintf(stderr, "wmt_loader: ioctl that bai: %s (errno %d)\n",
			strerror(errno), errno);
		close(stp);
		return 11;
	}
	printf("wmt_loader: ioctl tra %d -> %s. Xem dmesg.\n", r,
	       r == 0 ? "THANH CONG" : "khong ro");
	close(stp);
	return 0;
}

int main(int argc, char **argv)
{
	int fd, stp, chipid, ret, i;

	/* ================= pha 1: /dev/wmtdetect -> WMT_init ============== */
	/*
	 * v5: kernel 4.14 khong co CONFIG_DEVTMPFS nen node khong tu sinh.
	 * v4 chi tu mknod /dev/stpwmt, quen /dev/wmtdetect.  Ten trong
	 * /proc/devices la "mtk_wcn_detect" (major 154), khong phai
	 * "wmtdetect".
	 */
	if (access(DEV_WMTDETECT, F_OK) != 0) {
		int m = major_by_name("mtk_wcn_detect");

		if (m <= 0)
			m = major_by_name("wmtdetect");
		if (m > 0 && mknod(DEV_WMTDETECT, S_IFCHR | 0600, makedev(m, 0)) == 0)
			printf("wmt_loader: da tu mknod %s (major %d)\n",
			       DEV_WMTDETECT, m);
		else
			fprintf(stderr,
				"wmt_loader: %s chua co va khong tu tao duoc (major=%d)\n",
				DEV_WMTDETECT, m);
	}

	if (argc > 1) {
		if (!strcmp(argv[1], "--on"))
			return power_ctrl(1);
		if (!strcmp(argv[1], "--off"))
			return power_ctrl(0);
		fprintf(stderr,
			"dung: %s          # nap patch (nhu cu)\n"
			"      %s --on     # bat CONNSYS (LPBK_POWER_CTRL arg=2)\n"
			"      %s --off    # tat CONNSYS\n",
			argv[0], argv[0], argv[0]);
		return 1;
	}

	fd = open(DEV_WMTDETECT, O_RDWR);
	if (fd < 0) {
		fprintf(stderr,
			"wmt_loader: khong mo duoc %s: %s\n"
			"  -> wmt_drv.ko da nap chua? (lsmod | grep wmt_drv)\n",
			DEV_WMTDETECT, strerror(errno));
		return 1;
	}

	chipid = ioctl(fd, COMBO_IOCTL_GET_SOC_CHIP_ID);
	if (chipid <= 0) {
		fprintf(stderr, "wmt_loader: GET_SOC_CHIP_ID that bai (%d): %s\n",
			chipid, strerror(errno));
		close(fd);
		return 2;
	}
	printf("wmt_loader: SoC chip id = 0x%x\n", chipid);

	if (ioctl(fd, COMBO_IOCTL_SET_CHIP_ID, chipid) < 0) {
		fprintf(stderr, "wmt_loader: SET_CHIP_ID that bai: %s\n", strerror(errno));
		close(fd);
		return 3;
	}
	ret = ioctl(fd, COMBO_IOCTL_DO_MODULE_INIT, chipid);
	if (ret < 0) {
		if (errno == EBUSY) {
			fprintf(stderr,
				"wmt_loader: DO_MODULE_INIT tra EBUSY - driver o che do BUILT-IN va da khoi tao luc boot. Di tiep.\n");
		} else {
			fprintf(stderr, "wmt_loader: DO_MODULE_INIT that bai: %s\n",
				strerror(errno));
			close(fd);
			return 4;
		}
	}
	printf("wmt_loader: DO_MODULE_INIT xong (ret=%d)\n", ret);
	close(fd);

	if (access(DEV_STPWMT, F_OK) != 0) {
		/*
		 * Tren kernel khong co CONFIG_DEVTMPFS (LOS 4.14) node khong tu
		 * sinh.  Tu tao theo major doc tu /proc/devices truoc khi bo cuoc.
		 */
		int m = major_by_name("stpwmt");

		if (m <= 0)
			m = major_by_name("mtk_stp_wmt");
		if (m > 0 && mknod(DEV_STPWMT, S_IFCHR | 0600, makedev(m, 0)) == 0) {
			printf("wmt_loader: da tu mknod %s (major %d)\n",
			       DEV_STPWMT, m);
		} else {
			fprintf(stderr,
				"wmt_loader: %s chua co va khong tu tao duoc (major=%d) -> xem dmesg\n",
				DEV_STPWMT, m);
			return 5;
		}
	}
	printf("wmt_loader: %s da xuat hien\n", DEV_STPWMT);

	stp = open(DEV_STPWMT, O_RDWR);
	if (stp < 0) {
		fprintf(stderr, "wmt_loader: khong mo duoc %s: %s\n",
			DEV_STPWMT, strerror(errno));
		return 6;
	}

	/* ============ pha 2: cau hinh HIF = BTIF (BAT BUOC) =============== */
	if (ioctl(stp, WMT_IOCTL_SET_STP_MODE, STP_MODE_ARG) < 0) {
		fprintf(stderr,
			"wmt_loader: SET_STP_MODE(0x%02x) that bai: %s\n"
			"  -> khong co buoc nay, wmt_core_stp_init() se bao\n"
			"     \"no hif info!\" va bat nguon WiFi that bai.\n",
			STP_MODE_ARG, strerror(errno));
		close(stp);
		return 7;
	}
	printf("wmt_loader: STP mode = BTIF full (arg 0x%02x), FM = COMM\n", STP_MODE_ARG);

	if (ioctl(stp, WMT_IOCTL_LAUNCHER_STATE, 0) < 0)
		fprintf(stderr, "wmt_loader: LAUNCHER_STATE(0) that bai: %s (di tiep)\n",
			strerror(errno));
	else
		printf("wmt_loader: LAUNCHER_STATE = 0 (bao launcher dang song)\n");

	/* ============ pha 3: nap san thong tin ROM patch ================== */
	for (i = 0; i < (int)(sizeof(rom_patches) / sizeof(rom_patches[0])); i++) {
		struct wmt_rom_patch_info info;

		memset(&info, 0, sizeof(info));
		info.type = rom_patches[i].type;
		strncpy((char *)info.patchName, rom_patches[i].name,
			sizeof(info.patchName) - 1);

		if (read_patch_addr(rom_patches[i].name, info.addRess) < 0) {
			close(stp);
			return 8;
		}
		/*
		 * SUA CHINH (v6): byte THAP cua u4PatchAddr la CO, khong phai
		 * bit dia chi.  Bang chung tu chinh bo firmware cua ta - ca BON
		 * file ket thuc 0x11 du tro toi bon dich khac nhau:
		 *   ram_mcu 0xf0000011   ram_bt    0xf0080011
		 *   ram_wifi 0xf0140011  patch_mcu 0x0001c011
		 * Dia chi that khong the trung byte thap o ca bon.  Giu nguyen
		 * -> kernel tinh EMI off 0x11/0x80011/0x140011, tuc firmware bi
		 * ghi LECH 0x11 byte so voi cho ROM MCU di tim.
		 */
		info.addRess[0] = 0;
		if (ioctl(stp, WMT_IOCTL_SET_ROM_PATCH_INFO, &info) < 0) {
			fprintf(stderr, "wmt_loader: SET_ROM_PATCH_INFO(%s) that bai: %s\n",
				rom_patches[i].name, strerror(errno));
			close(stp);
			return 9;
		}
		printf("wmt_loader: rom patch type=%u %-30s addr=%02x %02x %02x %02x (EMI off 0x%06x)\n",
		       info.type, rom_patches[i].name,
		       info.addRess[0], info.addRess[1], info.addRess[2], info.addRess[3],
		       (info.addRess[2] << 16) | (info.addRess[1] << 8) | info.addRess[0]);
	}

	/* ============ pha 4: nap san multi-patch (PDA) ==================== */
	{
		WMT_PATCH_INFO pi;
		int num = 1;

		memset(&pi, 0, sizeof(pi));
		pi.dowloadSeq = 1;
		strncpy((char *)pi.patchName, mcu_patch, sizeof(pi.patchName) - 1);

		if (read_patch_addr(mcu_patch, pi.addRess) < 0) {
			close(stp);
			return 10;
		}
		/*
		 * Byte THAP cua u4PatchAddr la co thu tu/loai, khong phai bit
		 * dia chi: ca bon file firmware deu ket thuc 0x11 du tro toi
		 * bon dich khac nhau (0xf0000011 / 0xf0080011 / 0xf0140011 /
		 * 0x0001c011).  Phai xoa o CA HAI duong dang ky - ROM patch
		 * (ghi thang EMI) va multi-patch (dia chi di vao lenh WMT).
		 * Thieu cho nay thi chip nhan du patch roi ngung noi chuyen.
		 */
		pi.addRess[0] = 0;
		/* SET_PATCH_NUM phai truoc: handler chi commit khi du so luong */
		if (ioctl(stp, WMT_IOCTL_SET_PATCH_NUM, num) < 0) {
			fprintf(stderr, "wmt_loader: SET_PATCH_NUM that bai: %s\n",
				strerror(errno));
			close(stp);
			return 11;
		}
		if (ioctl(stp, WMT_IOCTL_SET_PATCH_INFO, &pi) < 0) {
			fprintf(stderr, "wmt_loader: SET_PATCH_INFO(%s) that bai: %s\n",
				mcu_patch, strerror(errno));
			close(stp);
			return 12;
		}
		printf("wmt_loader: patch seq=1 %-30s addr=%02x %02x %02x %02x\n",
		       mcu_patch, pi.addRess[0], pi.addRess[1], pi.addRess[2], pi.addRess[3]);
	}

	close(stp);
	printf("wmt_loader: XONG.\n");
	printf("wmt_loader: BAT CONNSYS bang:  %s --on\n", argv[0]);
	printf("wmt_loader: (/dev/wmtWifi do wlan/adaptor/wmt_cdev_wifi.c tao ra,\n");
	printf("wmt_loader:  khong co trong initramfs -> dung duong --on)\n");
	return 0;
}
