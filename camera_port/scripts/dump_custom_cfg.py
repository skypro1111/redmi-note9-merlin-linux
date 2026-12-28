#!/usr/bin/env python3
"""Decode NSCamCustomSensor custom config table from libcameracustom.so (MTK HAL).
usage: python3 -I dump_custom_cfg.py libcameracustom.so 0x34a748
Entry layout (40 bytes, from disassembly of the accessor functions):
 +0 sensorIdx, +4 mclk, +8 mipi port, +12 facing, +16 bitOrder, +20 orientation,
 +24 viewAngleH, +28 viewAngleV, +32 padPclkInv
"""
import struct, sys
data = open(sys.argv[1], 'rb').read()
va = int(sys.argv[2], 16)
# ELF64 program headers: find PT_LOAD containing va
e_phoff, = struct.unpack_from('<Q', data, 0x20)
e_phentsize, e_phnum = struct.unpack_from('<HH', data, 0x36)
off = None
for i in range(e_phnum):
    p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
        struct.unpack_from('<IIQQQQQQ', data, e_phoff + i * e_phentsize)
    if p_type == 1 and p_vaddr <= va < p_vaddr + p_filesz:
        off = va - p_vaddr + p_offset
print('file offset', hex(off))
names = ['idx', 'mclk', 'port', 'facing', 'bitorder', 'orient', 'angleH', 'angleV', 'pclkInv', 'pad']
print(' '.join(f'{n:>8s}' for n in names))
for i in range(14):
    vals = struct.unpack_from('<10I', data, off + i * 40)
    print(' '.join(f'{v:8d}' for v in vals))
    if vals[0] == 13:
        break
