#!/usr/bin/env python3
"""Rebase a PE32 image: apply base relocations for a new ImageBase and write the copy.
usage: rebase.py in out 0xNEWBASE"""
import sys,struct
d=bytearray(open(sys.argv[1],'rb').read());new=int(sys.argv[3],0)
pe=struct.unpack_from('<I',d,0x3c)[0];opt=pe+24
n=struct.unpack_from('<H',d,pe+6)[0];so=struct.unpack_from('<H',d,pe+20)[0]
old=struct.unpack_from('<I',d,opt+28)[0];delta=(new-old)&0xffffffff
rva,sz=struct.unpack_from('<II',d,opt+96+5*8)
secs=[struct.unpack_from('<8sIIII',d,opt+so+40*i) for i in range(n)]
def off(r):
    for s in secs:
        if s[2]<=r<s[2]+max(s[1],s[3]): return r-s[2]+s[4]
cnt=0
if sz:
    o=off(rva);end=o+sz
    while o<end:
        page,bs=struct.unpack_from('<II',d,o)
        if bs<8:break
        for i in range((bs-8)//2):
            e=struct.unpack_from('<H',d,o+8+2*i)[0]
            if e>>12==3:
                f=off(page+(e&0xfff));v=struct.unpack_from('<I',d,f)[0]
                struct.pack_into('<I',d,f,(v+delta)&0xffffffff);cnt+=1
        o+=bs
struct.pack_into('<I',d,opt+28,new)
open(sys.argv[2],'wb').write(d);print('rebased',cnt,'relocs',hex(old),'->',hex(new))
