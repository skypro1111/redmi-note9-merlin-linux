#!/usr/bin/python3
"""Test helper: builds a fake `super` image around a file-system image, with LP metadata written
from the field list of AOSP's metadata_format.h (independent of the parser's code path: this
writer packs field by field, the parser in scripts/vendor_extract.py unpacks rows).

  mk_fake_super.py OUT VENDOR_IMG [--split] [--v12] [--break-primary]

--split puts the vendor image into `super` as two extents in reversed physical order.
"""
import hashlib, struct, sys

out, vimg = sys.argv[1], sys.argv[2]
split, v12, brk = "--split" in sys.argv, "--v12" in sys.argv, "--break-primary" in sys.argv
vend = open(vimg, "rb").read()
assert len(vend) % 4096 == 0
MAXSZ, SLOTS = 65536, 2
first_sector = (4096 + 2 * 4096 + MAXSZ * SLOTS * 2) // 512
first_sector = (first_sector + 2047) // 2048 * 2048          # 1 MiB alignment like lpmake
SUPER = first_sector * 512 + len(vend) + (48 << 20)

# layout of the logical data: [system 8 MiB of 0x11][vendor part B][gap 4 MiB][vendor part A] ...
sys_sectors = (8 << 20) // 512
half = (len(vend) // 2) // 4096 * 4096 if split else len(vend)
posB = first_sector + sys_sectors                              # second half first on disk
posA = posB + (len(vend) - half) // 512 + (4 << 20) // 512
extents = [(sys_sectors, 0, first_sector, 0)]
if split:
    extents += [(half // 512, 0, posA, 0), ((len(vend) - half) // 512, 0, posB, 0)]
else:
    extents += [(len(vend) // 512, 0, posA, 0)]
parts = [(b"system", 1, 0, 1, 1), (b"vendor", 1, 1, len(extents) - 1, 1), (b"product", 1, len(extents), 0, 1)]
groups = [(b"default", 0, 0), (b"main", 0, SUPER - first_sector * 512)]
bdevs = [(first_sector, 1 << 20, 0, SUPER, b"super", 0)]

tables = b""
desc = []
def table(rows, fmt, size):
    global tables
    desc.append((len(tables), len(rows), size))
    for r in rows:
        b = struct.pack(fmt, *r)
        assert len(b) == size
        tables += b
table(parts, "<36sIIII", 52)
table(extents, "<QIQI", 24)
table(groups, "<36sIQ", 48)
table(bdevs, "<QIIQ36sI", 64)

hsize = 256 if v12 else 128
def header():
    h = struct.pack("<IHHI", 0x414C5030, 10, 2 if v12 else 0, hsize) + bytes(32)
    h += struct.pack("<I", len(tables)) + hashlib.sha256(tables).digest()
    for d in desc:
        h += struct.pack("<III", *d)
    h += bytes(hsize - len(h))
    return h[:12] + hashlib.sha256(h).digest() + h[44:]
meta = header() + tables
assert len(meta) <= MAXSZ

geo = struct.pack("<II", 0x616C4467, 52) + bytes(32) + struct.pack("<III", MAXSZ, SLOTS, 4096)
geo = geo[:8] + hashlib.sha256(geo).digest() + geo[40:]

img = bytearray(SUPER)
for off in (4096, 8192):
    img[off:off + len(geo)] = geo
base = 4096 + 2 * 4096
for slot in range(SLOTS * 2):                    # primaries, then backups
    img[base + slot * MAXSZ: base + slot * MAXSZ + len(meta)] = meta
if brk:
    img[base + 100] ^= 0xFF                      # damage primary slot 0
img[first_sector * 512: first_sector * 512 + (8 << 20)] = b"\x11" * (8 << 20)
if split:
    img[posA * 512: posA * 512 + half] = vend[:half]
    img[posB * 512: posB * 512 + len(vend) - half] = vend[half:]
else:
    img[posA * 512: posA * 512 + len(vend)] = vend
open(out, "wb").write(img)
print("fake super %s: %d bytes, vendor %d bytes in %d extent(s)" % (out, SUPER, len(vend), len(extents) - 1))
