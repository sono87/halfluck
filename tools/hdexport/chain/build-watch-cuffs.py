from pathlib import Path
import struct
from tempfile import TemporaryDirectory

from PIL import Image

from inspect_watch_cuffs import watch, rel, mapping, groups, frame, original
import watchhand

root = watch.root
base = root / 'campaign-complete-watch-depth/sdroot/apps/halfluck'
out = root / 'campaign-hd-cuffs-assets'
asset = Path('@HDASSETS@/worldassets/remaster/gun/suit_lf_hand.slwa')
wrist_actor = 340


def register(joints, _):
    assert all(joints[i][3] == 257 + m for i, m in rel['pairs'].items())
    return [(rel['pairs'].get(i, -1), rel['turn']) for i in range(len(joints))], rel['scale']


def classic_fabric(image):
    # Image 4 has the jacket and the white shirt band in the same atlas.
    # Shift the jacket's sampled dark cloth into the original gray fabric.
    # Keep the existing shirt, buttons, folds and stitched detail.
    cloth = watchhand.describe({10: groups[10]}, original['textures'], frame)['colour']
    raw = bytearray(image.tobytes())
    for i in range(0, len(raw), 4):
        red, green, blue, alpha = raw[i:i+4]
        if not alpha:
            continue
        luma = (54 * red + 183 * green + 19 * blue) / 256
        weight = min(1.0, max(0.0, (178 - luma) / 90))
        if luma < 20:
            weight *= luma / 20
        for channel, fabric_mean in enumerate((48, 52, 57)):
            raw[i+channel] = min(255, round(raw[i+channel] + weight * (cloth[channel] - fabric_mean)))
    return Image.frombytes('RGBA', image.size, bytes(raw))


def convert_cuff(source, image_id, switch, scratch):
    data = bytearray(source)
    _, _, materials, textures, meshes, _, _, material_at, atlas_at, mesh_at, *_ = struct.unpack_from('<14I', data, 72)
    records = watch.p.world.section(data, material_at, materials, '<4I')
    source_draws = watch.p.world.section(data, mesh_at, meshes, '<4I')
    sleeve = [(material, start, count, 0x01000000 | ((switch + 1) << 8))
              for material, start, count, flags in source_draws
              if records[material][0] == image_id and flags == 0x01000000]
    assert sleeve and textures == 12
    for record in sleeve:
        data.extend(struct.pack('<4I', *record))
    struct.pack_into('<I', data, 88, len(sleeve))
    struct.pack_into('<II', data, 108, len(source), len(data))

    if switch == 6:
        width, height, start, size = struct.unpack_from('<4I', data, atlas_at + 16 * image_id)
        original_art = Image.frombytes('RGBA', (width, height), bytes(data[start:start+size]))
        data[start:start+size] = classic_fabric(original_art).tobytes()
    scratch.write_bytes(data)
    atlases, draws = watch.p.actors.actor(scratch, None, register, wrist_actor, 0)
    return watch.p.compact_actor_atlases(atlases, [
        (id, t, b, flags, vertices, display_list, lanes)
        for id, t, b, flags, v, display_list in draws for vertices, lanes in [watch.p.trim(v)]
    ])


def build():
    assert mapping == {4: 7, 8: 5, 9: 6}
    watch.p.actors.encode_atlas = lambda image: watch.p.world.encode_atlas(image, axis_cap=128)
    out.mkdir(exist_ok=True)
    new_atlases, new_draws = [], []
    with TemporaryDirectory(dir=out) as temp:
        source = asset.read_bytes()
        for switch, image_id in ((5, 4), (6, 4), (7, 8)):
            atlases, draws = convert_cuff(source, image_id, switch, Path(temp) / f'cuff-{switch}.slwa')
            assert len(atlases) == 1 and atlases[0][1] == 14  # GX_TF_CMPR
            new_draws.extend((id, t + len(new_atlases), *fields) for id, t, *fields in draws)
            new_atlases.extend(atlases)
    banks = sorted(base.glob('a??.gwl'))
    assert len(banks) == 20
    for path in banks:
        atlases, draws = watch.load_actors(path)
        merged = draws + [(id, t + len(atlases), *fields) for id, t, *fields in new_draws]
        compact_atlases, compact_draws = watch.p.compact_actor_atlases(atlases + new_atlases, merged)
        assert {flags >> 8 for id, _, _, flags, *_ in compact_draws if id == wrist_actor} == set(range(11)) - {1, 2, 3, 4}
        assert len(draws) + len(new_draws) == len(compact_draws)
        for old, new in zip(draws, compact_draws):
            assert old[:1] == new[:1] and old[2:] == new[2:]
            assert watch.p.atlas_key(atlases[old[1]]) == watch.p.atlas_key(compact_atlases[new[1]])
        watch.save_actors(out / path.name, compact_atlases, compact_draws)
    print(f'{len(banks)} levelbanken, {len(new_draws)} extra manchet-draws, '
          f'grootste bank {max(p.stat().st_size for p in out.glob("a??.gwl")):,} bytes', flush=True)


if __name__ == '__main__':
    build()
