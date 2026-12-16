import importlib.util
import json
import re
from pathlib import Path

loader = importlib.util.spec_from_file_location('watch', Path(__file__).with_name('complete-watch-assets.py'))
watch = importlib.util.module_from_spec(loader)
loader.loader.exec_module(watch)
pipeline = watch.p
work = watch.root


def build():
    caravan = Path('@DECOMP@/src')
    front = (caravan/'game/front.c').read_text()
    prop_enum = (Path('@DECOMP@')/json.load(open('@UPSTREAM@', encoding='utf-8'))['constants_h']).read_text().split('typedef enum PROP\n')[1].split('} PROP;')[0]
    symbols = re.findall(r'^\s*(PROP_\w+)\s*,', prop_enum, re.M)
    sequences = re.findall(r'random_(?:rifles|pistols)_in_intro = \{([^}]+)\}', front)
    assert len(sequences) == 2
    requested = {symbols.index(symbol) for seq in sequences for symbol in re.findall(r'PROP_\w+', seq)}
    logos = work/'campaign-intro-assets/intro.gwl'
    banks = [logos, work/'campaign-multiplayer-assets/mp-props.gwl']
    banks += sorted((work/'campaign-complete-watch-depth/sdroot/apps/halfluck').glob('p??.gwl'))
    records = {}
    for bank in banks:
        blob, atlases, entries = pipeline.sections(bank, '>2H5I6f')
        for id in (requested | {1, 2}) & {entry[2] >> 16 for entry in entries} - records.keys():
            records[id] = [
                (atlases[t], b, f, blob[vo:vo+vn], blob[do:do+dn], (bbox[:3], bbox[3:]))
                for t,b,f,vo,vn,do,dn,*bbox in entries if f >> 16 == id
            ]
    assert {1, 2} <= records.keys()
    atlas_index, draws = {}, []
    for id in sorted(records):
        for atlas, *fields in records[id]:
            index = atlas_index.setdefault(pipeline.atlas_key(atlas), len(atlas_index))
            draws.append((index, *fields))
    data = pipeline.world.pack_scene(b'GWPR', list(atlas_index), draws)
    assert len(atlas_index) <= 128 and len(data) <= 4*1024*1024
    target = work/'campaign-intro-cast-assets/intro.gwl'
    target.write_bytes(data)
    print(f'{len(requested & records.keys())}/{len(requested)} cast weapons, {len(data):,} bytes')
    print('Without a matched weapon:', ', '.join(symbols[id] for id in sorted(requested-records.keys())))


if __name__ == '__main__':
    build()
