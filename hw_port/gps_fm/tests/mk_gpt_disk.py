#!/usr/bin/python3
"""Test helper: a disk image with a GPT and one partition NAME holding CONTENT at sector 2048.
  mk_gpt_disk.py OUT NAME CONTENT
"""
import struct, sys, uuid, zlib

out, name, content = sys.argv[1], sys.argv[2], open(sys.argv[3], "rb").read()
SEC = 512
nsec = (len(content) + SEC - 1) // SEC
total = 2048 + nsec + 2048
first, last = 2048, 2048 + nsec - 1
entry = (uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4").bytes_le + uuid.uuid4().bytes_le
         + struct.pack("<QQQ", first, last, 0) + name.encode("utf-16-le").ljust(72, b"\0"))
entries = entry + bytes(128 * 127)


def header(my_lba, other_lba, ent_lba):
    h = struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, my_lba, other_lba, 34, total - 34,
                    uuid.uuid4().bytes_le, ent_lba, 128, 128, zlib.crc32(entries))
    return h[:16] + struct.pack("<I", zlib.crc32(h)) + h[20:]


mbr = bytearray(SEC)
mbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF, 1, min(total - 1, 0xFFFFFFFF))
mbr[510:512] = b"\x55\xaa"
with open(out, "wb") as f:
    f.truncate(total * SEC)
    f.write(mbr)
    f.write(header(1, total - 1, 2).ljust(SEC, b"\0"))
    f.write(entries)
    f.seek(first * SEC)
    f.write(content)
    f.seek((total - 33) * SEC)
    f.write(entries)
    f.write(header(total - 1, 1, total - 33).ljust(SEC, b"\0"))
