// SPDX-License-Identifier: GPL-2.0
/*
 * mdfsd - the modem's file service, in place of the vendor ccci_fsd.
 * Serves the modem's NV files from the COPY made by nvcopy.sh; it has no
 * code path to a partition.
 *
 *   mdfsd --trace            read requests from /dev/ccci_fs, log them, never
 *                            answer (the modem waits; nothing is opened)
 *   mdfsd --serve            answer them from the copy
 *   mdfsd --selftest         replay built-in request packets against a temp
 *                            tree and compare the reply bytes; no device
 *   options: --root DIR      (default /var/lib/modem/nv-copy)
 *            --map L=SUBDIR  drive letter Q..Z to a directory under the root
 *                            (L= alone unmaps it); defaults below
 *            --dev PATH      (default /dev/ccci_fs)
 *
 * Protocol, decoded from the device's own /vendor/bin/ccci_fsd ("md_fsd
 * Ver:v2.3", ARM32; addresses are ELF vaddr), new-mode path (ccci version 6):
 *
 * Packet: [hdr: w0=data0, w1=length, w2=channel|seq<<16, w3=slot]
 *         [op u32][argc u32] argc x [len u32][data, padded to 4]
 *   receive 0xb784: accept only w3 < 5 and (w2 & 0xffff) == 14, else drop
 *   ("packet data check fail", no reply). data0 bit31 = more fragments: the
 *   first is copied whole into slot w3, each next one is hdr+op+chunk and
 *   only bytes [20..len) are appended; the last (bit31 clear) puts its
 *   header over slot[0..15]. Slot 0x40dc bytes, 5 slots.
 *   GetPackInfo 0xbcd4: argc > 6, a zero-length arg or args > 0x40c8 -> -2.
 *   op - 0x1001 > 0x24 -> -2.
 * Reply 0xc248: [hdr][op | 0xffff0000 (movt 0xc2dc)][argc][args]; hdr w0 =
 *   data0 & 0x7fffffff, w1 = length, w2 = request w2 + 1 (0xc4c4), w3 = slot.
 *   If length - 20 > 0xd80 it goes out in fragments (0xcab0): hdr (bit31 on
 *   all but the last) + op word + the next <= 0xd80 bytes after the op word.
 * Ops (reply args; "ret" = s32):
 *   1001 OPEN(path,flags)->ret=handle|err      1002 SEEK(h,off,whence)->pos
 *   1003 READ(h,len)->ret,count,data           1004 WRITE(h,data,len)->ret,n
 *   1005 CLOSE(h)  1006 CLOSEALL  1007 CREATEDIR(p)  1008 REMOVEDIR(p)
 *   1009 GETFILESIZE(h)->ret,size  100A GETFOLDERSIZE(p,flag)  100B RENAME
 *   100C MOVE(src,dst,flag)  100D COUNT(p,flag)  100E GETDISKINFO->ret,0x54
 *   100F DELETE(p)  1010 GETATTRIBUTES(p)->attr  1011 OPENHINT(p,fl,hint8)
 *   ->ret,hint  1012 FINDFIRST(pat,attr,mask,maxlen)->ret,0x34 entry,name
 *   1013 FINDNEXT(h,maxlen)  1014 FINDCLOSE(h)  1015 LOCKFAT->0
 *   1016 UNLOCKALL->1  1017 SHUTDOWN->argc 0  1018 XDELETE(p,flag)
 *   1019/101C CLEAR/SETDISKFLAG->0  101A GETDRIVE(type,serial,alt)
 *   101B GETCLUSTERSIZE(letter)  101D-1020 OTP_*  1021 RESTORE(p)
 *   1022 CMPT_READ(p,struct)->done/err,size,count,data  1023 BIN_REGION->-2
 *   1024 CMPT_WRITE(p,struct,data)->done/err,handle,written
 *   1025 GETFILEDETAIL(p)->ret,{mtime,atime,ctime} s64
 * Errors (FS_ErrorConv 0x1b694): ENOENT -9, EACCES -16, EMFILE -5, else -18;
 *   -2 param, -6 no more files, -10 bad handle, -19 unknown drive, -49 too
 *   long, -45 read-only, -12 no /dev/otp.
 * Drives (.data 0x21590): Z=/mnt/vendor/nvdata/md X=/mnt/vendor/protect_f/md
 *   Y=/mnt/vendor/protect_s/md W=/vendor/firmware V=/mnt/vendor/nvdata/md_cmn
 *   U=/data/vendor/mdlpm T=/vendor/etc/mdota S=/mnt/vendor/nvcfg
 *   R=/vendor/etc/md Q=/data/vendor_de/md.
 *   Here: Z=nvdata/md X=protect1/md Y=protect2/md V=nvdata/md_cmn S=nvcfg
 *   under the root; W U T R Q unmapped (answer as missing: -9).
 *
 * Safety, enforced here whatever the modem sends:
 *   - path jail: UTF-16 units must be printable ASCII; no ".." anywhere;
 *     every component is opened with openat(O_NOFOLLOW) under the drive
 *     directory; symlinks are refused (-16) and never listed
 *   - nothing outside the root is written; the drive roots themselves are
 *     never removed or renamed; RESTORE (rewrites NV from the bin region)
 *     and OTP (hardware) are refused; writes/creates inside the copy are done
 *   - logs: op, path, rc, lengths; never file data and never FIND results
 * Deviations from stock (safer, same bytes for sane requests): bounds are
 * checked (bad arg -> -2), READ error replies count 0 (stock sends none),
 * FINDNEXT skips "." and "..", replies too big are clamped, not dropped.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

enum {
	FS_OPEN = 0x1001, FS_SEEK, FS_READ, FS_WRITE, FS_CLOSE, FS_CLOSEALL,
	FS_CREATEDIR, FS_REMOVEDIR, FS_GETFILESIZE, FS_GETFOLDERSIZE, FS_RENAME,
	FS_MOVE, FS_COUNT, FS_GETDISKINFO, FS_DELETE, FS_GETATTRIBUTES,
	FS_OPENHINT, FS_FINDFIRST, FS_FINDNEXT, FS_FINDCLOSE, FS_LOCKFAT,
	FS_UNLOCKALL, FS_SHUTDOWN, FS_XDELETE, FS_CLEARDISKFLAG, FS_GETDRIVE,
	FS_GETCLUSTERSIZE, FS_SETDISKFLAG, FS_OTP_WRITE, FS_OTP_READ,
	FS_OTP_QUERYLEN, FS_OTP_LOCK, FS_RESTORE, FS_CMPT_READ, FS_BIN_REGION,
	FS_CMPT_WRITE, FS_GETFILEDETAIL,
};

#define E_GENERAL	(-1)
#define E_PARAM		(-2)
#define E_BAD_DRIVE	(-4)
#define E_TOO_MANY	(-5)
#define E_NO_MORE	(-6)
#define E_NOT_FOUND	(-9)
#define E_BAD_HANDLE	(-10)
#define E_OTP		(-12)
#define E_ACCESS	(-16)
#define E_FAIL		(-18)
#define E_PATH		(-19)
#define E_READ_ONLY	(-45)
#define E_TOO_LONG	(-49)

#define FL_READ_ONLY	0x00000100u
#define FL_CREATE	0x00010000u
#define FL_CREATE_ALWAYS 0x00020000u
#define FL_SYNC_MASK	0x01030000u
#define MV_COPY		1u
#define MV_KILL		2u
#define MV_OVERWRITE	0x10000u

#define HDR		16
#define NSLOT		5
#define SLOT		0x40dc
#define PAY_MAX		0x40c8
#define MTU		0xd80
#define FRAG_MAX	(MTU + HDR + 4)
#define CH_FS_RX	14
#define MAX_ARGS	6
#define NHANDLE		128
#define NAME_MAXC	255
#define PATH_MAXC	0xffe
#define MAX_COMP	32
#define MAX_DEPTH	32
#define COPY_MAX	(16u << 20)

struct arg { uint32_t len; const uint8_t *p; };
struct req {
	uint32_t w0, w2, slot, op, argc;
	struct arg a[MAX_ARGS];
};
struct out { uint8_t b[SLOT]; size_t n; uint32_t argc; int full; };
struct jpath { int drive, n, trailing; char c[MAX_COMP][NAME_MAXC + 1]; };
struct hnd {
	int used, type;			/* type 1 file, 2 find */
	int fd;
	DIR *d;
	uint32_t flags;
	uint8_t attr, mask;
	char pat[NAME_MAXC + 1];
};
typedef int (*wr_fn)(void *ctx, const uint8_t *b, size_t n);
struct fsd {
	wr_fn wr;
	void *ctx;
	int serve;
	uint8_t slot[NSLOT][SLOT];
	size_t off[NSLOT];
	int frag[NSLOT];
	struct out o;
};

static const char *root = "/var/lib/modem/nv-copy";
static const char *dev = "/dev/ccci_fs";
static char drive_dir[26][128];
static struct hnd H[NHANDLE + 1];
static struct fsd F;
static FILE *logf;

static void lg(const char *fmt, ...)
{
	va_list ap;
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	fprintf(logf, "[%5ld.%03ld] ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
	va_start(ap, fmt);
	vfprintf(logf, fmt, ap);
	va_end(ap);
	fputc('\n', logf);
	fflush(logf);
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

static const char *opname(uint32_t op)
{
	static const char * const n[] = { "OPEN", "SEEK", "READ", "WRITE", "CLOSE",
		"CLOSEALL", "CREATEDIR", "REMOVEDIR", "GETFILESIZE", "GETFOLDERSIZE",
		"RENAME", "MOVE", "COUNT", "GETDISKINFO", "DELETE", "GETATTRIBUTES",
		"OPENHINT", "FINDFIRST", "FINDNEXT", "FINDCLOSE", "LOCKFAT", "UNLOCKALL",
		"SHUTDOWN", "XDELETE", "CLEARDISKFLAG", "GETDRIVE", "GETCLUSTERSIZE",
		"SETDISKFLAG", "OTP_WRITE", "OTP_READ", "OTP_QUERYLEN", "OTP_LOCK",
		"RESTORE", "CMPT_READ", "BIN_REGION_ACCESS", "CMPT_WRITE", "GETFILEDETAIL" };

	return (op >= FS_OPEN && op <= FS_GETFILEDETAIL) ? n[op - FS_OPEN] : "UNKNOWN";
}

static int fserr(int e)
{
	switch (e) {
	case ENOENT: return E_NOT_FOUND;
	case EACCES: case ELOOP: return E_ACCESS;
	case EMFILE: return E_TOO_MANY;
	default: return E_FAIL;
	}
}

/* ------------------------------------------------------------ the jail */
static int drive_known(int c) { return c >= 'Q' && c <= 'Z'; }

/* 0, or an FS error; p->drive is set whenever the drive letter was valid */
static int jparse(const struct arg *a, struct jpath *p, int wild)
{
	char s[PATH_MAXC + 2], *q;
	size_t i, n, k = 0;

	p->drive = -1;
	p->n = 0;
	p->trailing = 0;
	if (!a || a->len < 2)
		return E_PATH;
	n = a->len / 2;
	for (i = 0; i < n; i++) {
		unsigned int w = a->p[2 * i] | a->p[2 * i + 1] << 8;

		if (!w)
			break;
		if (k >= PATH_MAXC)
			return E_TOO_LONG;
		if (w < 0x20 || w > 0x7e)
			return E_ACCESS;
		s[k++] = w == '\\' ? '/' : (char)w;
	}
	s[k] = 0;
	if (k < 2 || s[1] != ':' || !drive_known(s[0]))
		return E_PATH;
	p->drive = s[0] - 'A';
	if (strstr(s, ".."))		/* FS_ConvWcsToCs refuses ".." too */
		return E_ACCESS;
	p->trailing = k > 2 && s[k - 1] == '/';
	q = s + 2;
	while (*q) {
		char *e;
		size_t l;

		while (*q == '/')
			q++;
		if (!*q)
			break;
		for (e = q; *e && *e != '/'; e++)
			;
		l = (size_t)(e - q);
		if (l > NAME_MAXC)
			return E_TOO_LONG;
		if (!(l == 1 && *q == '.')) {
			int last = !*e;

			if (p->n >= MAX_COMP)
				return E_TOO_LONG;
			for (i = 0; i < l; i++)
				if (strchr(":\"<>|", q[i]) ||
				    ((q[i] == '*' || q[i] == '?') && !(wild && last)))
					return E_ACCESS;
			memcpy(p->c[p->n], q, l);
			p->c[p->n][l] = 0;
			p->n++;
		}
		q = e;
	}
	if (!drive_dir[p->drive][0])
		return E_NOT_FOUND;	/* a known drive with no copy: nothing there */
	return 0;
}

static const char *jshow(const struct arg *a, const struct jpath *p, char *b, size_t sz)
{
	size_t o;
	int i;

	if (p->drive < 0)
		return a ? "(bad path)" : "-";
	o = (size_t)snprintf(b, sz, "%c:", 'A' + p->drive);
	for (i = 0; i < p->n && o < sz; i++)
		o += (size_t)snprintf(b + o, sz - o, "/%s", p->c[i]);
	if (!p->n && o < sz)
		snprintf(b + o, sz - o, "/");
	return b;
}

static int is_link(int dfd, const char *name)
{
	struct stat st;

	return !fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) && S_ISLNK(st.st_mode);
}

static int open_base(int drive)
{
	char tmp[128], *tok, *save = NULL;
	int fd, nfd, e;

	fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return fserr(errno);
	snprintf(tmp, sizeof(tmp), "%s", drive_dir[drive]);
	for (tok = strtok_r(tmp, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
		nfd = openat(fd, tok, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		e = errno;
		close(fd);
		if (nfd < 0)
			return fserr(e);
		fd = nfd;
	}
	return fd;
}

/* the directory made of the first n components: fd >= 0, or FS error */
static int jwalk(const struct jpath *p, int n)
{
	int fd = open_base(p->drive), nfd, i, rc;

	if (fd < 0)
		return fd;
	for (i = 0; i < n; i++) {
		nfd = openat(fd, p->c[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (nfd < 0) {
			rc = is_link(fd, p->c[i]) ? E_ACCESS : fserr(errno);
			close(fd);
			return rc;
		}
		close(fd);
		fd = nfd;
	}
	return fd;
}

/* parent directory of the leaf; the drive root itself is not a leaf */
static int jparent(const struct jpath *p, const char **leaf)
{
	if (p->n < 1)
		return E_ACCESS;
	*leaf = p->c[p->n - 1];
	return jwalk(p, p->n - 1);
}

static int jstat(const struct jpath *p, struct stat *st)
{
	const char *leaf;
	int dfd, rc = 0;

	if (!p->n) {
		dfd = jwalk(p, 0);
		if (dfd < 0)
			return dfd;
		if (fstat(dfd, st))
			rc = fserr(errno);
		close(dfd);
		return rc;
	}
	dfd = jparent(p, &leaf);
	if (dfd < 0)
		return dfd;
	if (fstatat(dfd, leaf, st, AT_SYMLINK_NOFOLLOW))
		rc = fserr(errno);
	else if (S_ISLNK(st->st_mode))
		rc = E_ACCESS;
	close(dfd);
	return rc;
}

/* open a regular-file-ish leaf: fd >= 0 or FS error */
static int jopen(const struct jpath *p, int flags, mode_t mode)
{
	const char *leaf;
	int dfd, fd, rc;

	if (!p->n) {	/* the drive root: only as a directory, read-only */
		if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_CREAT))
			return E_FAIL;
		return jwalk(p, 0);
	}
	dfd = jparent(p, &leaf);
	if (dfd < 0)
		return dfd;
	fd = openat(dfd, leaf, flags | O_NOFOLLOW | O_CLOEXEC, mode);
	if (fd < 0)
		rc = is_link(dfd, leaf) ? E_ACCESS : fserr(errno);
	else
		rc = fd;
	close(dfd);
	return rc;
}

/* ------------------------------------------------------------ reply */
static void o_init(struct out *o, uint32_t op)
{
	memset(o->b, 0, HDR + 8);
	put32(o->b + HDR, op | 0xffff0000u);
	o->n = HDR + 8;
	o->argc = 0;
	o->full = 0;
}

static uint8_t *o_arg(struct out *o, uint32_t len)
{
	size_t pl = ((size_t)len + 3) & ~(size_t)3;
	uint8_t *d;

	if (o->n + 4 + pl > PAY_MAX) {
		o->full = 1;
		return NULL;
	}
	put32(o->b + o->n, len);
	d = o->b + o->n + 4;
	memset(d, 0, pl);
	o->n += 4 + pl;
	o->argc++;
	put32(o->b + HDR + 4, o->argc);
	return d;
}

static void o_u32(struct out *o, uint32_t v)
{
	uint8_t *d = o_arg(o, 4);

	if (d)
		put32(d, v);
}

static void o_mem(struct out *o, const void *p, uint32_t len)
{
	uint8_t *d = o_arg(o, len);

	if (d && len)
		memcpy(d, p, len);
}

/* ------------------------------------------------------------ handles */
static int h_new(void)
{
	int i;

	for (i = 1; i <= NHANDLE; i++)
		if (!H[i].used)
			return i;
	return -1;
}

static struct hnd *h_get(uint32_t h, int type)
{
	if (h < 1 || h > NHANDLE || !H[h].used || H[h].type != type)
		return NULL;
	return &H[h];
}

static int h_close(uint32_t h)
{
	struct hnd *x;
	int rc = 0;

	if (h < 1 || h > NHANDLE || !H[h].used)
		return E_BAD_HANDLE;
	x = &H[h];
	if (x->type == 2) {
		closedir(x->d);
	} else {
		if (x->flags & FL_SYNC_MASK)
			fsync(x->fd);
		if (close(x->fd))
			rc = fserr(errno);
	}
	memset(x, 0, sizeof(*x));
	return rc;
}

static void h_closeall(void)
{
	int i;

	for (i = 1; i <= NHANDLE; i++)
		if (H[i].used)
			h_close((uint32_t)i);
}

/* ------------------------------------------------------------ op helpers */
static int u32arg(const struct req *r, uint32_t i, uint32_t *v)
{
	if (r->argc <= i || r->a[i].len < 4)
		return 0;
	*v = le32(r->a[i].p);
	return 1;
}

static int u8arg(const struct req *r, uint32_t i, uint8_t *v)
{
	if (r->argc <= i || r->a[i].len < 1)
		return 0;
	*v = r->a[i].p[0];
	return 1;
}

static const struct arg *parg(const struct req *r, uint32_t i)
{
	return r->argc > i ? &r->a[i] : NULL;
}

static uint8_t attr_of(const struct stat *st)
{
	int ro = !(st->st_mode & 0333) && (st->st_mode & 0444);	/* FS_IsReadOnly */

	return (uint8_t)((ro ? 1 : 0) | (S_ISDIR(st->st_mode) ? 0x10 : 0));
}

/* FS_EntryLinuxToDos 0x1c314: the month field really is mday (stock) */
static uint32_t dos_dt(time_t t)
{
	struct tm tm;

	if (!localtime_r(&t, &tm))
		return 0;
	return ((uint32_t)(tm.tm_sec & 31) | (uint32_t)(tm.tm_min & 63) << 5 |
		(uint32_t)(tm.tm_hour & 31) << 11 | (uint32_t)(tm.tm_mday & 31) << 16 |
		(uint32_t)(tm.tm_mday & 15) << 21 | (uint32_t)tm.tm_year << 25) + 0x60000000u;
}

static void dos_entry(uint8_t *e, const struct stat *st)
{
	memset(e, 0, 0x34);
	e[0xb] = attr_of(st);
	put32(e + 0xe, dos_dt(st->st_atime));
	put32(e + 0x16, dos_dt(st->st_mtime));
	put32(e + 0x1c, (uint32_t)st->st_size);
}

/* FS_ConvCsToWcs 0x1c534: chars written; maxlen-1 when cut */
static uint32_t cs_to_wcs(const char *s, uint32_t maxlen, uint8_t *o)
{
	uint32_t i;

	if (!maxlen)
		return 0;
	for (i = 0; i < maxlen && s[i]; i++) {
		o[2 * i] = (uint8_t)(s[i] == '/' ? '\\' : s[i]);
		o[2 * i + 1] = 0;
	}
	if (i == maxlen) {
		o[2 * (maxlen - 1)] = 0;
		o[2 * (maxlen - 1) + 1] = 0;
		return maxlen - 1;
	}
	o[2 * i] = 0;
	o[2 * i + 1] = 0;
	return i;
}

/* PatMatch 0x8c98: '?' and '*', case-sensitive */
static int patmatch(const char *p, const char *s)
{
	const char *star = NULL, *ss = NULL;

	while (*s) {
		if (*p == '?' || (*p && *p != '*' && *p == *s)) {
			p++;
			s++;
		} else if (*p == '*') {
			star = p++;
			ss = s;
		} else if (star) {
			p = star + 1;
			s = ++ss;
		} else {
			return 0;
		}
	}
	while (*p == '*')
		p++;
	return !*p;
}

static int find_scan(struct hnd *h, uint8_t *entry, char *name)
{
	struct dirent *de;
	struct stat st;
	uint8_t fa;

	while ((de = readdir(h->d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (!patmatch(h->pat, de->d_name))
			continue;
		if (fstatat(dirfd(h->d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) || S_ISLNK(st.st_mode))
			continue;
		fa = attr_of(&st);
		if ((fa & h->attr) != h->attr || (fa & h->mask))
			continue;
		dos_entry(entry, &st);
		snprintf(name, NAME_MAXC + 1, "%s", de->d_name);
		return 0;
	}
	return E_NO_MORE;
}

/* FS_RecursiveSearch 0x1babc: flag 4 files, 8 dirs, 0x10 recurse */
static long rsearch(int dfd, uint32_t flag, uint32_t cs, uint32_t *clusters, int depth)
{
	DIR *d;
	struct dirent *de;
	struct stat st;
	long count = 0, sub;
	int fd;

	if (depth > MAX_DEPTH) {
		close(dfd);
		return 0;
	}
	d = fdopendir(dfd);
	if (!d) {
		close(dfd);
		return -1;
	}
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW))
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (flag & 8)
				count++;
			if (flag & 0x10) {
				fd = openat(dirfd(d), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
				if (fd >= 0) {
					sub = rsearch(fd, flag, cs, clusters, depth + 1);
					if (sub > 0)
						count += sub;
				}
			}
		} else if (S_ISREG(st.st_mode) && (flag & 4)) {
			if (cs >= 1 && st.st_size >= 1)
				*clusters += (uint32_t)(st.st_size / cs) + 1;
			count++;
		}
	}
	closedir(d);
	return count;
}

/* FS_RecursiveDelete 0x1c5bc: flag 4 files, 8 dirs, 0x10 recurse */
static long rdelete(int dfd, uint32_t flag, int depth)
{
	DIR *d;
	struct dirent *de;
	struct stat st;
	long count = 0, sub;
	int fd;

	if (depth > MAX_DEPTH) {
		close(dfd);
		return 0;
	}
	d = fdopendir(dfd);
	if (!d) {
		close(dfd);
		return -1;
	}
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW))
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (flag & 0x10) {
				fd = openat(dirfd(d), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
				if (fd >= 0) {
					sub = rdelete(fd, flag, depth + 1);
					if (sub > 0)
						count += sub;
				}
			}
			if ((flag & 8) && !unlinkat(dirfd(d), de->d_name, AT_REMOVEDIR))
				count++;
		} else if (S_ISREG(st.st_mode) && (flag & 4)) {
			if (!unlinkat(dirfd(d), de->d_name, 0))
				count++;
		}
	}
	closedir(d);
	return count;
}

static uint32_t cluster_size(int drive)
{
	struct statfs sf;
	int fd;

	if (!drive_dir[drive][0])
		return 0;
	fd = open_base(drive);
	if (fd < 0)
		return 0;
	if (fstatfs(fd, &sf)) {
		close(fd);
		return 0;
	}
	close(fd);
	return (uint32_t)sf.f_bsize;
}

static int op_open(const struct arg *path, uint32_t fl, char *shown, size_t ssz)
{
	struct jpath p;
	int of, fd, h, rc;

	rc = jparse(path, &p, 0);
	jshow(path, &p, shown, ssz);
	if (rc)
		return rc;
	if (fl & FL_CREATE_ALWAYS)
		of = O_RDWR | O_CREAT | O_TRUNC;
	else if (fl & FL_CREATE)
		of = O_RDWR | O_CREAT;
	else if (fl & FL_READ_ONLY)
		of = O_RDONLY;
	else
		of = O_RDWR;
	of |= (int)((fl >> 17) & 0x800);	/* O_NONBLOCK from 0x10000000 */
	h = h_new();
	if (h < 0)
		return E_TOO_MANY;
	fd = jopen(&p, of, 0660);
	if (fd < 0)
		return fd;
	H[h].used = 1;
	H[h].type = 1;
	H[h].fd = fd;
	H[h].flags = fl;
	return h;
}

static int op_seek(uint32_t h, int32_t off, uint32_t whence)
{
	struct hnd *x = h_get(h, 1);
	off_t pos;

	if (!x)
		return E_BAD_HANDLE;
	if (whence >= 3)
		return E_PARAM;
	pos = lseek(x->fd, off, (int)whence);
	if (pos < 0)
		return fserr(errno);
	return (int)pos;
}

static int op_read(uint32_t h, uint8_t *buf, uint32_t len, uint32_t *got)
{
	struct hnd *x = h_get(h, 1);
	ssize_t n;

	*got = 0;
	if (!x)
		return E_BAD_HANDLE;
	n = read(x->fd, buf, len);
	if (n < 0)
		return fserr(errno);
	*got = (uint32_t)n;
	return 0;
}

static int op_write(uint32_t h, const uint8_t *buf, uint32_t len, uint32_t *put)
{
	struct hnd *x = h_get(h, 1);
	ssize_t n;

	*put = 0;
	if (!x)
		return E_BAD_HANDLE;
	n = write(x->fd, buf, len);
	if (n < 0)
		return fserr(errno);
	*put = (uint32_t)n;
	return 0;
}

static int op_size(uint32_t h, uint32_t *size)
{
	struct hnd *x = h_get(h, 1);
	struct stat st;

	*size = 0;
	if (!x)
		return E_BAD_HANDLE;
	if (fstat(x->fd, &st))
		return fserr(errno);
	*size = (uint32_t)st.st_size;
	return 0;
}

/* copy a regular file inside the jail (MOVE with COPY) */
static int copy_file(const struct jpath *s, const struct jpath *d)
{
	static uint8_t buf[65536];
	struct stat st;
	int in, outfd, rc = 0;
	ssize_t n;
	uint64_t total = 0;

	in = jopen(s, O_RDONLY, 0);
	if (in < 0)
		return in;
	if (fstat(in, &st) || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > COPY_MAX) {
		close(in);
		return E_GENERAL;
	}
	outfd = jopen(d, O_WRONLY | O_CREAT | O_TRUNC, 0660);
	if (outfd < 0) {
		close(in);
		return outfd;
	}
	while ((n = read(in, buf, sizeof(buf))) > 0) {
		total += (uint64_t)n;
		if (total > COPY_MAX || write(outfd, buf, (size_t)n) != n) {
			rc = E_GENERAL;
			break;
		}
	}
	if (n < 0)
		rc = E_GENERAL;
	close(in);
	close(outfd);
	return rc;
}

static int xdelete(const struct jpath *p, uint32_t flag)
{
	struct stat st;
	const char *leaf;
	long cnt;
	int fd, pfd, rc;

	if (flag & ~0x1cu)
		return E_PARAM;
	rc = jstat(p, &st);
	if (rc)
		return rc;
	if (!S_ISDIR(st.st_mode))
		return E_PARAM;
	fd = jwalk(p, p->n);
	if (fd < 0)
		return fd;
	cnt = rdelete(fd, flag, 0);
	if (cnt < 0)
		return E_FAIL;
	if ((flag & 0x18) == 0x18 && p->n) {	/* never the drive root */
		pfd = jparent(p, &leaf);
		if (pfd >= 0) {
			if (!unlinkat(pfd, leaf, AT_REMOVEDIR))
				cnt++;
			close(pfd);
		}
	}
	return (int)cnt;
}

/* drives on one partition: same first directory under the root */
static int same_fs(int a, int b)
{
	size_t la = strcspn(drive_dir[a], "/"), lb = strcspn(drive_dir[b], "/");

	return la == lb && !strncmp(drive_dir[a], drive_dir[b], la);
}

static int leaf_op(const struct jpath *p, int what)
{
	const char *leaf;
	int dfd, rc = 0, r;

	dfd = jparent(p, &leaf);
	if (dfd < 0)
		return p->n ? dfd : (what == 0 ? E_FAIL : E_ACCESS);
	if (what == 0)
		r = mkdirat(dfd, leaf, 0770);
	else if (what == 1)
		r = unlinkat(dfd, leaf, AT_REMOVEDIR);
	else
		r = unlinkat(dfd, leaf, 0);
	if (r)
		rc = fserr(errno);
	close(dfd);
	return rc;
}

/* ------------------------------------------------------------ dispatch */
static void dispatch(const struct req *r, struct out *o)
{
	static uint8_t buf[PAY_MAX];
	char shown[PATH_MAXC + 8] = "-", shown2[PATH_MAXC + 8] = "-";
	struct jpath p, q;
	struct stat st;
	uint32_t v0 = 0, v1 = 0, v2 = 0, n = 0;
	int rc = 0;

	switch (r->op) {
	case FS_OPEN:
	case FS_OPENHINT:
		if (!u32arg(r, 1, &v1)) {
			rc = E_PARAM;
		} else {
			rc = op_open(parg(r, 0), v1, shown, sizeof(shown));
		}
		o_u32(o, (uint32_t)rc);
		if (r->op == FS_OPENHINT) {
			uint8_t hint[8] = { 0 };

			if (r->argc > 2)
				memcpy(hint, r->a[2].p, r->a[2].len < 8 ? r->a[2].len : 8);
			o_mem(o, hint, 8);
		}
		lg("%s %s flags=0x%08x rc=%d", opname(r->op), shown, v1, rc);
		return;
	case FS_SEEK:
		if (!u32arg(r, 0, &v0) || !u32arg(r, 1, &v1) || !u32arg(r, 2, &v2))
			rc = E_PARAM;
		else
			rc = op_seek(v0, (int32_t)v1, v2);
		o_u32(o, (uint32_t)rc);
		lg("SEEK h=%u off=%d whence=%u rc=%d", v0, (int32_t)v1, v2, rc);
		return;
	case FS_READ: {
		uint32_t max = PAY_MAX - (HDR + 8 + 8 + 8 + 4);

		if (!u32arg(r, 0, &v0) || !u32arg(r, 1, &v1))
			rc = E_PARAM;
		else
			rc = op_read(v0, buf, v1 > max ? max : v1, &n);
		o_u32(o, (uint32_t)rc);
		o_u32(o, n);
		o_mem(o, buf, n);
		lg("READ h=%u want=%u got=%u rc=%d", v0, v1, n, rc);
		return;
	}
	case FS_WRITE:
		if (!u32arg(r, 0, &v0) || r->argc < 2 || !u32arg(r, 2, &v2) || v2 > r->a[1].len)
			rc = E_PARAM;
		else
			rc = op_write(v0, r->a[1].p, v2, &n);
		o_u32(o, (uint32_t)rc);
		o_u32(o, n);
		lg("WRITE h=%u len=%u put=%u rc=%d", v0, v2, n, rc);
		return;
	case FS_CLOSE:
		rc = u32arg(r, 0, &v0) ? h_close(v0) : E_PARAM;
		break;
	case FS_CLOSEALL:
		h_closeall();
		break;
	case FS_CREATEDIR:
	case FS_REMOVEDIR:
	case FS_DELETE:
		rc = jparse(parg(r, 0), &p, 0);
		jshow(parg(r, 0), &p, shown, sizeof(shown));
		if (!rc)
			rc = leaf_op(&p, r->op == FS_CREATEDIR ? 0 : r->op == FS_REMOVEDIR ? 1 : 2);
		o_u32(o, (uint32_t)rc);
		lg("%s %s rc=%d", opname(r->op), shown, rc);
		return;
	case FS_GETFILESIZE:
		rc = u32arg(r, 0, &v0) ? op_size(v0, &n) : E_PARAM;
		o_u32(o, (uint32_t)rc);
		o_u32(o, n);
		lg("GETFILESIZE h=%u size=%u rc=%d", v0, n, rc);
		return;
	case FS_GETFOLDERSIZE:
	case FS_COUNT: {
		uint32_t cl = 0, cs;
		long cnt;
		int fd;

		u32arg(r, 1, &v1);
		rc = jparse(parg(r, 0), &p, 0);
		jshow(parg(r, 0), &p, shown, sizeof(shown));
		if (!rc)
			rc = jstat(&p, &st);
		if (!rc && !S_ISDIR(st.st_mode))
			rc = E_PARAM;
		if (!rc) {
			fd = jwalk(&p, p.n);
			cs = cluster_size('Z' - 'A');
			if (fd < 0)
				rc = fd;
			else if ((cnt = rsearch(fd, r->op == FS_COUNT ? (v1 & 0x1c) : 0x1c, cs, &cl, 0)) < 0)
				rc = E_FAIL;
			else if (r->op == FS_COUNT)
				rc = (int)cnt;
			else
				rc = (int)(v1 == 2 ? cl : cl * cs);
		}
		o_u32(o, (uint32_t)rc);
		lg("%s %s flag=0x%x rc=%d", opname(r->op), shown, v1, rc);
		return;
	}
	case FS_RENAME:
	case FS_MOVE: {
		const char *l1, *l2;
		int d1, d2;

		rc = jparse(parg(r, 0), &p, 0);
		jshow(parg(r, 0), &p, shown, sizeof(shown));
		v0 = (uint32_t)jparse(parg(r, 1), &q, 0);
		jshow(parg(r, 1), &q, shown2, sizeof(shown2));
		if (!rc)
			rc = (int)v0;
		if (r->op == FS_RENAME) {
			if (!rc) {
				d1 = jparent(&p, &l1);
				d2 = d1 < 0 ? d1 : jparent(&q, &l2);
				if (d1 < 0 || d2 < 0) {
					rc = d1 < 0 ? d1 : d2;
				} else if (!same_fs(p.drive, q.drive)) {
					rc = E_FAIL;	/* stock: rename() across partitions, EXDEV */
				} else if (is_link(d1, l1)) {
					rc = E_ACCESS;
				} else if (renameat(d1, l1, d2, l2)) {
					rc = fserr(errno);
				}
				if (d1 >= 0)
					close(d1);
				if (d2 >= 0)
					close(d2);
			}
			o_u32(o, (uint32_t)rc);
			lg("RENAME %s -> %s rc=%d", shown, shown2, rc);
			return;
		}
		if (!u32arg(r, 2, &v2) || (v2 & 3) == 0 || (v2 & ~0x10003u))
			rc = rc ? rc : E_PARAM;
		if (!rc && !strcmp(shown, shown2))
			rc = E_PARAM;
		if (!rc) {
			struct stat sd;
			int ret = E_FAIL;

			rc = jstat(&p, &st);
			if (!rc && (v2 & MV_KILL) && (attr_of(&st) & 1))
				rc = E_READ_ONLY;
			if (!rc && (v2 & MV_OVERWRITE) && !jstat(&q, &sd)) {
				if (attr_of(&sd) & 1)
					rc = E_READ_ONLY;
				else
					ret = S_ISDIR(sd.st_mode) ? xdelete(&q, 0x1c) : leaf_op(&q, 2);
			}
			if (!rc)
				rc = (v2 & MV_COPY) ? copy_file(&p, &q) : ret;
		}
		o_u32(o, (uint32_t)rc);
		lg("MOVE %s -> %s flag=0x%x rc=%d", shown, shown2, v2, rc);
		return;
	}
	case FS_GETDISKINFO: {
		uint8_t e[0x54] = { 0 };
		struct statfs sf;
		int fd = drive_dir['Z' - 'A'][0] ? open_base('Z' - 'A') : -1;

		if (fd < 0 || fstatfs(fd, &sf)) {
			rc = E_GENERAL;
		} else {
			put32(e + 0x30, 512);
			put32(e + 0x34, (uint32_t)sf.f_bsize >> 9);
			put64(e + 0x38, (uint64_t)sf.f_blocks);
			put32(e + 0x40, 512);
		}
		if (fd >= 0)
			close(fd);
		o_u32(o, (uint32_t)rc);
		o_mem(o, e, sizeof(e));
		lg("GETDISKINFO rc=%d", rc);
		return;
	}
	case FS_GETATTRIBUTES:
		rc = jparse(parg(r, 0), &p, 0);
		jshow(parg(r, 0), &p, shown, sizeof(shown));
		if (!rc)
			rc = jstat(&p, &st);
		if (!rc)
			rc = attr_of(&st);
		o_u32(o, (uint32_t)rc);
		lg("GETATTRIBUTES %s rc=%d", shown, rc);
		return;
	case FS_FINDFIRST:
	case FS_FINDNEXT: {
		uint8_t entry[0x34] = { 0 }, wname[2 * (NAME_MAXC + 1)];
		char name[NAME_MAXC + 1];
		uint32_t maxlen = 0, nch = 0;
		uint8_t at = 0, mk = 0;

		if (r->op == FS_FINDFIRST) {
			int fd, h;
			DIR *d;

			if (!u8arg(r, 1, &at) || !u8arg(r, 2, &mk) || !u32arg(r, 3, &maxlen)) {
				rc = E_PARAM;
			} else {
				rc = jparse(parg(r, 0), &p, 1);
				jshow(parg(r, 0), &p, shown, sizeof(shown));
			}
			if (!rc && !p.n)
				rc = E_NO_MORE;
			if (!rc) {
				struct hnd tmp;

				memset(&tmp, 0, sizeof(tmp));
				fd = jwalk(&p, p.n - 1);
				d = fd < 0 ? NULL : fdopendir(fd);
				if (fd < 0) {
					rc = fd;
				} else if (!d) {
					close(fd);
					rc = fserr(errno);
				} else {
					tmp.d = d;
					tmp.attr = at;
					tmp.mask = mk;
					snprintf(tmp.pat, sizeof(tmp.pat), "%s", p.trailing ? "" : p.c[p.n - 1]);
					if (p.trailing)
						tmp.pat[0] = 0;
					rc = tmp.pat[0] ? find_scan(&tmp, entry, name) : E_NO_MORE;
					if (!rc && (h = h_new()) < 0)
						rc = E_TOO_MANY;
					if (rc) {
						closedir(d);
					} else {
						tmp.used = 1;
						tmp.type = 2;
						tmp.fd = -1;
						H[h] = tmp;
						rc = h;
					}
				}
			}
		} else {
			struct hnd *x;

			if (!u32arg(r, 0, &v0) || !u32arg(r, 1, &maxlen))
				rc = E_PARAM;
			else if (!(x = h_get(v0, 2)))
				rc = E_BAD_HANDLE;
			else
				rc = find_scan(x, entry, name);
			snprintf(shown, sizeof(shown), "h=%u", v0);
		}
		if (maxlen > NAME_MAXC + 1)
			maxlen = NAME_MAXC + 1;
		if (rc >= 0 && (r->op == FS_FINDNEXT ? rc == 0 : rc > 0)) {
			nch = cs_to_wcs(name, maxlen, wname);
			entry[0xc] = strlen(name) < maxlen;
		} else {
			memset(entry, 0, sizeof(entry));
		}
		o_u32(o, (uint32_t)rc);
		o_mem(o, entry, sizeof(entry));
		o_mem(o, wname, nch ? nch * 2 + 2 : 0);
		lg("%s %s attr=0x%x mask=0x%x maxlen=%u rc=%d namelen=%u", opname(r->op), shown,
		   at, mk, maxlen, rc, nch);
		return;
	}
	case FS_FINDCLOSE:
		rc = (u32arg(r, 0, &v0) && h_get(v0, 2)) ? h_close(v0) : E_BAD_HANDLE;
		break;
	case FS_LOCKFAT:
	case FS_CLEARDISKFLAG:
	case FS_SETDISKFLAG:
		rc = 0;
		break;
	case FS_UNLOCKALL:
		rc = 1;
		break;
	case FS_SHUTDOWN:
		h_closeall();
		lg("SHUTDOWN (all handles closed)");
		return;			/* argc 0 */
	case FS_XDELETE:
		rc = jparse(parg(r, 0), &p, 0);
		jshow(parg(r, 0), &p, shown, sizeof(shown));
		if (!rc)
			rc = u32arg(r, 1, &v1) ? xdelete(&p, v1) : E_PARAM;
		o_u32(o, (uint32_t)rc);
		lg("XDELETE %s flag=0x%x rc=%d", shown, v1, rc);
		return;
	case FS_GETDRIVE: {	/* FS_CCCI_GetDrive 0x1a3e8 */
		uint32_t t, s, a;

		rc = E_PARAM;
		if (u32arg(r, 0, &t) && u32arg(r, 1, &s) && u32arg(r, 2, &a) &&
		    (t & 0x1c) && !(t & ~0x1cu)) {
			int b4 = t != 0x10 ? s > 1 : 1;

			if (!((b4 && t != 0x10 && s != 2) || s == 0 || (t == 0x10 && s > 1) ||
			      (a != 1 && (a & 1)) || (a != 2 && (a & 2))) && t == 4)
				rc = 'Z';
		}
		break;
	}
	case FS_GETCLUSTERSIZE:
		if (!u32arg(r, 0, &v0) || !drive_known((int)v0))
			rc = E_BAD_DRIVE;
		else
			rc = (n = cluster_size((int)v0 - 'A')) ? (int)n : E_FAIL;
		break;
	case FS_OTP_WRITE:
	case FS_OTP_LOCK:
		rc = E_OTP;
		lg("%s refused: no OTP here", opname(r->op));
		break;
	case FS_OTP_READ:
		u32arg(r, 2, &v2);
		if (v2 > PAY_MAX - (HDR + 8 + 8 + 4))
			v2 = PAY_MAX - (HDR + 8 + 8 + 4);
		o_u32(o, (uint32_t)E_OTP);
		memset(buf, 0, v2);
		o_mem(o, buf, v2);
		lg("OTP_READ refused: no OTP here, len=%u", v2);
		return;
	case FS_OTP_QUERYLEN:
		o_u32(o, (uint32_t)E_OTP);
		o_u32(o, 0);
		lg("OTP_QUERYLEN refused: no OTP here");
		return;
	case FS_RESTORE:
		rc = jparse(parg(r, 0), &p, 0);
		jshow(parg(r, 0), &p, shown, sizeof(shown));
		rc = rc == E_PATH ? E_PATH : E_FAIL;
		o_u32(o, (uint32_t)rc);
		lg("RESTORE %s refused by policy (no bin region) rc=%d", shown, rc);
		return;
	case FS_BIN_REGION:
		rc = E_PARAM;
		break;
	case FS_CMPT_READ: {	/* FS_CCCI_CMPT_Read 0x1e524 */
		uint32_t w[10] = { 0 }, done = 1, max = PAY_MAX - (HDR + 8 + 12 + 8 + 8 + 4);
		int h = -1;

		if (r->argc < 2 || r->a[1].len < 0x24) {
			w[2] = (uint32_t)E_PARAM;
			rc = E_PARAM;
		} else {
			memcpy(w, r->a[1].p, r->a[1].len < 0x28 ? r->a[1].len : 0x28);
			w[9] = 0;
			if (!(w[0] & 1)) {
				w[1] = 0, w[2] = (uint32_t)E_FAIL, rc = -7;	/* "miss read flag" */
			} else if ((h = op_open(parg(r, 0), w[3], shown, sizeof(shown))) < 0) {
				w[1] = 0, w[2] = (uint32_t)h, rc = -1;
			} else {
				int t;

				if (w[0] & 2) {
					t = op_size((uint32_t)h, &w[4]);
					if (t < 0)
						w[1] = 1, w[2] = (uint32_t)t, rc = -2;
					else
						done = 3;
				}
				if (!rc && (w[0] & 4)) {
					t = op_seek((uint32_t)h, (int32_t)w[5], w[6]);
					if (t < 0)
						w[1] = done, w[2] = (uint32_t)t, rc = -3;
					else
						done |= 4;
				}
				if (!rc && (w[0] & 8)) {
					t = op_read((uint32_t)h, buf, w[8] > max ? max : w[8], &w[9]);
					if (t < 0)
						w[1] = done, w[2] = (uint32_t)t, rc = -4;
					else
						done |= 8;
				}
				t = h_close((uint32_t)h);
				if (!rc) {
					if (!(w[0] & 0x10))
						rc = -6;	/* "miss close flag": w1/w2 stay */
					else if (t < 0)
						w[1] = done, w[2] = (uint32_t)t, rc = -5;
					else
						w[1] = done | 0x10, w[2] = 0;
				}
			}
		}
		o_mem(o, (uint8_t[8]){ (uint8_t)w[1], (uint8_t)(w[1] >> 8), (uint8_t)(w[1] >> 16),
			(uint8_t)(w[1] >> 24), (uint8_t)w[2], (uint8_t)(w[2] >> 8), (uint8_t)(w[2] >> 16),
			(uint8_t)(w[2] >> 24) }, 8);
		o_u32(o, w[4]);
		o_u32(o, w[9]);
		o_mem(o, buf, w[9]);
		lg("CMPT_READ %s ops=0x%x len=%u got=%u rc=%d", shown, w[0], w[8], w[9], rc);
		return;
	}
	case FS_CMPT_WRITE: {	/* FS_CCCI_CMPT_Write 0x1e9fc */
		uint32_t w[11] = { 0 }, done = 0;
		int32_t h;

		if (r->argc < 3 || r->a[1].len < 0x24) {
			w[2] = (uint32_t)E_PARAM;
			rc = E_PARAM;
		} else {
			memcpy(w, r->a[1].p, r->a[1].len < 0x2c ? r->a[1].len : 0x2c);
			w[10] = 0;
			h = (int32_t)w[8];
			if (h < 0) {
				if (!(w[0] & 1)) {
					w[1] = 0, w[2] = (uint32_t)E_PARAM, rc = E_PARAM;
				} else {
					h = op_open(parg(r, 0), w[3], shown, sizeof(shown));
					done = 1;
					if (h < 0)
						w[1] = 0, w[2] = (uint32_t)h, rc = -1;
				}
			}
			if (!rc) {
				int t;

				w[9] = (uint32_t)h;
				if (w[0] & 4) {
					t = op_seek((uint32_t)h, (int32_t)w[4], w[5]);
					if (t < 0)
						w[1] = done, w[2] = (uint32_t)t, rc = -3, h_close((uint32_t)h);
					else
						done |= 4;
				}
				if (!rc && (w[0] & 0x20)) {
					t = w[7] > r->a[2].len ? E_PARAM :
					    op_write((uint32_t)h, r->a[2].p, w[7], &w[10]);
					if (t < 0)
						w[1] = done, w[2] = (uint32_t)t, rc = -4, h_close((uint32_t)h);
					else
						done |= 0x20;
				}
				if (!rc && (w[0] & 0x10)) {
					t = h_close((uint32_t)h);
					if (t < 0)
						w[1] = done, w[2] = (uint32_t)t, rc = -5;
					else
						done |= 0x10;
				}
				if (!rc)
					w[1] = done, w[2] = 0;
			}
		}
		o_mem(o, (uint8_t[8]){ (uint8_t)w[1], (uint8_t)(w[1] >> 8), (uint8_t)(w[1] >> 16),
			(uint8_t)(w[1] >> 24), (uint8_t)w[2], (uint8_t)(w[2] >> 8), (uint8_t)(w[2] >> 16),
			(uint8_t)(w[2] >> 24) }, 8);
		o_u32(o, w[9]);
		o_u32(o, w[10]);
		lg("CMPT_WRITE %s ops=0x%x len=%u put=%u rc=%d", shown, w[0], w[7], w[10], rc);
		return;
	}
	case FS_GETFILEDETAIL: {
		uint8_t d[0x18] = { 0 };

		rc = jparse(parg(r, 0), &p, 0);
		jshow(parg(r, 0), &p, shown, sizeof(shown));
		if (!rc)
			rc = jstat(&p, &st);
		if (!rc) {
			put64(d, (uint64_t)(int64_t)st.st_mtime);
			put64(d + 8, (uint64_t)(int64_t)st.st_atime);
			put64(d + 16, (uint64_t)(int64_t)st.st_ctime);
		}
		o_u32(o, (uint32_t)rc);
		o_mem(o, d, sizeof(d));
		lg("GETFILEDETAIL %s rc=%d", shown, rc);
		return;
	}
	default:
		rc = E_PARAM;
		break;
	}
	o_u32(o, (uint32_t)rc);
	lg("%s rc=%d", opname(r->op), rc);
}

/* ------------------------------------------------------------ packet core */
static void send_reply(struct fsd *f, const struct req *r, struct out *o)
{
	uint8_t fr[FRAG_MAX];
	uint32_t w0 = r->w0 & 0x7fffffffu;
	size_t total = o->n, sent, rem, chunk;

	if (o->full) {
		lg("REPLY %s too big for the stream buffer, not sent", opname(r->op));
		return;
	}
	put32(o->b, w0);
	put32(o->b + 4, (uint32_t)total);
	put32(o->b + 8, r->w2 + 1);
	put32(o->b + 12, r->slot);
	if (total - 20 <= MTU) {
		if (f->wr(f->ctx, o->b, total) != (int)total)
			lg("write reply: %s", strerror(errno));
		return;
	}
	for (sent = 0; sent + 20 < total; sent += chunk) {
		rem = total - 20 - sent;
		chunk = rem > MTU ? MTU : rem;
		put32(fr, rem > MTU ? w0 | 0x80000000u : w0);
		put32(fr + 4, (uint32_t)(chunk + 20));
		put32(fr + 8, r->w2 + 1);
		put32(fr + 12, r->slot);
		memcpy(fr + 16, o->b + 16, 4);
		memcpy(fr + 20, o->b + 20 + sent, chunk);
		if (f->wr(f->ctx, fr, chunk + 20) != (int)(chunk + 20)) {
			lg("write reply fragment: %s", strerror(errno));
			return;
		}
	}
}

/* GetPackInfo 0xbcd4 plus our own bounds; 0 or E_PARAM */
static int unpack(const uint8_t *b, size_t n, struct req *r)
{
	size_t off = HDR + 8, sum = 0;
	uint32_t i;

	if (n < HDR + 8)
		return E_PARAM;
	r->argc = le32(b + HDR + 4);
	if (r->argc > MAX_ARGS) {
		r->argc = 0;
		return E_PARAM;
	}
	for (i = 0; i < r->argc; i++) {
		if (off + 4 > n)
			goto bad;
		r->a[i].len = le32(b + off);
		off += 4;
		if (!r->a[i].len || r->a[i].len > n - off)
			goto bad;
		r->a[i].p = b + off;
		sum += 4 + ((r->a[i].len + 3) & ~3u);
		off += (r->a[i].len + 3) & ~3u;
		if (off > n)
			off = n;
	}
	if (sum > PAY_MAX)
		goto bad;
	return 0;
bad:
	r->argc = 0;
	return E_PARAM;
}

static void trace(const struct req *r, int rc, size_t n)
{
	static const uint32_t pathops[] = { FS_OPEN, FS_CREATEDIR, FS_REMOVEDIR,
		FS_GETFOLDERSIZE, FS_RENAME, FS_MOVE, FS_COUNT, FS_DELETE, FS_GETATTRIBUTES,
		FS_OPENHINT, FS_FINDFIRST, FS_XDELETE, FS_RESTORE, FS_CMPT_READ,
		FS_CMPT_WRITE, FS_GETFILEDETAIL };
	char shown[PATH_MAXC + 8] = "-";
	struct jpath p;
	size_t i;
	uint32_t fl = 0;

	if (!rc && r->argc)
		for (i = 0; i < sizeof(pathops) / sizeof(pathops[0]); i++)
			if (r->op == pathops[i]) {
				jparse(&r->a[0], &p, r->op == FS_FINDFIRST);
				jshow(&r->a[0], &p, shown, sizeof(shown));
			}
	if (r->op == FS_OPEN || r->op == FS_OPENHINT)
		u32arg(r, 1, &fl);
	lg("TRACE op=%s(0x%x) argc=%u slot=%u seq=%u len=%zu path=%s flags=0x%08x%s",
	   opname(r->op), r->op, r->argc, r->slot, r->w2 >> 16, n, shown, fl,
	   rc ? " (bad argument block)" : "");
}

static void fsd_packet(struct fsd *f, const uint8_t *b, size_t n)
{
	struct req r;
	int rc;

	memset(&r, 0, sizeof(r));
	r.w0 = le32(b);
	r.w2 = le32(b + 8);
	r.slot = le32(b + 12);
	r.op = le32(b + HDR);
	rc = unpack(b, n, &r);
	trace(&r, rc, n);
	if (!f->serve)
		return;
	o_init(&f->o, r.op);
	if (rc || r.op - FS_OPEN > 0x24u) {
		o_u32(&f->o, (uint32_t)E_PARAM);
		if (!rc)
			lg("UNKNOWN op 0x%x rc=-2", r.op);
	} else {
		dispatch(&r, &f->o);
	}
	send_reply(f, &r, &f->o);
}

static void fsd_rx(struct fsd *f, const uint8_t *b, size_t n)
{
	uint32_t w0, slot;
	size_t s;

	if (n < HDR + 4 || n > SLOT) {
		lg("DROP packet len=%zu", n);
		return;
	}
	w0 = le32(b);
	slot = le32(b + 12);
	if (slot >= NSLOT || (le32(b + 8) & 0xffff) != CH_FS_RX) {
		lg("DROP packet data check fail: slot=%u ch=%u", slot, le32(b + 8) & 0xffff);
		return;
	}
	s = slot;
	if (!f->frag[s]) {
		memcpy(f->slot[s], b, n);
		f->off[s] = n;
	} else {
		if (f->off[s] + (n - 20) > SLOT) {
			lg("DROP fragment overflows slot %u", slot);
			f->frag[s] = 0;
			return;
		}
		memcpy(f->slot[s] + f->off[s], b + 20, n - 20);
		f->off[s] += n - 20;
	}
	if (w0 & 0x80000000u) {
		f->frag[s] = 1;
		return;
	}
	if (f->frag[s])
		memcpy(f->slot[s], b, HDR);
	f->frag[s] = 0;
	fsd_packet(f, f->slot[s], f->off[s]);
}

/* ------------------------------------------------------------ self test */
struct pk { uint8_t b[SLOT]; size_t n; uint32_t argc; };

static void pk_op(struct pk *k, uint32_t op)
{
	memset(k->b, 0, HDR + 8);
	k->n = HDR + 8;
	k->argc = 0;
	k->b[HDR] = op & 0xff;
	k->b[HDR + 1] = (op >> 8) & 0xff;
}

static void pk_raw(struct pk *k, const void *p, uint32_t len)
{
	uint32_t i, pl = (len + 3) / 4 * 4;

	for (i = 0; i < 4; i++)
		k->b[k->n + i] = (len >> (8 * i)) & 0xff;
	memcpy(k->b + k->n + 4, p, len);
	for (i = len; i < pl; i++)
		k->b[k->n + 4 + i] = 0;
	k->n += 4 + pl;
	k->argc++;
	k->b[HDR + 4] = (uint8_t)k->argc;
}

static void pk_u32(struct pk *k, uint32_t v)
{
	uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };

	pk_raw(k, b, 4);
}

static void pk_path(struct pk *k, const char *s)
{
	uint8_t b[600];
	size_t i, l = strlen(s);

	for (i = 0; i <= l; i++) {
		b[2 * i] = (uint8_t)s[i];
		b[2 * i + 1] = 0;
	}
	pk_raw(k, b, (uint32_t)(2 * l + 2));
}

static void pk_hdr(struct pk *k, uint32_t w0, uint32_t seq, uint32_t slot, uint32_t ch)
{
	uint32_t v[4] = { w0, (uint32_t)k->n, ch | seq << 16, slot };
	int i, j;

	for (i = 0; i < 4; i++)
		for (j = 0; j < 4; j++)
			k->b[4 * i + j] = (v[i] >> (8 * j)) & 0xff;
}

#define NCAP 8
static uint8_t cap[NCAP][FRAG_MAX];
static size_t capn[NCAP];
static int ncap;
static uint8_t got[SLOT];
static size_t gotn;
static int bad, cnt;

static int cap_wr(void *ctx, const uint8_t *b, size_t n)
{
	(void)ctx;
	if (ncap < NCAP && n <= FRAG_MAX) {
		memcpy(cap[ncap], b, n);
		capn[ncap] = n;
	}
	ncap++;
	return (int)n;
}

static void ok(const char *name, int cond)
{
	cnt++;
	if (!cond)
		bad++;
	printf("SELFTEST %-44s %s\n", name, cond ? "ok" : "WRONG");
}

static uint32_t W(size_t off) { return off + 4 <= gotn ? le32(got + off) : 0xdeadbeef; }

/* send k (optionally split into request fragments), reassemble the reply */
static int xfer(struct pk *k, uint32_t w0, uint32_t slot, int split)
{
	int i;
	size_t sent;

	ncap = 0;
	gotn = 0;
	pk_hdr(k, w0, 7, slot, CH_FS_RX);
	if (!split || k->n <= FRAG_MAX) {
		fsd_rx(&F, k->b, k->n);
	} else {
		static uint8_t fr[FRAG_MAX];

		memcpy(fr, k->b, FRAG_MAX);
		put32(fr, w0 | 0x80000000u);
		put32(fr + 4, FRAG_MAX);
		fsd_rx(&F, fr, FRAG_MAX);
		for (sent = FRAG_MAX; sent < k->n; ) {
			size_t c = k->n - sent > MTU ? MTU : k->n - sent;

			memcpy(fr, k->b, 20);
			put32(fr, sent + c < k->n ? w0 | 0x80000000u : w0);
			put32(fr + 4, (uint32_t)(c + 20));
			memcpy(fr + 20, k->b + sent, c);
			fsd_rx(&F, fr, c + 20);
			sent += c;
		}
	}
	if (!ncap || ncap > NCAP)
		return ncap;
	memcpy(got, cap[0], capn[0]);
	gotn = capn[0];
	for (i = 0; i < ncap; i++) {
		int more = i + 1 < ncap;

		if (le32(cap[i]) != ((w0 & 0x7fffffffu) | (more ? 0x80000000u : 0)) ||
		    le32(cap[i] + 4) != capn[i] || le32(cap[i] + 8) != ((7u << 16) | 15u) ||
		    le32(cap[i] + 12) != slot || le32(cap[i] + 16) != le32(cap[0] + 16)) {
			printf("SELFTEST fragment %d header wrong\n", i);
			bad++;
		}
		if (i) {
			memcpy(got + gotn, cap[i] + 20, capn[i] - 20);
			gotn += capn[i] - 20;
		}
	}
	return ncap;
}

/* compare the logical reply after the header with words, then tail bytes */
static int expect(const uint32_t *w, size_t nw, const void *tail, size_t tn)
{
	size_t i, want = HDR + 4 * nw + (tn + 3) / 4 * 4;

	if (gotn != want || (ncap == 1 && le32(got + 4) != gotn))
		return 0;
	for (i = 0; i < nw; i++)
		if (le32(got + HDR + 4 * i) != w[i])
			return 0;
	return !tn || !memcmp(got + HDR + 4 * nw, tail, tn);
}

#define EXPECT(name, tail, tn, ...) do { \
	static const uint32_t w_[] = { __VA_ARGS__ }; \
	ok(name, expect(w_, sizeof(w_) / sizeof(w_[0]), tail, tn)); } while (0)
#define R(op) (0xffff0000u | (op))
#define NEG(x) ((uint32_t)(int32_t)(x))

static void mkfile(const char *dir, const char *name, const char *data)
{
	char path[600];
	FILE *fp;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	fp = fopen(path, "w");
	if (fp) {
		fputs(data, fp);
		fclose(fp);
	}
}

static int rm_rf(const char *path)
{
	char cmd[700];

	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
	return system(cmd);
}

static void req1(struct pk *k, uint32_t op, const char *path)
{
	pk_op(k, op);
	pk_path(k, path);
}

static int selftest(void)
{
	static const struct { const char *p; uint32_t rc; } jail[] = {
		{ "Z:\\NVRAM\\NVD_DATA\\MT4A_001", 1 },
		{ "Z:\\..\\..\\etc\\shadow", NEG(-16) },
		{ "Z:..\\x", NEG(-16) },
		{ "Z:\\NVRAM\\..\\..\\x", NEG(-16) },
		{ "Z:\\NVRAM/../x", NEG(-16) },
		{ "A:\\x", NEG(-19) },
		{ "z:\\x", NEG(-19) },
		{ "W:\\x", NEG(-9) },
		{ "Z:\\LINK\\x", NEG(-16) },
		{ "Z:\\LNKF", NEG(-16) },
		{ "Z:\\NVRAM\\NVD_DATA\\MISSING", NEG(-9) },
		{ "Z:\\NVRAM\\NVD_DATA\\MT4A_001\\x", NEG(-18) },
		{ "Z:\\a*b", NEG(-16) },
		{ "X:\\FILE_X", 1 },
		{ "Y:\\FILE_Y", 1 },
		{ "V:\\FILE_V", 1 },
		{ "S:\\FILE_S", 1 },
	};
	static struct pk k;
	static uint8_t pat[0x2000];
	char tmp[] = "/tmp/mdfsd-test-XXXXXX", d[400], path[600];
	struct timespec ts[2] = { { 1614834367, 0 }, { 1614920767, 0 } };
	uint32_t dos_a = (7u | 6u << 5 | 5u << 11 | 4u << 16 | 4u << 21 | 121u << 25) + 0x60000000u;
	uint32_t dos_m = (7u | 6u << 5 | 5u << 11 | 5u << 16 | 5u << 21 | 121u << 25) + 0x60000000u;
	unsigned int i;
	FILE *fp;

	setenv("TZ", "UTC0", 1);
	tzset();
	if (!mkdtemp(tmp))
		return 1;
	root = tmp;
	memset(drive_dir, 0, sizeof(drive_dir));
	snprintf(drive_dir['Z' - 'A'], 128, "nvdata/md");
	snprintf(drive_dir['X' - 'A'], 128, "protect1/md");
	snprintf(drive_dir['Y' - 'A'], 128, "protect2/md");
	snprintf(drive_dir['V' - 'A'], 128, "nvdata/md_cmn");
	snprintf(drive_dir['S' - 'A'], 128, "nvcfg");
	snprintf(d, sizeof(d), "mkdir -p %s/nvdata/md/NVRAM/NVD_DATA %s/nvdata/md_cmn %s/protect1/md "
		 "%s/protect2/md %s/nvcfg %s/outside", tmp, tmp, tmp, tmp, tmp, tmp);
	if (system(d))
		return 1;
	snprintf(d, sizeof(d), "%s/nvdata/md/NVRAM/NVD_DATA", tmp);
	mkfile(d, "MT4A_001", "synthetic-nv-0001");
	mkfile(d, "MT4A_002", "x");
	mkfile(d, "OTHER", "o");
	snprintf(path, sizeof(path), "%s/MT4A_001", d);
	utimensat(AT_FDCWD, path, ts, 0);
	snprintf(path, sizeof(path), "%s/OTHER", d);
	chmod(path, 0444);
	snprintf(path, sizeof(path), "%s/outside", tmp);
	mkfile(path, "secret", "s");
	snprintf(path, sizeof(path), "%s/protect1/md", tmp); mkfile(path, "FILE_X", "x");
	snprintf(path, sizeof(path), "%s/protect2/md", tmp); mkfile(path, "FILE_Y", "y");
	snprintf(path, sizeof(path), "%s/nvdata/md_cmn", tmp); mkfile(path, "FILE_V", "v");
	snprintf(path, sizeof(path), "%s/nvcfg", tmp); mkfile(path, "FILE_S", "s");
	snprintf(d, sizeof(d), "ln -s %s/outside %s/nvdata/md/LINK && ln -s %s/outside/secret %s/nvdata/md/LNKF",
		 tmp, tmp, tmp, tmp);
	if (system(d))
		return 1;
	F.wr = cap_wr;
	F.serve = 1;

	/* the jail, through OPEN read-only */
	for (i = 0; i < sizeof(jail) / sizeof(jail[0]); i++) {
		uint32_t w[4] = { R(FS_OPEN), 1, 4, jail[i].rc };

		req1(&k, FS_OPEN, jail[i].p);
		pk_u32(&k, 0x100);
		xfer(&k, 0x1234, 0, 0);
		snprintf(path, sizeof(path), "jail OPEN %s", jail[i].p);
		ok(path, expect(w, 4, NULL, 0));
		pk_op(&k, FS_CLOSEALL);
		xfer(&k, 0, 0, 0);
	}

	/* OPEN / GETFILESIZE / READ / SEEK / CLOSE, header rules */
	req1(&k, FS_OPEN, "Z:\\NVRAM\\NVD_DATA\\MT4A_001");
	pk_u32(&k, 0x100);
	xfer(&k, 0x12345678, 3, 0);
	EXPECT("OPEN -> handle 1", NULL, 0, R(FS_OPEN), 1, 4, 1);
	ok("reply header w0 w1 w2+1 slot", ncap == 1 && le32(got) == 0x12345678 &&
	   le32(got + 4) == 32 && le32(got + 8) == (7u << 16 | 15) && le32(got + 12) == 3);
	pk_op(&k, FS_GETFILESIZE); pk_u32(&k, 1); xfer(&k, 0, 1, 0);
	EXPECT("GETFILESIZE", NULL, 0, R(FS_GETFILESIZE), 2, 4, 0, 4, 17);
	pk_op(&k, FS_READ); pk_u32(&k, 1); pk_u32(&k, 4); xfer(&k, 0, 2, 0);
	EXPECT("READ 4", "synt", 4, R(FS_READ), 3, 4, 0, 4, 4, 4);
	pk_op(&k, FS_SEEK); pk_u32(&k, 1); pk_u32(&k, 2); pk_u32(&k, 1); xfer(&k, 0, 4, 0);
	EXPECT("SEEK cur+2", NULL, 0, R(FS_SEEK), 1, 4, 6);
	pk_op(&k, FS_READ); pk_u32(&k, 1); pk_u32(&k, 100); xfer(&k, 0, 0, 0);
	EXPECT("READ to EOF", "tic-nv-0001", 11, R(FS_READ), 3, 4, 0, 4, 11, 11);
	pk_op(&k, FS_SEEK); pk_u32(&k, 1); pk_u32(&k, 0); pk_u32(&k, 3); xfer(&k, 0, 0, 0);
	EXPECT("SEEK whence 3", NULL, 0, R(FS_SEEK), 1, 4, NEG(-2));
	pk_op(&k, FS_WRITE); pk_u32(&k, 1); pk_raw(&k, "ab", 2); pk_u32(&k, 2); xfer(&k, 0, 0, 0);
	EXPECT("WRITE on read-only handle", NULL, 0, R(FS_WRITE), 2, 4, NEG(-18), 4, 0);
	pk_op(&k, FS_CLOSE); pk_u32(&k, 1); xfer(&k, 0, 0, 0);
	EXPECT("CLOSE", NULL, 0, R(FS_CLOSE), 1, 4, 0);
	xfer(&k, 0, 0, 0);
	EXPECT("CLOSE again", NULL, 0, R(FS_CLOSE), 1, 4, NEG(-10));
	pk_op(&k, FS_READ); pk_u32(&k, 1); pk_u32(&k, 4); xfer(&k, 0, 0, 0);
	EXPECT("READ closed handle", NULL, 0, R(FS_READ), 3, 4, NEG(-10), 4, 0, 0);

	/* create + write + read back from disk */
	req1(&k, FS_OPEN, "Z:\\NVRAM\\NVD_DATA\\NEWF"); pk_u32(&k, 0x10000); xfer(&k, 0, 0, 0);
	EXPECT("OPEN CREATE", NULL, 0, R(FS_OPEN), 1, 4, 1);
	pk_op(&k, FS_WRITE); pk_u32(&k, 1); pk_raw(&k, "hello", 5); pk_u32(&k, 5); xfer(&k, 0, 0, 0);
	EXPECT("WRITE 5", NULL, 0, R(FS_WRITE), 2, 4, 0, 4, 5);
	pk_op(&k, FS_WRITE); pk_u32(&k, 1); pk_raw(&k, "hello", 5); pk_u32(&k, 9); xfer(&k, 0, 0, 0);
	EXPECT("WRITE len > data", NULL, 0, R(FS_WRITE), 2, 4, NEG(-2), 4, 0);
	pk_op(&k, FS_CLOSE); pk_u32(&k, 1); xfer(&k, 0, 0, 0);
	snprintf(path, sizeof(path), "%s/nvdata/md/NVRAM/NVD_DATA/NEWF", tmp);
	fp = fopen(path, "r");
	ok("NEWF on disk", fp && fread(d, 1, 10, fp) == 5 && !memcmp(d, "hello", 5));
	if (fp)
		fclose(fp);

	/* dirs, attributes, delete */
	req1(&k, FS_CREATEDIR, "Z:\\NEWDIR"); xfer(&k, 0, 0, 0);
	EXPECT("CREATEDIR", NULL, 0, R(FS_CREATEDIR), 1, 4, 0);
	xfer(&k, 0, 0, 0);
	EXPECT("CREATEDIR exists", NULL, 0, R(FS_CREATEDIR), 1, 4, NEG(-18));
	req1(&k, FS_GETATTRIBUTES, "Z:\\NEWDIR"); xfer(&k, 0, 0, 0);
	EXPECT("GETATTRIBUTES dir", NULL, 0, R(FS_GETATTRIBUTES), 1, 4, 0x10);
	req1(&k, FS_GETATTRIBUTES, "Z:\\NVRAM\\NVD_DATA\\OTHER"); xfer(&k, 0, 0, 0);
	EXPECT("GETATTRIBUTES read-only", NULL, 0, R(FS_GETATTRIBUTES), 1, 4, 1);
	req1(&k, FS_GETATTRIBUTES, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); xfer(&k, 0, 0, 0);
	EXPECT("GETATTRIBUTES file", NULL, 0, R(FS_GETATTRIBUTES), 1, 4, 0);
	req1(&k, FS_GETATTRIBUTES, "Z:\\"); xfer(&k, 0, 0, 0);
	EXPECT("GETATTRIBUTES drive root", NULL, 0, R(FS_GETATTRIBUTES), 1, 4, 0x10);
	req1(&k, FS_REMOVEDIR, "Z:\\NEWDIR"); xfer(&k, 0, 0, 0);
	EXPECT("REMOVEDIR", NULL, 0, R(FS_REMOVEDIR), 1, 4, 0);
	req1(&k, FS_REMOVEDIR, "Z:\\"); xfer(&k, 0, 0, 0);
	EXPECT("REMOVEDIR drive root refused", NULL, 0, R(FS_REMOVEDIR), 1, 4, NEG(-16));
	req1(&k, FS_GETATTRIBUTES, "Z:\\NEWDIR"); xfer(&k, 0, 0, 0);
	EXPECT("GETATTRIBUTES gone", NULL, 0, R(FS_GETATTRIBUTES), 1, 4, NEG(-9));
	req1(&k, FS_DELETE, "Z:\\NVRAM\\NVD_DATA\\NEWF"); xfer(&k, 0, 0, 0);
	EXPECT("DELETE", NULL, 0, R(FS_DELETE), 1, 4, 0);
	xfer(&k, 0, 0, 0);
	EXPECT("DELETE again", NULL, 0, R(FS_DELETE), 1, 4, NEG(-9));
	snprintf(path, sizeof(path), "%s/nvdata/md/NVRAM/NVD_DATA/MT4A_001", tmp);
	utimensat(AT_FDCWD, path, ts, 0);	/* the READs above moved atime */
	req1(&k, FS_GETFILEDETAIL, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); xfer(&k, 0, 0, 0);
	ok("GETFILEDETAIL mtime atime", gotn == HDR + 8 + 8 + 4 + 0x18 && W(HDR + 12) == 0 &&
	   W(HDR + 16) == 0x18 && W(HDR + 20) == 1614920767 && W(HDR + 24) == 0 &&
	   W(HDR + 28) == 1614834367);

	/* FINDFIRST / FINDNEXT / FINDCLOSE */
	{
		char names[2][16] = { "", "" };
		int j;

		pk_op(&k, FS_FINDFIRST); pk_path(&k, "Z:\\NVRAM\\NVD_DATA\\MT4A_*");
		pk_raw(&k, "\0", 1); pk_raw(&k, "\0", 1); pk_u32(&k, 64);
		for (j = 0; j < 2; j++) {
			xfer(&k, 0, 0, 0);
			ok(j ? "FINDNEXT hit" : "FINDFIRST hit", W(HDR) == R(j ? FS_FINDNEXT : FS_FINDFIRST) &&
			   W(HDR + 4) == 3 && W(HDR + 12) == (j ? 0u : 1u) && W(HDR + 16) == 0x34 &&
			   got[HDR + 20 + 0xb] == 0 && got[HDR + 20 + 0xc] == 1 &&
			   W(HDR + 20 + 0x34) == 18 && got[HDR + 20 + 0x34 + 4 + 16] == 0);
			for (i = 0; i < 8; i++)
				names[j][i] = (char)got[HDR + 20 + 0x34 + 4 + 2 * i];
			if (!strcmp(names[j], "MT4A_001"))
				ok("FIND entry size and DOS times", W(HDR + 20 + 0x1c) == 17 &&
				   le32(got + HDR + 20 + 0xe) == dos_a && le32(got + HDR + 20 + 0x16) == dos_m);
			pk_op(&k, FS_FINDNEXT); pk_u32(&k, 1); pk_u32(&k, 64);
		}
		ok("FIND names are the MT4A_* set", (!strcmp(names[0], "MT4A_001") && !strcmp(names[1], "MT4A_002")) ||
		   (!strcmp(names[1], "MT4A_001") && !strcmp(names[0], "MT4A_002")));
		xfer(&k, 0, 0, 0);
		ok("FINDNEXT end", gotn == HDR + 8 + 8 + 4 + 0x34 + 4 && W(HDR + 12) == NEG(-6) &&
		   W(HDR + 20 + 0x34) == 0);
		pk_op(&k, FS_FINDCLOSE); pk_u32(&k, 1); xfer(&k, 0, 0, 0);
		EXPECT("FINDCLOSE", NULL, 0, R(FS_FINDCLOSE), 1, 4, 0);
		xfer(&k, 0, 0, 0);
		EXPECT("FINDCLOSE again", NULL, 0, R(FS_FINDCLOSE), 1, 4, NEG(-10));
	}
	pk_op(&k, FS_FINDFIRST); pk_path(&k, "Z:\\NVRAM\\NVD_DATA\\NOPE*");
	pk_raw(&k, "\0", 1); pk_raw(&k, "\0", 1); pk_u32(&k, 64); xfer(&k, 0, 0, 0);
	ok("FINDFIRST no match", gotn == HDR + 8 + 8 + 4 + 0x34 + 4 && W(HDR + 12) == NEG(-6));
	pk_op(&k, FS_FINDFIRST); pk_path(&k, "Z:\\NVRAM\\");
	pk_raw(&k, "\0", 1); pk_raw(&k, "\0", 1); pk_u32(&k, 64); xfer(&k, 0, 0, 0);
	ok("FINDFIRST trailing separator", W(HDR + 12) == NEG(-6));
	pk_op(&k, FS_FINDFIRST); pk_path(&k, "Z:\\*");
	pk_raw(&k, "\x10", 1); pk_raw(&k, "\0", 1); pk_u32(&k, 64); xfer(&k, 0, 0, 0);
	ok("FINDFIRST dirs only (links hidden)", W(HDR + 12) == 1 && got[HDR + 20 + 0xb] == 0x10 &&
	   W(HDR + 20 + 0x34) == 12 && got[HDR + 20 + 0x34 + 4] == 'N');
	pk_op(&k, FS_FINDNEXT); pk_u32(&k, 1); pk_u32(&k, 64); xfer(&k, 0, 0, 0);
	ok("FINDNEXT dirs only end", W(HDR + 12) == NEG(-6));
	pk_op(&k, FS_FINDCLOSE); pk_u32(&k, 1); xfer(&k, 0, 0, 0);
	pk_op(&k, FS_FINDFIRST); pk_path(&k, "Z:\\NVRAM\\NVD_DATA\\OTH*");
	pk_raw(&k, "\0", 1); pk_raw(&k, "\x01", 1); pk_u32(&k, 64); xfer(&k, 0, 0, 0);
	ok("FINDFIRST mask read-only", W(HDR + 12) == NEG(-6));
	pk_op(&k, FS_FINDFIRST); pk_path(&k, "Z:\\NVRAM\\NVD_DATA\\OTH?R");
	pk_raw(&k, "\0", 1); pk_raw(&k, "\0", 1); pk_u32(&k, 4); xfer(&k, 0, 0, 0);
	ok("FINDFIRST name cut at maxlen", W(HDR + 12) == 1 && got[HDR + 20 + 0xb] == 1 &&
	   got[HDR + 20 + 0xc] == 0 && W(HDR + 20 + 0x34) == 8 &&
	   !memcmp(got + HDR + 20 + 0x34 + 4, "O\0T\0H\0\0\0", 8));
	pk_op(&k, FS_CLOSEALL); xfer(&k, 0, 0, 0);
	EXPECT("CLOSEALL", NULL, 0, R(FS_CLOSEALL), 1, 4, 0);

	/* fragmented WRITE request, fragmented READ replies */
	for (i = 0; i < sizeof(pat); i++)
		pat[i] = (uint8_t)(i * 7 + 3);
	req1(&k, FS_OPEN, "Z:\\BIG"); pk_u32(&k, 0x20000); xfer(&k, 0, 0, 0);
	EXPECT("OPEN CREATE_ALWAYS", NULL, 0, R(FS_OPEN), 1, 4, 1);
	pk_op(&k, FS_WRITE); pk_u32(&k, 1); pk_raw(&k, pat, 0x1000); pk_u32(&k, 0x1000);
	ok("fragmented request sent as 2 fragments", k.n > FRAG_MAX && k.n - FRAG_MAX <= MTU);
	xfer(&k, 0x55, 1, 1);
	EXPECT("WRITE 0x1000 in fragments", NULL, 0, R(FS_WRITE), 2, 4, 0, 4, 0x1000);
	pk_op(&k, FS_WRITE); pk_u32(&k, 1); pk_raw(&k, pat + 0x1000, 0x1000); pk_u32(&k, 0x1000);
	xfer(&k, 0x55, 4, 1);
	EXPECT("WRITE second 0x1000", NULL, 0, R(FS_WRITE), 2, 4, 0, 4, 0x1000);
	{
		static const struct { uint32_t n; } b[] = { { 0xd68 }, { 0xd6c }, { 0x1ae8 }, { 0x2000 } };

		for (i = 0; i < sizeof(b) / sizeof(b[0]); i++) {
			uint32_t w[7] = { R(FS_READ), 3, 4, 0, 4, b[i].n, b[i].n };
			size_t total = HDR + 28 + b[i].n, last = (total - 20) % MTU ? (total - 20) % MTU + 20 : FRAG_MAX;
			int frames = (int)((total - 20 + MTU - 1) / MTU);

			pk_op(&k, FS_SEEK); pk_u32(&k, 1); pk_u32(&k, 0); pk_u32(&k, 0); xfer(&k, 0, 0, 0);
			pk_op(&k, FS_READ); pk_u32(&k, 1); pk_u32(&k, b[i].n);
			xfer(&k, 0x99, 2, 0);
			snprintf(path, sizeof(path), "READ 0x%x: %d frame(s), data", b[i].n, frames);
			ok(path, ncap == frames && capn[0] == (frames == 1 ? total : FRAG_MAX) &&
			   capn[ncap - 1] == (frames == 1 ? total : last) && expect(w, 7, pat, b[i].n));
		}
	}
	pk_op(&k, FS_CLOSE); pk_u32(&k, 1); xfer(&k, 0, 0, 0);

	/* dropped / rejected packets */
	pk_op(&k, FS_CLOSEALL); xfer(&k, 0, 5, 0);
	ok("slot 5 dropped, no reply", ncap == 0);
	pk_op(&k, FS_CLOSEALL); pk_hdr(&k, 0, 1, 0, 3); ncap = 0; fsd_rx(&F, k.b, k.n);
	ok("channel 3 dropped, no reply", ncap == 0);
	pk_op(&k, FS_OPEN); for (i = 0; i < 7; i++) pk_u32(&k, 0x100);
	xfer(&k, 0, 0, 0);
	EXPECT("argc 7 -> -2", NULL, 0, R(FS_OPEN), 1, 4, NEG(-2));
	pk_op(&k, FS_OPEN); pk_path(&k, "Z:\\x"); pk_raw(&k, "", 0); xfer(&k, 0, 0, 0);
	EXPECT("zero-length arg -> -2", NULL, 0, R(FS_OPEN), 1, 4, NEG(-2));
	pk_op(&k, FS_OPEN); pk_u32(&k, 0); put32(k.b + HDR + 8, 0xfffffff0); xfer(&k, 0, 0, 0);
	EXPECT("arg past the end -> -2", NULL, 0, R(FS_OPEN), 1, 4, NEG(-2));
	pk_op(&k, 0x1030); xfer(&k, 0, 0, 0);
	EXPECT("unknown op -> -2", NULL, 0, R(0x1030), 1, 4, NEG(-2));
	pk_op(&k, FS_OPEN); pk_path(&k, "Z:\\x"); pk_u32(&k, 0); xfer(&k, 0, 0, 0);
	ok("short open (CREATE missing) -> -9", W(HDR + 12) == NEG(-9));
	{	/* a continuation that overflows the slot is dropped */
		static uint8_t fr[FRAG_MAX];

		ncap = 0;
		pk_op(&k, FS_CLOSEALL); pk_hdr(&k, 0x80000000u, 1, 2, CH_FS_RX);
		fsd_rx(&F, k.b, k.n);
		memset(fr, 0, sizeof(fr));
		memcpy(fr, k.b, 20);
		put32(fr + 4, FRAG_MAX);
		for (i = 0; i < 6; i++)
			fsd_rx(&F, fr, FRAG_MAX);
		ok("slot overflow dropped, no reply", ncap == 0);
	}

	/* small ops */
	pk_op(&k, FS_GETDRIVE); pk_u32(&k, 4); pk_u32(&k, 1); pk_u32(&k, 0); xfer(&k, 0, 0, 0);
	EXPECT("GETDRIVE 4,1,0", NULL, 0, R(FS_GETDRIVE), 1, 4, 'Z');
	pk_op(&k, FS_GETDRIVE); pk_u32(&k, 8); pk_u32(&k, 1); pk_u32(&k, 0); xfer(&k, 0, 0, 0);
	EXPECT("GETDRIVE 8,1,0", NULL, 0, R(FS_GETDRIVE), 1, 4, NEG(-2));
	pk_op(&k, FS_GETDRIVE); pk_u32(&k, 4); pk_u32(&k, 0); pk_u32(&k, 0); xfer(&k, 0, 0, 0);
	EXPECT("GETDRIVE 4,0,0", NULL, 0, R(FS_GETDRIVE), 1, 4, NEG(-2));
	pk_op(&k, FS_LOCKFAT); xfer(&k, 0, 0, 0);
	EXPECT("LOCKFAT", NULL, 0, R(FS_LOCKFAT), 1, 4, 0);
	pk_op(&k, FS_UNLOCKALL); xfer(&k, 0, 0, 0);
	EXPECT("UNLOCKALL", NULL, 0, R(FS_UNLOCKALL), 1, 4, 1);
	pk_op(&k, FS_SETDISKFLAG); xfer(&k, 0, 0, 0);
	EXPECT("SETDISKFLAG", NULL, 0, R(FS_SETDISKFLAG), 1, 4, 0);
	pk_op(&k, FS_SHUTDOWN); xfer(&k, 0, 0, 0);
	EXPECT("SHUTDOWN argc 0", NULL, 0, R(FS_SHUTDOWN), 0);
	pk_op(&k, FS_GETDISKINFO); xfer(&k, 0, 0, 0);
	ok("GETDISKINFO", gotn == HDR + 8 + 8 + 4 + 0x54 && W(HDR + 12) == 0 && W(HDR + 16) == 0x54 &&
	   W(HDR + 20 + 0x30) == 512 && W(HDR + 20 + 0x40) == 512 && W(HDR + 20 + 0x34) >= 1);
	pk_op(&k, FS_GETCLUSTERSIZE); pk_u32(&k, 'Z'); xfer(&k, 0, 0, 0);
	ok("GETCLUSTERSIZE Z", (int32_t)W(HDR + 12) >= 512);
	pk_op(&k, FS_GETCLUSTERSIZE); pk_u32(&k, 'A'); xfer(&k, 0, 0, 0);
	EXPECT("GETCLUSTERSIZE A", NULL, 0, R(FS_GETCLUSTERSIZE), 1, 4, NEG(-4));
	pk_op(&k, FS_OTP_READ); pk_u32(&k, 0); pk_u32(&k, 0); pk_u32(&k, 8); xfer(&k, 0, 0, 0);
	EXPECT("OTP_READ refused", "\0\0\0\0\0\0\0\0", 8, R(FS_OTP_READ), 2, 4, NEG(-12), 8);
	pk_op(&k, FS_OTP_WRITE); pk_u32(&k, 0); xfer(&k, 0, 0, 0);
	EXPECT("OTP_WRITE refused", NULL, 0, R(FS_OTP_WRITE), 1, 4, NEG(-12));
	pk_op(&k, FS_OTP_QUERYLEN); pk_u32(&k, 0); xfer(&k, 0, 0, 0);
	EXPECT("OTP_QUERYLEN refused", NULL, 0, R(FS_OTP_QUERYLEN), 2, 4, NEG(-12), 4, 0);
	req1(&k, FS_RESTORE, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); xfer(&k, 0, 0, 0);
	EXPECT("RESTORE refused", NULL, 0, R(FS_RESTORE), 1, 4, NEG(-18));
	pk_op(&k, FS_BIN_REGION); xfer(&k, 0, 0, 0);
	EXPECT("BIN_REGION_ACCESS", NULL, 0, R(FS_BIN_REGION), 1, 4, NEG(-2));
	req1(&k, FS_OPENHINT, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); pk_u32(&k, 0x100); pk_raw(&k, "ABCDEFGH", 8);
	xfer(&k, 0, 0, 0);
	EXPECT("OPENHINT", "ABCDEFGH", 8, R(FS_OPENHINT), 2, 4, 1, 8);
	pk_op(&k, FS_CLOSEALL); xfer(&k, 0, 0, 0);

	/* CMPT */
	{
		uint8_t s[0x28] = { 0 };

		put32(s, 0x1f); put32(s + 12, 0x100); put32(s + 20, 2); put32(s + 32, 4);
		req1(&k, FS_CMPT_READ, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); pk_raw(&k, s, 0x28);
		xfer(&k, 0, 0, 0);
		EXPECT("CMPT_READ open+size+seek+read+close", "nthe", 4, R(FS_CMPT_READ), 4,
		       8, 0x1f, 0, 4, 17, 4, 4, 4);
		put32(s, 0x0f);
		req1(&k, FS_CMPT_READ, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); pk_raw(&k, s, 0x28);
		xfer(&k, 0, 0, 0);
		ok("CMPT_READ without close flag", W(HDR + 8) == 8 && W(HDR + 28) == 4);
		put32(s, 0x1e);
		req1(&k, FS_CMPT_READ, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); pk_raw(&k, s, 0x28);
		xfer(&k, 0, 0, 0);
		EXPECT("CMPT_READ without open flag", NULL, 0, R(FS_CMPT_READ), 4, 8, 0, NEG(-18), 4, 0, 4, 0, 0);
	}
	{
		uint8_t s[0x2c] = { 0 };

		put32(s, 0x31); put32(s + 12, 0x10000); put32(s + 28, 3); put32(s + 32, 0xffffffffu);
		req1(&k, FS_CMPT_WRITE, "Z:\\CMPTW"); pk_raw(&k, s, 0x2c); pk_raw(&k, "abc", 3);
		xfer(&k, 0, 0, 0);
		EXPECT("CMPT_WRITE open+write+close", NULL, 0, R(FS_CMPT_WRITE), 3, 8, 0x31, 0, 4, 1, 4, 3);
		snprintf(path, sizeof(path), "%s/nvdata/md/CMPTW", tmp);
		fp = fopen(path, "r");
		ok("CMPTW on disk", fp && fread(d, 1, 10, fp) == 3 && !memcmp(d, "abc", 3));
		if (fp)
			fclose(fp);
		put32(s, 0x30);
		req1(&k, FS_CMPT_WRITE, "Z:\\CMPTW"); pk_raw(&k, s, 0x2c); pk_raw(&k, "abc", 3);
		xfer(&k, 0, 0, 0);
		EXPECT("CMPT_WRITE no handle no open", NULL, 0, R(FS_CMPT_WRITE), 3, 8, 0, NEG(-2), 4, 0, 4, 0);
	}

	/* rename, move, count, folder size, xdelete */
	req1(&k, FS_RENAME, "Z:\\NVRAM\\NVD_DATA\\MT4A_002"); pk_path(&k, "Z:\\NVRAM\\NVD_DATA\\MT4A_00X");
	xfer(&k, 0, 0, 0);
	EXPECT("RENAME", NULL, 0, R(FS_RENAME), 1, 4, 0);
	req1(&k, FS_GETATTRIBUTES, "Z:\\NVRAM\\NVD_DATA\\MT4A_00X"); xfer(&k, 0, 0, 0);
	EXPECT("RENAME target exists", NULL, 0, R(FS_GETATTRIBUTES), 1, 4, 0);
	req1(&k, FS_RENAME, "Z:\\CP"); pk_path(&k, "X:\\CP"); xfer(&k, 0, 0, 0);
	EXPECT("RENAME across partitions", NULL, 0, R(FS_RENAME), 1, 4, NEG(-18));
	req1(&k, FS_RENAME, "Z:\\LNKF"); pk_path(&k, "Z:\\L2"); xfer(&k, 0, 0, 0);
	EXPECT("RENAME of a symlink refused", NULL, 0, R(FS_RENAME), 1, 4, NEG(-16));
	req1(&k, FS_MOVE, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); pk_path(&k, "Z:\\CP"); pk_u32(&k, 1);
	xfer(&k, 0, 0, 0);
	EXPECT("MOVE copy", NULL, 0, R(FS_MOVE), 1, 4, 0);
	snprintf(path, sizeof(path), "%s/nvdata/md/CP", tmp);
	fp = fopen(path, "r");
	ok("MOVE copy on disk", fp && fread(d, 1, 40, fp) == 17 && !memcmp(d, "synthetic-nv-0001", 17));
	if (fp)
		fclose(fp);
	req1(&k, FS_MOVE, "Z:\\NVRAM\\NVD_DATA\\MT4A_001"); pk_path(&k, "Z:\\CP"); pk_u32(&k, 0);
	xfer(&k, 0, 0, 0);
	EXPECT("MOVE flag 0", NULL, 0, R(FS_MOVE), 1, 4, NEG(-2));
	req1(&k, FS_MOVE, "Z:\\CP"); pk_path(&k, "Z:\\CP"); pk_u32(&k, 1);
	xfer(&k, 0, 0, 0);
	EXPECT("MOVE same path", NULL, 0, R(FS_MOVE), 1, 4, NEG(-2));
	req1(&k, FS_COUNT, "Z:\\NVRAM\\NVD_DATA"); pk_u32(&k, 4); xfer(&k, 0, 0, 0);
	EXPECT("COUNT files", NULL, 0, R(FS_COUNT), 1, 4, 3);
	req1(&k, FS_COUNT, "Z:\\CP"); pk_u32(&k, 4); xfer(&k, 0, 0, 0);
	EXPECT("COUNT on a file", NULL, 0, R(FS_COUNT), 1, 4, NEG(-2));
	req1(&k, FS_GETFOLDERSIZE, "Z:\\NVRAM\\NVD_DATA"); pk_u32(&k, 2); xfer(&k, 0, 0, 0);
	EXPECT("GETFOLDERSIZE clusters", NULL, 0, R(FS_GETFOLDERSIZE), 1, 4, 3);
	snprintf(d, sizeof(d), "mkdir -p %s/nvdata/md/XD/sub && echo a > %s/nvdata/md/XD/a && echo b > %s/nvdata/md/XD/sub/b",
		 tmp, tmp, tmp);
	if (system(d))
		bad++;
	req1(&k, FS_XDELETE, "Z:\\XD"); pk_u32(&k, 1); xfer(&k, 0, 0, 0);
	EXPECT("XDELETE bad flag", NULL, 0, R(FS_XDELETE), 1, 4, NEG(-2));
	req1(&k, FS_XDELETE, "Z:\\CP"); pk_u32(&k, 0x1c); xfer(&k, 0, 0, 0);
	EXPECT("XDELETE on a file", NULL, 0, R(FS_XDELETE), 1, 4, NEG(-2));
	req1(&k, FS_XDELETE, "Z:\\XD"); pk_u32(&k, 0x1c); xfer(&k, 0, 0, 0);
	EXPECT("XDELETE tree", NULL, 0, R(FS_XDELETE), 1, 4, 4);
	req1(&k, FS_GETATTRIBUTES, "Z:\\XD"); xfer(&k, 0, 0, 0);
	EXPECT("XDELETE tree gone", NULL, 0, R(FS_GETATTRIBUTES), 1, 4, NEG(-9));
	snprintf(path, sizeof(path), "%s/outside/secret", tmp);
	ok("outside untouched", !access(path, F_OK));

	/* handle exhaustion */
	for (i = 0; i < NHANDLE; i++) {
		req1(&k, FS_OPEN, "Z:\\CP"); pk_u32(&k, 0x100); xfer(&k, 0, 0, 0);
	}
	ok("128th handle", W(HDR + 12) == 128);
	xfer(&k, 0, 0, 0);
	EXPECT("129th open -> -5", NULL, 0, R(FS_OPEN), 1, 4, NEG(-5));
	pk_op(&k, FS_CLOSEALL); xfer(&k, 0, 0, 0);

	rm_rf(tmp);
	printf("RESULT selftest=%s bad=%d of %d\n", bad ? "FAIL" : "PASS", bad, cnt);
	return bad ? 1 : 0;
}

/* ------------------------------------------------------------ main */
static int dev_wr(void *ctx, const uint8_t *b, size_t n)
{
	int fd = *(int *)ctx, tries;
	ssize_t w = -1;

	for (tries = 0; tries < 100; tries++) {
		w = write(fd, b, n);
		if (w >= 0 || (errno != EINTR && errno != EAGAIN && errno != EBUSY))
			break;
		usleep(10000);
	}
	return (int)w;
}

static int root_is_safe(const char *r)
{
	static const char * const bad_prefix[] = { "/dev", "/mnt/vendor", "/vendor", "/proc", "/sys" };
	char real[PATH_MAX];
	size_t i, l;

	if (!realpath(r, real) || !strcmp(real, "/"))
		return 0;
	for (i = 0; i < sizeof(bad_prefix) / sizeof(bad_prefix[0]); i++) {
		l = strlen(bad_prefix[i]);
		if (!strncmp(real, bad_prefix[i], l) && (real[l] == '/' || !real[l]))
			return 0;
	}
	return 1;
}

int main(int argc, char **argv)
{
	static uint8_t pkt[SLOT];
	int i, fd, do_serve = -1;

	logf = stdout;
	snprintf(drive_dir['Z' - 'A'], 128, "nvdata/md");
	snprintf(drive_dir['X' - 'A'], 128, "protect1/md");
	snprintf(drive_dir['Y' - 'A'], 128, "protect2/md");
	snprintf(drive_dir['V' - 'A'], 128, "nvdata/md_cmn");
	snprintf(drive_dir['S' - 'A'], 128, "nvcfg");
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--trace")) do_serve = 0;
		else if (!strcmp(argv[i], "--serve")) do_serve = 1;
		else if (!strcmp(argv[i], "--selftest")) return selftest();
		else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
		else if (!strcmp(argv[i], "--dev") && i + 1 < argc) dev = argv[++i];
		else if (!strcmp(argv[i], "--map") && i + 1 < argc) {
			const char *m = argv[++i];

			if (!drive_known(m[0]) || m[1] != '=' || strstr(m, "..") || m[2] == '/' ||
			    strlen(m + 2) >= 128)
				return fprintf(stderr, "bad --map %s\n", m), 2;
			snprintf(drive_dir[m[0] - 'A'], 128, "%s", m + 2);
		} else
			return fprintf(stderr, "usage: mdfsd --trace|--serve|--selftest [--root DIR] [--map L=SUBDIR] [--dev PATH]\n"), 2;
	}
	if (do_serve < 0)
		return fprintf(stderr, "say --trace or --serve\n"), 2;
	if (do_serve && !root_is_safe(root))
		return fprintf(stderr, "root %s missing or not a copy directory\n", root), 1;
	fd = open(dev, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return fprintf(stderr, "open %s: %s\n", dev, strerror(errno)), 1;
	F.wr = dev_wr;
	F.ctx = &fd;
	F.serve = do_serve;
	lg("START mode=%s root=%s Z=%s X=%s Y=%s V=%s S=%s", do_serve ? "serve" : "trace", root,
	   drive_dir['Z' - 'A'], drive_dir['X' - 'A'], drive_dir['Y' - 'A'],
	   drive_dir['V' - 'A'], drive_dir['S' - 'A']);
	for (;;) {
		ssize_t n = read(fd, pkt, sizeof(pkt));

		if (n < 0) {
			if (errno == EINTR)
				continue;
			lg("read: %s", strerror(errno));
			return 1;
		}
		fsd_rx(&F, pkt, (size_t)n);
	}
}
