#!/usr/bin/env python3
# Parse a Novatek NT36xxx host-download firmware image the way the mainline
# driver (drivers/input/touchscreen/novatek-nvt-ts-spi.c) and the vendor driver
# (nt36xxx_fw_update.c nvt_bin_header_parser) do, and report whether every
# bounds check of the mainline upload path passes.
import struct, sys, hashlib

def u32(b, o): return struct.unpack_from('<I', b, o)[0]

def main(path):
    fw = open(path, 'rb').read()
    n = len(fw)
    print(f"file {path}\n size {n} (0x{n:x}) sha256 {hashlib.sha256(fw).hexdigest()}")
    ok = True
    ilm = dict(bin=u32(fw, 0), sram=u32(fw, 4), size=u32(fw, 8), crc=u32(fw, 0x18))
    dlm = dict(bin=u32(fw, 12), sram=u32(fw, 16), size=u32(fw, 20), crc=u32(fw, 0x1c))
    ov = fw[0x28]
    ov_en, ov_cnt = (ov >> 4) & 1, ov & 0xf
    print(f" ILM bin 0x{ilm['bin']:06x} sram 0x{ilm['sram']:06x} size 0x{ilm['size']:x} crc 0x{ilm['crc']:08x}")
    print(f" DLM bin 0x{dlm['bin']:06x} sram 0x{dlm['sram']:06x} size 0x{dlm['size']:x} crc 0x{dlm['crc']:08x}")
    print(f" overlay byte 0x{ov:02x}: enabled {ov_en} count {ov_cnt}")
    # vendor: version byte + inverse must be 0xff (FW_BIN_VER_OFFSET)
    for name, p in (('ILM', ilm), ('DLM', dlm)):
        end = p['bin'] + p['size'] + 1          # mainline uploads size + 1 bytes
        good = end <= n
        ok &= good
        print(f"  {name}: bin_addr + size + 1 = 0x{end:x} <= 0x{n:x}: {'ok' if good else 'FAIL'}")
        if p['size'] > 0xffff:
            print(f"  note: {name} size needs more than 16 bits (vendor hw_crc=1 writes 2 length bytes)")
    # mainline: info_count = DIV_ROUND_UP(ilm.bin_addr - 0x30, 16)
    info_count = -(-(ilm['bin'] - 0x30) // 16)
    # vendor: count 16-byte steps from 0x30 while pos < end (end = first u32 = ilm bin addr)
    print(f" info partitions: {info_count} (header end 0x{ilm['bin']:x})")
    def parts(off, cnt, label):
        nonlocal ok
        if off + cnt * 16 > n:
            ok = False
            print(f"  {label}: header table out of file: FAIL")
            return
        for i in range(cnt):
            sram, size, binaddr, crc = struct.unpack_from('<4I', fw, off + i * 16)
            end = binaddr + size + 1
            good = end <= n
            ok &= good
            kind = 'reserved (size 0, skipped)' if size == 0 else ''
            print(f"  {label}-{i}: sram 0x{sram:06x} size 0x{size:x} bin 0x{binaddr:06x} crc 0x{crc:08x} "
                  f"end 0x{end:x} {'ok' if good else 'FAIL'} {kind}")
    parts(0x30, info_count, 'info')
    if ov_en:
        parts(dlm['bin'], ov_cnt, 'overlay')
    # end flag as checked by the vendor (nvt_get_fw_need_write_size)
    for i in range(n // 4096, 0, -1):
        tag = fw[i * 4096 - 3:i * 4096]
        if tag in (b'NVT', b'MOD'):
            print(f" vendor end flag {tag.decode()} at sector {i} (need_write_size 0x{i*4096:x})")
            break
    else:
        print(" vendor end flag not found")
    print(" RESULT:", "all mainline bounds checks pass" if ok else "a mainline bounds check FAILS")
    return 0 if ok else 1

if __name__ == '__main__':
    rc = 0
    for p in sys.argv[1:]:
        rc |= main(p)
    sys.exit(rc)
