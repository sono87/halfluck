import argparse
from collections import defaultdict
import math
from pathlib import Path
import struct

from PIL import Image

from gx_cmpr import cmpr_pixels


def rgba8(image):
    raw = bytearray()
    for y in range(0, image.height, 4):
        for x in range(0, image.width, 4):
            tile = list(image.crop((x,y,x+4,y+4)).get_flattened_data())
            raw.extend(c for r,g,b,a in tile for c in (a,r))
            raw.extend(c for r,g,b,a in tile for c in (g,b))
    return raw


def section(data, offset, count, layout):
    row = struct.Struct(layout)
    if not count or offset < 128 or offset + row.size*count > len(data):
        raise ValueError(f"Invalid table at {offset}")
    return list(row.iter_unpack(data[offset:offset+row.size*count]))


def aligned(blob, data):
    blob.extend(bytes((-len(blob)) % 32))
    offset = len(blob)
    blob.extend(data)
    return offset


def build(source):
    raw = source.read_bytes()
    magic, version, kind = struct.unpack_from("<4sII", raw)
    if magic != b"SLWA" or version not in (1,2,3) or kind != 2 or raw[12:44].split(b"\0",1)[0].decode("ascii") != source.stem:
        raise ValueError("Unexpected background archive")
    vc,ic,mc,tc,gc,vo,io,mo,to,go,length = struct.unpack_from("<11I",raw,72)
    if length != len(raw):
        raise ValueError("Unexpected archive length")
    vertices = section(raw,vo,vc,"<5f4B")
    indices = [i for i, in section(raw,io,ic,"<I")]
    materials = section(raw,mo,mc,"<4I")
    meshes = section(raw,go,gc,"<4I")
    textures = section(raw,to,tc,"<4I")

    # Texture 46 is the outer mountain mesh, behind the bridge and cliff walls.
    materials = [(texture, blend, flags | (32 if source.stem == "dam" and texture == 46 and blend == 0 else 0), extra)
                 for texture, blend, flags, extra in materials]
    draws = build_draws(vertices, indices, materials, meshes, len(textures),
                        cell_size={"bunker":8192,"bunker2":8192,"runway":45000,
                                   "statuepark":2556800,"jungle":30640}.get(source.stem,2048))
    panorama_textures = {texture for texture, _, flags, _ in materials if flags & 16}
    # The Dam source stores the semi-transparent water albedo in atlas 67.
    # Its alpha represents water opacity, not a cutout threshold.
    water_textures = {texture for texture, blend, flags, _ in materials
                      if source.stem == "dam" and texture == 67 and blend == 1 and not flags & 16}
    atlas = []
    for i, (w,h,offset,n) in enumerate(textures):
        if not (1 <= w <= 4096 and 1 <= h <= 4096 and n == 4*w*h and offset+n <= length):
            raise ValueError("Invalid atlas payload")
        image = Image.frombytes("RGBA", (w, h), raw[offset:offset+n])
        atlas.append(encode_atlas(image, i in panorama_textures, mipmapped=True,
                                  alpha_mips=i in water_textures, axis_cap=128 if source.stem=="frigate" else None))
    return pack_scene(b"GWLV",atlas,draws)


def build_draws(vertices, indices, materials, meshes, texture_count,
                *, spatial=True, texture_base=0, prop_id=0, cell_size=2048):
    draws = []
    ic,tc=len(indices),texture_count
    seen=set()
    for material, first, count, _ in meshes:
        texture, blend, flags, _ = materials[material]
        flags &= 0x3f  # Store only bits understood by the GX scene format.
        if texture >= tc or blend not in (0,1,2) or count % 3 or first+count > ic:
            raise ValueError("Invalid material or mesh")
        buckets = defaultdict(list)
        for tri in range(first, first + count, 3):
            corners = indices[tri:tri+3]
            positions = [tuple(round(x, 3) for x in vertices[v][:3]) for v in corners]
            if len(set(positions)) != 3:
                continue
            # Keep separately authored overlays. Drop identical triangles within a material.
            key = (material, tuple(sorted(vertices[v] for v in corners)))
            if key in seen:
                continue
            seen.add(key)
            cell = tuple(math.floor(sum(vertices[v][axis] for v in corners) / (3*cell_size))
                         for axis in (0, 2)) if spatial and not flags & 16 else (0,0)
            buckets[cell] += corners
        for chunk in (local[i:i+65535] for local in buckets.values()
                      for i in range(0,len(local),65535)):
            if not chunk:
                continue
            remap = {}
            vdata = bytearray()
            dl = bytearray(struct.pack(">BH",0x96,len(chunk)))
            bounds = [[math.inf]*3,[-math.inf]*3]
            for index in chunk:
                if index not in remap:
                    remap[index] = len(remap)
                    x,y,z,u,v,r,g,b,a = vertices[index]
                    if not all(map(math.isfinite,(x,y,z,u,v))):
                        raise ValueError("Non-finite vertex")
                    vdata += struct.pack(">3f4B2f",x,y,z,r,g,b,a,u,v)
                    for axis, value in enumerate((x,y,z)):
                        bounds[0][axis] = min(bounds[0][axis],value)
                        bounds[1][axis] = max(bounds[1][axis],value)
                idx = remap[index]
                dl += struct.pack(">3H",idx,idx,idx)
            dl.extend(bytes((-len(dl))%32))
            draws.append((texture+texture_base,blend,flags | (prop_id<<16),vdata,dl,bounds))

    return draws


def encode_atlas(image, panorama=False, *, mipmapped=False, alpha_mips=False, axis_cap=None):
    limits = (axis_cap, axis_cap) if axis_cap else (512, 256) if panorama else (256, 256)
    dims = tuple(min(limit, max(8, 1 << (size-1).bit_length()))
                 for size, limit in zip(image.size, limits))
    if dims != image.size:
        image = image.resize(dims, Image.Resampling.LANCZOS)
    opaque = image.getchannel("A").getextrema() == (255,255)
    encode = cmpr_pixels if opaque else rgba8
    # Keep cutouts and alpha overlays at their authored coverage.
    lod = min(5, min(dims).bit_length() - 3) if mipmapped and (opaque or alpha_mips) else 0
    payload = bytearray(encode(image))
    for level in range(1, lod + 1):
        scaled = image.resize(tuple(size >> level for size in dims), Image.Resampling.BOX)
        payload.extend(encode(scaled))
    return dims,14 if opaque else 6,int(panorama) | lod << 1,payload


def pack_scene(magic,atlas,draws):
    tc=len(atlas)
    blob = bytearray(32+16*tc+48*len(draws))
    for i,(dims,fmt,clamp,payload) in enumerate(atlas):
        dest=aligned(blob,payload)
        struct.pack_into(">4H2I",blob,32+i*16,*dims,fmt,clamp,dest,len(payload))
    for i,(texture,blend,flags,vdata,dl,bounds) in enumerate(draws):
        vpos,dpos = aligned(blob,vdata),aligned(blob,dl)
        struct.pack_into(">2H5I6f",blob,32+16*tc+i*48,texture,blend,flags,vpos,len(vdata),
                         dpos,len(dl),*bounds[0],*bounds[1])
    struct.pack_into(">4s4I",blob,0,magic,1,len(blob),tc,len(draws))
    return blob


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("archive",type=Path)
    p.add_argument("output",type=Path)
    a = p.parse_args()
    data = build(a.archive)
    temporary = a.output.with_suffix(".tmp")
    temporary.write_bytes(data)
    temporary.replace(a.output)
    print(f"{a.output}: {len(data):,} bytes")
