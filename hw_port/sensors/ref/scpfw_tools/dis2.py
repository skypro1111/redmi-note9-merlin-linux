# Thumb disassembler for the firmware part of scp1.img (needs capstone).
# usage: dis2.py fw.bin base(hex, run = file_off + base) file_start file_end
# The main firmware runs at base 0x800; the ICM driver overlay at base -0x4cf16.
import sys,struct,re
from capstone import *
fw=open(sys.argv[1],'rb').read(); BASE=int(sys.argv[2],16)
md=Cs(CS_ARCH_ARM,CS_MODE_THUMB|CS_MODE_MCLASS)
def cstr(a):
    for b in (BASE,0x800):
        o=a-b
        if 0<=o<len(fw):
            e=fw.find(b'\0',o)
            if 2<e-o<90:
                try:
                    s=fw[o:e].decode()
                    if all(31<ord(c)<127 or c in '\n\r\t' for c in s): return s
                except: pass
st,en=int(sys.argv[3],16),int(sys.argv[4],16)
o=st
while o<en:
    got=False
    for i in md.disasm(fw[o:o+4],o+BASE):
        got=True
        extra=''
        m=re.search(r'\[pc, #(-?0x[0-9a-f]+|-?\d+)\]',i.op_str)
        if m and i.mnemonic.startswith('ldr'):
            la=((i.address+4)&~3)+int(m.group(1),0); lo=la-BASE
            if 0<=lo<len(fw)-3:
                v=struct.unpack_from('<I',fw,lo)[0]; extra=' ; =%#x %s'%(v,repr(cstr(v)) if cstr(v) else '')
        print('%6x(f%6x): %-8s %s%s'%(i.address,o,i.mnemonic,i.op_str,extra))
        o+=i.size
        break
    if not got:
        print('%6x(f%6x): .short %#x'%(o+BASE,o,struct.unpack_from('<H',fw,o)[0])); o+=2
