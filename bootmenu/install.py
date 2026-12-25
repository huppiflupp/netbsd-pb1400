#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""install.py IMAGE [DEFAULT [SECONDS]] [KEY=KERNEL.elf ...] : graphical boot menu on a disk IMAGE that already has the PB1400 text menu.
DEFAULT is a key (6 = Windows NT). 4=, 5=, 6=, 7= put a new boot file (stage 2 + kernel) on the disk first. Then writes "PB1400 Menu"
(contiguous, invisible, locked) and stage 1. Existing boot files stay as they are. Works on image files only. Needs hfsutils and build/ (build.sh)."""
import sys,struct,subprocess,tempfile,pathlib,stat
B=pathlib.Path(__file__).resolve().parent/'build'; MAX=1024-0x190
NAME={'4':'PB1400 Rhapsody','5':'PB1400 AROS','6':'PB1400 Windows NT','7':'PB1400 OS2'}; MARK={'2':b'PBBM','3':b'PBBN','4':b'PBB4','6':b'PBB6'}
CODE={'1':0x12,'2':0x13,'3':0x14,'4':0x15,'5':0x17,'6':0x16,'7':0x1a}	# key code of the digit
U=struct.unpack_from
def partition(f):
    f.seek(512); n=U('>I',f.read(512),4)[0]; r=[]
    for i in range(1,n+1):
        f.seek(i*512); e=f.read(512); assert e[:2]==b'PM'
        if e[48:80].rstrip(b'\0')==b'Apple_HFS': r.append(U('>II',e,8)[0])
    assert len(r)==1,'exactly one HFS partition expected'; return r[0]
def extent(f,start,name):
    """(byte offset in the volume, length, contiguous bytes) of a file in the root directory"""
    f.seek(start*512+1024); m=f.read(512); assert m[:2]==b'BD'
    al,=U('>I',m,20); st,=U('>H',m,28); cat=b''
    for i in range(3):
        a,c=U('>HH',m,150+4*i); f.seek((start+st)*512+a*al); cat+=f.read(c*al)
    size=U('>I',m,146)[0]; assert len(cat)>=size,'catalog in more than 3 extents'
    ns,=U('>H',cat,32)
    no,=U('>I',cat,24)                                 # first leaf node; follow the chain, unused nodes hold old contents
    while no:
        nd=cat[no*ns:no*ns+ns]; no,=U('>I',nd,0); assert nd[8]==0xff
        for r in range(U('>H',nd,10)[0]):
            p,=U('>H',nd,ns-2*(r+1)); nl=nd[p+6]
            if U('>I',nd,p+2)[0]!=2 or nd[p+7:p+7+nl]!=name.encode(): continue
            d=p+1+nd[p]; d+=d&1
            if nd[d]!=2: continue
            a,c=U('>HH',nd,d+74); return st*512+a*al,U('>I',nd,d+26)[0],c*al
    return None
def h(img,*cmds):
    subprocess.run(['hmount',img],check=True,stdout=subprocess.DEVNULL)
    try:
        for must,c in cmds: subprocess.run(c,check=must,stdout=subprocess.DEVNULL,stderr=None if must else subprocess.DEVNULL)
    finally: subprocess.run(['humount'],check=True)
def store(img,f,start,name,data):
    """contiguous file; returns its position"""
    data+=bytes(-len(data)%512); n=':'+name; fill=[]
    with tempfile.TemporaryDirectory() as td:
        p=td+'/d'; open(p,'wb').write(data); h(img,(0,['hattrib','-l',n]),(0,['hdel',n]))
        for t in range(12):
            h(img,(1,['hcopy','-r',p,n])); e=extent(f,start,name)
            if e[2]>=len(data): break
            open(td+'/f','wb').write(bytes(e[2])); fill.append(f':PB1400 fill {t}'); h(img,(1,['hdel',n]),(1,['hcopy','-r',td+'/f',fill[-1]]))     # plug the hole and try again
        else: sys.exit('no contiguous space')
        h(img,(1,['hattrib','-t','boot','-c','PB14','+i','+l',n]),*[(1,['hdel',x]) for x in fill])
    o,l,_=extent(f,start,name); assert l==len(data); f.seek(start*512+o); assert f.read(l)==data,'file differs on disk'; return o,l
def menu(pos,default,secs):
    """the menu file: pos = {key: (offset, length)}"""
    m=bytearray((B/'menu.bin').read_bytes()); assert m[4:8]==b'PBMU'; keys=sorted(pos); struct.pack_into('>4h',m,24,keys.index(default),secs,len(keys),0)
    for i,k in enumerate(keys): struct.pack_into('>II4B',m,32+12*i,*pos[k],int(k),CODE[k],int(k),0)
    return bytes(m)
def main():
    img=sys.argv[1]; todo=dict(a.split('=',1) for a in sys.argv[2:] if '=' in a); rest=[a for a in sys.argv[2:] if '=' not in a]; default=(rest+['6'])[0]; secs=int((rest+['6','10'][len(rest):])[1]); assert set(todo)<=set(NAME)
    assert stat.S_ISREG(pathlib.Path(img).stat().st_mode),'image files only'
    s1=bytearray((B/'stage1.bin').read_bytes()); s2=(B/'stage2.bin').read_bytes(); assert len(s1)<=MAX and len(s2)==4096 and s2[0x800:0x804]==b'PB14'
    f=open(img,'r+b',buffering=0); start=partition(f); f.seek(start*512); bb=bytearray(f.read(1024)); assert bb[:2]==b'LK' and U('>h',bb,4)[0]==0x190-4,'no PB1400 boot menu'
    pos={'1':(0,0)}
    for k,m in MARK.items():
        i=bb.find(m,0x190)
        if i>0 and U('>II',bb,i-8)[1]: pos[k]=U('>II',bb,i-8)
    for k in '57':
        e=extent(f,start,NAME[k])
        if e: pos[k]=e[:2]
    for k,elf in todo.items():
        d=open(elf,'rb').read(); assert d[:4]==b'\x7fELF'; pos[k]=store(img,f,start,NAME[k],s2+d)
    pos['m']=store(img,f,start,'PB1400 Menu',menu(pos,default,secs))
    for k,m in {**MARK,'m':b'PBMG'}.items():
        j=s1.find(m); assert j>0
        if k in pos: struct.pack_into('>II',s1,j-8,*pos[k])
    bb[0x190:]=bytes(s1).ljust(MAX,b'\xda'); f.seek(start*512); f.write(bb); f.close(); print('stage 1: %d bytes;'%len(s1),', '.join(f'{k}: {o:#x}+{l}' for k,(o,l) in sorted(pos.items())))
if __name__=='__main__': main()
