"""Writes outputs/asset-coverage.csv for coverage-assets.py:
the cartridge models with their HD status in the bundles built so far."""
import csv, struct
from pathlib import Path
root = Path('@CHAIN@')
app = root / 'work/campaign-bunker-silo-final/sdroot/apps/halfluck'
def actor_ids(blob):
    t, n = struct.unpack_from('>2I', blob, 12)
    return {struct.unpack_from('>H', blob, 32+16*t+32*i)[0] for i in range(n)}
def prop_ids(blob):
    t, n = struct.unpack_from('>2I', blob, 12)
    return {struct.unpack_from('>I', blob, 32+16*t+48*i+4)[0] >> 16 for i in range(n)}
actors = {int(b.stem[1:]): actor_ids(b.read_bytes()) for b in app.glob('a??.gwl')}
props = {int(b.stem[1:]): prop_ids(b.read_bytes()) for b in app.glob('p??.gwl')}
animated = {279:400,291:401,292:402,296:403,288:404,283:405,284:406}
(root/'outputs').mkdir(exist_ok=True)
with (root/'work/campaign-hd/model-conversion.csv').open(encoding='utf-8-sig', newline='') as src, \
     (root/'outputs/asset-coverage.csv').open('w', encoding='utf-8-sig', newline='') as out:
    w = csv.writer(out)
    w.writerow(['Missie-ID','Categorie','Asset-ID','Model','Status'])
    for row in csv.DictReader(src):
        stage, id, cat, status = int(row['Stage']), int(row['ID']), row['Category'], row['Status']
        if cat == 'gun' and id in actors[stage]: status = 'HD-model in missiepakket'
        if cat == 'prop' and (id in props[stage] or animated.get(id) in actors[stage]): status = 'HD-model in missiepakket'
        if row['Model'] in ('prop/tvscreen','prop/tv4screen'):
            status = 'Dynamisch scherm uit ROM, remasterpakket bevat geen model'
        w.writerow([stage, cat, id, row['Model'], status])
    w.writerow([33, 'prop', 104, 'prop/window', 'HD-model in missiepakket' if 104 in props[33] else 'RGBA8-ruit'])
