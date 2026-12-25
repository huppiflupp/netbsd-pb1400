#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""aros-partition.py IMAGE AROSDISK START : makes an Apple partition of type AROS in the free area at sector START and copies AROSDISK (with its RDB) into it. Image files only."""
import sys,struct,os,stat
img,src,start=sys.argv[1],sys.argv[2],int(sys.argv[3]); assert stat.S_ISREG(os.stat(img).st_mode); n=os.path.getsize(src); assert n%512==0; n//=512
f=open(img,'r+b'); f.seek(512); m=bytearray(f.read(63*512)); c=struct.unpack_from('>I',m,4)[0]; E=[bytearray(m[i*512:i*512+512]) for i in range(c)]
assert all(e[:2]==b'PM' for e in E) and not any(m[c*512:c*512+512]) and c<62
i=[k for k,e in enumerate(E) if struct.unpack_from('>I',e,8)[0]==start and e[48:80].rstrip(b'\0')==b'Apple_Free']; assert len(i)==1 and i[0]==c-1,'the free area must be the last entry'
fr=E[-1]; g=struct.unpack_from('>I',fr,12)[0]; assert g>n
a=bytearray(fr); a[16:48]=b'AROS'.ljust(32,b'\0'); a[48:80]=b'AROS'.ljust(32,b'\0'); struct.pack_into('>I',a,12,n); struct.pack_into('>II',a,80,0,n)
struct.pack_into('>II',fr,8,start+n,g-n); struct.pack_into('>II',fr,80,0,g-n); E.insert(c-1,a)
for e in E: struct.pack_into('>I',e,4,c+1)
f.seek(start*512); s=open(src,'rb')
while (b:=s.read(1<<20)):
    if any(b): f.write(b)
    else: f.seek(len(b),1)
f.seek(512); f.write(b''.join(E)); f.close(); print('AROS',start,n)
