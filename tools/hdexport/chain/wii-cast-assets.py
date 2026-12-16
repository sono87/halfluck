import importlib.util
import json
from pathlib import Path

loader = importlib.util.spec_from_file_location('watch', Path(__file__).with_name('complete-watch-assets.py'))
watch = importlib.util.module_from_spec(loader)
loader.loader.exec_module(watch)
pipeline = watch.p
work = watch.root
source = Path('@HDASSETS@/worldassets/remaster/char')
out = work/'campaign-intro-cast-assets'


def build():
    # Default cast and the player's alternate outfits use the models already
    # registered to their cartridge rigs. One character wears a separate head.
    required = {5, 6, 7, 8, 9, 10, 11, 16, 19, 22, 23, 24, 25, 79, 197}
    optional = {0, 2, 3, 4, 12, 13, 17, 18, 20, 21, 32, 35, 37, 38, 39}
    found = {}
    for bank in sorted((work/'campaign-hd-cuffs-assets').glob('a??.gwl')):
        atlases, draws = watch.load_actors(bank)
        for id in (required|optional) & {d[0] for d in draws} - found.keys():
            found[id] = [(atlases[t], id, blend, flags, vertices, display, lanes)
                         for key,t,blend,flags,vertices,display,lanes in draws if key == id]
    pipeline.actors.encode_atlas = lambda im: pipeline.world.encode_atlas(im,axis_cap=128)
    for id,name in json.load(open('@UPSTREAM@', encoding='utf-8'))['alt_outfits']:
        model = pipeline.cartridge/'chr'/name/'Model.c'
        atlases, draws = pipeline.actors.actor(source/f'{name}.slwa',model,pipeline.actors.body_map,id,0)
        found[id] = [(atlases[t], key, blend, flags, vertices, display, lanes)
                     for key,t,blend,flags,v,display in draws for vertices,lanes in [pipeline.trim(v)]]
    assert not (required-found.keys()), sorted(required-found.keys())
    textures, entries = [], []
    for id in sorted(found):
        for atlas, key, *part in found[id]:
            entries.append((key,len(textures),*part))
            textures.append(atlas)
    textures,entries = pipeline.compact_actor_atlases(textures,entries)
    out.mkdir(exist_ok=True)
    watch.save_actors(out/'a90.gwl',textures,entries)
    print(f'{len(found)} cast models, {len(textures)} atlases, {(out/"a90.gwl").stat().st_size:,} bytes')


if __name__ == '__main__':
    build()
