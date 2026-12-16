from collections import Counter
import csv
import re
import struct
import sys
from pathlib import Path

root = Path(r'@CHAIN@/work')
port = root / 'campaign-hd/port'
sources = root / 'retail-paired-source'
destination = root / 'campaign-paired-assets'
base = root / 'campaign-gx-facility-head/sdroot/apps/halfluck'
sys.path[:0] = [str(port / 'tools'), str(root), str(root / 'retail-tools/extract/tools/worldasset')]
import build_dam_actors as actors
import build_dam_props as props
import build_dam_world as world
import prepare
import stagechars
import viewmodels

destination.mkdir(exist_ok=True)
cartridge = Path('@DECOMP@')
classic, remaster = (sources / 'files' / name for name in ('original', 'new'))
def source_entries(layer):
    return {path.parent.relative_to(layer).as_posix().casefold(): path
            for path in layer.rglob('default.bin')}


keys = source_entries(classic)
enhanced = source_entries(remaster)
pairs = keys.keys() & enhanced.keys()
with (destination / 'source-pairs.csv').open('w', newline='', encoding='utf-8-sig') as file:
    report = csv.writer(file)
    report.writerow(['Asset', 'Classic bytes', 'Remaster bytes'])
    for key in sorted(keys.keys() | enhanced.keys()):
        sizes = [items[key].stat().st_size if key in items else '' for items in (keys, enhanced)]
        report.writerow([key, *sizes])
print('Paired source models:', Counter(key.split('/')[0] for key in pairs), flush=True)


def get_sections(path, width):
    blob = path.read_bytes()
    atlases, draws = struct.unpack_from('>2I', blob, 12)
    textures = []
    tables_end = 32 + atlases*16 + draws*width
    assert tables_end <= len(blob)
    for w, h, fmt, flags, offset, length in struct.iter_unpack('>4H2I', blob[32:32+atlases*16]):
        textures.append(((w, h), fmt, flags, blob[offset:offset+length]))
    layout = '>4H6I' if width == 32 else '>2H5I6f'
    entries = list(struct.iter_unpack(layout, blob[32+atlases*16:tables_end]))
    return blob, textures, entries


def get_prop_draw(blob, entry, texture_offset=0):
    texture, blend, flags, vo, vn, do, dn, *bounds = entry
    return (texture + texture_offset, blend, flags, blob[vo:vo+vn],
            blob[do:do+dn], (bounds[:3], bounds[3:]))


# Use the paired retail window on Dam, which instantiates prop 104 twenty times.
prepare.convert_prop('window', 'window', str(sources), str(destination), pane=False)
window_path = destination / 'remaster/prop/window.slwa'
vertices, indices, materials, meshes, images = props.source_model(
    window_path, cartridge / 'assets/obseg/prop/window/Model.c')
dam_blob, dam_atlas, dam_draws = get_sections(base / 'p33.gwl', 48)
assert 'prop/window' in pairs and not any(d[2] >> 16 == 104 for d in dam_draws)
window = world.build_draws(vertices, indices, materials, meshes, len(images),
                           spatial=False, texture_base=len(dam_atlas), prop_id=104)
assert window and all(draw[1] == 1 for draw in window)
new_draws = [get_prop_draw(dam_blob, d) for d in dam_draws]
assert any(texture[1] == 6 for texture in images)
unique_atlases = {}
atlas_ids = [unique_atlases.setdefault((*atlas[:3], bytes(atlas[3])), len(unique_atlases))
             for atlas in dam_atlas+images]
merged = [(atlas_ids[draw[0]], *draw[1:]) for draw in new_draws+window]
dam_props = world.pack_scene(b'GWPR', list(unique_atlases), merged)
assert len(dam_props) <= 4*1024*1024
(destination / 'p33.gwl').write_bytes(dam_props)
print('Dam props with blended glass:', len(dam_props), 'bytes', flush=True)
if '--glass-only' in sys.argv:
    sys.exit(0)


levelboot = (root / 'levelboot.py').read_text(encoding='utf-8-sig')
level_map = re.search(r'LEVEL_IDS\s*=\s*\{(.*?)\}', levelboot, re.S)[1]
stage_names = {int(v): k for k, v in re.findall(r'"([a-z0-9_]+)"\s*:\s*(\d+)', level_map)}
stagechars.level_names = lambda _: {name: id for id, name in stage_names.items()}
actors.encode_atlas = lambda image: world.encode_atlas(image, axis_cap=128)
head_group_a = {1, 2, 19, 23, 25, 30, 31, 32, 33, 34, 35, 37}
head_group_b = {0, 3, 4, 17, 18, 20, 38, 39}


def pack_influences(vertices):
    rows = []
    for offset in range(0, len(vertices), 76):
        influences = [vertices[offset+i:offset+i+16] for i in range(0, 64, 16)
                      if vertices[offset+i+13]]
        rows.append((influences, vertices[offset+64:offset+76]))
    width = max(len(influences) for influences, _ in rows)
    return b''.join(b''.join(influences) + bytes(16*(width-len(influences))) + tail
                    for influences, tail in rows), width


def head_map(joints, model):
    mapping, scale = actors.body_map(joints, model)
    tech, tech_scale = actors.body_map(joints, cartridge / 'assets/obseg/chr/techman/Model.c')
    if abs(tech_scale / scale - 1) > 0.01:
        raise ValueError('head scale differs for the two bodies')
    # Refuse heads that weight joints with different indices on the two bodies.
    return [(matrix, turn) if (matrix, turn) == tech[idx] else (-1, 0)
            for idx, (matrix, turn) in enumerate(mapping)], scale


head_assets = {}
weapon_rows = {}
with (root / 'campaign-hd/model-conversion.csv').open(encoding='utf-8-sig', newline='') as file:
    for row in csv.DictReader(file):
        if row['Category'] == 'gun' and row['Status'] == 'GX actor memory budget':
            weapon_rows.setdefault(int(row['Stage']), []).append((int(row['ID']), row['Model']))
weapon_aliases = {'autoshot': 'automaticshotgun', 'goldwppk': 'goldppk',
                  'silverwppk': 'silverppk', 'rocketlaunch': 'rocketlauncher',
                  'grenadelaunch': 'grenadelauncher'}
weapon_switches = viewmodels.gun_switch_names(str(cartridge))
weapon_assets = {}
weapons_added = []
hat_assets = []
for hat_id, name in [(480, 'hatbird'), (481, 'hatbirdbrown'), (482, 'hathelmet'), (483, 'hathelmetgrey')]:
    if 'prop/' + name not in pairs:
        continue
    prepare.convert_prop(name, name, str(sources), str(destination))
    hat_path = destination / 'remaster/prop' / (name + '.slwa')
    hat_assets.append(actors.actor(hat_path, None, lambda joints, _: ([(0, 0)], 4.694835789837408),
                                  hat_id, 0, attachment=(-6.5635905265808105, 2448.701416015625, 0.0)))
for stage, level in stage_names.items():
    existing = base / f'a{stage:02}.gwl'
    if not existing.is_file():
        continue
    inventory = stagechars.inventory(level, root=str(cartridge))
    if not any(actor['index'] in head_group_a | head_group_b for actor in inventory['bodies']):
        continue
    data, atlases, entries = get_sections(existing, 32)
    draws = [(id, texture, blend, flags, data[vo:vo+vn], data[do:do+dn], lanes)
             for id, texture, blend, flags, vo, vn, do, dn, lanes, _ in entries]
    count = 0
    for head in inventory['heads']:
        id, key = head['index'], head['key']
        if key not in pairs or not 42 <= id < 128:
            continue
        if id not in head_assets:
            try:
                prepare.convert_character('head', key.split('/')[1], str(sources), str(destination))
                path = destination / 'remaster' / (key + '.slwa')
                model = cartridge / 'assets/obseg/chr/oliveguard/Model.c'
                head_assets[id] = actors.actor(path, model, head_map, 128+id, 0)
            except (ValueError, KeyError, prepare.CharacterRefused) as exc:
                print(f'{key}: {exc}', flush=True)
                head_assets[id] = None
        if head_assets[id] is None:
            continue
        textures, parts = head_assets[id]
        if len(atlases)+len(textures) > 192:
            print(f'{level}: atlas limit at {key}', flush=True)
            break
        for id, texture, blend, flags, vertices, display in parts:
            packed, lanes = pack_influences(vertices)
            draws.append((id, len(atlases)+texture, blend, flags, packed, display, lanes))
        atlases.extend(textures)
        count += 1
    if not count:
        continue
    for textures, parts in hat_assets:
        for id, texture, blend, flags, vertices, display in parts:
            packed, lanes = pack_influences(vertices)
            draws.append((id, len(atlases)+texture, blend, flags, packed, display, lanes))
        atlases.extend(textures)
    assert len(atlases) <= 192
    installed = {draw[0] for draw in draws}
    atlas_lookup = {(*atlas[:3], bytes(atlas[3])): i for i, atlas in enumerate(atlases)}
    for weapon_id, key in weapon_rows.get(stage, []):
        item = key.split('/')[1]
        retail_item = weapon_aliases.get(item, item)
        if weapon_id in installed or 'gun/' + retail_item not in pairs:
            continue
        if weapon_id not in weapon_assets:
            try:
                prepare.convert_viewmodel(item, retail_item, str(sources), str(destination), weapon_switches)
                model = cartridge / 'assets/obseg/gun' / item / 'Model.c'
                path = destination / 'remaster/gun' / (item + '.slwa')
                weapon_assets[weapon_id] = actors.actor(path, model, actors.weapon_map, weapon_id, 0)
            except (ValueError, KeyError, OSError, prepare.CharacterRefused) as exc:
                print(f'{key}: {exc}', flush=True)
                weapon_assets[weapon_id] = None
        if weapon_assets[weapon_id] is None:
            continue
        textures, parts = weapon_assets[weapon_id]
        extra_atlases = {}
        remap = []
        for atlas in textures:
            atlas = (*atlas[:3], bytes(atlas[3]))
            index = atlas_lookup.get(atlas)
            if index is None:
                index = extra_atlases.setdefault(atlas, len(atlases) + len(extra_atlases))
            remap.append(index)
        extra_draws = []
        for id, texture, blend, flags, vertices, display in parts:
            packed, lanes = pack_influences(vertices)
            extra_draws.append((id, remap[texture], blend, flags, packed, display, lanes))
        prospective = 32 + sum(len(t[3])+48 for t in [*atlases, *extra_atlases])
        prospective += sum(len(d[4])+len(d[5])+96 for d in draws+extra_draws)
        if (len(atlases)+len(extra_atlases) <= 192 and len(draws)+len(extra_draws) <= 2048
                and prospective <= 8*1024*1024 and extra_draws):
            atlas_lookup.update(extra_atlases)
            atlases.extend(extra_atlases)
            draws.extend(extra_draws)
            weapons_added.append((stage, weapon_id, key, retail_item))
    blob = bytearray(32+16*len(atlases)+32*len(draws))
    for i, (dims, fmt, flags, payload) in enumerate(atlases):
        off = actors.aligned(blob, payload)
        struct.pack_into('>4H2I', blob, 32+16*i, *dims, fmt, flags, off, len(payload))
    for i, (id, texture, blend, flags, vertices, display, lanes) in enumerate(draws):
        vo, do = actors.aligned(blob, vertices), actors.aligned(blob, display)
        struct.pack_into('>4H6I', blob, 32+16*len(atlases)+32*i, id, texture, blend, flags,
                         vo, len(vertices), do, len(display), lanes, 0)
    assert len(blob) <= 8*1024*1024 and len(draws) <= 2048
    struct.pack_into('>4s4I', blob, 0, b'GWSK', 2, len(blob), len(atlases), len(draws))
    (destination / existing.name).write_bytes(blob)
    print(level, count, 'head assets', len(blob), 'bytes', flush=True)
with (destination / 'weapons-added.csv').open('w', newline='', encoding='utf-8-sig') as file:
    report = csv.writer(file)
    report.writerow(['Stage', 'ID', 'Cartridge model', 'Remaster model'])
    report.writerows(weapons_added)
print('Additional Wii weapon entries:', len(weapons_added), flush=True)
