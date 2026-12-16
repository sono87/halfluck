import argparse
import re
import statistics
import struct
from pathlib import Path

from PIL import Image

from build_dam_world import build_draws, encode_atlas, pack_scene, section

# Cartridge prop IDs read from the Dam setup and the PROP enum.
PROPS = {
    33:"console_sev2b",155:"gas_plant_sw2_do1",159:"gas_plant_wc_cub1",
    1:"alarm2",38:"desk1",45:"keyboard1",48:"mainframe1",53:"metal_crate3",
    62:"oil_drum7",63:"padlock",70:"satdish",82:"wood_sm_crate4",90:"boxes2x4",
    73:"swivel_chair1",75:"tv1",115:"bodyarmour",116:"bodyarmourvest",
    158:"gas_plant_met1_do1",178:"damgatedoor",223:"hatpeaked",
    325:"door_rollertrain",335:"modembox",336:"doorpanel",
    184:"chrkalash",191:"chrwppk",204:"chrwppksil",205:"chrtt33",210:"chrsniperrifle",
}


def source_model(path,n64_model):
    raw=path.read_bytes()
    if struct.unpack_from("<4sII",raw)!=(b"SLWA",4,6) or struct.unpack_from("<I",raw,124)[0]!=1:
        raise ValueError(f"{path.name}: expected a single-joint prop")
    vc,ic,mc,tc,gc,vo,io,mo,to,go,length=struct.unpack_from("<11I",raw,72)
    if length!=len(raw):
        raise ValueError(f"{path.name}: file length mismatch")
    boxes=re.findall(r"ModelRoData_BoundingBoxRecord\s+\w+\s*=\s*\{[^{}]+\{([^{}]+)\}",
                     n64_model.read_text())
    if len(boxes)!=1:
        raise ValueError(f"{path.name}: expected one N64 bounding box")
    box=[float(i) for i in boxes[0].split(",")]
    ref=struct.unpack_from("<6f",raw,48)
    original=section(raw,vo,vc,"<5f4B")
    if path.stem.startswith("chr"):
        # The source puts the weapon along Y; the cartridge points its barrel toward -X.
        ref=(ref[1],-ref[3],ref[2],ref[4],-ref[0],ref[5])
        original=[(v[1],-v[0],v[2],*v[3:]) for v in original]
    source_extents = [ref[k+3]-ref[k] for k in range(3)]
    native_extents = [box[2*k+1]-box[2*k] for k in range(3)]
    axes = [k for k in range(3) if native_extents[k] > 0]
    if len(axes) < 2 or any(source_extents[k] <= 0 for k in axes):
        raise ValueError(f"{path.name}: incomplete reference bounds")
    if any(source_extents[k] > max(source_extents)*0.001
           for k in range(3) if k not in axes):
        raise ValueError(f"{path.name}: expected a flat reference on the planar axis")
    scale = statistics.median(native_extents[k]/source_extents[k] for k in axes)
    if any(abs(source_extents[k]*scale/native_extents[k]-1)>0.06 for k in axes):
        raise ValueError(f"{path.name}: incompatible model axes")
    origin=[0.5*(box[2*k]+box[2*k+1]-scale*(ref[k]+ref[k+3])) for k in range(3)]
    vertices=[tuple(v[k]*scale+origin[k] for k in range(3))+v[3:]
              for v in original]
    if path.stem == "door_rollertrain":
        # The baked paint and shadows in the dark atlas carry the door's colour.
        # Limit the second colour modulation to a subtle difference between faces.
        vertices=[(*v[:5], *(160+c*95//255 for c in v[5:8]), v[8]) for v in vertices]
    indices=[i for i, in section(raw,io,ic,"<I")]
    materials=section(raw,mo,mc,"<4I")
    meshes=section(raw,go,gc,"<4I")
    if path.stem == "doorpanel":
        # The inset lamp faces are rendered by the cartridge's live switch nodes.
        housing = [mesh for mesh in meshes if mesh[0] == 0 or mesh[2] == 6]
        if len(housing) != len(meshes) - 1:
            raise ValueError("Unexpected door panel mesh layout")
        meshes = housing
    atlas=[]
    for w,h,off,n in section(raw,to,tc,"<4I"):
        if not (1<=w<=4096 and 1<=h<=4096 and n==4*w*h and off+n<=length):
            raise ValueError(f"{path.name}: invalid atlas")
        atlas.append(encode_atlas(Image.frombytes("RGBA",(w,h),raw[off:off+n]), mipmapped=True))
    return vertices,indices,materials,meshes,atlas


def build(source,cartridge):
    atlas,draws=[],[]
    for number,name in PROPS.items():
        path,=source.rglob(f"prop/{name}.slwa")
        vertices,indices,materials,meshes,images=source_model(path,cartridge/name/"Model.c")
        draws.extend(build_draws(vertices,indices,materials,meshes,len(images),
                                 spatial=False,texture_base=len(atlas),prop_id=number))
        atlas.extend(images)
    return pack_scene(b"GWPR",atlas,draws)


if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("source",type=Path)
    p.add_argument("cartridge",type=Path)
    p.add_argument("output",type=Path)
    a=p.parse_args()
    data=build(a.source,a.cartridge)
    temp=a.output.with_suffix(".tmp")
    temp.write_bytes(data)
    temp.replace(a.output)
    print(f"{len(PROPS)} models, {len(data):,} bytes")
