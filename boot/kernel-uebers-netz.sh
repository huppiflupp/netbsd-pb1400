#!/bin/sh
# Install a kernel over ssh directly into the boot file on the internal Mac disk (no Mac installer).
# Usage: rom-boot/kernel-uebers-netz.sh <kernel> [host]   (default host: $PB_HOST)
# Reads the location (offset, length) from stage1 in the boot blocks of dk0 (marker PBBM), checks that
# the new boot file fits into the HFS blocks already allocated, saves the old one to obj/kernel-varianten/,
# writes file + new length and compares checksums.  Only safe with kernels that have the pic_m2 level fix.
# WARNING: writes to the raw disk of the PowerBook.
set -e
K=$1; H=${2:-${PB_HOST:?set PB_HOST or pass the host}}; T=$(mktemp -d); HERE=$(cd "$(dirname "$0")" && pwd)
S="ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=40 root@$H"
python3 "$HERE/paket.py" "$K" "$T/package.bin" >/dev/null
$S 'dd if=/dev/rdk0 bs=512 count=3 2>/dev/null' > "$T/head.bin"
# catalog file (first extent) for the real allocation of the boot file (filPyLen)
read CS CN < <(python3 -c "import struct,sys; m=open(sys.argv[1],'rb').read()[1024:1536]; al,=struct.unpack('>I',m[20:24]); st,=struct.unpack('>H',m[28:30]); a,n=struct.unpack('>HH',m[0x96:0x9a]); print(st+a*al//512, n*al//512)" "$T/head.bin")
$S "dd if=/dev/rdk0 bs=512 skip=$CS count=$CN 2>/dev/null" > "$T/cat.bin"
python3 - "$T" <<'P'
import struct,sys
t=sys.argv[1]; b=bytearray(open(t+"/head.bin","rb").read())
assert b[:2]==b'LK' and b[1024:1026]==b'BD', "no HFS boot blocks on dk0"
m=b.find(b'PBBM',0,1024); ofs,ln=struct.unpack('>II',b[m-8:m]); al=struct.unpack('>I',b[1024+0x14:1024+0x18])[0]
p=open(t+"/package.bin","rb").read(); v,l1,l2=struct.unpack('>III',p[4:16]); st1=p[16:16+l1]; boot=p[16+l1:16+l1+l2]
k=st1.find(b'PBBM'); assert bytes(b[0x190:0x190+k-8])==st1[:k-8], "stage1 on disk differs: use the Mac installer first"
st=struct.unpack('>H',b[1024+28:1024+30])[0]; blk=(ofs//512-st)*512//al; cat=open(t+"/cat.bin","rb").read(); py=[]
for i in range(0,len(cat)-90,2):
    if cat[i]==2 and cat[i+1]==0 and struct.unpack('>H',cat[i+74:i+76])[0]==blk:
        py.append(struct.unpack('>I',cat[i+30:i+34])[0])
assert len(py)==1, f"boot file not found uniquely in the HFS catalog ({py})"
print(f"boot file: {len(boot)} bytes, allocated {py[0]} bytes")
assert len(boot)<=py[0], "new boot file does not fit the allocated blocks: Mac installer needed"
open(t+"/new.bin","wb").write(boot+b'\0'*((-len(boot))%512)); b[m-4:m]=struct.pack('>I',(len(boot)+511)//512*512); open(t+"/bb.bin","wb").write(bytes(b[:1024]))
# round the length to whole sectors like the installer: stage1 reads sectors, an odd length gives 'Load error'
sek=ofs//512; open(t+"/w","w").write(f"{sek} {ln} {(len(boot)+511)//512}\n")
P
read SEC OLDLEN N < "$T/w"; PRE=$(( (128 - SEC % 128) % 128 ))
$S "dd if=/dev/rdk0 bs=512 skip=$SEC count=$PRE 2>/dev/null; dd if=/dev/rdk0 bs=64k skip=$(( (SEC+PRE)/128 )) count=$(( ((OLDLEN+511)/512 - PRE + 127)/128 )) 2>/dev/null" | head -c $OLDLEN > "$HERE/../obj/kernel-varianten/startdatei-intern-$(date +%Y%m%d-%H%M).bin"
$S 'cat > /tmp/new-start.bin' < "$T/new.bin"; $S 'cat > /tmp/new-bb.bin' < "$T/bb.bin"
$S "dd if=/tmp/new-start.bin of=/dev/rdk0 bs=512 count=$PRE seek=$SEC 2>/dev/null; dd if=/tmp/new-start.bin bs=512 skip=$PRE 2>/dev/null | dd of=/dev/rdk0 ibs=512 obs=64k seek=$(( (SEC+PRE)/128 )) 2>/dev/null; sync
 dd if=/dev/rdk0 bs=512 count=$PRE skip=$SEC 2>/dev/null > /tmp/r1; dd if=/dev/rdk0 bs=64k skip=$(( (SEC+PRE)/128 )) count=$(( (N-PRE+127)/128 )) 2>/dev/null | head -c $(( (N-PRE)*512 )) > /tmp/r2
 a=\$(cat /tmp/r1 /tmp/r2 | sha256); b=\$(sha256 < /tmp/new-start.bin); [ \"\$a\" = \"\$b\" ] || { echo 'boot file written incorrectly!'; exit 1; }
 dd if=/tmp/new-bb.bin of=/dev/rdk0 bs=512 count=2 2>/dev/null; sync; [ \"\$(dd if=/dev/rdk0 bs=512 count=2 2>/dev/null | sha256)\" = \"\$(sha256 < /tmp/new-bb.bin)\" ] && echo 'kernel installed, checksums match.'"
rm -rf "$T"
