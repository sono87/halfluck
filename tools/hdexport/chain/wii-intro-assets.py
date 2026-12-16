import json
import sys
from pathlib import Path

from PIL import Image

work = Path('@CHAIN@/work')
sys.path[:0] = [str(work/'retail-tools/extract/tools/worldasset'), str(work/'campaign-hd/port/tools')]
import remasterchar
from build_dam_world import build_draws, encode_atlas, pack_scene


def logo(name, model, atlas_base):
    source = work/f'retail-paired-source/files/new/prop/{name}/default.bin'
    data = remasterchar.read_static(source, uv_scale=None if model == 1 else 1/32768)
    original = data['vertices']
    bounds = [[fn(v[k] for v in original) for k in range(3)] for fn in (min, max)]
    width = bounds[1][0] - bounds[0][0]
    height = bounds[1][1] - bounds[0][1]
    scale = 2.0/(height if model == 1 else width)
    origin = [(lo+hi)/2 for lo,hi in zip(*bounds)]
    # Use the supplied gold reflection for the first badge and the supplied
    # title gradient across the actual letter mesh.
    texture = data['textures'][1 if model == 1 else 0]
    image = Image.frombytes('RGBA',(texture['w'],texture['h']),texture['rgba']).convert('RGB').convert('RGBA')
    vertices = []
    ring_vertices = []
    for x,y,z,u,v,r,g,b,a in original:
        fraction = (y-bounds[0][1])/height
        if model == 1:
            if u == v == .5:
                u = .36 + .28*(x-bounds[0][0])/width
                v = .25 + .45*(1-fraction)
            shade = .74 + .26*(z-bounds[0][2])/(bounds[1][2]-bounds[0][2])
            r,g,b = (int(colour*shade) for colour in (r,g,b))
        else:
            ring_vertices.append(((x-origin[0])*scale,(y-origin[1])*scale,(z-origin[2])*scale,
                                  u,v,135,135,135,255))
            u,v = .5,1.0-fraction
        vertices.append(((x-origin[0])*scale,(y-origin[1])*scale,(z-origin[2])*scale,u,v,r,g,b,255))
    parts = data['draws'] if model == 1 else data['draws'][:2]
    indices = [index for draw in parts for index in draw['indices']]
    draws = build_draws(vertices,indices,[(0,0,0,0)],[(0,0,len(indices),0)],1,
                       spatial=False,texture_base=atlas_base,prop_id=model)
    assert draws and len(indices) % 3 == 0
    print(name,len(vertices),len(indices)//3,'triangles',bounds,flush=True)
    atlases = [encode_atlas(image,axis_cap=128,mipmapped=True)]
    if model == 2:
        ring_indices = [index for draw in data['draws'][2:] for index in draw['indices']]
        assert ring_indices
        shade = image.convert('L').convert('RGBA')
        atlases.append(encode_atlas(shade,axis_cap=128,mipmapped=True))
        draws += build_draws(ring_vertices,ring_indices,[(0,0,0,0)],[(0,0,len(ring_indices),0)],1,
                             spatial=False,texture_base=atlas_base+1,prop_id=model)
    return atlases, draws


if __name__ == '__main__':
    first_name, title_name = json.load(open('@UPSTREAM@', encoding='utf-8'))['intro_logos']
    first, first_draws = logo(first_name,1,0)
    title, title_draws = logo(title_name,2,1)
    blob = pack_scene(b'GWPR',first+title,first_draws+title_draws)
    assert len(blob) < 512*1024
    out = work/'campaign-intro-assets'
    out.mkdir(exist_ok=True)
    (out/'intro.gwl').write_bytes(blob)
    print(f'{len(blob):,} bytes in intro.gwl')
