// SPDX-License-Identifier: GPL-2.0
/*
 * mdrpcd - replacement for the vendor /vendor/bin/ccci_rpcd (MT6768 merlin,
 * "ccci_rpcd Ver:v2.00", ARM32, 28196 bytes, BuildID 3a1cda8b...).
 *
 * The kernel (port_rpc.c port_rpc_recv_match) hands four RPC ops to the
 * user node /dev/ccci_rpc: QUERY_AP_SYS_PROPERTY 0x400F, SAR_TABLE_IDX_QUERY
 * 0x4010, AMMS_DRDI_CONTROL 0x4014, SAVE_MD_CAPID 0x4015. The modem waits for
 * the answer; nobody read the node in run 3.
 *
 * Behaviour copied from the stock binary (addresses = ccci_rpcd .text):
 *  - /sys/kernel/ccci/version is "6" -> table entry 5 -> "/dev/ccci_rpc",
 *    open O_RDWR (0x5df8-0x61c4); version 3/5/6 selects the stream mode:
 *    plain read()/write(), a malloc'd 0x2864 byte buffer = 5 slots of 0x814
 *    (0x6194-0x620c). The mmap/ioctl 0x5201/0x80045202 mode is not used.
 *  - read(fd, buf, 0xd94) (0x64ec). Header = struct ccci_header (16 bytes):
 *    data[0], data[1], channel|seq<<16, reserved = request slot (0x6530).
 *    data[0] bit 31 set = more fragments follow. First fragment stored whole,
 *    later fragments repeat header+op_id (0x14 bytes) which are skipped; the
 *    last fragment's header replaces the stored one (0x6564-0x663c).
 *  - parse: op_id, para_num (<= 6), then per arg u32 len + data padded to 4;
 *    4 + sum(4 + pad4(len)) must be <= 0x800 (0x6690-0x66e8), else error.
 *  - 0x400F: key = arg0 (NUL put at key[len]), property_get(key, val, NULL),
 *    reply 2 args: {4, int ret}, {strlen(val)+1, val} (0x697c-0x6a00).
 *    property_get() of a missing key returns 0 and "" -> {4,0},{1,"\0"}.
 *  - 0x4010: mtk_sar_table_id_get() is "mov r0,#0; bx lr" (0x6f84) and the
 *    value variable is the zero-initialised [sp+0x34]: reply {4,0},{4,0}
 *    (0x6b2c-0x6b88).
 *  - any other op: libccci_tc1_srv.so is not on this vendor, so "Unknow RPC
 *    Operation ID": reply 1 arg {4, -2} (0x6b8c-0x6be4 -> 0x6708-0x672c).
 *    The same reply for para_num > 6 or args > 0x800 (0x66ec -> 0x6708).
 *  - reply (0x6730-0x6904): written from the request slot; op_id |= 0xFFFF0000,
 *    para_num = n, args as above; header data[0] &= ~bit31, data[1] = total,
 *    word 2 += 1 (channel RPC_RX 32 -> RPC_TX 33, seq kept), reserved kept;
 *    total = 0x18 + sum(4 + pad4(len)); if an arg would pass 0x800 nothing is
 *    written (0x67c8-0x67d8 -> 0x6830). total never exceeds 0xd94 then, so the
 *    stock fragmenting writer (0x6a30) is unreachable and not reproduced.
 *
 * Deliberate differences (safety, no effect on well-formed traffic):
 *  - stock trusts data[1] as the copy length; we use the read() length and
 *    bound every copy by the slot size (0x814).
 *  - stock only rejects slot < 0 and then EXITS; we accept slots 0..4 (the
 *    five 0x814 slots stock allocates) and drop anything else, staying up.
 *  - stock writes the key NUL in place at key[len]; we copy the key out.
 *  - args must lie inside the received bytes, else the -2 reply.
 *  - on a read() error we sleep 100 ms before retrying (stock spins).
 *  - no wake locks (Android only), no TC1 vendor library.
 *
 * Properties: no Android property service here, so a table answers 0x400F.
 * See prop_builtin[] for where every value comes from. --props FILE adds
 * build.prop style "key=value" lines, --prop key=value one entry; later
 * entries win. Keys not in the table are answered exactly like a missing
 * Android property.
 *
 * Log: one line per request: slot, op id, key (0x400F), reply length.
 * Property values are not logged.
 *
 * Usage: mdrpcd [--dev PATH] [--props FILE] [--prop k=v]... [--quiet]
 *        mdrpcd --selftest     (prints RESULT selftest=PASS|FAIL)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RPC_READ_MAX		0xd94	/* read size, 0x64f4 */
#define RPC_SLOT_SIZE		0x814	/* per slot buffer, 0x6568 */
#define RPC_SLOTS		5	/* 0x2864 / 0x814 */
#define RPC_MAX_ARGS		6	/* 0x669c */
#define RPC_ARGS_MAX_LEN	0x800	/* 0x66e0, 0x67d4 */
#define RPC_FRAG_HDR		0x14	/* header + op_id repeated per fragment */
#define RPC_RESP_ID		0xFFFF0000u
#define RPC_MORE_BIT		0x80000000u
#define PROP_VALUE_MAX		92	/* __strlen_chk(val, 0x5c), 0x69cc */
#define PROP_KEY_MAX		256

#define OP_QUERY_AP_SYS_PROPERTY	0x400F
#define OP_SAR_TABLE_IDX_QUERY		0x4010
#define OP_AMMS_DRDI_CONTROL		0x4014
#define OP_SAVE_MD_CAPID		0x4015

/* ---------------------------------------------------------------- props */

struct prop {
	char *key;
	char *val;
};

/*
 * Built-in answers. Sources:
 *  [fw]  key name found in the modem image (md1img, MOLY.LR12A.R3.MP.V98.P114)
 *        next to "custom_nvram_get_property_value :%s, got error:%d"
 *        (pcore/custom/service/nvram/custom_nvram_sec.c): ro.product.device
 *        ("get product name:%s", compared with merlin/lancelot/galahad/shiva),
 *        ro.boot.hwlevel ("get hwlevel:%s"), ro.miui.customized.region.
 *  [gp]  device_backups/redmi/mainline_prep_20261211/info/getprop.txt, the
 *        last Android on this phone (crDroid on the stock vendor) with
 *        vendor.mtk.md1.status=ready.
 *  [bp]  vendor/build.prop of the extracted vendor (= vendor_build.prop).
 * ro.boot.hwlevel and ro.miui.customized.region are absent in [gp] and in
 * the stock kernel command line -> deliberately NOT in the table (answered
 * as missing: ret 0, value ""), which is what that working system answered.
 * Runtime/user state (persist.vendor.radio.nitz_*, raf*, provision*) is left
 * out on purpose.
 */
static const char *const prop_builtin[][2] = {
	{ "ro.product.device", "merlinx" },		/* [fw] [gp] */
	{ "ro.build.type", "user" },			/* [gp] */
	{ "ro.vendor.build.type", "user" },		/* [bp] [gp] */
	{ "ro.hardware", "mt6768" },			/* [gp] */
	{ "ro.board.platform", "mt6768" },		/* [gp] */
	{ "ro.boot.hardware", "mt6768" },		/* [gp] */
	{ "ro.boot.product.hardware.sku", "merlinnfc" },	/* [gp] */
	{ "ro.boot.radio.multisim.config", "dsds" },	/* [gp] */
	{ "ro.bootmode", "normal" },			/* [gp] */
	{ "ro.product.manufacturer", "Xiaomi" },	/* [gp] */
	{ "ro.product.brand", "Redmi" },		/* [gp] */
	{ "ro.product.model", "Redmi Note 9" },		/* [gp] */
	{ "persist.radio.multisim.config", "dsds" },	/* [bp] [gp] */
	{ "persist.vendor.radio.msimmode", "dsds" },	/* [bp] [gp] */
	{ "ro.vendor.radio.max.multisim", "dsds" },	/* [bp] */
	{ "ro.telephony.sim.count", "2" },		/* [gp] */
	{ "ro.telephony.default_network", "10,10,10,10" },	/* [bp] [gp] */
	{ "ro.vendor.mtk_md1_support", "12" },		/* [bp] [gp] */
	{ "ro.vendor.mtk_ps1_rat", "C/Lf/Lt/W/T/G" },	/* [bp] [gp] */
	{ "ro.vendor.mtk_protocol1_rat_config", "C/Lf/Lt/W/T/G" },	/* [bp] */
	{ "persist.vendor.radio.mtk_ps2_rat", "L/W/G" },	/* [bp] [gp] */
	{ "persist.vendor.radio.mtk_ps3_rat", "G" },	/* [bp] [gp] */
	{ "ro.vendor.num_md_protocol", "2" },		/* [bp] [gp] */
	{ "ro.vendor.mtk_c2k_support", "1" },		/* [bp] [gp] */
	{ "ro.vendor.mtk_c2k_lte_mode", "2" },		/* [bp] [gp] */
	{ "ro.vendor.mtk_eccci_c2k", "1" },		/* [bp] [gp] */
	{ "ro.vendor.mtk_lte_support", "1" },		/* [bp] [gp] */
	{ "ro.vendor.mtk_md_world_mode_support", "1" },	/* [bp] [gp] */
	{ "ro.vendor.mtk_single_bin_modem_support", "1" },	/* [bp] [gp] */
	{ "ro.vendor.mtk_modem_monitor_support", "1" },	/* [bp] [gp] */
	{ "ro.vendor.mtk_ril_mode", "c6m_1rild" },	/* [bp] [gp] */
	{ "ro.vendor.md_prop_ver", "1" },		/* [bp] [gp] */
	{ "ro.vendor.md_auto_setup_ims", "1" },		/* [bp] [gp] */
	{ "ro.vendor.md_log_memdump_wait", "15" },	/* [bp] */
	{ "ro.vendor.mtk_sim_card_onoff", "3" },	/* [bp] [gp] */
	{ "ro.vendor.sim_me_lock_mode", "0" },		/* [bp] [gp] */
	{ "ro.vendor.mtk_external_sim_support", "1" },	/* [bp] [gp] */
	{ "ro.vendor.mtk_external_sim_only_slots", "0" },	/* [bp] [gp] */
	{ "persist.vendor.radio.mtk_dsbp_support", "2" },	/* [bp] [gp] */
	{ "persist.vendor.md_c2k_cap_dep_check", "0" },	/* [bp] [gp] */
	{ "persist.vendor.ims_support", "1" },		/* [bp] [gp] */
	{ "persist.vendor.mims_support", "2" },		/* [bp] [gp] */
	{ "persist.vendor.volte_support", "1" },	/* [bp] [gp] */
	{ "persist.vendor.vilte_support", "1" },	/* [bp] [gp] */
	{ "persist.vendor.mtk_ct_volte_support", "3" },	/* [bp] [gp] */
};

static struct prop *props;
static size_t nprops, cap_props;

static int prop_set(const char *k, const char *v)
{
	size_t i;

	if (!*k || strlen(k) >= PROP_KEY_MAX)
		return -1;
	for (i = 0; i < nprops; i++)
		if (!strcmp(props[i].key, k))
			break;
	if (i == nprops) {
		if (nprops == cap_props) {
			size_t nc = cap_props ? cap_props * 2 : 64;
			struct prop *np = realloc(props, nc * sizeof(*np));

			if (!np)
				return -1;
			props = np;
			cap_props = nc;
		}
		props[i].key = strdup(k);
		props[i].val = NULL;
		if (!props[i].key)
			return -1;
		nprops++;
	}
	free(props[i].val);
	/* Android truncates to PROP_VALUE_MAX-1 characters */
	props[i].val = strndup(v, PROP_VALUE_MAX - 1);
	return props[i].val ? 0 : -1;
}

static void prop_clear(void)
{
	size_t i;

	for (i = 0; i < nprops; i++) {
		free(props[i].key);
		free(props[i].val);
	}
	free(props);
	props = NULL;
	nprops = cap_props = 0;
}

static void prop_load_builtin(void)
{
	size_t i;

	for (i = 0; i < sizeof(prop_builtin) / sizeof(prop_builtin[0]); i++)
		prop_set(prop_builtin[i][0], prop_builtin[i][1]);
}

static int prop_load_file(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[1024];
	int n = 0;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		char *s = line, *eq, *e;

		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '#' || *s == '\n' || !*s || !strncmp(s, "import ", 7))
			continue;
		eq = strchr(s, '=');
		if (!eq)
			continue;
		*eq = 0;
		e = eq + 1 + strcspn(eq + 1, "\r\n");
		*e = 0;
		for (e = e - 1; e > eq && (*e == ' ' || *e == '\t'); e--)
			*e = 0;
		for (e = eq - 1; e >= s && (*e == ' ' || *e == '\t'); e--)
			*e = 0;
		for (e = eq + 1; *e == ' ' || *e == '\t'; e++)
			;
		if (!prop_set(s, e))
			n++;
	}
	fclose(f);
	return n;
}

/* Android property_get(key, value, NULL): length, or 0 and "" if missing */
static int prop_get(const char *k, char val[PROP_VALUE_MAX])
{
	size_t i;

	for (i = 0; i < nprops; i++)
		if (!strcmp(props[i].key, k)) {
			snprintf(val, PROP_VALUE_MAX, "%s", props[i].val);
			return (int)strlen(val);
		}
	val[0] = 0;
	return 0;
}

/* ------------------------------------------------------------ protocol */

static int quiet;

static void logm(const char *fmt, ...)
{
	struct timespec ts;
	va_list ap;

	if (quiet)
		return;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	fprintf(stderr, "[%5ld.%03ld] mdrpcd: ", (long)ts.tv_sec,
		ts.tv_nsec / 1000000);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static uint32_t rd32(const uint8_t *p)
{
	uint32_t v;

	memcpy(&v, p, 4);
	return v;
}

static void wr32(uint8_t *p, uint32_t v)
{
	memcpy(p, &v, 4);
}

struct rpc_state {
	uint8_t slot[RPC_SLOTS][RPC_SLOT_SIZE];
	uint32_t off[RPC_SLOTS];
	uint8_t partial[RPC_SLOTS];
};

struct rpc_arg {
	uint32_t len;
	const uint8_t *buf;
};

/*
 * Build the reply in place in the slot (stock does the same) and copy it to
 * out. Returns the reply length, or 0 if nothing is to be written.
 */
static size_t rpc_reply(uint8_t *s, const struct rpc_arg *a, unsigned int n,
			uint8_t *out, size_t outsz)
{
	uint8_t tmp[RPC_SLOT_SIZE];
	uint32_t total = 0x18;
	uint8_t *p;
	unsigned int i;

	/* args may point into s: assemble in tmp first */
	memcpy(tmp, s, 0x18);
	p = tmp + 0x18;
	for (i = 0; i < n; i++) {
		uint32_t pad = (a[i].len + 3) & ~3u;

		if (total + a[i].len + 8 > RPC_ARGS_MAX_LEN) {
			logm("reply overflow (arg %u len %u), not sent", i, a[i].len);
			return 0;
		}
		wr32(p, a[i].len);
		memset(p + 4, 0, pad);
		memcpy(p + 4, a[i].buf, a[i].len);
		p += 4 + pad;
		total += 4 + pad;
	}
	/* op_id: movt r1,#0xffff (0x6790) replaces the upper half */
	wr32(tmp + 0x10, (rd32(tmp + 0x10) & 0xFFFFu) | RPC_RESP_ID);
	wr32(tmp + 0x14, n);					/* para_num */
	wr32(tmp + 0x00, rd32(tmp + 0x00) & ~RPC_MORE_BIT);	/* data[0] */
	wr32(tmp + 0x04, total);				/* data[1] */
	wr32(tmp + 0x08, rd32(tmp + 0x08) + 1);			/* RX -> TX */
	/* tmp + 0x0c: reserved = slot, unchanged */
	if (total > outsz)
		return 0;
	memcpy(s, tmp, total);
	memcpy(out, tmp, total);
	return total;
}

/* one complete request in slot s (len bytes) */
static size_t rpc_handle(uint8_t *s, uint32_t len, unsigned int slot,
			 uint8_t *out, size_t outsz)
{
	struct rpc_arg in[RPC_MAX_ARGS], rep[2];
	static int32_t i32a, i32b;
	static char val[PROP_VALUE_MAX];
	uint32_t op, np, off = 4, pos = 0x18, i;
	size_t rl;
	int bad = 0;

	if (len < 0x18) {
		logm("slot %u: short request (%u bytes), dropped", slot, len);
		return 0;
	}
	op = rd32(s + 0x10);
	np = rd32(s + 0x14);
	if (np > RPC_MAX_ARGS) {
		bad = 1;
	} else {
		for (i = 0; i < np; i++) {
			uint32_t al;

			if (pos + 4 > len) {
				bad = 1;
				break;
			}
			al = rd32(s + pos);
			if (al > RPC_ARGS_MAX_LEN || pos + 4 + al > len) {
				bad = 1;
				break;
			}
			in[i].len = al;
			in[i].buf = s + pos + 4;
			off += 4 + ((al + 3) & ~3u);
			pos += 4 + ((al + 3) & ~3u);
		}
		if (!bad && off > RPC_ARGS_MAX_LEN)
			bad = 1;
	}
	if (bad) {
		i32a = -2;
		rep[0].len = 4;
		rep[0].buf = (const uint8_t *)&i32a;
		rl = rpc_reply(s, rep, 1, out, outsz);
		logm("slot %u op 0x%x: bad packet info (para_num %u), reply -2 len %zu",
		     slot, op, np, rl);
		return rl;
	}

	switch (op) {
	case OP_QUERY_AP_SYS_PROPERTY: {
		char key[PROP_KEY_MAX];
		uint32_t kl = np ? in[0].len : 0;

		/* stock: key[len] = 0 then property_get(key) */
		if (kl >= sizeof(key))
			kl = sizeof(key) - 1;
		if (np)
			memcpy(key, in[0].buf, kl);
		key[kl] = 0;
		i32a = prop_get(key, val);
		rep[0].len = 4;
		rep[0].buf = (const uint8_t *)&i32a;
		rep[1].len = (uint32_t)strlen(val) + 1;
		rep[1].buf = (const uint8_t *)val;
		rl = rpc_reply(s, rep, 2, out, outsz);
		logm("slot %u op 0x400f QUERY_AP_SYS_PROPERTY key <%s> %s, reply len %zu",
		     slot, key, i32a ? "found" : "missing", rl);
		return rl;
	}
	case OP_SAR_TABLE_IDX_QUERY:
		i32a = 0;	/* mtk_sar_table_id_get() return */
		i32b = 0;	/* its output, never written by the stub */
		rep[0].len = 4;
		rep[0].buf = (const uint8_t *)&i32a;
		rep[1].len = 4;
		rep[1].buf = (const uint8_t *)&i32b;
		rl = rpc_reply(s, rep, 2, out, outsz);
		logm("slot %u op 0x4010 SAR_TABLE_IDX_QUERY, reply len %zu", slot, rl);
		return rl;
	default:
		i32a = -2;
		rep[0].len = 4;
		rep[0].buf = (const uint8_t *)&i32a;
		rl = rpc_reply(s, rep, 1, out, outsz);
		logm("slot %u op 0x%x (%s) unknown to stock rpcd, reply -2 len %zu",
		     slot, op,
		     op == OP_AMMS_DRDI_CONTROL ? "AMMS_DRDI_CONTROL" :
		     op == OP_SAVE_MD_CAPID ? "SAVE_MD_CAPID" : "?", rl);
		return rl;
	}
}

/*
 * Feed one read() result. Returns reply length (0 = nothing to write yet).
 */
static size_t rpc_feed(struct rpc_state *st, const uint8_t *b, size_t n,
		       uint8_t *out, size_t outsz)
{
	uint32_t d0, slot, add;
	uint8_t *s;

	if (n < 16) {
		logm("short read %zu, dropped", n);
		return 0;
	}
	d0 = rd32(b);
	slot = rd32(b + 12);
	if (slot >= RPC_SLOTS) {
		/* stock: "invalid ReqBufIndex" and exit for < 0; we stay up */
		logm("invalid ReqBufIndex %d, dropped", (int)slot);
		return 0;
	}
	s = st->slot[slot];
	if (!st->partial[slot]) {
		/* first or only fragment: store whole */
		if (n > RPC_SLOT_SIZE) {
			logm("slot %u: packet %zu > slot, dropped", slot, n);
			return 0;
		}
		memcpy(s, b, n);
		st->off[slot] = (uint32_t)n;
		if (d0 & RPC_MORE_BIT) {
			st->partial[slot] = 1;
			return 0;
		}
	} else {
		add = n >= RPC_FRAG_HDR ? (uint32_t)(n - RPC_FRAG_HDR) : 0;
		if (st->off[slot] + add > RPC_SLOT_SIZE) {
			logm("slot %u: reassembly overflow, dropped", slot);
			st->partial[slot] = 0;
			st->off[slot] = 0;
			return 0;
		}
		memcpy(s + st->off[slot], b + RPC_FRAG_HDR, add);
		st->off[slot] += add;
		if (d0 & RPC_MORE_BIT)
			return 0;
		memcpy(s, b, 16);	/* last fragment's header */
		st->partial[slot] = 0;
	}
	n = st->off[slot];
	st->off[slot] = 0;
	return rpc_handle(s, (uint32_t)n, slot, out, outsz);
}

/* ------------------------------------------------------------ selftest */

static int st_bad;

static void st_check(const char *name, const uint8_t *got, size_t gl,
		     const uint32_t *exp_words, size_t ew, const uint8_t *exp_tail,
		     size_t et)
{
	uint8_t exp[256];
	size_t el = ew * 4 + et;

	memcpy(exp, exp_words, ew * 4);
	if (et)
		memcpy(exp + ew * 4, exp_tail, et);
	if (gl == el && !memcmp(got, exp, el)) {
		printf("SELFTEST %-44s ok (%zu bytes)\n", name, gl);
		return;
	}
	st_bad++;
	printf("SELFTEST %-44s WRONG got %zu want %zu\n", name, gl, el);
}

/* request builder (inputs only; expected replies below are literal) */
static size_t mkreq(uint8_t *b, uint32_t d0, uint32_t seq, uint32_t slot,
		    uint32_t op, uint32_t np, const void *a0, uint32_t l0,
		    const void *a1, uint32_t l1)
{
	size_t n = 0x18;

	if (np >= 1 && a0) {
		wr32(b + n, l0);
		memset(b + n + 4, 0xA5, (l0 + 3) & ~3u);
		memcpy(b + n + 4, a0, l0);
		n += 4 + ((l0 + 3) & ~3u);
	}
	if (np >= 2 && a1) {
		wr32(b + n, l1);
		memset(b + n + 4, 0xA5, (l1 + 3) & ~3u);
		memcpy(b + n + 4, a1, l1);
		n += 4 + ((l1 + 3) & ~3u);
	}
	wr32(b + 0, d0);
	wr32(b + 4, (uint32_t)n);
	wr32(b + 8, 32u | (seq << 16));	/* CCCI_RPC_RX */
	wr32(b + 12, slot);
	wr32(b + 16, op);
	wr32(b + 20, np);
	return n;
}

static int selftest(void)
{
	static struct rpc_state st;
	uint8_t b[RPC_READ_MAX], o[RPC_READ_MAX];
	size_t n, r;

	quiet = 1;
	prop_clear();
	prop_load_builtin();

	/* T1: key with NUL ("ro.product.device\0", 18 bytes) -> "merlinx" */
	n = mkreq(b, 0, 0x123, 1, 0x400F, 1, "ro.product.device", 18, NULL, 0);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0x00000000, 0x0000002c, 0x01230021,
			0x00000001, 0xFFFF400F, 2, 4, 7, 8 };
		st_check("T1 0x400F found, NUL in key", o, r, w, 9,
			 (const uint8_t *)"merlinx\0", 8);
	}

	/* T2: same key without NUL, 17 bytes, data[0] = 0x1234 kept */
	n = mkreq(b, 0x1234, 0, 0, 0x400F, 1, "ro.product.device", 17, NULL, 0);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0x00001234, 0x0000002c, 0x00000021,
			0, 0xFFFF400F, 2, 4, 7, 8 };
		st_check("T2 0x400F found, no NUL, odd length", o, r, w, 9,
			 (const uint8_t *)"merlinx\0", 8);
	}

	/* T3: missing key, 16 bytes no NUL (multiple of 4), followed by a
	 * second arg that must not become part of the key */
	n = mkreq(b, 0, 0, 2, 0x400F, 2, "ro.boot.hwlevel.", 16, "XYZ", 3);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0, 0x00000028, 0x00000021, 2,
			0xFFFF400F, 2, 4, 0, 1, 0 };
		st_check("T3 0x400F missing, key len 16, 2nd arg", o, r, w, 10,
			 NULL, 0);
	}

	/* T4: firmware key absent on the working system */
	n = mkreq(b, 0, 7, 0, 0x400F, 1, "ro.miui.customized.region", 26, NULL, 0);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0, 0x28, 0x00070021, 0,
			0xFFFF400F, 2, 4, 0, 1, 0 };
		st_check("T4 0x400F ro.miui.customized.region", o, r, w, 10,
			 NULL, 0);
	}

	/* T5: SAR, no args -> {4,0},{4,0} */
	n = mkreq(b, 0, 0, 1, 0x4010, 0, NULL, 0, NULL, 0);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0, 0x28, 0x21, 1, 0xFFFF4010, 2,
			4, 0, 4, 0 };
		st_check("T5 0x4010 SAR_TABLE_IDX_QUERY", o, r, w, 10, NULL, 0);
	}

	/* T6: AMMS_DRDI_CONTROL with one arg -> unknown, {4,-2} */
	{
		uint32_t a = 3;

		n = mkreq(b, 0, 0, 0, 0x4014, 1, &a, 4, NULL, 0);
	}
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0, 0x20, 0x21, 0, 0xFFFF4014, 1,
			4, 0xFFFFFFFE };
		st_check("T6 0x4014 AMMS_DRDI_CONTROL -> -2", o, r, w, 8, NULL, 0);
	}

	/* T7: SAVE_MD_CAPID -> -2 */
	{
		uint32_t a = 0x55;

		n = mkreq(b, 0, 0, 4, 0x4015, 1, &a, 4, NULL, 0);
	}
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0, 0x20, 0x21, 4, 0xFFFF4015, 1,
			4, 0xFFFFFFFE };
		st_check("T7 0x4015 SAVE_MD_CAPID -> -2", o, r, w, 8, NULL, 0);
	}

	/* T8: para_num 7 -> -2 */
	n = mkreq(b, 0, 0, 0, 0x400F, 0, NULL, 0, NULL, 0);
	wr32(b + 20, 7);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0, 0x20, 0x21, 0, 0xFFFF400F, 1,
			4, 0xFFFFFFFE };
		st_check("T8 para_num 7 -> -2", o, r, w, 8, NULL, 0);
	}

	/* T9: arg declared 0x900 (> 0x800) -> -2 */
	n = mkreq(b, 0, 0, 0, 0x400F, 0, NULL, 0, NULL, 0);
	wr32(b + 20, 1);
	wr32(b + 24, 0x900);
	memset(b + 28, 'a', 0x7e0);
	n = 28 + 0x7e0;
	wr32(b + 4, (uint32_t)n);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0, 0x20, 0x21, 0, 0xFFFF400F, 1,
			4, 0xFFFFFFFE };
		st_check("T9 arg len 0x900 -> -2", o, r, w, 8, NULL, 0);
	}

	/* T10: arg length beyond the bytes received -> -2 (our check) */
	n = mkreq(b, 0, 0, 3, 0x400F, 1, "ro.product.device", 18, NULL, 0);
	wr32(b + 24, 200);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	{
		static const uint32_t w[] = { 0, 0x20, 0x21, 3, 0xFFFF400F, 1,
			4, 0xFFFFFFFE };
		st_check("T10 arg past end of packet -> -2", o, r, w, 8, NULL, 0);
	}

	/* T11: two fragments: [hdr|op|np|len|"ro.prod"] + [hdr|op|"uct.device\0"] */
	{
		uint8_t f1[64], f2[64];
		static const char k[] = "ro.product.device";	/* 18 incl. NUL */

		memset(f1, 0, sizeof(f1));
		memset(f2, 0, sizeof(f2));
		wr32(f1 + 0, RPC_MORE_BIT);
		wr32(f1 + 8, 32 | (5u << 16));
		wr32(f1 + 12, 2);
		wr32(f1 + 16, 0x400F);
		wr32(f1 + 20, 1);
		wr32(f1 + 24, 18);
		memcpy(f1 + 28, k, 7);			/* 35 bytes */
		wr32(f1 + 4, 35);
		wr32(f2 + 0, 0);
		wr32(f2 + 8, 32 | (6u << 16));
		wr32(f2 + 12, 2);
		wr32(f2 + 16, 0x400F);
		memcpy(f2 + 20, k + 7, 11);		/* "uct.device\0" */
		wr32(f2 + 4, 31);
		r = rpc_feed(&st, f1, 35, o, sizeof(o));
		if (r) {
			st_bad++;
			printf("SELFTEST T11a first fragment answered   WRONG\n");
		}
		r = rpc_feed(&st, f2, 31, o, sizeof(o));
	}
	{
		/* header of the last fragment: seq 6 */
		static const uint32_t w[] = { 0, 0x2c, 0x00060021, 2,
			0xFFFF400F, 2, 4, 7, 8 };
		st_check("T11 fragmented request reassembled", o, r, w, 9,
			 (const uint8_t *)"merlinx\0", 8);
	}

	/* T12: invalid slot -> no reply, daemon state intact */
	n = mkreq(b, 0, 0, 0xFFFFFFFF, 0x400F, 1, "ro.product.device", 18, NULL, 0);
	r = rpc_feed(&st, b, n, o, sizeof(o));
	if (r) {
		st_bad++;
		printf("SELFTEST %-44s WRONG\n", "T12 invalid slot dropped");
	} else {
		printf("SELFTEST %-44s ok\n", "T12 invalid slot dropped");
	}

	/* T12b: packet larger than a slot (stock would overrun) -> dropped */
	n = mkreq(b, 0, 0, 0, 0x4010, 0, NULL, 0, NULL, 0);
	wr32(b + 4, 0x900);
	r = rpc_feed(&st, b, 0x900, o, sizeof(o));
	if (r) {
		st_bad++;
		printf("SELFTEST %-44s WRONG\n", "T12b packet > slot dropped");
	} else {
		printf("SELFTEST %-44s ok\n", "T12b packet > slot dropped");
	}

	/* T13: --prop override and build.prop style file */
	{
		char path[] = "/tmp/mdrpcd_selftest_XXXXXX";
		int fd = mkstemp(path);
		static const char txt[] =
			"# comment\nimport /x.prop\nro.boot.hwlevel = MP\n"
			"ro.vendor.x=1\n";

		if (fd < 0 || write(fd, txt, sizeof(txt) - 1) < 0) {
			st_bad++;
			printf("SELFTEST T13 tmp file                     WRONG\n");
		} else {
			close(fd);
			prop_load_file(path);
			unlink(path);
			n = mkreq(b, 0, 0, 0, 0x400F, 1, "ro.boot.hwlevel", 16, NULL, 0);
			r = rpc_feed(&st, b, n, o, sizeof(o));
			{
				static const uint32_t w[] = { 0, 0x28, 0x21, 0,
					0xFFFF400F, 2, 4, 2, 3 };
				st_check("T13 props file key=value", o, r, w, 9,
					 (const uint8_t *)"MP\0\0", 4);
			}
		}
	}

	/* T14: long value truncated to 91 chars like Android */
	{
		char lv[200];

		memset(lv, 'v', sizeof(lv) - 1);
		lv[sizeof(lv) - 1] = 0;
		prop_set("x.long", lv);
		n = mkreq(b, 0, 0, 0, 0x400F, 1, "x.long", 7, NULL, 0);
		r = rpc_feed(&st, b, n, o, sizeof(o));
		if (r == 0x18 + 8 + 4 + 92 && rd32(o + 0x1c) == 91 &&
		    rd32(o + 0x20) == 92 && o[0x24 + 91] == 0)
			printf("SELFTEST %-44s ok\n", "T14 value truncated to 91");
		else {
			st_bad++;
			printf("SELFTEST %-44s WRONG\n", "T14 value truncated to 91");
		}
	}

	prop_clear();
	printf("RESULT selftest=%s bad=%d\n", st_bad ? "FAIL" : "PASS", st_bad);
	return st_bad ? 1 : 0;
}

/* ---------------------------------------------------------------- main */

static volatile sig_atomic_t stop;

static void on_sig(int s)
{
	(void)s;
	stop = 1;
}

int main(int argc, char **argv)
{
	static struct rpc_state st;
	static uint8_t b[RPC_READ_MAX], o[RPC_READ_MAX];
	const char *dev = "/dev/ccci_rpc";
	struct sigaction sa;
	int i, fd;

	for (i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--selftest"))
			return selftest();
	prop_load_builtin();
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--dev") && i + 1 < argc) {
			dev = argv[++i];
		} else if (!strcmp(argv[i], "--props") && i + 1 < argc) {
			int n = prop_load_file(argv[++i]);

			if (n < 0) {
				fprintf(stderr, "mdrpcd: cannot read %s: %s\n",
					argv[i], strerror(errno));
				return 2;
			}
			logm("%d properties from %s", n, argv[i]);
		} else if (!strcmp(argv[i], "--prop") && i + 1 < argc) {
			char *k = strdup(argv[++i]), *eq = k ? strchr(k, '=') : NULL;

			if (!eq) {
				fprintf(stderr, "mdrpcd: --prop wants key=value\n");
				return 2;
			}
			*eq = 0;
			prop_set(k, eq + 1);
			free(k);
		} else if (!strcmp(argv[i], "--serve")) {
			/* default mode; stageb.sh starts "mdrpcd --serve" */
		} else if (!strcmp(argv[i], "--quiet")) {
			quiet = 1;
		} else {
			fprintf(stderr,
				"usage: %s [--dev PATH] [--props FILE] [--prop k=v]... [--quiet] | --selftest\n",
				argv[0]);
			return 2;
		}
	}

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;	/* no SA_RESTART: read() returns EINTR */
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	fd = open(dev, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "mdrpcd: open %s: %s\n", dev, strerror(errno));
		return 1;
	}
	logm("serving %s, %zu properties", dev, nprops);
	while (!stop) {
		ssize_t n = read(fd, b, sizeof(b));
		size_t r;

		if (n < 0) {
			if (errno == EINTR)
				continue;
			logm("read: %s", strerror(errno));
			usleep(100000);
			continue;
		}
		if (n == 0)
			continue;
		r = rpc_feed(&st, b, (size_t)n, o, sizeof(o));
		if (r) {
			ssize_t w = write(fd, o, r);

			if (w != (ssize_t)r)
				logm("write %zu: %zd (%s)", r, w,
				     w < 0 ? strerror(errno) : "short");
		}
	}
	logm("exit");
	close(fd);
	prop_clear();
	return 0;
}
