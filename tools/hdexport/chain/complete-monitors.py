import importlib.util
from pathlib import Path
import re
import struct
import sys

from PIL import Image

spec=importlib.util.spec_from_file_location('pipeline',Path(__file__).with_name('runway-assets.py'))
p=importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)
sys.path.insert(0,str(p.root/'retail-tools/extract/tools/texpack'))
import caff
import xdecode

native=p.cartridge.parent
archive=p.retail/'files/new/texture'
out=p.root/'campaign-complete-assets'
source=p.root/'campaign-coverage-test/sdroot/apps/halfluck/textures.gxt'
blob=source.read_bytes()
count=struct.unpack_from('>I',blob,8)[0]
rows=[struct.unpack_from('>6HI',blob,16+i*16) for i in range(count)]
textures={row[0]:(row[:6],blob[row[6]:end]) for row,end in zip(rows,[x[6] for x in rows[1:]]+[len(blob)])}
header=(native/'image_externs.h').read_text().split('typedef enum IMAGEIDS',1)[1].split('}',1)[0].split('{',1)[1]
symbols={name:i for i,name in enumerate(re.findall(r'^\s*([A-Za-z_]\w*)\s*,',header,re.M))}
monitor_table=(native/'oddtextures.c').read_text().split('sImageTableEntry s_monitorimages[] = {',1)[1].split('};',1)[0]
frames=re.findall(r'\{(IMAGE_\w+),\s*(0x[0-9A-Fa-f]+|\d+),\s*(0x[0-9A-Fa-f]+|\d+),[^{}]*\},?\s*// (monitors/[^\s]+)',monitor_table)
assert len(frames)==50
for symbol,raw_w,raw_h,name in frames:
    w,h=int(raw_w,0),int(raw_h,0)
    path=archive/name/'default.rba'
    bank=caff.parse(path)
    entry,=bank['texs']
    image=Image.fromarray(xdecode.decode(caff.base_level(bank,entry),entry['fmt'],entry['w'],entry['h'],mip_levels=entry['mips']))
    if image.width<=w and image.height<=h:
        # Preserve the screen's animation coordinates and compositing. Give
        # authored low-resolution frames a higher-resolution reconstruction.
        image=image.resize((min(256,2*w),min(128,2*h)), Image.Resampling.LANCZOS)
    dims,fmt,_,pixels=p.world.encode_atlas(image)
    id=symbols[symbol]
    textures[id]=((id,w,h,*dims,fmt),pixels)
    print(f'{symbol}: {w}x{h} logical, {dims[0]}x{dims[1]} GX',flush=True)
start=(16+16*len(textures)+31)&~31
output=bytearray(start)
for i,(_, (entry,pixels)) in enumerate(sorted(textures.items())):
    struct.pack_into('>6HI',output,16+16*i,*entry,len(output))
    output.extend(pixels)
struct.pack_into('>4s3I',output,0,b'GWTX',1,len(textures),len(output))
out.mkdir(exist_ok=True)
(out/'textures.gxt').write_bytes(output)
