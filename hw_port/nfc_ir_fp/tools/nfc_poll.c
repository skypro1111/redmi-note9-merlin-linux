// SPDX-License-Identifier: MIT
/*
 * nfc_poll: power up a Linux NFC device, poll for a tag and print what was
 * found, through the kernel's NFC generic netlink interface (family "nfc").
 *
 * Debian 13 has no packaged tool for the kernel NFC stack (neard and its
 * nfctool are not in trixie; libnfc does not use the kernel stack), hence
 * this small program. No library needed.
 *
 * NOT TESTED AGAINST AN NFC DEVICE. The netlink plumbing (family lookup,
 * acks, dumps) was run against other families in a container.
 *
 *   nfc_poll            list devices, power up the first, poll 20 s
 *   nfc_poll -d 0 -t 60 -n 3   device 0, 60 s per tag, three tags
 *   nfc_poll -l         only list devices
 *   nfc_poll -k         leave the device powered at exit
 */

#include <errno.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nfc.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define BUFSZ 16384

static int cmd_fd, evt_fd;
static uint32_t seq = 1;
static int family_id = -1, events_grp = -1;

struct req {
	struct nlmsghdr n;
	struct genlmsghdr g;
	char attrs[512];
};

static void req_init(struct req *r, int type, int cmd, int flags)
{
	memset(r, 0, sizeof(*r));
	r->n.nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN);
	r->n.nlmsg_type = type;
	r->n.nlmsg_flags = NLM_F_REQUEST | flags;
	r->n.nlmsg_seq = ++seq;
	r->g.cmd = cmd;
	r->g.version = 1;
}

static void req_add(struct req *r, int type, const void *data, int len)
{
	struct nlattr *a = (struct nlattr *)((char *)&r->n +
					     NLMSG_ALIGN(r->n.nlmsg_len));

	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + len;
	memcpy((char *)a + NLA_HDRLEN, data, len);
	r->n.nlmsg_len = NLMSG_ALIGN(r->n.nlmsg_len) + NLA_ALIGN(a->nla_len);
}

static void req_add_u32(struct req *r, int type, uint32_t v)
{
	req_add(r, type, &v, sizeof(v));
}

/* Index the attributes of a message by type. */
static void parse_attrs(struct nlattr *a, int len, struct nlattr **tb, int max)
{
	memset(tb, 0, sizeof(*tb) * (max + 1));
	while (len >= (int)NLA_HDRLEN && a->nla_len >= NLA_HDRLEN &&
	       a->nla_len <= len) {
		int t = a->nla_type & NLA_TYPE_MASK;

		if (t <= max)
			tb[t] = a;
		len -= NLA_ALIGN(a->nla_len);
		a = (struct nlattr *)((char *)a + NLA_ALIGN(a->nla_len));
	}
}

#define A_DATA(a)	((void *)((char *)(a) + NLA_HDRLEN))
#define A_LEN(a)	((int)(a)->nla_len - NLA_HDRLEN)
#define A_U32(a)	(*(uint32_t *)A_DATA(a))
#define A_U16(a)	(*(uint16_t *)A_DATA(a))
#define A_U8(a)		(*(uint8_t *)A_DATA(a))

typedef void (*msg_cb)(struct genlmsghdr *g, struct nlattr *attrs, int len);

/*
 * Send a request and read until its ack (or the end of a dump). Returns 0 or
 * a negative errno from the kernel. `cb` gets every answer message.
 */
static int transact(struct req *r, msg_cb cb)
{
	char buf[BUFSZ];
	int dump = r->n.nlmsg_flags & NLM_F_DUMP;

	if (!dump)
		r->n.nlmsg_flags |= NLM_F_ACK;
	if (send(cmd_fd, r, r->n.nlmsg_len, 0) < 0)
		return -errno;

	for (;;) {
		int len = recv(cmd_fd, buf, sizeof(buf), 0);
		struct nlmsghdr *h;

		if (len < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		for (h = (struct nlmsghdr *)buf; NLMSG_OK(h, len);
		     h = NLMSG_NEXT(h, len)) {
			if (h->nlmsg_seq != r->n.nlmsg_seq)
				continue;
			if (h->nlmsg_type == NLMSG_ERROR) {
				struct nlmsgerr *e = NLMSG_DATA(h);

				return e->error;	/* 0 is the ack */
			}
			if (h->nlmsg_type == NLMSG_DONE)
				return 0;
			if (cb) {
				struct genlmsghdr *g = NLMSG_DATA(h);

				cb(g, (struct nlattr *)((char *)g + GENL_HDRLEN),
				   h->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN));
			}
		}
	}
}

static const char *want_group = NFC_GENL_MCAST_EVENT_NAME;

static void family_cb(struct genlmsghdr *g, struct nlattr *attrs, int len)
{
	struct nlattr *tb[CTRL_ATTR_MAX + 1], *grp;
	int glen;

	parse_attrs(attrs, len, tb, CTRL_ATTR_MAX);
	if (tb[CTRL_ATTR_FAMILY_ID])
		family_id = A_U16(tb[CTRL_ATTR_FAMILY_ID]);
	if (!tb[CTRL_ATTR_MCAST_GROUPS])
		return;

	grp = A_DATA(tb[CTRL_ATTR_MCAST_GROUPS]);
	glen = A_LEN(tb[CTRL_ATTR_MCAST_GROUPS]);
	while (glen >= (int)NLA_HDRLEN && grp->nla_len >= NLA_HDRLEN &&
	       grp->nla_len <= glen) {
		struct nlattr *gt[CTRL_ATTR_MCAST_GRP_MAX + 1];

		parse_attrs(A_DATA(grp), A_LEN(grp), gt, CTRL_ATTR_MCAST_GRP_MAX);
		if (gt[CTRL_ATTR_MCAST_GRP_NAME] && gt[CTRL_ATTR_MCAST_GRP_ID] &&
		    !strcmp(A_DATA(gt[CTRL_ATTR_MCAST_GRP_NAME]), want_group))
			events_grp = A_U32(gt[CTRL_ATTR_MCAST_GRP_ID]);
		glen -= NLA_ALIGN(grp->nla_len);
		grp = (struct nlattr *)((char *)grp + NLA_ALIGN(grp->nla_len));
	}
}

static int resolve_family(const char *name)
{
	struct req r;

	req_init(&r, GENL_ID_CTRL, CTRL_CMD_GETFAMILY, 0);
	req_add(&r, CTRL_ATTR_FAMILY_NAME, name, strlen(name) + 1);
	return transact(&r, family_cb);
}

static int first_dev = -1, want_dev = -1;
static uint32_t dev_protocols;

static void proto_names(uint32_t mask)
{
	static const char * const n[] = { "?", "jewel", "mifare", "felica",
		"iso14443a", "nfc-dep", "iso14443b", "iso15693" };
	int i;

	for (i = 1; i < 8; i++)
		if (mask & (1u << i))
			printf(" %s", n[i]);
}

static void device_cb(struct genlmsghdr *g, struct nlattr *attrs, int len)
{
	struct nlattr *tb[NFC_ATTR_MAX + 1];
	uint32_t idx;

	parse_attrs(attrs, len, tb, NFC_ATTR_MAX);
	if (!tb[NFC_ATTR_DEVICE_INDEX])
		return;
	idx = A_U32(tb[NFC_ATTR_DEVICE_INDEX]);
	printf("device %u: %s, powered %d, protocols 0x%x:", idx,
	       tb[NFC_ATTR_DEVICE_NAME] ?
			(char *)A_DATA(tb[NFC_ATTR_DEVICE_NAME]) : "?",
	       tb[NFC_ATTR_DEVICE_POWERED] ?
			A_U8(tb[NFC_ATTR_DEVICE_POWERED]) : -1,
	       tb[NFC_ATTR_PROTOCOLS] ? A_U32(tb[NFC_ATTR_PROTOCOLS]) : 0);
	if (tb[NFC_ATTR_PROTOCOLS])
		proto_names(A_U32(tb[NFC_ATTR_PROTOCOLS]));
	printf("\n");

	if (first_dev < 0)
		first_dev = idx;
	if ((want_dev < 0 && (int)idx == first_dev) || (int)idx == want_dev)
		if (tb[NFC_ATTR_PROTOCOLS])
			dev_protocols = A_U32(tb[NFC_ATTR_PROTOCOLS]);
}

static void hex(const char *name, struct nlattr *a)
{
	int i;

	if (!a)
		return;
	printf("  %s:", name);
	for (i = 0; i < A_LEN(a); i++)
		printf(" %02x", ((uint8_t *)A_DATA(a))[i]);
	printf("\n");
}

static int targets;

static void target_cb(struct genlmsghdr *g, struct nlattr *attrs, int len)
{
	struct nlattr *tb[NFC_ATTR_MAX + 1];

	parse_attrs(attrs, len, tb, NFC_ATTR_MAX);
	if (!tb[NFC_ATTR_TARGET_INDEX])
		return;
	targets++;
	printf("TAG %u: protocols 0x%x:", A_U32(tb[NFC_ATTR_TARGET_INDEX]),
	       tb[NFC_ATTR_PROTOCOLS] ? A_U32(tb[NFC_ATTR_PROTOCOLS]) : 0);
	if (tb[NFC_ATTR_PROTOCOLS])
		proto_names(A_U32(tb[NFC_ATTR_PROTOCOLS]));
	printf("\n");
	if (tb[NFC_ATTR_TARGET_SENS_RES])
		printf("  SENS_RES (ATQA): 0x%04x\n",
		       A_U16(tb[NFC_ATTR_TARGET_SENS_RES]));
	if (tb[NFC_ATTR_TARGET_SEL_RES])
		printf("  SEL_RES (SAK): 0x%02x\n",
		       A_U8(tb[NFC_ATTR_TARGET_SEL_RES]));
	hex("NFCID1 (UID)", tb[NFC_ATTR_TARGET_NFCID1]);
	hex("SENSB_RES", tb[NFC_ATTR_TARGET_SENSB_RES]);
	hex("SENSF_RES", tb[NFC_ATTR_TARGET_SENSF_RES]);
	hex("ISO15693 UID", tb[NFC_ATTR_TARGET_ISO15693_UID]);
}

static int simple_cmd(int cmd, int dev)
{
	struct req r;

	req_init(&r, family_id, cmd, 0);
	req_add_u32(&r, NFC_ATTR_DEVICE_INDEX, dev);
	return transact(&r, NULL);
}

/* Wait for NFC_EVENT_TARGETS_FOUND of our device. 1 found, 0 timeout. */
static int wait_targets(int dev, int timeout_s)
{
	char buf[BUFSZ];
	struct pollfd p = { .fd = evt_fd, .events = POLLIN };
	int left = timeout_s * 1000;

	while (left > 0) {
		struct nlmsghdr *h;
		int len, r = poll(&p, 1, 250);

		left -= 250;
		if (r <= 0)
			continue;
		len = recv(evt_fd, buf, sizeof(buf), 0);
		for (h = (struct nlmsghdr *)buf; len > 0 && NLMSG_OK(h, len);
		     h = NLMSG_NEXT(h, len)) {
			struct genlmsghdr *g = NLMSG_DATA(h);
			struct nlattr *tb[NFC_ATTR_MAX + 1];

			if (h->nlmsg_type != family_id)
				continue;
			parse_attrs((struct nlattr *)((char *)g + GENL_HDRLEN),
				    h->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN),
				    tb, NFC_ATTR_MAX);
			if (g->cmd == NFC_EVENT_TARGETS_FOUND &&
			    tb[NFC_ATTR_DEVICE_INDEX] &&
			    (int)A_U32(tb[NFC_ATTR_DEVICE_INDEX]) == dev)
				return 1;
		}
	}
	return 0;
}

static int nl_open(void)
{
	struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);

	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("netlink");
		exit(2);
	}
	return fd;
}

int main(int argc, char **argv)
{
	int opt, timeout = 20, count = 1, list_only = 0, keep = 0, rc, i;
	const char *family = NFC_GENL_NAME;
	uint32_t mask = 0;
	struct req r;

	while ((opt = getopt(argc, argv, "d:t:n:p:lkF:G:h")) != -1) {
		switch (opt) {
		case 'd': want_dev = atoi(optarg); break;
		case 't': timeout = atoi(optarg); break;
		case 'n': count = atoi(optarg); break;
		case 'p': mask = strtoul(optarg, NULL, 0); break;
		case 'l': list_only = 1; break;
		case 'k': keep = 1; break;
		case 'F': family = optarg; break;	/* self-test of the lookup */
		case 'G': want_group = optarg; break;
		default:
			fprintf(stderr,
				"usage: %s [-d index] [-t seconds] [-n tags] [-p protocol-mask] [-l] [-k]\n",
				argv[0]);
			return 2;
		}
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	cmd_fd = nl_open();
	rc = resolve_family(family);
	if (rc || family_id < 0) {
		printf("FAIL: no generic netlink family \"%s\" (%s): kernel without CONFIG_NFC?\n",
		       family, strerror(-rc));
		return 1;
	}
	printf("netlink family \"%s\" id %d, group \"%s\" id %d\n", family,
	       family_id, want_group, events_grp);
	if (strcmp(family, NFC_GENL_NAME))
		return 0;

	req_init(&r, family_id, NFC_CMD_GET_DEVICE, NLM_F_DUMP);
	rc = transact(&r, device_cb);
	if (rc || first_dev < 0) {
		printf("FAIL: no NFC device registered (%s): driver not bound, see dmesg\n",
		       rc ? strerror(-rc) : "empty list");
		return 1;
	}
	if (list_only)
		return 0;
	if (want_dev < 0)
		want_dev = first_dev;

	evt_fd = nl_open();
	if (events_grp < 0 ||
	    setsockopt(evt_fd, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP, &events_grp,
		       sizeof(events_grp)) < 0) {
		perror("joining the events group");
		return 2;
	}

	rc = simple_cmd(NFC_CMD_DEV_UP, want_dev);
	if (rc && rc != -EALREADY) {
		printf("FAIL: power up of device %d: %s%s\n", want_dev,
		       strerror(-rc), rc == -ETIMEDOUT ?
		       " (the chip did not answer CORE_RESET/CORE_INIT)" : "");
		return 1;
	}
	printf("device %d is up (the chip answered CORE_RESET and CORE_INIT)\n",
	       want_dev);

	if (!mask)
		mask = dev_protocols & ~(1u << NFC_PROTO_NFC_DEP);

	for (i = 0; i < count; i++) {
		req_init(&r, family_id, NFC_CMD_START_POLL, 0);
		req_add_u32(&r, NFC_ATTR_DEVICE_INDEX, want_dev);
		req_add_u32(&r, NFC_ATTR_IM_PROTOCOLS, mask);
		rc = transact(&r, NULL);
		if (rc) {
			printf("FAIL: start poll: %s\n", strerror(-rc));
			break;
		}
		printf("polling (mask 0x%x) for %d s: hold a tag to the back of the phone\n",
		       mask, timeout);
		if (!wait_targets(want_dev, timeout)) {
			printf("NO TAG within %d s\n", timeout);
			simple_cmd(NFC_CMD_STOP_POLL, want_dev);
			rc = 1;
			break;
		}
		targets = 0;
		req_init(&r, family_id, NFC_CMD_GET_TARGET, NLM_F_DUMP);
		req_add_u32(&r, NFC_ATTR_DEVICE_INDEX, want_dev);
		rc = transact(&r, target_cb);
		if (rc || !targets) {
			printf("FAIL: target list: %s\n",
			       rc ? strerror(-rc) : "empty");
			rc = 1;
			break;
		}
		printf("PASS: %d tag(s) found\n", targets);
		if (i + 1 < count) {
			/* a found tag stays selected: go down and up to poll again */
			simple_cmd(NFC_CMD_DEV_DOWN, want_dev);
			sleep(1);
			if (simple_cmd(NFC_CMD_DEV_UP, want_dev))
				break;
		}
	}

	if (!keep)
		simple_cmd(NFC_CMD_DEV_DOWN, want_dev);
	return rc ? 1 : 0;
}
