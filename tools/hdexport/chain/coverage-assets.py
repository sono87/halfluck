from collections import defaultdict
import csv
import importlib.util
from pathlib import Path
import struct

spec = importlib.util.spec_from_file_location('pipeline', Path(__file__).with_name('runway-assets-cov.py'))
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)
root = p.root
p.base = root / 'campaign-bunker-silo-final/sdroot/apps/halfluck'
p.destination = root / 'campaign-coverage-assets'
p.destination.mkdir(exist_ok=True)

inventory = root.parent / 'outputs/asset-coverage.csv'
with inventory.open(encoding='utf-8-sig', newline='') as file:
    backlog = [row for row in csv.DictReader(file) if row['Categorie']=='prop'
               and row['Status'] not in ('HD-model in missiepakket','converted')]

aliases = {
    'sev_door4_wind':'sevdoor4wind', 'gasplant_clear_door':'gasplantcleardoor',
    'train_door2':'traindoor2', 'jungle3_tree':'jungle3tree',
}
moving = {'tank':404,'tiger':405,'roofgun':407,'door_eyelid':408,'door_iris':409,
          'groundgun':410,'helicopter':411}
rigid_jobs, moving_jobs = defaultdict(list), defaultdict(list)
for row in backlog:
    stage,id = (int(row[key]) for key in ('Missie-ID','Asset-ID'))
    name = row['Model'].split('/')[1]
    if name in moving:
        moving_jobs[stage].append((moving[name],name))
    else:
        source = aliases.get(name,name)
        if (p.retail/'files/new/prop'/source/'default.bin').is_file() and name not in ('tvscreen','tv4screen'):
            rigid_jobs[stage].append((id,name,source))
for stage,jobs in sorted(rigid_jobs.items()):
    p.extend_props(stage,jobs)

for stage,jobs in sorted(moving_jobs.items()):
    p.extend_actors(stage,jobs)


def load_actor_file(path):
    blob,atlases,entries=p.sections(path,'>4H6I')
    return atlases,[(id,t,b,f,blob[vo:vo+vn],blob[do:do+dn],lanes)
                   for id,t,b,f,vo,vn,do,dn,lanes,_ in entries]


def save_actor_file(path, atlases, draws):
    assert len(atlases)<=192 and len(draws)<=2048
    out=bytearray(32+16*len(atlases)+32*len(draws))
    for i,(dims,fmt,flags,pixels) in enumerate(atlases):
        offset=p.world.aligned(out,pixels)
        struct.pack_into('>4H2I',out,32+i*16,*dims,fmt,flags,offset,len(pixels))
    for i,(id,t,b,f,v,dl,lanes) in enumerate(draws):
        vo,do=p.world.aligned(out,v),p.world.aligned(out,dl)
        struct.pack_into('>4H6I',out,32+16*len(atlases)+32*i,id,t,b,f,vo,len(v),do,len(dl),lanes,0)
    assert len(out)<=8*1024*1024
    struct.pack_into('>4s4I',out,0,b'GWSK',2,len(out),len(atlases),len(draws))
    path.write_bytes(out)


# These are the same item IDs and animated cartridge models in each mission.
for stage,donor,weapon in [(22,20,287),(25,20,286)]:
    path=p.destination/f'a{stage:02}.gwl'
    atlases,draws=load_actor_file(path if path.is_file() else p.base/path.name)
    existing=len(draws)
    assert not any(d[0]==weapon for d in draws)
    donor_atlases,donor_draws=load_actor_file(p.base/f'a{donor:02}.gwl')
    draws.extend((id,len(atlases)+t,*rest) for id,t,*rest in donor_draws if id==weapon)
    assert len(draws)>existing
    try:
        atlases,draws=p.compact_actor_atlases(atlases+donor_atlases,draws)
        save_actor_file(path,atlases,draws)
    except AssertionError:
        print(stage,weapon,'does not fit the tested Wii budget')
    else:
        print(stage,weapon,'added validated donor weapon')
