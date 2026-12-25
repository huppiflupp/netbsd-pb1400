#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""gfx.py : draws title and pictograms (own drawings, no logos) -> build/gfx.bin (one 256-colour table + 8-bit images) and build/preview.png
gfx.bin: magic 'GFX1', count, 256 x RGB(3 bytes), then per image: width, height (2 bytes each), pixels. A 96x84 picture private/KEY.png replaces the drawing (for your own machine; keep trademarked logos out of the repository). Image 0 is the title, then the tiles in the order of TILES."""
from PIL import Image, ImageDraw, ImageFont
import struct, math, pathlib
B=pathlib.Path(__file__).resolve().parent/'build'; B.mkdir(exist_ok=True)
BG=(0,0,51); TW,TH=108,128; S=6
F='/usr/share/fonts/open-sans/OpenSans-%s.ttf'
def font(w,s): return ImageFont.truetype(F%w,s)
def canvas(w,h): return Image.new('RGB',(w*S,h*S),BG)
def fit(d): return lambda *a:[x*S for x in a]
def mac(d,q):
    d.rounded_rectangle(q(20,4,76,74),4*S,fill=(222,214,194),outline=(120,112,96),width=S); d.rounded_rectangle(q(27,11,69,45),3*S,fill=(60,70,92))
    d.rectangle(q(29,13,67,43),fill=(150,190,230)); d.ellipse(q(38,20,42,26),fill=BG); d.ellipse(q(54,20,58,26),fill=BG); d.arc(q(37,20,59,38),25,155,fill=BG,width=2*S)
    d.rectangle(q(48,55,68,57),fill=(90,84,72)); d.rectangle(q(24,74,72,80),fill=(196,188,168),outline=(120,112,96),width=S)
def bsd(d,q):
    d.line(q(24,6,40,80),fill=(230,230,236),width=4*S)
    p=[(26+x, 8+x*0.02+4*math.sin(x/9)) for x in range(0,55)]; r=[(35+x,46+4*math.sin(x/9)) for x in range(48,-1,-1)]
    d.polygon([(a*S,b*S) for a,b in p+r],fill=(242,126,30)); d.line([(a*S,(b+8)*S) for a,b in [(29+x,16+4*math.sin(x/9)) for x in range(0,52)]],fill=(255,176,90),width=3*S)
def be(d,q):
    d.ellipse(q(8,20,58,70),fill=(40,96,216)); d.ellipse(q(20,32,46,58),fill=BG); d.ellipse(q(44,14,88,58),fill=(222,48,52)); d.ellipse(q(55,25,77,47),fill=BG); d.ellipse(q(28,40,38,50),fill=(140,180,255)); d.ellipse(q(61,31,71,41),fill=(255,160,150))
def rhap(d,q):
    for i in range(32): c=i/31; d.ellipse(q(12+i*.55,6+i*.45,84-i*.75,78-i*.85),fill=(int(40+110*c),int(70+120*c),int(150+95*c)))
    w=(255,255,255); d.ellipse(q(30,54,42,63),fill=w); d.ellipse(q(54,48,66,57),fill=w); d.line(q(41,58,41,28),fill=w,width=3*S); d.line(q(65,52,65,22),fill=w,width=3*S); d.polygon(q(39.5,28,66.5,21,66.5,29,39.5,36),fill=w)
def nt(d,q):
    d.rectangle(q(12,10,84,76),fill=(192,192,192),outline=(240,240,240),width=S); d.rectangle(q(15,13,81,23),fill=(0,0,128)); d.rectangle(q(72,15,79,21),fill=(192,192,192))
    for i,c in enumerate(((216,60,48),(70,168,72),(60,104,208),(236,196,56))): x,y=20+(i%2)*30,28+(i//2)*23; d.rectangle(q(x,y,x+26,y+19),fill=c)
def aros(d,q):
    R=36; im=d._image
    for y in range(-R*S,R*S):
        for x in range(-R*S,R*S):
            u,v=x/(R*S),y/(R*S); r=u*u+v*v
            if r>=1: continue
            a=.3; X=u*math.cos(a)+v*math.sin(a); Y=-u*math.sin(a)+v*math.cos(a); z=math.sqrt(1-r); k=(int(math.floor(math.atan2(X,z)/(math.pi/8)))+int(math.floor(math.asin(Y)/(math.pi/8))))&1
            s=.55+.45*max(0,z*.8-u*.3-v*.4); im.putpixel((48*S+x,42*S+y),tuple(int(c*s) for c in ((225,40,40) if k else (245,245,245))))
def os2(d,q):
    d.rounded_rectangle(q(10,12,86,74),8*S,fill=(24,84,168),outline=(150,196,240),width=2*S); d.text((48*S,43*S),'OS/2',font=font('Bold',26*S),fill=(255,255,255),anchor='mm')
TILES=[('Mac OS',mac,'1'),('NetBSD',bsd,'2'),('BeOS',be,'3'),('Rhapsody',rhap,'4'),('AROS',aros,'5'),('Windows NT',nt,'6'),('OS/2 Warp',os2,'7')]
def tile(name,fn,key):
    im=canvas(TW,TH); o=canvas(96,84); d=ImageDraw.Draw(o); own=B.parent/'private'/(key+'.png')
    if not own.exists(): fn(d,fit(d)); im.paste(o,(6*S,6*S))
    im=im.resize((TW,TH),Image.LANCZOS)
    if own.exists(): p=Image.open(own).convert('RGBA'); im.paste(p,(6,6),p)
    d=ImageDraw.Draw(im)
    d.text((TW//2,102),name,font=font('Semibold',15),fill=(255,255,255),anchor='mm'); d.text((TW//2,118),key,font=font('Regular',12),fill=(153,153,204),anchor='mm'); return im
def title():
    im=Image.new('RGB',(720,72),BG); d=ImageDraw.Draw(im); a,b=font('Light',44),font('Bold',44); t,u='PowerBook 1400 ','PowerPC'; w=d.textlength(t,font=a)+d.textlength(u,font=b); x=(720-w)/2
    d.text((x,36),t,font=a,fill=(240,244,252),anchor='lm'); d.text((x+d.textlength(t,font=a),36),u,font=b,fill=(255,153,51),anchor='lm'); return im
ims=[title()]+[tile(*t) for t in TILES]
W=max(i.width for i in ims); A=Image.new('RGB',(W,sum(i.height for i in ims)),BG); y=0; pos=[]
for i in ims: A.paste(i,(0,y)); pos.append(y); y+=i.height
P=A.quantize(254,method=Image.MEDIANCUT,dither=Image.NONE); pal=(P.getpalette()+[0]*768)[:762]+list(BG)+[255]*3
P=P.point(lambda v:v); out=b'GFX1'+struct.pack('>H',len(ims))+bytes(pal)
bg=P.getpixel((W-1,A.height-1))                        # exactly the background colour, so that no edge shows
pal[3*bg:3*bg+3]=BG; out=b'GFX1'+struct.pack('>H',len(ims))+bytes(pal)
for i,y in zip(ims,pos): c=P.crop((0,y,i.width,y+i.height)); out+=struct.pack('>HH',i.width,i.height)+c.tobytes()
(B/'gfx.bin').write_bytes(out); print(len(out),'bytes'); v=Image.new('RGB',(800,340),BG); v.paste(ims[0],(40,40))
for k,i in enumerate(ims[1:]): v.paste(i,(22+k*108,150))
v.save(B/'preview.png')
