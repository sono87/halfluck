import importlib.util
from pathlib import Path
import inspect_geometry as geometry

spec = importlib.util.spec_from_file_location('watch', Path(__file__).with_name('complete-watch-assets.py'))
watch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(watch)
out = geometry.root/'campaign-multiplayer-assets'


def build_actors():
    models = {}
    for bank in sorted((geometry.root/'campaign-hd-cuffs-assets').glob('a??.gwl')):
        atlases, parts = watch.load_actors(bank)
        for id in {part[0] for part in parts}:
            if id not in models:
                models[id] = [(atlases[part[1]], part) for part in parts if part[0] == id]
    playable = [5, 16, 7, 10, 6, 8, 9, 12, 13, 17, 18, 19, 20, 21, 0, 2, 3, 4,
                22, 23, 35, 37, 38, 39]
    priorities = ([5, 16, 7, 10, 258, 259, 260, 261, 262, 263, 264, 340] +
                  playable[4:14] + [266, 267, 268, 269, 271, 272, 273, 274, 275, 278,
                                    279, 280, 281, 286, 287, 270, 276, 277] + playable[14:] +
                  [id for id in sorted(models) if 128 <= id < 256])
    atlases, parts = [], []
    chosen = []
    for id in priorities:
        if id not in models or id in chosen:
            continue
        merged_atlases = atlases + [tex for tex, _ in models[id]]
        merged_parts = parts + [(id, len(atlases)+i, *part[2:])
                                for i, (_, part) in enumerate(models[id])]
        compact, draws = watch.p.compact_actor_atlases(merged_atlases, merged_parts)
        size = (sum(len(t[-1])+48 for t in compact) +
                sum(len(part[4])+len(part[5])+96 for part in draws))
        if len(compact) <= 192 and size <= 9*1024*1024:
            atlases, parts = compact, draws
            chosen.append(id)
    assert {5, 16, 7, 10, 258, 340} <= set(chosen)
    watch.save_actors(out/'mp-actors.gwl', atlases, parts)
    print(f'Multiplayer actors: {len(chosen)} models, {len(atlases)} atlases, IDs {sorted(chosen)}')


def build_props():
    models = {}
    # Native weapon pickups and supplies are the shared set. For stages with
    # authored campaign geometry the existing stage prop bank is still used.
    requested = set(range(180, 224)) | {33, 38, 53, 62, 75, 82, 115, 116, 234}
    for bank in sorted(geometry.app.glob('p??.gwl')):
        packed, atlases, entries = watch.p.sections(bank, '>2H5I6f')
        for id in {entry[2] >> 16 for entry in entries} & requested:
            if id in models:
                continue
            models[id] = [(atlases[t], b, f, packed[vo:vo+vn], packed[do:do+dn], (bbox[:3], bbox[3:]))
                          for t,b,f,vo,vn,do,dn,*bbox in entries if f >> 16 == id]
    ids, atlases, draws = {}, [], []
    for records in models.values():
        for atlas, *fields in records:
            key = watch.p.atlas_key(atlas)
            index = ids.setdefault(key, len(ids))
            if index == len(atlases):
                atlases.append(atlas)
            draws.append((index, *fields))
    data = watch.p.world.pack_scene(b'GWPR', atlases, draws)
    assert len(atlases)<=128 and len(data)<=4*1024*1024
    (out/'mp-props.gwl').write_bytes(data)
    print(f'Multiplayer props: {len(models)} models, {len(atlases)} atlases, {len(data):,} bytes')


if __name__ == '__main__':
    build_actors()
    build_props()
