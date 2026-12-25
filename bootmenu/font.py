#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""font.py : Open Sans as small bitmaps with 16 grey levels -> build/font1.bin (text), build/font2.bin (labels); hex digits for stage 2 -> build/hex.bin (16 x 12 bytes, 1 bit per pixel)
font: height (1 byte), 0, 95 widths, 0, 95 offsets (4 bytes each), pixels 0..15"""
from PIL import Image, ImageDraw, ImageFont
import struct, pathlib, os
MONO=os.environ.get('MONO_FONT','/usr/share/fonts/nerd-fonts/JetBrainsMono/JetBrainsMonoNLNerdFont-Regular.ttf')   # any 8x12 monospaced font
B=pathlib.Path(__file__).resolve().parent/'build'; B.mkdir(exist_ok=True)
def font(name,size,out):
    f=ImageFont.truetype(f'/usr/share/fonts/open-sans/OpenSans-{name}.ttf',size); a,d=f.getmetrics(); h=a+d; w=[];o=[];p=b''
    for c in range(32,127):
        n=round(f.getlength(chr(c))); im=Image.new('L',(n,h)); ImageDraw.Draw(im).text((0,0),chr(c),font=f,fill=255); w.append(n); o.append(len(p)); p+=bytes(v>>4 for v in im.tobytes())
    r=bytes([h,0])+bytes(w)+b'\0'; r+=struct.pack('>95I',*[x+len(r)+380 for x in o])+p; (B/out).write_bytes(r+bytes(-len(r)%4)); print(out,h,len(r))
font('Semibold',17,'font1.bin'); font('Regular',12,'font2.bin')
f=ImageFont.truetype(MONO,12); r=b''
for c in '0123456789ABCDEF':
    im=Image.new('1',(8,12)); d=ImageDraw.Draw(im); d.fontmode='1'; d.text((0,-1),c,font=f,fill=1); r+=im.tobytes()
assert len(r)==192; (B/'hex.bin').write_bytes(r)
