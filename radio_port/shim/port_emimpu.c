// SPDX-License-Identifier: GPL-2.0
/*
 * EMI MPU setup for the CONNSYS shared memory, for the mt6768-mainline TF-A.
 *
 * The connectivity MCU is bus master domain 2. It can only reach a DRAM range
 * that an EMI MPU region opens for it, and only EL3 may program the MPU.
 * Downstream did that through the MediaTek EMI driver; on mainline there is no
 * such driver, so the two regions are requested here, directly.
 *
 * The ABI is the project's TF-A (plat/mediatek/mt6768/drivers/emi_mpu):
 *   SMC  MTK_SIP_SMC_CMD(0x50b), a1 = op, a2..a4 = arguments
 *   SET  a2 = region << 24 | first 64K block (absolute)
 *        a3 = group  << 24 | last 64K block (absolute)
 *        a4 = the group's permission word
 *   READ a2 = what (0 start, 1 end, 2 permissions), a3 = region, a4 = group
 * It serves region 26 (consys EMI, 4 MiB) and region 29 (WiFi reserved memory,
 * 0x410000) only, wants the range 16 MiB aligned below 0xc0000000, wants
 * exactly the two permission words below, group 1 before group 0, and the
 * lock bit on region 29 group 0 and nowhere else.
 */
#include <linux/arm-smccc.h>
#include <linux/bits.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/printk.h>
#include <linux/types.h>

#define PORT_SIP_EMIMPU		0xc200050bUL
#define PORT_EMIMPU_SET		0
#define PORT_EMIMPU_READ	2
#define PORT_EMIMPU_READ_SA	0
#define PORT_EMIMPU_READ_EA	1
#define PORT_EMIMPU_READ_APC	2

#define PORT_EMI_DRAM_BASE	0x40000000ULL
#define PORT_EMI_ALIGN_BITS	16
/* domain 0 (AP) and domain 2 (CONN) read/write, everything else forbidden */
#define PORT_EMI_APC0		0x00b6da28U
#define PORT_EMI_APC1		0x00b6db6dU
#define PORT_EMI_LOCK		BIT(31)
#define PORT_EMI_WIFI_REGION	29

static bool emimpu = true;
module_param(emimpu, bool, 0444);
MODULE_PARM_DESC(emimpu, "Ask TF-A to open the CONNSYS memory in the EMI MPU (default on)");

static int port_emimpu_read(u32 what, u32 region, u32 group, u32 *val)
{
	struct arm_smccc_res res;

	arm_smccc_smc(PORT_SIP_EMIMPU, PORT_EMIMPU_READ, what, region, group,
		      0, 0, 0, &res);
	/* registers are 32 bit, the error codes are negative */
	if (upper_32_bits(res.a0))
		return -EIO;
	*val = lower_32_bits(res.a0);
	return 0;
}

static bool port_emimpu_is_set(u32 region, u32 first, u32 last)
{
	u32 off = PORT_EMI_DRAM_BASE >> PORT_EMI_ALIGN_BITS;
	u32 sa, ea, apc0, apc1;

	if (port_emimpu_read(PORT_EMIMPU_READ_SA, region, 0, &sa) ||
	    port_emimpu_read(PORT_EMIMPU_READ_EA, region, 0, &ea) ||
	    port_emimpu_read(PORT_EMIMPU_READ_APC, region, 0, &apc0) ||
	    port_emimpu_read(PORT_EMIMPU_READ_APC, region, 1, &apc1))
		return false;

	pr_info("wifiport: EMI MPU region %u now: sa=%#x ea=%#x apc0=%#x apc1=%#x\n",
		region, sa, ea, apc0, apc1);
	return sa == first - off && ea == last - off &&
	       (apc0 & ~PORT_EMI_LOCK) == PORT_EMI_APC0 &&
	       (apc1 & ~PORT_EMI_LOCK) == PORT_EMI_APC1;
}

/**
 * port_emimpu_set - open [base, base + size) for the AP and the CONN domain
 * @region: EMI MPU region, 26 (consys EMI) or 29 (WiFi reserved memory)
 * @base:   physical start
 * @size:   length in bytes
 *
 * Returns 0 when the region is in place, a negative errno otherwise. The raw
 * firmware answer is logged either way, and callers carry on after a failure:
 * a firmware that set the region up itself needs no call at all.
 */
int port_emimpu_set(unsigned int region, phys_addr_t base, size_t size)
{
	struct arm_smccc_res res;
	u32 first, last, apc0;

	if (!emimpu) {
		pr_info("wifiport: EMI MPU region %u: left alone (emimpu=0)\n",
			region);
		return 0;
	}
	if (!size || base < PORT_EMI_DRAM_BASE ||
	    (base | size) & (BIT(PORT_EMI_ALIGN_BITS) - 1)) {
		pr_err("wifiport: EMI MPU region %u: bad range %pa + %#zx\n",
		       region, &base, size);
		return -EINVAL;
	}
	first = base >> PORT_EMI_ALIGN_BITS;
	last = (base + size - 1) >> PORT_EMI_ALIGN_BITS;

	/* set already, e.g. by an earlier load: the WiFi region locks */
	if (port_emimpu_is_set(region, first, last)) {
		pr_info("wifiport: EMI MPU region %u: %pa + %#zx already open\n",
			region, &base, size);
		return 0;
	}

	arm_smccc_smc(PORT_SIP_EMIMPU, PORT_EMIMPU_SET, region << 24 | first,
		      1U << 24 | last, PORT_EMI_APC1, 0, 0, 0, &res);
	if (res.a0) {
		pr_err("wifiport: EMI MPU region %u: %pa + %#zx group 1 refused, firmware said %#lx\n",
		       region, &base, size, res.a0);
		return -EPERM;
	}

	apc0 = PORT_EMI_APC0;
	if (region == PORT_EMI_WIFI_REGION)
		apc0 |= PORT_EMI_LOCK;
	arm_smccc_smc(PORT_SIP_EMIMPU, PORT_EMIMPU_SET, region << 24 | first,
		      last, apc0, 0, 0, 0, &res);
	if (res.a0) {
		pr_err("wifiport: EMI MPU region %u: %pa + %#zx group 0 refused, firmware said %#lx\n",
		       region, &base, size, res.a0);
		return -EPERM;
	}

	pr_info("wifiport: EMI MPU region %u: %pa + %#zx open for AP and CONN\n",
		region, &base, size);
	return 0;
}
EXPORT_SYMBOL_GPL(port_emimpu_set);
