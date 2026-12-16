import re,struct,sys,csv
from pathlib import Path
from PIL import Image
w=Path('work').resolve()
sys.path[:0]=[str(w/'retail-tools/extract/tools/texpack'),str(w/'campaign-hd/port/tools')]
import caff,xdecode,build_dam_world as gx
native=Path('@DECOMP@/assets')
raw=(native/'image_externs.h').read_text().split('typedef enum IMAGEIDS',1)[1].split('}',1)[0].split('{',1)[1]
names=re.findall(r'^\s*([A-Za-z_]\w*)\s*,',raw,re.M)
assert len(names)==2698
base=(w/'campaign-audit-expanded-live-0/sdroot/apps/halfluck/textures.gxt').read_bytes()
count=struct.unpack_from('>I',base,8)[0]
records=[struct.unpack_from('>6HI',base,16+i*16) for i in range(count)]
data={row[0]:(row[:-1],base[row[-1]:records[i+1][-1] if i+1<count else len(base)]) for i,row in enumerate(records)}
verified=[]
added_bytes=0
mappings=re.findall(r'\{(IMAGE_\w+),\s*(0x[0-9A-Fa-f]+|\d+),\s*(0x[0-9A-Fa-f]+|\d+),[^{}]*\},?\s*// ([\w/]+)',(native/'oddtextures.c').read_text())
from collections import Counter
path_counts=Counter(row[3].lower() for row in mappings)
for symbol,lw,lh,name in mappings:
 if path_counts[name.lower()]!=1: continue
 files=list((w/'retail-source/files/texture'/name.lower()).glob('default.*'))
 if len(files)!=1: continue
 path=files[0]
 key=names.index(symbol); lw,lh=int(lw,0),int(lh,0)
 if key in data: continue
 bundle=caff.parse(path)
 if len(bundle['texs'])!=1:
  print('Ambiguous:',name,len(bundle['texs']))
  continue
 texture,=bundle['texs']
 try:
  rgba=xdecode.decode(caff.base_level(bundle,texture),texture['fmt'],texture['w'],texture['h'],mip_levels=texture['mips'])
 except (ValueError, KeyError) as error:
  print('Skipped',name,error)
  continue
 source=Image.fromarray(rgba,'RGBA')
 if source.width*source.height<=lw*lh and name.startswith('bg/') and name.split('/')[-1] not in {'clouds','water1','water2'}: continue
 if not 0.5 <= (source.width*lh)/(source.height*lw) <= 2: continue
 dims,fmt,_,pixels=gx.encode_atlas(source,axis_cap=128)
 if added_bytes+len(pixels)>512*1024: continue
 added_bytes+=len(pixels)
 data[key]=((key,lw,lh,*dims,fmt),pixels)
 verified.append((f'{key:04x}',symbol,name,f'{lw}x{lh}',f'{source.width}x{source.height}',f'{dims[0]}x{dims[1]}','CMPR' if fmt==14 else 'RGBA8'))
 print(verified[-1])
start=(16+16*len(data)+31)&~31
table=bytearray()
payload=bytearray()
for key in sorted(data):
 row,pixels=data[key]
 table.extend(struct.pack('>6HI',*row,start+len(payload)))
 payload.extend(pixels)
pack=(struct.pack('>4sIII',b'GWTX',1,len(data),start+len(payload))+table).ljust(start,b'\0')+payload
(w/'campaign-hd/retail-textures.gxt').write_bytes(pack)
with (w/'campaign-hd/retail-textures.csv').open('w',newline='',encoding='utf-8-sig') as file:
 out=csv.writer(file)
 out.writerow(['Texture-ID','N64-naam','Retailbron','N64-maat','Retailmaat','GX-maat','GX-formaat'])
 out.writerows(verified)
