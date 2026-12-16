import json
import importlib.util
from pathlib import Path
import sys

spec = importlib.util.spec_from_file_location('pipeline', Path(__file__).with_name('runway-assets.py'))
pipeline = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pipeline)

root = pipeline.root
pipeline.base = root / 'campaign-runway-surface-objects/sdroot/apps/halfluck'
pipeline.destination = root / 'campaign-bunker-silo-assets'
pipeline.destination.mkdir(exist_ok=True)
vendor = root / 'retail-tools/extract/tools/worldasset'
local_tools = pipeline.destination / 'model-tools'
local_tools.mkdir(exist_ok=True)


def stage_tool(name, edits):
    code = (vendor / name).read_text(encoding='utf-8')
    split = code.index('def read_static(') if name == 'remasterchar.py' else 0
    prefix, code = code[:split], code[split:]
    for before, after in edits:
        assert code.count(before) == 1, (name, before)
        code = code.replace(before, after)
    (local_tools / name).write_text(prefix+code, encoding='utf-8')


stage_tool('remasterworld.py', [
    ('if nw < 12 or nw + 4 > stride - 4 or off + count * stride > len(blob):',
     'if nw < 12 or nw + 4 > stride or off + count * stride > len(blob):'),
])
stage_tool('remasterchar.py', [
    ('    coord_only = coord_only_strides(blob)          # #90 records with no colour',
     '''    coord_only = coord_only_strides(blob)          # #90 records with no colour
    normal_only = name.casefold() == 'carbmw' and static_fetches(blob, follow_full=True).get(16) == [{0: 57, 12: 7}]
    normal_layout = (16,) if normal_only else ()'''),
    ('tuple(STATIC_LAYOUT) + tuple(STATIC_ONLY_LAYOUT) +\n',
     'tuple(STATIC_LAYOUT) + tuple(STATIC_ONLY_LAYOUT) + normal_layout +\n'),
    ('            sph = sphere_at.get(voff) if stride == 20 else None',
     '''            if stride == 16 and voff not in sphere_at:
                normals = remasterworld._pool_normals(blob, voff, stride, nv, 12)
                if normals is None:
                    raise CharacterError('%s: invalid reflection normals' % name)
                sphere_at[voff] = remasterworld.sphere_uvs(normals)
            sph = sphere_at.get(voff) if stride in (16,20) else None'''),
])
sys.path[:0] = [str(local_tools), str(vendor.parent / 'texpack')]
import remasterchar

read_static = remasterchar.read_static


def read_known_static(path, images=True, uv_scale=None):
    source = Path(path)
    name = source.parent.name.casefold()
    if images and uv_scale is None and name == 'stool1':
        # Both generations carry the same UV endpoints on the corresponding
        # draws. The remaster's larger atlas keeps that fractional UV scale.
        def limits(d):
            return [(min(d['vertices'][i][3] for i in draw['indices']),
                     max(d['vertices'][i][3] for i in draw['indices'])) for draw in d['draws']]
        classic = pipeline.retail / 'files/original/prop/stool1/default.bin'
        old, new = (limits(read_static(path, images=False)) for path in (classic, source))
        assert len(old) == len(new) and all(abs(x-y) <= 1/2048 for a,b in zip(old,new) for x,y in zip(a,b))
        uv_scale = 1.0
    if images and uv_scale is None and name == 'hatchsevx':
        import gameshade
        raw = read_static(source, images=False)
        uv_scale, match = gameshade.game_coords_scale(str(pipeline.base / 'rom.z64'), name,
              raw['vertices'], raw['draws'], remasterchar.TEXCOORD_DOUBLINGS, root='@DECOMP@')
        assert match == {0:619,1:710} and uv_scale == 4.0
    return read_static(path, images=images, uv_scale=uv_scale)


remasterchar.read_static = read_known_static
pipeline.extend_props(36, [(72,'stool1'), (301,'carbmw')])
pipeline.extend_props(9, [(138,'sev_door4_wind','sevdoor4wind'), (248,json.load(open('@UPSTREAM@', encoding='utf-8'))['key_prop'])])
pipeline.extend_props(20, [(259,'chrcircuitboard'), (272,'chrdattape')])
pipeline.extend_props(26, [(273,'chrplastique')])
pipeline.extend_props(43, [(166,'sevdoorwood'), (119,'hatchbolt'), (167,'sevdoorwind'),
                           (244,'chrkeybolt'), (295,'hatchsevx')])
for path in sorted(pipeline.base.glob('a??.gwl')):
    stage = int(path.stem[1:])
    extra = {26:[(405,'tiger')], 43:[(403,'sevdish'), (406,'milcopter')]}.get(stage, [])
    pipeline.extend_actors(stage, [(263,'skorpion'),*extra])
