import sys
import struct
import zipfile
from pathlib import Path
from PIL import Image

sys.path.insert(0,'@CHAIN@/work/campaign-hd/port/tools')
from gx_cmpr import cmpr_pixels

root=Path('@HDASSETS@/worldassets')
base=Path('@CHAIN@/work/textures-161.gxt').read_bytes()
magic,version,count,size=struct.unpack_from('>4sIII',base)
assert (magic,version,size)==(b'GWTX',1,len(base))
entries={}
for i in range(count):
    record=struct.unpack_from('>6HI',base,16+i*16)
    number,_,_,w,h,fmt,offset=record
    block=8 if fmt==14 else 4
    length=((w+block-1)//block)*((h+block-1)//block)*(64 if fmt==6 else 32)
    entries[number]=(record[:-1],base[offset:offset+length])

# Material order is cross-checked against the corresponding cartridge prop draw lists.
matches=[
    (410,'cryptdoor1a',0,32,32),
    (406,'cryptdoor1a',1,64,64),
    (1174,'cryptdoor1b',0,32,32),
    (404,'cryptdoor3',2,16,64),
]
for number,stem,texture,lw,lh in matches:
    path,=root.rglob('prop/'+stem+'.slwa')
    raw=path.read_bytes()
    magic,version,kind=struct.unpack_from('<4sII',raw)
    assert (magic,version,kind)==(b'SLWA',4,6)
    count,offset=struct.unpack_from('<I',raw,84)[0],struct.unpack_from('<I',raw,104)[0]
    assert texture<count and number not in entries
    w,h,start,n=struct.unpack_from('<4I',raw,offset+16*texture)
    assert n==w*h*4 and start+n<=len(raw)
    image=Image.frombytes('RGBA',(w,h),raw[start:start+n])
    assert image.getchannel('A').getextrema()==(255,255)
    target=tuple(min(256,2**(x-1).bit_length()) for x in (w,h))
    image=image.resize(target,Image.Resampling.LANCZOS)
    entries[number]=((number,lw,lh,*target,14),cmpr_pixels(image))
    print(number,stem,texture,(w,h),target)
start=(16+16*len(entries)+31)&~31
table=bytearray()
data=bytearray()
for key in sorted(entries):
    info,blob=entries[key]
    table.extend(struct.pack('>6HI',*info,start+len(data)))
    data.extend(blob)
out=Path(sys.argv[1])
out.write_bytes((struct.pack('>4sIII',b'GWTX',1,len(entries),start+len(data))+table).ljust(start,b'\0')+data)
print(len(entries),out.stat().st_size)
