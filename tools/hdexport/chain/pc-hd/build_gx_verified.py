import csv, io, re, struct, sys, zipfile
from pathlib import Path
import numpy as np
from PIL import Image
from caff import Caff
from x360tex import read_textures,decode
from texfix import bleed_cutout
sys.path.insert(0,'@CHAIN@/work/campaign-hd/port/tools')
from gx_cmpr import cmpr_pixels
from build_dam_world import rgba8

r=Path('work')
source=r/'pc-hd-input/Bean/files/new'
base=(r/'textures-all.gxt').read_bytes()
magic,version,count,total=struct.unpack_from('>4sIII',base)
assert (magic,version,total)==(b'GWTX',1,len(base))
entries={}
for i in range(count):
    record=struct.unpack_from('>6HI',base,16+i*16)
    number,_,_,w,h,fmt,offset=record
    block=8 if fmt==14 else 4
    length=((w+block-1)//block)*((h+block-1)//block)*(64 if fmt==6 else 32)
    entries[number]=(record[:-1],base[offset:offset+length])
old_ids=set(entries)
verified={}
report=[]
cache={}
for row in csv.DictReader(open(r/'pc-hd/remaster_map.csv',encoding='utf-8-sig',newline='')):
    if row['status']!='confirmed' or row['hd']!='1':
        continue
    number=int(row['texnum'])
    key,ordinal,label=re.fullmatch(r'new/(.+)#(\d+):(.+)',row['asset']).groups()
    path=(source/key/'default.bin').resolve()
    assert path.is_relative_to(source.resolve())
    if path not in cache: cache[path]=list(read_textures(Caff(path)))
    t=cache[path][int(ordinal)]
    expected=row['name'] or label
    marker=lambda text: re.search(r'_0x([\da-f]{8})',text,re.I)
    a,b=marker(expected),marker(t['name'])
    assert (a.group(1).lower()==b.group(1).lower() if a and b else expected==t['name']),(number,key,expected,t['name'])
    assert (t['w'],t['h'])==(int(row['xw']),int(row['xh'])),(number,key)
    assert t['gpu'] is not None
    assert number not in verified
    lw,lh=int(row['n64w']),int(row['n64h'])
    verified[number]=(lw,lh)
    if number in entries:
        report.append([number,key,'bestaande koppeling behouden',lw,lh,'',''])
        continue
    image=decode(t['gpu'],t['fmt'],t['w'],t['h'],t['swap'],t['mips'])
    orient=int(row['orient'])
    if orient&4: image=image.transpose(1,0,2)
    if orient&1: image=image[::-1]
    if orient&2: image=image[:,::-1]
    image=np.ascontiguousarray(image)
    bleed_cutout(image)
    pic=Image.fromarray(image)
    w,h=(min(128,max(8,2**(x-1).bit_length())) for x in pic.size)
    if (w,h)!=pic.size: pic=pic.resize((w,h),Image.Resampling.LANCZOS)
    assert 0<lw<=256 and 0<lh<=256
    opaque=pic.getchannel('A').getextrema()==(255,255)
    fmt=14 if opaque else 6
    entries[number]=((number,lw,lh,w,h,fmt),cmpr_pixels(pic) if opaque else rgba8(pic))
    report.append([number,key,'toegevoegd',lw,lh,w,h])
assert len(verified)==175,len(verified)
assert len(entries)>len(old_ids)
offset=(16+16*len(entries)+31)&~31
data=bytearray()
table=bytearray()
for n in sorted(entries):
    info,blob=entries[n]
    table.extend(struct.pack('>6HI',*info,offset+len(data)))
    data.extend(blob)
out=(struct.pack('>4sIII',b'GWTX',1,len(entries),offset+len(data))+table).ljust(offset,b'\0')+data
assert len(out)<16*1024*1024
(r/'pc-hd-new.gxt').write_bytes(out)
with (r/'pc-hd-added.csv').open('w',newline='',encoding='utf-8-sig') as f:
    writer=csv.writer(f)
    writer.writerow(['N64-ID','HD-bronmodel','Status','N64-breedte','N64-hoogte','GX-breedte','GX-hoogte'])
    writer.writerows(sorted(report))
print('Checked',len(verified),'Added',len(entries)-len(old_ids),'Total',len(entries),'Bytes',len(out))
