#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Report where GPS-core firmware images may sit in a libmnl.so that fwextract.py does not know.
(Added for the merlin port.) It only reports; it writes a file only with --write, and nothing
here loads anything into the chip.

usage: fwfind.py libmnl.so [--write DIR]

For every place where the 16-byte head of the known MT6755 image occurs it prints the file
offset, the ELF section, the symbol that covers it (if the library has one) with its size, the
distance to the next occurrence, and SHA-256 sums of the candidate lengths. Which image belongs
to the MT6631, and how long it is, has to be decided from this report and from the code that
references it; a guessed image must not be downloaded.
"""
import hashlib, re, struct, sys

from fwextract import HEAD, KNOWN
import fwimage


def elf_tables(d):
    """([(name, addr, offset, size)], [(value, size, name)]) for ELF32/64 little-endian."""
    if d[:4] != b"\x7fELF" or d[5] != 1:
        return [], []
    is64 = d[4] == 2
    if is64:
        shoff, = struct.unpack_from("<Q", d, 40)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 58)
    else:
        shoff, = struct.unpack_from("<I", d, 32)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 46)
    raw = []
    for i in range(shnum):
        o = shoff + i * shentsize
        if is64:
            name, typ, _, addr, off, size, link, _, _, entsize = struct.unpack_from("<IIQQQQIIQQ", d, o)
        else:
            name, typ, _, addr, off, size, link, _, _, entsize = struct.unpack_from("<IIIIIIIIII", d, o)
        raw.append((name, typ, addr, off, size, link, entsize))

    def cstr(base, n):
        e = d.index(b"\0", base + n)
        return d[base + n:e].decode("ascii", "replace")

    stro = raw[shstrndx][3] if shstrndx < len(raw) else 0
    secs = [(cstr(stro, r[0]), r[2], r[3], r[4]) for r in raw]
    syms = []
    for name, typ, addr, off, size, link, entsize in raw:
        if typ not in (2, 11) or not entsize or link >= len(raw):
            continue
        strs = raw[link][3]
        for k in range(size // entsize):
            o = off + k * entsize
            if is64:
                st_name, _, _, _, st_value, st_size = struct.unpack_from("<IBBHQQ", d, o)
            else:
                st_name, st_value, st_size = struct.unpack_from("<III", d, o)
            if st_size:
                syms.append((st_value, st_size, cstr(strs, st_name)))
    return secs, syms


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    path = sys.argv[1]
    wdir = sys.argv[sys.argv.index("--write") + 1] if "--write" in sys.argv else None
    d = open(path, "rb").read()
    secs, syms = elf_tables(d)
    print("%s: %d bytes, sha256 %s, %d sections, %d sized symbols" % (path, len(d), hashlib.sha256(d).hexdigest(), len(secs), len(syms)))
    offs = [m.start() for m in re.finditer(re.escape(HEAD), d)]
    print("16-byte head %s: %d occurrence(s)" % (HEAD.hex(), len(offs)))
    for n in (8, 4):
        print("  first %d bytes of it: %d occurrence(s)" % (n, len(re.findall(re.escape(HEAD[:n]), d))))
    for i, off in enumerate(offs):
        sec = next((s for s in secs if s[3] and s[2] <= off < s[2] + s[3] and s[0] != ".bss"), None)
        vaddr = sec[1] + off - sec[2] if sec else None
        sym = next((s for s in syms if vaddr is not None and s[0] <= vaddr < s[0] + s[1]), None)
        nxt = offs[i + 1] - off if i + 1 < len(offs) else None
        print("candidate %d: file offset %d (0x%x), section %s, vaddr %s" % (
            i, off, off, sec[0] if sec else "?", "0x%x" % vaddr if vaddr is not None else "?"))
        print("   symbol: %s" % ("%s, size %d, starts %d bytes before" % (sym[2], sym[1], vaddr - sym[0]) if sym else "none"))
        print("   distance to the next head: %s" % (nxt if nxt else "- (last one)"))
        lens = sorted({61440} | ({nxt} if nxt else set()) | ({sym[1] - (vaddr - sym[0])} if sym else set()))
        for ln in lens:
            img = d[off:off + ln]
            sha = hashlib.sha256(img).hexdigest()
            print("   %6d bytes: sha256 %s%s" % (ln, sha, "  = " + KNOWN[sha][1] if sha in KNOWN else ""))
            if wdir:
                out = "%s/cand%d_%d.bin" % (wdir, i, ln)
                open(out, "wb").write(img)
                print("          written to %s" % out)
        print("   bytes 16..47: %s" % d[off + 16:off + 48].hex(" "))
    # images with the 8-byte header (code size in words, start, exec, key) in front of the code:
    # the head search above misses the ones whose code differs in the first 16 bytes
    hdrs = []
    for m in re.finditer(rb"(?s)..\x00[\x74\x80]\x04[\x74\x80].\x00\xfb\x41", d):
        words, start, exe, key = struct.unpack_from("<4H", d, m.start())
        if words >= 0x1000 and exe == start + 4 and m.start() + 8 + words * 2 <= len(d):
            hdrs.append((m.start(), words, start, exe, key))
    print("images with a header (words, start, exec, key): %d" % len(hdrs))
    for off, words, start, exe, key in hdrs:
        code = d[off + 8:off + 8 + words * 2]
        sha = hashlib.sha256(code).hexdigest()
        print("   offset %d (0x%x): %d bytes of code, start 0x%04x, exec 0x%04x, key %d, sha256 %s%s" % (
            off, off, len(code), start, exe, key, sha, "  = " + fwimage.PROFILES[sha] if sha in fwimage.PROFILES else ""))
    k = fwimage.cut(d)
    if k:
        print("this library is known: its code selects %s at offset 0x%x, %d bytes" % (k[0]["desc"], k[0]["offset"], k[0]["length"]))
    names = sorted(set(m.decode() for m in re.findall(rb"MT[0-9]{4}[A-Z0-9_]{0,16}", d)))
    print("chip names in the library: %s" % (", ".join(names[:80]) or "none"))
    return 0 if offs or hdrs else 1


if __name__ == "__main__":
    sys.exit(main())
