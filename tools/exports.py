#!/usr/bin/env python3
"""List PE exports as 'RVA name ordinal' (stdout) for entries files / loader."""
import sys,struct
d=open(sys.argv[1],'rb').read()
pe=struct.unpack_from('<I',d,0x3c)[0];opt=pe+24
n=struct.unpack_from('<H',d,pe+6)[0];so=struct.unpack_from('<H',d,pe+20)[0]
base=struct.unpack_from('<I',d,opt+28)[0]
rva,sz=struct.unpack_from('<II',d,opt+96)
secs=[struct.unpack_from('<8sIIII',d,opt+so+40*i) for i in range(n)]
def off(r):
    for s in secs:
        if s[2]<=r<s[2]+max(s[1],s[3]): return r-s[2]+s[4]
if not sz: sys.exit()
e=off(rva)
(_,_,_,_,nm,ob,nf,nn,af,an,ao)=struct.unpack_from('<IIHHIIIIIII',d,e)
names={}
for i in range(nn):
    nrva=struct.unpack_from('<I',d,off(an)+4*i)[0];ordi=struct.unpack_from('<H',d,off(ao)+2*i)[0]
    names[ordi]=d[off(nrva):].split(b'\0')[0].decode()
for i in range(nf):
    f=struct.unpack_from('<I',d,off(af)+4*i)[0]
    if f: print('%08X'%(base+f),names.get(i,''),i+ob)
