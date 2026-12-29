#!/usr/bin/env python3
# usage: dis.py <pe> <start va> <len> : capstone disassembly with import names (for reading the original code)
import sys,pefile
from capstone import *
p=pefile.PE(sys.argv[1]); base=p.OPTIONAL_HEADER.ImageBase
va=int(sys.argv[2],16); n=int(sys.argv[3],16)
iat={}
for e in getattr(p,'DIRECTORY_ENTRY_IMPORT',[]):
    for i in e.imports: iat[i.address]=e.dll.decode()+'!'+((i.name or b'#%d'%i.ordinal).decode())
for i in Cs(CS_ARCH_X86,CS_MODE_32).disasm(p.get_data(va-base,n),va):
    op=i.op_str
    if '[0x' in op:
        try:
            a=int(op.split('[0x')[1].split(']')[0],16)
            if a in iat: op+='   ; '+iat[a]
        except Exception: pass
    print(f"{i.address:x} {i.mnemonic} {op}")
