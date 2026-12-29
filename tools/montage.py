#!/usr/bin/env python3
# usage: montage.py out.png in1.bmp in2.bmp ... : 3-column half-size contact sheet of 640x480 24-bit BMP dumps (via sips for the PNG)
import sys,struct,subprocess,os
out=sys.argv[1]; files=sys.argv[2:]
cols=3; W,H=320,240; rows=(len(files)+cols-1)//cols
img=bytearray(cols*W*rows*H*3)
def load(f):
    d=open(f,'rb').read(); w,h=struct.unpack_from('<ii',d,18); row=(w*3+3)&~3
    return w,h,d[54:],row
for k,f in enumerate(files):
    w,h,px,row=load(f); cx,cy=(k%cols)*W,(k//cols)*H
    for y in range(H):
        sy=h-1-(y*2)  # bmp is bottom-up
        for x in range(W):
            o=sy*row+(x*2)*3
            t=((cy+(H-1-y))*cols*W+cx+x)*3   # output also bottom-up
            img[t:t+3]=px[o:o+3]
Wt,Ht=cols*W,rows*H
hdr=b'BM'+struct.pack('<IHHIIiiHHIIiiII',54+len(img),0,0,54,40,Wt,Ht,1,24,0,len(img),2835,2835,0,0)
open(out+'.bmp','wb').write(hdr+img)
subprocess.run(['sips','-s','format','png',out+'.bmp','--out',out],capture_output=True); os.remove(out+'.bmp')
