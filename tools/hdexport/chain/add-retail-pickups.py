import csv, io, shutil, struct, sys, zipfile
from pathlib import Path
w=Path('work').resolve(); output=Path('outputs')
import os
sys.path[:0]=[str(w/'campaign-hd/port/tools'),str(w),str(w/'retail-tools/extract/tools/worldasset')]
import build_dam_props as props
import build_dam_world as gx
import stageprops

source=Path('@HDASSETS@')
decomp=Path('@DECOMP@')
props.encode_atlas=lambda image,**kwargs:gx.encode_atlas(image,axis_cap=64,**kwargs)
native_source=decomp/'assets/obseg/prop'
converted={}
failed=[]
for entry in stageprops.prop_records(str(decomp)):
    model=entry['index']
    slug=entry['name'].lower()
    if not slug.startswith('chr'): continue
    paths=list(source.rglob(f'prop/{slug}.slwa'))
    if len(paths)!=1: continue
    try:
        vs,ix,materials,meshes,images=props.source_model(paths[0],native_source/slug/'Model.c')
        draws=gx.build_draws(vs,ix,materials,meshes,len(images),spatial=False,prop_id=model)
        if not draws: raise ValueError('Geen tekenlijsten')
        converted[model]=(slug,images,draws)
    except (ValueError,OSError) as exc:
        failed.append((model,slug,str(exc)))

def unpack(blob):
    _,version,size,ac,dc=struct.unpack_from('>4s4I',blob)
    assert version==1 and size==len(blob)
    atlases=[]
    for i in range(ac):
        tw,th,fmt,flags,off,length=struct.unpack_from('>4H2I',blob,32+i*16)
        atlases.append(((tw,th),fmt,flags,blob[off:off+length]))
    draws=[]
    for i in range(dc):
        tex,blend,flags,v,vn,d,dn,*bb=struct.unpack_from('>2H5I6f',blob,32+ac*16+i*48)
        draws.append((tex,blend,flags,blob[v:v+vn],blob[d:d+dn],(bb[:3],bb[3:])))
    assert gx.pack_scene(b'GWPR',atlases,draws)==blob
    return atlases,draws

src=w/'campaign-hd/bundles'; dst=w/'pickups'; dst.mkdir(exist_ok=True)
report=io.StringIO(); writer=csv.writer(report)
for path in sorted(src.glob('p??.gwl')):
    stage=int(path.stem[1:]); original_blob=path.read_bytes()
    atlases,draws=unpack(original_blob)
    models={d[2]>>16 for d in draws}
    bundle=original_blob
    for model,(slug,images,new_draws) in converted.items():
        if model in models:continue
        base_atlas=len(atlases)
        shifted=[(tex+base_atlas,*draw) for tex,*draw in new_draws]
        candidate=gx.pack_scene(b'GWPR',atlases+images,draws+shifted)
        if len(atlases)+len(images)>128 or len(draws)+len(shifted)>2048 or len(candidate)>4*1024*1024:
            continue
        atlases.extend(images); draws.extend(shifted); bundle=candidate
    (dst/path.name).write_bytes(bundle)
print(len(converted),'pickups')
