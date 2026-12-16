import importlib.util
from pathlib import Path
import re
from shutil import copy2
import struct

spec=importlib.util.spec_from_file_location('watch',Path(__file__).with_name('complete-watch-assets.py'))
watch=importlib.util.module_from_spec(spec)
spec.loader.exec_module(watch)
p=watch.p
p.base=watch.app
p.destination=watch.out
hd=Path('@HDASSETS@/worldassets/remaster')
rom=str(p.base/'rom.z64')

import remasterchar

read_static=remasterchar.read_static


def known_uv(path,images=True,uv_scale=None):
    # These draws retain a reference image's original normalized coordinates
    # even though its new atlas uses a smaller portion of the image.
    file=Path(path)
    item=file.parent.name.casefold()
    compare={'chrblackbox':(-2,-1),'damchaindoor':(-1,)}
    if images and uv_scale is None and item in compare:
        def coords(model, i):
            draw=model['draws'][i]
            return tuple((min(model['vertices'][j][axis] for j in draw['indices']),
                          max(model['vertices'][j][axis] for j in draw['indices'])) for axis in (3,4))
        original=p.retail/'files/original/prop'/item/'default.bin'
        a,b=(read_static(q,images=False) for q in (original,file))
        for i in compare[item]:
            assert all(abs(v1-v2)<=1/4096 for x,y in zip(coords(a,i),coords(b,i)) for v1,v2 in zip(x,y))
        uv_scale=1.0
    return read_static(path,images=images,uv_scale=uv_scale)


remasterchar.read_static=known_uv
divergence_applies=p.prepare.divergence_applies
def keep_opaque_crypt_panel(code,item):
    # This door's native model uses only opaque commands. Keep its own
    # authored face and make it opaque instead of blending it over the wall.
    return False if code=='D-054' and item=='cryptdoor4' else divergence_applies(code,item)
p.prepare.divergence_applies=keep_opaque_crypt_panel

rigid_model=p.rigid_model
def model_with_opaque_crypt(asset,path):
    if asset.stem!='cryptdoor4':
        return rigid_model(asset,path)
    import gameshade
    opaque, triangles=gameshade.prop_blends(rom,'cryptdoor4')
    assert opaque==0 and triangles==12
    data=bytearray(asset.read_bytes())
    _,_,nm,_,_,_,_,mo,*_=struct.unpack_from('<11I',data,72)
    for i in range(nm):
        struct.pack_into('<I',data,mo+i*16+4,0)
    asset.write_bytes(data)
    return rigid_model(asset,path)
p.rigid_model=model_with_opaque_crypt

bg=p.destination/'remaster/background'
bg.mkdir(parents=True,exist_ok=True)
copy2(hd/'background/temple.slwa',bg/'temple.slwa')
for stage,jobs in {
    22:[(274,'chrblackbox')], 24:[(274,'chrblackbox')],
    28:[(41,'disc_reader','diskreader')],
    30:[(180,'damchaindoor'),(211,'chrrocketlaunch')],
    32:[(175,'cryptdoor4')],
    37:[(108,'jungle3_tree','jungle3tree'),(109,'palm'),(110,'palmtree')],
    39:[(207,'chrautoshot')],
}.items():
    p.extend_props(stage,jobs)


def pivots(path):
    text,nodes,groups,root=p.actors.read_tree(path)
    for name,pivot,matrix in re.findall(r'ModelRoData_GroupSimpleRecord (\w+)\s*=\s*\{\s*\{([^}]+)\}\s*,\s*([^,]+),',text):
        groups[name]=(tuple(float(x.strip().rstrip('f')) for x in pivot.split(',')),int(matrix.strip(),0))
    return {matrix:pivot for pivot,matrix in groups.values()}


def mapped_vehicle(name, id):
    model=p.cartridge/'prop'/name/'Model.c'
    asset=hd/'prop'/(name+'.slwa')
    data=asset.read_bytes()
    vc,_,_,_,_,_,_,_,_,_,_,skin,jo,jc=struct.unpack_from('<14I',data,72)
    weighted={data[i+k] for i in range(skin,skin+vc*8,8) for k in range(4) if data[i+k+4]}
    native=pivots(model)
    transform=None
    if name=='groundgun':
        def mapper(joints,path):
            # The two barrel positions identify the slots more reliably than
            # the ambiguous part tags in this asset's source table.
            parts={b'SKEL_BAR2':260,b'SKEL_BARREL':261,b'BEAN_END1':261,b'BEAN_END2':260}
            mapped=[(n,q,pos,parts.get(n,part)) for n,q,pos,part in joints]
            return p.moving_map(mapped,path,weighted)
    elif name=='helicopter':
        joints=p.world.section(data,jo,jc,'<24si3fII')
        origin=[tuple(j[2:5]) for j in joints]
        # The Cradle model moved both rotors. Convert the fuselage between
        # the two measured mounting points and attach each rotor to its own
        # cartridge animation matrix at the matching mount.
        front=p.actors.sub(origin[2],origin[1]); back=p.actors.sub(origin[3],origin[1])
        scale=(front[2]-back[2])/(native[2][2]-native[3][2])
        assert 1<scale<1.6
        front=tuple(v/scale for v in front); back=tuple(v/scale for v in back)
        d0=p.actors.sub(native[2],front); d1=p.actors.sub(native[3],back)
        def mapper(joints,_):
            return [(part-257,0) for *_,part in joints],scale
        def transform(j,v):
            if j!=1:
                return v
            amount=max(0.0,min(1.0,(v[2]-back[2])/(front[2]-back[2])))
            return tuple(k+f+(e-f)*amount for k,f,e in zip(v,d1,d0))
    else:
        def mapper(joints,path):
            return p.moving_map(joints,path,weighted)
    p.actors.encode_atlas=lambda image:p.world.encode_atlas(image,axis_cap=128)
    a,d=p.actors.actor(asset,model,mapper,id,0,adjust_local=transform)
    return a,[(id,t,b,f,pixels,dl,lanes) for id,t,b,f,v,dl in d
             for pixels,lanes in [p.trim(v)]]


def append_asset(stage, asset):
    path=p.destination/f'a{stage:02}.gwl'
    atlases,draws=watch.load_actors(path)
    more,new=asset
    ids={row[0] for row in new}
    assert ids.isdisjoint(row[0] for row in draws)
    merged=draws+[(id,t+len(atlases),*rest) for id,t,*rest in new]
    atlases,merged=p.compact_actor_atlases(atlases+more,merged)
    watch.save_actors(path,atlases,merged)
    print(stage,'animated prop',sorted(ids),'ready',flush=True)


for name,id,stages in [('groundgun',410,(32,37)),('tiger',405,(22,)),('helicopter',411,(41,))]:
    try:
        item=mapped_vehicle(name,id)
    except (ValueError, KeyError) as error:
        print(name,error,flush=True)
        continue
    for stage in stages:
        append_asset(stage,item)


def jeep_model():
    # Identify the four connected wheel meshes in the supplied HD model.
    # Their hubs ride the four animation matrices of the cartridge vehicle.
    p.prepare.convert_prop('jeep','jeep',str(p.retail),str(p.destination),rom=rom)
    path=p.destination/'remaster/prop/jeep.slwa'
    data=bytearray(path.read_bytes())
    vc,ic,_,_,_,vo,io,_,_,_,_,skin,_,_=struct.unpack_from('<14I',data,72)
    verts=p.world.section(data,vo,vc,'<5f4B')
    indices=[i for i, in p.world.section(data,io,ic,'<I')]
    pos=[tuple(round(v,1) for v in vertex[:3]) for vertex in verts]
    roots={v:v for v in pos}
    def find(v):
        while roots[v]!=v:
            v=roots[v]
        return v
    for i in range(0,len(indices),3):
        a,b,c=(pos[k] for k in indices[i:i+3])
        roots[find(b)]=find(a)
        roots[find(c)]=find(a)
    components={}
    for v in roots:
        components.setdefault(find(v),[]).append(v)
    wheels=[]
    for points in components.values():
        low=tuple(min(v[k] for v in points) for k in range(3))
        high=tuple(max(v[k] for v in points) for k in range(3))
        dim=tuple(b-a for a,b in zip(low,high))
        if 110<len(points)<200 and 0.9<dim[1]/dim[2]<1.1 and dim[0]<dim[1]*0.5:
            wheels.append((tuple((a+b)*0.5 for a,b in zip(low,high)),points,dim))
    assert len(wheels)==4
    axes=tuple(sum(hub[k] for hub,_,_ in wheels)/4 for k in range(3))
    hubs={1+int(h[0]>axes[0])+2*int(h[2]<axes[2]):(h,points,dim) for h,points,dim in wheels}
    assert set(hubs)=={1,2,3,4}
    table={point:i for i,(_,points,_) in hubs.items() for point in points}
    for i, v in enumerate(pos):
        data[skin+8*i]=table.get(v,0)
    model=p.cartridge/'prop/jeep/Model.c'
    native=pivots(model)
    root_origin=(sum(native[i][0] for i in hubs)/4,sum(native[i][1] for i in hubs)/4,sum(native[i][2] for i in hubs)/4)
    sx=(native[2][0]-native[1][0])/(hubs[2][0][0]-hubs[1][0][0])
    sz=(native[1][2]-native[3][2])/(hubs[1][0][2]-hubs[3][0][2])
    scale=sum(dim[2] for _,_,dim in wheels)/(4*782.0)
    at=len(data)
    for i,hub in enumerate([axes,*[hubs[i][0] for i in range(1,5)]]):
        data.extend(struct.pack('<24si3fII',b'BODY' if i==0 else f'WHEEL{i}'.encode(),-1 if i==0 else 0,*hub,257+i,0))
    struct.pack_into('<I',data,112,len(data))
    struct.pack_into('<2I',data,120,at,5)
    path.write_bytes(data)

    def map_jeep(joints,_):
        return [(i,0) for i in range(len(joints))],scale

    def chassis(i,pos):
        if i:
            return pos
        return (pos[0]*scale*sx+root_origin[0],pos[1]+root_origin[1],pos[2]*scale*sz+root_origin[2])

    textures,parts=p.actors.actor(path,model,map_jeep,412,0,adjust_local=chassis)
    return textures,[(id,t,b,f,pixels,dl,lanes) for id,t,b,f,v,dl in parts
                     for pixels,lanes in [p.trim(v)]]


append_asset(29,jeep_model())
