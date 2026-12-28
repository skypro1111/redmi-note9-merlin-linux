#!/usr/bin/python3
"""Copies the GPS user-space files of the previous Android out of the phone's `super` partition.
For the phone (Debian, root). Read-only towards `super`: the partition is opened O_RDONLY, nothing
is mounted, no loop or device-mapper device is created.

  vendor_extract.py --list            parse the dynamic-partition table and print it (touches
                                      nothing else; run this first)
  vendor_extract.py                   list, then copy the GPS files of `vendor` to
                                      /root/gps_fm/vendor_files
  options: --super PATH   (default /dev/disk/by-partlabel/super)
           --image FILE   a file instead of the block device (tests, or a copy of super)
           --partition N  logical partition to read (default: vendor, vendor_a, vendor_b)
           --out DIR      (default /root/gps_fm/vendor_files)
           --work DIR     (default /root/gps_fm/work; needs room for the vendor image plus its
                          unpacked content; removed at the end unless --keep-work)

How it works
  1. The logical partitions of Android 10+ live inside `super`, described by the "LP" metadata
     (AOSP system/core/fs_mgr/liblp/include/liblp/metadata_format.h): geometry at byte 4096 (copy
     at 8192), metadata slots from byte 12288, backup copies after them. Every checksum (geometry,
     header, tables: SHA-256) is verified and the primary copy is compared with the backup.
  2. The extents of the chosen partition are copied into a plain image file in the work directory.
  3. That file is unpacked by a user-space tool: ext4 with `debugfs -R "rdump / DIR"` (e2fsprogs),
     EROFS with `fsck.erofs --extract=DIR` (erofs-utils; this kernel has no CONFIG_EROFS_FS).
     Neither mounts anything; both read the image file, not the partition.
  4. Files are picked by name (the ROM's paths may differ from stock), plus the shared libraries
     the GPS programs name in DT_NEEDED as far as they are in vendor.

Exit status: 0 done; 1 refused or failed; 3 a tool is missing (the message says which package);
4 unsupported file system (the image is kept).
"""
import argparse, hashlib, os, re, shutil, stat, struct, subprocess, sys

SECTOR = 512
GEOMETRY_MAGIC = 0x616C4467
HEADER_MAGIC = 0x414C5030
RESERVED = 4096
GEOMETRY_SIZE = 4096

# Names of the MediaTek GPS user space, from the published trees (hardware/mediatek gps/mnl:
# mnld, libmnl; agps: mtk_agpsd; lbs_hidl_service; GNSS HAL) and what stock ran on this phone
# (init.svc.mnld, agpsd, gnss_service, lbs_hidl_service).
NAME_RE = re.compile(r"mnl|gps|gnss|agps|(^|[^a-z])lbs|slp_conf|hotstill|geofence|^libDR\.so|"
                     r"(^|[^a-z])epo|supl|(^|[^a-z])flp", re.I)
RC_RE = re.compile(rb"mnld|gnss|agps|lbs_hidl|/dev/stpgps|/dev/gps")
MAX_FILE = 64 << 20
MAX_TOTAL = 400 << 20


def say(*a):
    print(*a, flush=True)


def die(msg, code=1):
    say("REFUSED/FAILED: " + msg)
    sys.exit(code)


# ---------------------------------------------------------------- the block device, read-only

def check_source(path, is_image):
    """Open the source read-only after making sure it is what we think it is."""
    real = os.path.realpath(path)
    st = os.stat(real)
    if is_image:
        if not stat.S_ISREG(st.st_mode):
            die("--image wants a regular file: %s" % real)
        return os.open(real, os.O_RDONLY), st.st_size, real
    if not stat.S_ISBLK(st.st_mode):
        die("%s is not a block device (use --image for a file)" % real)
    name = os.path.basename(real)
    sysdir = "/sys/class/block/" + name
    label = None
    try:
        for line in open(sysdir + "/uevent"):
            if line.startswith("PARTNAME="):
                label = line.strip().split("=", 1)[1]
    except OSError:
        pass
    if label != "super":
        die("%s has partition label %r, not 'super'" % (real, label))
    # nothing may have it (or a device built on top of it) mounted
    devs = {open(sysdir + "/dev").read().strip(): name}
    hold = sysdir + "/holders"
    if os.path.isdir(hold):
        for h in os.listdir(hold):
            try:
                devs[open("%s/%s/dev" % (hold, h)).read().strip()] = h
            except OSError:
                pass
        if os.listdir(hold):
            say("note: devices on top of super: %s" % " ".join(os.listdir(hold)))
    for line in open("/proc/self/mountinfo"):
        f = line.split()
        if f[2] in devs:
            die("%s is mounted at %s; this script only works on an unmounted super" % (devs[f[2]], f[4]))
    fd = os.open(real, os.O_RDONLY)
    size = os.lseek(fd, 0, os.SEEK_END)
    return fd, size, real


def pread(fd, off, n):
    out = b""
    while len(out) < n:
        b = os.pread(fd, n - len(out), off + len(out))
        if not b:
            break
        out += b
    return out


# ---------------------------------------------------------------- LP metadata

def parse_geometry(buf):
    magic, struct_size = struct.unpack_from("<II", buf, 0)
    if magic != GEOMETRY_MAGIC or not 52 <= struct_size <= GEOMETRY_SIZE:
        return None
    g = bytearray(buf[:struct_size])
    want = bytes(g[8:40])
    g[8:40] = bytes(32)
    if hashlib.sha256(g).digest() != want:
        return None
    max_size, slots, block = struct.unpack_from("<III", buf, 40)
    return {"metadata_max_size": max_size, "slot_count": slots, "logical_block_size": block}


def parse_metadata(fd, off, max_size):
    """One metadata copy at byte `off`. Returns (dict, raw bytes) or (None, reason)."""
    head = pread(fd, off, 256)
    if len(head) < 128:
        return None, "short read"
    magic, major, minor, hsize = struct.unpack_from("<IHHI", head, 0)
    if magic != HEADER_MAGIC:
        return None, "no header magic (0x%08x)" % magic
    if major != 10 or not 128 <= hsize <= 256:
        return None, "version %d.%d, header size %d: not understood" % (major, minor, hsize)
    h = bytearray(head[:hsize])
    want = bytes(h[12:44])
    h[12:44] = bytes(32)
    if hashlib.sha256(h).digest() != want:
        return None, "header checksum mismatch"
    tables_size = struct.unpack_from("<I", head, 44)[0]
    if hsize + tables_size > max_size:
        return None, "tables larger than the slot"
    tables = pread(fd, off + hsize, tables_size)
    if hashlib.sha256(tables).digest() != bytes(head[48:80]):
        return None, "tables checksum mismatch"
    desc = [struct.unpack_from("<III", head, 80 + 12 * i) for i in range(4)]
    for o, n, es in desc:
        if o + n * es > tables_size:
            return None, "table outside the tables area"

    def rows(i, fmt, minsize):
        o, n, es = desc[i]
        if n and es < minsize:
            raise ValueError("entry size %d < %d" % (es, minsize))
        return [struct.unpack_from(fmt, tables, o + k * es) for k in range(n)]

    def cstr(b):
        return b.split(b"\0", 1)[0].decode("ascii", "replace")

    try:
        parts = [{"name": cstr(r[0]), "attributes": r[1], "first_extent": r[2], "num_extents": r[3],
                  "group": r[4]} for r in rows(0, "<36sIIII", 52)]
        exts = [{"num_sectors": r[0], "type": r[1], "data": r[2], "source": r[3]}
                for r in rows(1, "<QIQI", 24)]
        groups = [{"name": cstr(r[0]), "flags": r[1], "max": r[2]} for r in rows(2, "<36sIQ", 48)]
        bdevs = [{"first_logical_sector": r[0], "alignment": r[1], "alignment_offset": r[2],
                  "size": r[3], "name": cstr(r[4]), "flags": r[5]} for r in rows(3, "<QIIQ36sI", 64)]
    except (ValueError, struct.error) as ex:
        return None, "tables: %s" % ex
    for p in parts:
        if p["first_extent"] + p["num_extents"] > len(exts):
            return None, "partition %s points outside the extent table" % p["name"]
    md = {"version": "%d.%d" % (major, minor), "partitions": parts, "extents": exts,
          "groups": groups, "block_devices": bdevs}
    return md, bytes(head[:hsize]) + tables


class Logical:
    """Byte reader over the extents of one logical partition."""

    def __init__(self, fd, exts, dev_size):
        self.fd, self.map, pos = fd, [], 0
        for e in exts:
            n = e["num_sectors"] * SECTOR
            if e["type"] == 0:
                if e["source"] != 0:
                    die("extent on block device %d: only a single-device super is handled" % e["source"])
                if e["data"] * SECTOR + n > dev_size:
                    die("extent ends beyond the device (sector %d + %d)" % (e["data"], e["num_sectors"]))
                self.map.append((pos, n, e["data"] * SECTOR))
            elif e["type"] == 1:
                self.map.append((pos, n, None))          # zero-filled
            else:
                die("extent target type %d not understood" % e["type"])
            pos += n
        self.size = pos

    def read(self, off, n):
        out = bytearray()
        for start, ln, phys in self.map:
            if off >= start + ln or off + n <= start:
                continue
            a = max(off, start)
            b = min(off + n, start + ln)
            out += bytes(b - a) if phys is None else pread(self.fd, phys + (a - start), b - a)
        return bytes(out)

    def fstype(self):
        if self.size < 4096:
            return "empty"
        b = self.read(0, 4096)
        if b[1080:1082] == b"\x53\xef":
            return "ext4"
        if b[1024:1028] == b"\xe2\xe1\xf5\xe0":
            return "erofs"
        if b[1024:1028] == b"\x10\x20\xf5\xf2":
            return "f2fs"
        if b[:4] == b"hsqs":
            return "squashfs"
        if b[:4] == b"\x3a\xff\x26\xed":
            return "android-sparse"
        return "unknown"


def read_lp(fd, dev_size, out_lines):
    def log(s):
        out_lines.append(s)
        say(s)

    geo = None
    for which, off in (("primary", RESERVED), ("backup", RESERVED + GEOMETRY_SIZE)):
        g = parse_geometry(pread(fd, off, GEOMETRY_SIZE))
        log("LP geometry (%s, byte %d): %s" % (which, off, "ok, " + str(g) if g else "INVALID"))
        geo = geo or g
    if not geo:
        die("no valid LP geometry: this is not an Android super partition (or it was overwritten)")
    ms, slots = geo["metadata_max_size"], geo["slot_count"]
    base = RESERVED + 2 * GEOMETRY_SIZE
    chosen = None
    for slot in range(slots):
        p, praw = parse_metadata(fd, base + slot * ms, ms)
        b, braw = parse_metadata(fd, base + (slots + slot) * ms, ms)
        same = "identical" if p and b and praw == braw else "DIFFERENT" if p and b else "-"
        log("LP metadata slot %d: primary %s, backup %s, primary vs backup: %s" % (
            slot, "ok v" + p["version"] if p else "INVALID (%s)" % praw,
            "ok v" + b["version"] if b else "INVALID (%s)" % braw, same))
        if chosen is None and (p or b):
            chosen = (slot, p or b)
    if not chosen:
        die("no metadata slot with valid checksums")
    slot, md = chosen
    log("using slot %d" % slot)
    for d in md["block_devices"]:
        log("block device '%s': size %d bytes (this device: %d), first logical sector %d" % (
            d["name"], d["size"], dev_size, d["first_logical_sector"]))
    if len(md["block_devices"]) != 1:
        die("%d block devices in the table: only a single-device super is handled" % len(md["block_devices"]))
    log("%-18s %-6s %-14s %13s  %-8s extents (first sector + sectors)" % ("partition", "attr", "group", "bytes", "content"))
    for p in md["partitions"]:
        ex = md["extents"][p["first_extent"]:p["first_extent"] + p["num_extents"]]
        p["reader"] = Logical(fd, ex, dev_size)
        p["fstype"] = p["reader"].fstype()
        grp = md["groups"][p["group"]]["name"] if p["group"] < len(md["groups"]) else "?"
        log("%-18s 0x%-4x %-14s %13d  %-8s %s" % (
            p["name"], p["attributes"], grp, p["reader"].size, p["fstype"],
            " ".join("%s%d+%d" % ("" if e["type"] == 0 else "zero:", e["data"], e["num_sectors"]) for e in ex) or "-"))
    return md


# ---------------------------------------------------------------- unpacking the image

def need_tool(name, pkg):
    p = shutil.which(name) or next((d + "/" + name for d in ("/usr/sbin", "/sbin") if os.path.exists(d + "/" + name)), None)
    if not p:
        say("MISSING TOOL: %s. Install it and run again:  apt-get install %s" % (name, pkg))
        sys.exit(3)
    return p


def unpack(img, fstype, root):
    os.makedirs(root, exist_ok=True)
    if fstype == "ext4":
        tool = need_tool("debugfs", "e2fsprogs")
        # debugfs opens the image read-only unless -w is given
        r = subprocess.run([tool, "-R", "rdump / %s" % root, img], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    elif fstype == "erofs":
        tool = need_tool("fsck.erofs", "erofs-utils")
        r = subprocess.run([tool, "--extract=%s" % root, "--overwrite", "--no-preserve", img], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        if r.returncode and "unrecognized option" in r.stdout:
            r = subprocess.run([tool, "--extract=%s" % root, img], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    else:
        say("UNSUPPORTED: the partition holds '%s'. The image is kept: %s" % (fstype, img))
        sys.exit(4)
    tail = [l for l in r.stdout.splitlines() if l.strip()][-6:]
    say("%s exit %d%s" % (os.path.basename(tool), r.returncode, "".join("\n   | " + l[:160] for l in tail)))
    n = sum(len(f) for _, _, f in os.walk(root))
    if n == 0:
        die("%s unpacked nothing from %s (image kept)" % (os.path.basename(tool), img))
    return n


# ---------------------------------------------------------------- choosing the files

def elf_needed(path):
    """(elf class 32/64, [DT_NEEDED names]) or None if not a dynamic ELF file."""
    try:
        with open(path, "rb") as f:
            d = f.read()
    except OSError:
        return None
    if len(d) < 64 or d[:4] != b"\x7fELF" or d[5] != 1:
        return None
    is64 = d[4] == 2
    try:
        if is64:
            phoff, = struct.unpack_from("<Q", d, 32)
            phentsize, phnum = struct.unpack_from("<HH", d, 54)
        else:
            phoff, = struct.unpack_from("<I", d, 28)
            phentsize, phnum = struct.unpack_from("<HH", d, 42)
        loads, dyn = [], None
        for i in range(phnum):
            o = phoff + i * phentsize
            if is64:
                ptype, _, off, vaddr, _, filesz = struct.unpack_from("<IIQQQQ", d, o)
            else:
                ptype, off, vaddr, _, filesz = struct.unpack_from("<IIIII", d, o)
            if ptype == 1:
                loads.append((vaddr, off, filesz))
            elif ptype == 2:
                dyn = (off, filesz)
        if not dyn:
            return None

        def v2o(v):
            for vaddr, off, filesz in loads:
                if vaddr <= v < vaddr + filesz:
                    return off + v - vaddr
            return None

        ent = 16 if is64 else 8
        needed, strtab = [], None
        for o in range(dyn[0], dyn[0] + dyn[1], ent):
            tag, val = struct.unpack_from("<qQ" if is64 else "<iI", d, o)
            if tag == 0:
                break
            if tag == 1:
                needed.append(val)
            elif tag == 5:
                strtab = v2o(val)
        if strtab is None:
            return None
        return (64 if is64 else 32), [d[strtab + n:d.index(b"\0", strtab + n)].decode("ascii", "replace") for n in needed]
    except (struct.error, ValueError, IndexError):
        return None


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def inside(root, rel, target):
    """Resolve a symlink target found at root/rel inside the unpacked tree; None if it leaves it."""
    for _ in range(8):
        if target.startswith("/vendor/"):
            cand = os.path.normpath(os.path.join(root, target[len("/vendor/"):]))
        elif target.startswith("/"):
            return None
        else:
            cand = os.path.normpath(os.path.join(root, os.path.dirname(rel), target))
        if not (cand + "/").startswith(root.rstrip("/") + "/"):
            return None
        if os.path.islink(cand):
            rel, target = os.path.relpath(cand, root), os.readlink(cand)
            continue
        return cand if os.path.isfile(cand) else None
    return None


def select(root, out):
    listing, chosen = [], {}          # chosen: rel -> reason

    def pick(rel, why):
        chosen.setdefault(rel, why)

    libs = {32: {}, 64: {}}           # soname -> rel, per ELF class (by directory)
    for dp, dns, fns in os.walk(root):
        dns.sort()
        for fn in sorted(fns):
            full = os.path.join(dp, fn)
            rel = os.path.relpath(full, root)
            st = os.lstat(full)
            if stat.S_ISLNK(st.st_mode):
                listing.append("l %10d %s -> %s" % (0, rel, os.readlink(full)))
            elif stat.S_ISREG(st.st_mode):
                listing.append("f %10d %s" % (st.st_size, rel))
            else:
                listing.append("? %10d %s" % (0, rel))
                continue
            top = rel.split("/", 1)[0]
            if re.search(r"\.so(\.\d+)*$", fn) and top in ("lib", "lib64"):
                libs[64 if top == "lib64" else 32].setdefault(fn, rel)
            parts = rel.lower().split("/")
            if NAME_RE.search(fn) or any(NAME_RE.search(d) for d in parts[:-1]):
                pick(rel, "name")
            elif rel in ("build.prop", "etc/build.prop", "default.prop", "etc/fstab.mt6768", "etc/vintf/manifest.xml"):
                pick(rel, "build information")
            elif fn.endswith(".rc") and stat.S_ISREG(st.st_mode) and st.st_size < (1 << 20):
                try:
                    if RC_RE.search(open(full, "rb").read()):
                        pick(rel, "init script that names a GPS service")
                except OSError:
                    pass
    # shared libraries the GPS programs ask for, as far as vendor has them
    needed_txt, todo, seen = [], sorted(chosen), set()
    while todo:
        rel = todo.pop(0)
        if rel in seen:
            continue
        seen.add(rel)
        full = os.path.join(root, rel)
        if os.path.islink(full):
            full = inside(root, rel, os.readlink(full))
            if not full:
                continue
        info = elf_needed(full)
        if not info:
            continue
        cls, names = info
        res = []
        for n in names:
            hit = libs[cls].get(n)
            if hit:
                res.append(n)
                if hit not in chosen:
                    pick(hit, "DT_NEEDED of " + rel)
                    todo.append(hit)
            else:
                res.append(n + " (not in vendor)")
        needed_txt.append("%s [ELF%d]: %s" % (rel, cls, ", ".join(res) or "-"))
    # copy
    manifest, total, skipped = [], 0, []
    for rel in sorted(chosen):
        src = os.path.join(root, rel)
        note = ""
        if os.path.islink(src):
            tgt = os.readlink(src)
            real = inside(root, rel, tgt)
            note = "  (symlink to %s%s)" % (tgt, "" if real else ", target not in vendor")
            if not real:
                manifest.append({"sha": "-", "size": 0, "rel": rel, "why": chosen[rel] + note})
                continue
            src = real
        size = os.path.getsize(src)
        if size > MAX_FILE or total + size > MAX_TOTAL:
            skipped.append("%s (%d bytes)" % (rel, size))
            continue
        dst = os.path.join(out, "vendor", rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        os.chmod(dst, 0o644)
        total += size
        manifest.append({"sha": sha256(dst), "size": size, "rel": rel, "why": chosen[rel] + note})
    open(os.path.join(out, "MANIFEST.txt"), "w").write(
        "".join("%-64s %10d %s  [%s]\n" % (m["sha"], m["size"], m["rel"], m["why"]) for m in manifest))
    open(os.path.join(out, "needed.txt"), "w").write("\n".join(needed_txt) + "\n")
    open(os.path.join(out, "vendor_filelist.txt"), "w").write("\n".join(listing) + "\n")
    return manifest, needed_txt, skipped, total, len(listing)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--super", default="/dev/disk/by-partlabel/super")
    ap.add_argument("--image")
    ap.add_argument("--partition")
    ap.add_argument("--out", default="/root/gps_fm/vendor_files")
    ap.add_argument("--work", default="/root/gps_fm/work")
    ap.add_argument("--keep-work", action="store_true")
    a = ap.parse_args()

    fd, dev_size, real = check_source(a.image or a.super, bool(a.image))
    say("source: %s, %d bytes, opened read-only; this script mounts nothing" % (real, dev_size))
    lines = []
    md = read_lp(fd, dev_size, lines)
    if a.list:
        say("RESULT: list only, nothing copied")
        return 0

    names = [a.partition] if a.partition else ["vendor", "vendor_a", "vendor_b"]
    part = next((p for n in names for p in md["partitions"] if p["name"] == n and p["reader"].size), None)
    if not part:
        die("no logical partition named %s with a size" % " / ".join(names))
    rd, fst = part["reader"], part["fstype"]
    say("reading '%s': %d bytes, %s" % (part["name"], rd.size, fst))
    if fst in ("empty", "unknown", "android-sparse"):
        die("no file system signature at the start of '%s' (%s): the extent table and the partition "
            "content do not agree; nothing copied" % (part["name"], fst))

    # the unpack tool is looked for before anything is copied
    if fst == "ext4":
        need_tool("debugfs", "e2fsprogs")
    elif fst == "erofs":
        need_tool("fsck.erofs", "erofs-utils")

    out, work = os.path.abspath(a.out), os.path.abspath(a.work)
    for d in (out, work):
        os.makedirs(d, exist_ok=True)
    free = shutil.disk_usage(work).free
    want = rd.size * (2 if fst == "ext4" else 5) + (256 << 20)
    if free < want:
        die("%s has %d MiB free, %d MiB wanted (image + unpacked files)" % (work, free >> 20, want >> 20))
    open(os.path.join(out, "lp_layout.txt"), "w").write("\n".join(lines) + "\n")

    img = os.path.join(work, part["name"] + ".img")
    h, pos = hashlib.sha256(), 0
    with open(img, "wb") as f:
        while pos < rd.size:
            b = rd.read(pos, min(8 << 20, rd.size - pos))
            if not b:
                die("short read from super at logical byte %d" % pos)
            f.write(b)
            h.update(b)
            pos += len(b)
    os.close(fd)
    say("image: %s, %d bytes, sha256 %s" % (img, pos, h.hexdigest()))

    root = os.path.join(work, part["name"] + "_root")
    if os.path.lexists(root):
        shutil.rmtree(root)
    n = unpack(img, fst, root)
    say("unpacked %d files into %s" % (n, root))

    manifest, needed, skipped, total, nlist = select(root, out)
    props = {}
    for cand in ("build.prop", "etc/build.prop"):
        p = os.path.join(root, cand)
        if os.path.isfile(p):
            shutil.copyfile(p, os.path.join(out, "vendor_build.prop"))
            for line in open(p, errors="replace"):
                if line.startswith(("ro.vendor.build.fingerprint=", "ro.vendor.build.date=", "ro.vendor.build.version.sdk=")):
                    k, v = line.strip().split("=", 1)
                    props[k] = v
            break
    for k in sorted(props):
        say("%s = %s" % (k, props[k]))
    if not props:
        say("no vendor build.prop found")

    say("--- copied to %s/vendor (%d files, %d bytes); full list of vendor (%d entries) in vendor_filelist.txt" % (out, len(manifest), total, nlist))
    for m in manifest:
        say("   %10d %s  [%s]" % (m["size"], m["rel"], m["why"]))
    say("--- libraries asked for (needed.txt):")
    for l in needed:
        say("   " + l)
    for s in skipped:
        say("skipped (too large): " + s)

    if not a.keep_work:
        shutil.rmtree(root, ignore_errors=True)
        os.unlink(img)
        try:
            os.rmdir(work)
        except OSError:
            pass
        say("work files removed")
    else:
        say("work files kept: %s" % work)
    base = [os.path.basename(m["rel"]) for m in manifest if m["sha"] != "-"]
    have_mnld = "mnld" in base
    have_lib = any(re.match(r"libmnl.*\.so$", b) for b in base)
    say("RESULT: mnld %s, libmnl %s, %d files in %s" % (
        "found" if have_mnld else "NOT FOUND", "found" if have_lib else "NOT FOUND", len(manifest), out))
    return 0 if (have_mnld or have_lib) else 1


if __name__ == "__main__":
    sys.exit(main())
