import argparse
from collections import Counter
import math
from pathlib import Path
import re
import struct

from PIL import Image

from build_dam_world import aligned, encode_atlas, section

def _upstream(key):
    """A name from the upstream decomp or the game files. These live in
    upstream/names.json, outside the published source; the installer passes its
    path in HALFLUCK_UPSTREAM."""
    import json, os
    path = os.environ.get('HALFLUCK_UPSTREAM')
    if not path:
        here = os.path.dirname(os.path.abspath(__file__))
        while not os.path.exists(os.path.join(here, 'upstream', 'names.json')):
            if os.path.dirname(here) == here:
                raise SystemExit('upstream/names.json not found (set HALFLUCK_UPSTREAM)')
            here = os.path.dirname(here)
        path = os.path.join(here, 'upstream', 'names.json')
    with open(path, encoding='utf-8') as f:
        return json.load(f)[key]


BODY_IDS = {int(k): v for k, v in _upstream("dam_bodies").items()}
WEAPONS = {"ITEM_WPPK":"wppk", "ITEM_WPPKSIL":"wppksil", "ITEM_TT33":"tt33",
           "ITEM_AK47":"ak47", "ITEM_SNIPERRIFLE":"sniperrifle"}


def sub(a,b):
    return tuple(x-y for x,y in zip(a,b))


def rot(v,turn):
    x,y,z=v
    return ((x,y,z),(-y,x,z),(-x,-y,z),(y,-x,z))[turn]


def direction(a,b):
    size=math.hypot(*a)*math.hypot(*b)
    return sum(x*y for x,y in zip(a,b))/size if size else -2.0


def read_tree(path):
    text=re.sub(r"//[^\n]*","",path.read_text())
    nodes={}
    for name,args in re.findall(r"^ModelNode (\w+)\s*=\s*\{([^}]+)\};",text,re.M):
        nodes[name]=[x.strip().lstrip("&") for x in args.split(",")]
    groups={}
    for name,origin,joint,matrix in re.findall(
            r"ModelRoData_GroupRecord (\w+)\s*=\s*\{\s*\{([^}]+)\}\s*,\s*([^,]+),\s*([^,]+),",text):
        groups[name]=(tuple(float(x.strip().rstrip("f")) for x in origin.split(",")),
                      int(matrix.strip(),0))
    root=next(n for n,fields in nodes.items() if fields[2]=="NULL")
    return text,nodes,groups,root


def body_map(joints,path):
    _,nodes,groups,root=read_tree(path)
    tree=[]
    def walk(name,parent):
        fields=nodes[name]
        if fields[1] in groups:
            origin,matrix=groups[fields[1]]
            tree.append((parent,origin,matrix))
            parent=len(tree)-1
        child=fields[5]
        if fields[0]!="MODELNODE_OPCODE_HEAD":
            while child!="NULL":
                walk(child,parent)
                child=nodes[child][3]
    walk(root,-1)
    ca=Counter(j[1] for j in joints)
    cg=Counter(j[0] for j in tree)
    ia=next(k for k in range(len(joints)) if ca[k]>=2)
    ig=next(k for k in range(len(tree)) if cg[k]>=2)
    match={}
    turn={}
    a=ia
    while a>=0:
        match[a]=ig
        turn[a]=0
        a=joints[a][1]
    queue=[ia]
    pairs=[]
    for parent in queue:
        kids=[i for i,j in enumerate(joints) if j[1]==parent]
        others=[i for i,j in enumerate(tree) if j[0]==match[parent]]
        if not kids: continue
        best=None
        for t in range(4):
            remaining=others.copy()
            picks=[]
            score=0.0
            for k in kids:
                delta=sub(joints[k][2],joints[parent][2])
                if not remaining: break
                g=max(remaining,key=lambda n:direction(rot(delta,t),tree[n][1]))
                d=direction(rot(delta,t),tree[g][1])
                if d<0.7: break
                score+=d
                picks.append(g)
                remaining.remove(g)
            if len(picks)==len(kids) and (best is None or score>best[0]):
                best=(score,t,picks)
        if best is None: raise ValueError(f"{path}: unmatched joint {joints[parent][0]}")
        _,turn[parent],picks=best
        for k,g in zip(kids,picks):
            match[k]=g
            turn[k]=turn[parent]
            queue.append(k)
            pairs.append((math.hypot(*sub(joints[k][2],joints[parent][2])),
                          math.hypot(*tree[g][1])))
    scale=sum(a for a,_ in pairs)/sum(g for _,g in pairs)
    if any(abs(a-scale*g)>0.36*scale*g for a,g in pairs):
        raise ValueError(f"{path}: skeleton scale mismatch")
    return [(tree[match[i]][2],turn[i]) for i in range(len(joints))], scale


def weapon_map(joints,path):
    text,nodes,groups,root=read_tree(path)
    simple={}
    for name,origin,matrix in re.findall(
            r"ModelRoData_GroupSimpleRecord (\w+)\s*=\s*\{\s*\{([^}]+)\}\s*,\s*([^,]+),",text):
        simple[name]=(tuple(float(x.strip().rstrip("f")) for x in origin.split(",")),
                      int(matrix.strip(),0))
    groups.update(simple)
    switch_text=re.search(r"SwitchNodes\[\d+\]\s*=\s*\{([^}]+)\}",text).group(1)
    switches=re.findall(r"ModelNode_\w+|0x00000000|NULL",switch_text)
    def group(node,descend=False):
        if node not in nodes: return None
        fields=nodes[node]
        if fields[1] in groups: return groups[fields[1]]
        return group(fields[5],True) if descend else None
    def absolute(node):
        origin=[0.0]*3
        while node in nodes:
            part=group(node)
            if part:
                origin=[x+y for x,y in zip(origin,part[0])]
            node=nodes[node][2]
        return tuple(origin)
    origin,matrix=group(root)
    match={}
    pairs=[]
    for i,(_,parent,bind,part) in enumerate(joints):
        if parent<0:
            anchor=bind
            match[i]=(matrix,0)
        elif part:
            n=switches[part-1]
            while n in nodes and group(n) is None:
                n=nodes[n][5]
            g=group(n)
            if not g: continue
            match[i]=(g[1],0)
            pairs.append((math.hypot(*sub(bind,anchor)),
                          math.hypot(*sub(absolute(n),origin))))
        elif parent in match and math.hypot(*sub(bind,joints[parent][2]))<0.01:
            match[i]=match[parent]
    distance=sum(g for _,g in pairs if g>0)
    if distance:
        scale=sum(a for a,g in pairs if g>0)/distance
    else:
        # A rigid model can expose only its root. Use the paired root offsets
        # only when they share an axis and every joint maps to that matrix.
        native_radius=math.hypot(*origin)
        if (len(groups)!=1 or len(match)!=len(joints) or
                any(bound!=matrix for bound,_ in match.values()) or
                native_radius==0 or direction(anchor,origin)<0.99999):
            raise ValueError(f"{path}: no comparable weapon pivot")
        scale=math.hypot(*anchor)/native_radius
    if not 0.1<scale<100 or any(abs(a-scale*g)>0.28*max(a,scale*g)+5 for a,g in pairs if g):
        raise ValueError(f"{path}: incompatible weapon pivots")
    return [match.get(i,(-1,0)) for i in range(len(joints))],scale


def truck_map(joints,path):
    _,_,groups,_=read_tree(path)
    origins={m:o for o,m in groups.values()}
    names={n:i for i,(n,_,_,_) in enumerate(joints)}
    root=joints[names[b"BASE"]][2]
    scales=[]
    for n,_,p,part in joints:
        if n.startswith(b"WHEEL") and part:
            origin=origins[part-257]
            for a in (1,2):
                scales.append((p[a]-root[a])/origin[a])
    scale=sum(scales)/len(scales)
    if any(abs(s-scale)>scale*0.02 for s in scales):
        raise ValueError("Truck axles are not registered")
    mapping=[]
    for n,_,_,part in joints:
        if not part and n.startswith(b"PASTED__"):
            part=joints[names[n[8:]]][3]
        mapping.append((part-257 if part else -1,0))
    return mapping,scale


def actor(path,model,method,identifier,atlas_base,attachment=None,adjust_local=None):
    raw=path.read_bytes()
    magic,version,kind=struct.unpack_from("<4sII",raw)
    if magic!=b"SLWA" or version!=4 or kind not in (3,4,5,6):
        raise ValueError(f"{path}: expected a v4 actor")
    vc,ic,mc,tc,gc,vo,io,mo,to,go,length,so,jo,jc=struct.unpack_from("<14I",raw,72)
    if length!=len(raw): raise ValueError(f"{path}: wrong length")
    joints=[(n.split(b"\0")[0],p,(x,y,z),part)
            for n,p,x,y,z,part,_ in section(raw,jo,jc,"<24si3fII")]
    mapping,scale=method(joints,model)
    axle_offsets = {}
    if identifier == 400:
        _, _, groups, _ = read_tree(model)
        native = {matrix: origin for origin, matrix in groups.values()}
        root = joints[0][2]
        # Align the imported wheel surfaces to their rest positions along the
        # cartridge axles. Y/Z still pivot around the animated wheel center.
        axle_offsets = {j: (position[0] - root[0]) / scale - native[matrix][0]
                        for j, (_, _, position, _,) in enumerate(joints)
                        for matrix, _ in [mapping[j]] if matrix > 0}
    print(path.stem,round(scale,4),mapping)
    vertices=section(raw,vo,vc,"<5f4B")
    skin=section(raw,so,vc,"<8B")
    indices=section(raw,io,ic,"<I")
    materials=section(raw,mo,mc,"<4I")
    atlas=[]
    for w,h,off,n in section(raw,to,tc,"<4I"):
        if not (w*h*4==n and off+n<=length): raise ValueError("Invalid actor atlas")
        atlas.append(encode_atlas(Image.frombytes("RGBA",(w,h),raw[off:off+n])))
    draws=[]
    covered=set()
    for material,start,count,flags in section(raw,go,gc,"<4I"):
        texture,blend,_,_=materials[material]
        if identifier == 340 and flags & 0x01000000:
            if not flags & 0x0000ff00:
                continue  # Cuffs without a retail match are drawn by the game.
            flags &= 0xffff
        if kind==5 and ((flags>>8)&255)==2: continue  # original muzzle-flash pass
        corners = [index for index, in indices[start:start+count]]
        if identifier == 400:
            kept = []
            for first in range(0, len(corners), 3):
                tri = corners[first:first+3]
                key = tuple(sorted(tuple(round(x, 3) for x in vertices[index][:3])
                                   for index in tri))
                if len(set(key)) == 3 and key not in covered:
                    kept.extend(tri)
                    covered.add(key)
            corners = kept
        if not corners:
            continue
        remap={}
        vertices_out=bytearray()
        dl=bytearray(struct.pack(">BH",0x96,len(corners)))
        for index in corners:
            if index not in remap:
                x,y,z,u,v,r,g,b,a=vertices[index]
                if identifier == 400 and material in (1, 4, 5) and z >= -2066:
                    # Restore the olive paint on the cargo sides and chassis panels.
                    r,g,b = (r*87//100, g, b*72//100)
                if identifier == 400 and material == 1 and z < -2066:
                    # Use one complete tailgate across the width of the truck.
                    u = min(0.998, max(0.002, (416.667-x)/833.334))
                    v = min(0.998, max(0.002, v))
                    r,g,b = (max(115,c) for c in (r,g,b))
                remap[index]=len(remap)
                sx=skin[index]
                if sum(sx[4:])!=255: raise ValueError("Invalid skin weights")
                for j,q in zip(sx[:4],sx[4:]):
                    if q:
                        matrix,t=mapping[j]
                        if not 0<=matrix<64: raise ValueError(f"{path}: unbound active skin joint")
                        origin = attachment if attachment is not None else joints[j][2]
                        local=rot(tuple(c/scale for c in sub((x,y,z),origin)),t)
                        if adjust_local is not None:
                            local=adjust_local(j,local)
                        if j in axle_offsets:
                            local=(local[0]+axle_offsets[j],local[1],local[2])
                    else:
                        matrix,local=0,(0,0,0)
                    vertices_out+=struct.pack(">3f2B2x",*local,matrix,q)
                vertices_out+=struct.pack(">4B2f",r,g,b,a,u,v)
            vtx=remap[index]
            dl+=struct.pack(">3H",vtx,vtx,vtx)
        dl.extend(bytes((-len(dl))%32))
        draws.append((identifier,texture+atlas_base,blend,flags,vertices_out,dl))
    return atlas,draws


def build(src,cartridge,constants):
    text=constants.read_text().split("typedef enum ITEM_IDS")[1].split("} ITEM_IDS")[0]
    items={}
    value=-1
    for item,explicit in re.findall(r"^\s*(ITEM_\w+)\s*(?:=\s*(-?\d+)\s*)?,",text,re.M):
        value=int(explicit) if explicit else value+1
        items[item]=value
    jobs=[(i,f"char/{name}",cartridge/"chr"/name/"Model.c",body_map)
          for i,name in BODY_IDS.items()]
    jobs += [(256+items[item],f"gun/{name}",cartridge/"gun"/name/"Model.c",weapon_map)
             for item,name in WEAPONS.items()]
    jobs.append((400,"prop/miltruck",cartridge/"prop/miltruck/Model.c",truck_map))
    atlases=[]
    draws=[]
    for key,name,model,method in jobs:
        path,=src.rglob(name+".slwa")
        try:
            a,d=actor(path,model,method,key,len(atlases))
        except (ValueError, KeyError, ZeroDivisionError, AttributeError) as err:
            print(f"Skipped {name}: {err}")
            continue
        atlases.extend(a)
        draws.extend(d)
    if not draws: raise ValueError("No matching actors")
    blob=bytearray(32+16*len(atlases)+32*len(draws))
    for i,(dims,fmt,clamp,pixels) in enumerate(atlases):
        off=aligned(blob,pixels)
        struct.pack_into(">4H2I",blob,32+i*16,*dims,fmt,clamp,off,len(pixels))
    for i,(key,texture,blend,flags,v,dl) in enumerate(draws):
        vpos,dpos=aligned(blob,v),aligned(blob,dl)
        struct.pack_into(">4H6I",blob,32+16*len(atlases)+32*i,key,texture,blend,flags,
                         vpos,len(v),dpos,len(dl),0,0)
    struct.pack_into(">4s4I",blob,0,b"GWSK",1,len(blob),len(atlases),len(draws))
    return blob


if __name__=="__main__":
    p=argparse.ArgumentParser()
    for arg in ("source","cartridge","constants","output"): p.add_argument(arg,type=Path)
    a=p.parse_args()
    a.output.write_bytes(build(a.source,a.cartridge,a.constants))
