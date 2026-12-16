from collections import Counter
import math
from pathlib import Path
import re
import statistics
import struct
import sys

root = Path(r'@CHAIN@/work')
base = root / 'campaign-paired-verified/sdroot/apps/halfluck'
port = root / 'campaign-hd/port'
destination = root / 'campaign-runway-surface-assets'
retail = root / 'retail-paired-source'
cartridge = Path('@DECOMP@/assets/obseg')
sys.path[:0] = [str(port / 'tools'), str(root), str(root / 'retail-tools/extract/tools/worldasset')]
import build_dam_actors as actors
import build_dam_props as props
import build_dam_world as world
import prepare

destination.mkdir(exist_ok=True)


def texture_pack():
    blob = (base / 'textures.gxt').read_bytes()
    _, version, count, size = struct.unpack_from('>4s3I', blob)
    assert version == 1 and size == len(blob)
    table = [struct.unpack_from('>6HI', blob, 16+16*i) for i in range(count)]
    records = {row[0]: (row[1:6], blob[row[6]:end])
               for row, end in zip(table, [r[6] for r in table[1:]]+[size])}
    # Retail labels describe weapon effects, unlike the cartridge's image names.
    orange, blue = records[0x857], records[0x850]
    assert orange[0] == blue[0] == (16, 32, 16, 64, 6)
    records[0x850], records[0x857] = orange, blue
    del records[0x856]  # The cartridge supplies the blue laser's round end cap.
    begin = (16+16*len(records)+31)&~31
    packed = bytearray(begin)
    for i, (id, (dims, pixels)) in enumerate(sorted(records.items())):
        struct.pack_into('>6HI', packed, 16+16*i, id, *dims, len(packed))
        packed.extend(pixels)
    struct.pack_into('>4s3I', packed, 0, b'GWTX', 1, len(records), len(packed))
    (destination / 'textures.gxt').write_bytes(packed)


def sections(path, layout):
    blob = path.read_bytes()
    t, n = struct.unpack_from('>2I', blob, 12)
    size = struct.calcsize(layout)
    textures = [((w,h),fmt,sampling,blob[offset:offset+length])
                for w,h,fmt,sampling,offset,length in struct.iter_unpack('>4H2I', blob[32:32+16*t])]
    entries = list(struct.iter_unpack(layout, blob[32+t*16:32+t*16+n*size]))
    return blob, textures, entries


def atlas_key(atlas):
    return (*atlas[:3], bytes(atlas[3]))


def rigid_model(asset, model):
    # The existing one-joint converter assumes all pickups lie along a gun's
    # axis and one collision box covers the model. The documents, keys and
    # doors here have independently checked axes and a single rigid matrix.
    blob = asset.read_bytes()
    nverts, nindices, nmats, ntextures, nmeshes, vo, io, mo, to, go, size = struct.unpack_from('<11I', blob, 72)
    assert struct.unpack_from('<I', blob, 124)[0] == 1 and size == len(blob)
    boxes = re.findall(r'ModelRoData_BoundingBoxRecord\s+\w+\s*=\s*\{[^{}]+\{([^{}]+)\}', model.read_text())
    boxes = [tuple(float(term) for term in box.split(',')) for box in boxes]
    bounds = [(min(box[2*i] for box in boxes), max(box[2*i+1] for box in boxes)) for i in range(3)]
    ref = struct.unpack_from('<6f', blob, 48)
    raw_vertices = world.section(blob,vo,nverts,'<5f4B')
    if asset.stem in ('chrautoshot','chrrocketlaunch'):
        # The paired pickup is authored upright. The cartridge places it
        # along its negative X barrel axis.
        ref=(ref[1],-ref[3],ref[2],ref[4],-ref[0],ref[5])
        raw_vertices=[(y,-x,z,*rest) for x,y,z,*rest in raw_vertices]
    if asset.stem in ('palm','palmtree','jungle3_tree'):
        ref=tuple(fn(v[i] for v in raw_vertices) for fn in (min,max) for i in range(3))
    width = [ref[i+3]-ref[i] for i in range(3)]
    ratios = [(b-a)/width[i] for i,(a,b) in enumerate(bounds) if b>a and width[i]>0]
    if len(ratios)!=sum(b>a for a,b in bounds) or len(ratios)<2:
        raise ValueError('incompatible planar axes')
    # A thin key's collision thickness is quantized to whole cartridge
    # units. Register the artwork from the two measured longitudinal axes.
    checked = [r for r,w in zip(ratios,[w for w in width if w>0]) if w >= max(width)*0.1]
    scale = statistics.median(checked if len(checked)>=2 else ratios)
    # The pickup's original authored housing and the cartridge collision box
    # have different depths. With this paired prop use their measured extents
    # on each axis so the replacement stays inside its collision envelope.
    scaled_axes = asset.stem=='chrplastique' and len(ratios)==3 and all(abs(r/scale-1)<0.16 for r in ratios)
    if asset.stem in ('palm','palmtree','jungle3_tree','chrautoshot','chrrocketlaunch') and len(ratios)==3:
        scaled_axes=True
    if not scaled_axes and any(abs(r/scale-1)>0.06 for r in (checked if len(checked)>=2 else ratios)):
        raise ValueError(f'axes disagree {ratios}')
    scale_by_axis=ratios if scaled_axes else (scale,)*3
    offset = [0.5*(sum(bounds[i])-scale_by_axis[i]*(ref[i]+ref[i+3])) for i in range(3)]
    vertices = [tuple(v[i]*scale_by_axis[i]+offset[i] for i in range(3))+v[3:]
                for v in raw_vertices]
    indices = [i for i, in world.section(blob,io,nindices,'<I')]
    materials = world.section(blob,mo,nmats,'<4I')
    meshes = world.section(blob,go,nmeshes,'<4I')
    from PIL import Image
    atlases = [world.encode_atlas(Image.frombytes('RGBA',(w,h),blob[off:off+n]), mipmapped=True,axis_cap=128)
               for w,h,off,n in world.section(blob,to,ntextures,'<4I')]
    return vertices, indices, materials, meshes, atlases


def extend_props(stage, jobs):
    path = base / f'p{stage:02}.gwl'
    blob, atlases, entries = sections(path, '>2H5I6f')
    draws = [(t,b,f,blob[vo:vo+vn],blob[do:do+dn],(box[:3],box[3:]))
             for t,b,f,vo,vn,do,dn,*box in entries]
    for id, name, *retail_alias in jobs:
        model = cartridge / 'prop' / name / 'Model.c'
        assert not any(draw[2] >> 16 == id for draw in draws)
        try:
            prepare.convert_prop(name,retail_alias[0] if retail_alias else name,
                                 str(retail),str(destination),rom=str(base / 'rom.z64'))
            asset = destination / 'remaster/prop' / (name+'.slwa')
            v,ix,m,meshes,images = rigid_model(asset,model)
            new = world.build_draws(v,ix,m,meshes,len(images),spatial=False,texture_base=len(atlases),prop_id=id)
            if not new:
                raise ValueError('empty converted prop')
            merged = {}
            remap = [merged.setdefault(atlas_key(image),len(merged)) for image in atlases+images]
            mapped = [(remap[t],*tail) for t,*tail in draws+new]
            pack = world.pack_scene(b'GWPR',list(merged),mapped)
            if len(merged)>128 or len(pack)>4*1024*1024:
                raise ValueError('prop budget')
        except (ValueError, KeyError, OSError, prepare.CharacterRefused) as exc:
            print(f'{stage} {id} {name}: {exc}', flush=True)
        else:
            atlases, draws = list(merged), mapped
            print(f'{stage} {id} {name}: added rigid prop', flush=True)
    (destination / path.name).write_bytes(world.pack_scene(b'GWPR',atlases,draws))


def moving_map(joints,path,weighted):
    text,nodes,groups,_ = actors.read_tree(path)
    for name,pivot,matrix in re.findall(r'ModelRoData_GroupSimpleRecord (\w+)\s*=\s*\{\s*\{([^}]+)\}\s*,\s*([^,]+),',text):
        groups[name]=(tuple(float(x.strip().rstrip('f')) for x in pivot.split(',')),int(matrix.strip(),0))
    native = {matrix:pivot for pivot,matrix in groups.values()}
    pairs = []
    active = set(weighted)
    for joint in weighted:
        while joints[joint][1]>=0:
            joint=joints[joint][1]
            active.add(joint)
    for i,(_,parent,origin,part) in enumerate(joints):
        if i not in active:
            continue
        if parent<0 or part==joints[parent][3] or part-257 not in native:
            continue
        delta=actors.sub(origin,joints[parent][2]); pivot=native[part-257]
        a,g=math.hypot(*delta),math.hypot(*pivot)
        if a<1 and g<1:
            continue
        if not a or not g or actors.direction(delta,pivot)<0.98:
            raise ValueError(f'unregistered pivot {part-257}')
        pairs.append((a,g))
    if not pairs:
        raise ValueError('no matched pivots')
    scale=sum(a for a,_ in pairs)/sum(g for _,g in pairs)
    if any(abs(a-scale*g)>0.04*max(a,scale*g) for a,g in pairs):
        raise ValueError('joint scales disagree')
    print(path.parent.name,'joint scale', round(scale,4),flush=True)
    return [(part-257,0) for *_,part in joints],scale


def trim(vertices):
    rows=[]
    for offset in range(0,len(vertices),76):
        lanes=[vertices[offset+i:offset+i+16] for i in range(0,64,16) if vertices[offset+i+13]]
        rows.append((lanes,vertices[offset+64:offset+76]))
    width=max(len(lanes) for lanes,_ in rows)
    return b''.join(b''.join(lanes)+bytes(16*(width-len(lanes)))+tail for lanes,tail in rows),width


def compact_actor_atlases(atlases, draws):
    # Retail files include shader inputs that no Wii draw actually binds.
    # Keep one copy of each referenced GX atlas, retaining draw order.
    unique = {}
    mapped = []
    for model, texture, *rest in draws:
        new_id = unique.setdefault(atlas_key(atlases[texture]), len(unique))
        mapped.append((model, new_id, *rest))
    return list(unique), mapped


def rigid_weapon(asset, model):
    raw = asset.read_bytes()
    ref = struct.unpack_from('<6f', raw, 48)
    text,nodes,groups,root=actors.read_tree(model)
    switch_table=re.search(r'SwitchNodes\[\d+\]\s*=\s*\{([^}]+)\}',text)[1]
    switches=re.findall(r'ModelNode_\w+|0x00000000|NULL',switch_table)
    if switches[1] not in nodes or any(value in nodes for value in switches[29:35]):
        raise ValueError('weapon has a different muzzle or cuff layout')
    vertices=dict(re.findall(r'Vertex (Vertex_\w+)\[VERTEXGROUPCOUNT\d+\]\s*=\s*\{(.*?)^\};',text,re.S|re.M))
    lists=dict(re.findall(r'ModelRoData_DisplayListRecord (\w+)\s*=\s*\{[^}]*?&(Vertex_\w+),',text,re.S))
    weapon=[]
    for node,fields in nodes.items():
        if fields[0]!='MODELNODE_OPCODE_DL':
            continue
        ancestor,pivot=node,(0,0,0)
        while ancestor in nodes and ancestor!=switches[1]:
            fields_at=nodes[ancestor]
            if fields_at[1] in groups:
                pivot=tuple(x+y for x,y in zip(pivot,groups[fields_at[1]][0]))
            ancestor=fields_at[2]
        if ancestor!=switches[1]:
            for corner in re.findall(r'\{\s*\{\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*\}',vertices[lists[fields[1]]]):
                weapon.append(tuple(float(v)+offset for v,offset in zip(corner,pivot)))
    bounds = [(min(v[k] for v in weapon),max(v[k] for v in weapon)) for k in range(3)]
    ratios = [(ref[k+3]-ref[k])/(hi-lo) for k,(lo,hi) in enumerate(bounds)]
    scale = statistics.median(ratios)
    if any(abs(s/scale-1)>0.03 for s in ratios):
        raise ValueError('cartridge and remaster weapon extents differ')
    origin,matrix=groups[nodes[root][1]]
    anchor = tuple((ref[k]+ref[k+3])*0.5-scale*((lo+hi)*0.5-origin[k]) for k,(lo,hi) in enumerate(bounds))

    def mapper(joints, _):
        if len(joints)!=1:
            raise ValueError('expected a rigid weapon from the paired bounds')
        return [(matrix,0)],scale

    return mapper,anchor


def extend_actors(stage, jobs):
    path = base / f'a{stage:02}.gwl'
    blob,atlases,entries=sections(path,'>4H6I')
    draws=[(id,t,b,f,blob[vo:vo+vn],blob[do:do+dn],lanes) for id,t,b,f,vo,vn,do,dn,lanes,_ in entries]
    atlases,draws=compact_actor_atlases(atlases,draws)
    actors.encode_atlas=lambda image:world.encode_atlas(image,axis_cap=128)
    for id,name in jobs:
        kind='gun' if id==263 else 'prop'
        asset=Path('@HDASSETS@/worldassets/remaster')/kind/(name+'.slwa')
        model=cartridge/kind/name/'Model.c'
        try:
            if kind=='gun':
                mapper,offset=rigid_weapon(asset,model)
            else:
                data=asset.read_bytes()
                count, = struct.unpack_from('<I',data,72)
                skin, = struct.unpack_from('<I',data,116)
                weighted={data[i+k] for i in range(skin,skin+count*8,8) for k in range(4) if data[i+k+4]}
                mapper=lambda joints,path:moving_map(joints,path,weighted)
                offset=None
            textures,parts=actors.actor(asset,model,mapper,id,len(atlases),attachment=offset)
            extra=[(n,t,b,f,packed,dl,lanes) for n,t,b,f,v,dl in parts for packed,lanes in [trim(v)]]
            new_atlases,new_draws=compact_actor_atlases(atlases+textures,draws+extra)
            budget=sum(len(a[3])+48 for a in new_atlases)+sum(len(d[4])+len(d[5])+96 for d in new_draws)+32
            if budget>8*1024*1024 or len(new_atlases)>192:
                raise ValueError('actor budget')
        except (ValueError,KeyError,OSError) as exc:
            print(f'{stage} {name}: {exc}',flush=True)
        else:
            atlases,draws=new_atlases,new_draws
            print(f'{stage} {name}: added {"viewmodel" if kind=="gun" else "animated prop"}',flush=True)
    out=bytearray(32+16*len(atlases)+32*len(draws))
    for i,(dims,fmt,flags,pixels) in enumerate(atlases):
        offset=world.aligned(out,pixels)
        struct.pack_into('>4H2I',out,32+i*16,*dims,fmt,flags,offset,len(pixels))
    for i,(id,t,b,f,v,dl,lanes) in enumerate(draws):
        vo,do=world.aligned(out,v),world.aligned(out,dl)
        struct.pack_into('>4H6I',out,32+16*len(atlases)+32*i,id,t,b,f,vo,len(v),do,len(dl),lanes,0)
    struct.pack_into('>4s4I',out,0,b'GWSK',2,len(out),len(atlases),len(draws))
    (destination/path.name).write_bytes(out)


if __name__ == '__main__':
    texture_pack()
    extend_props(35,[(243,'chrkeyyale')])
    extend_props(36,[(166,'sevdoorwood'),(167,'sevdoorwind'),(72,'stool1'),(243,'chrkeyyale'),
                     (244,'chrkeybolt'),(260,'chrmap'),(293,'safedoor'),(301,'carbmw')])
    extend_actors(35,[(401,'plane'),(402,'gun_runway1'),(404,'tank')])
    extend_actors(36,[(403,'sevdish')])
