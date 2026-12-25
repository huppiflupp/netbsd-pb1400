#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""os2-partition.py IMAGE OS2AREA START : turns the free entry at sector START (same length) into a partition of type OS2 and copies OS2AREA into it. Image files only."""
import sys,struct,os,stat
img,src,start=sys.argv[1],sys.argv[2],int(sys.argv[3]); assert stat.S_ISREG(os.stat(img).st_mode); n=os.path.getsize(src)//512
f=open(img,'r+b'); f.seek(512); m=bytearray(f.read(63*512)); c=struct.unpack_from('>I',m,4)[0]; ok=0
for i in range(c):
    o=i*512; assert m[o:o+2]==b'PM'
    if struct.unpack_from('>II',m,o+8)==(start,n):
        assert m[o+48:o+80].rstrip(b'\0') in(b'Apple_Free',b'OS2'); m[o+16:o+48]=b'OS2-Warp'.ljust(32,b'\0'); m[o+48:o+80]=b'OS2'.ljust(32,b'\0'); ok+=1
assert ok==1; f.seek(start*512); s=open(src,'rb')
while (b:=s.read(1<<20)):
    if any(b): f.write(b)
    else: f.seek(len(b),1)
f.seek(512); f.write(m); f.close(); print('OS2',start,n)
