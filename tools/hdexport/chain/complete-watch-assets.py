import importlib.util
from pathlib import Path
import struct

spec=importlib.util.spec_from_file_location('pipeline',Path(__file__).with_name('runway-assets.py'))
p=importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)
root=p.root
app=root/'campaign-coverage-test/sdroot/apps/halfluck'
out=root/'campaign-complete-assets'
out.mkdir(exist_ok=True)


def load_actors(path):
    raw,atlases,entries=p.sections(path,'>4H6I')
    return atlases,[(id,t,b,f,raw[vo:vo+vn],raw[do:do+dn],lanes)
                   for id,t,b,f,vo,vn,do,dn,lanes,_ in entries]


def save_actors(path, atlases, draws):
    assert len(atlases)<=192 and len(draws)<=2048
    out=bytearray(32+16*len(atlases)+32*len(draws))
    for i,(dims,fmt,flags,pixels) in enumerate(atlases):
        at=p.world.aligned(out,pixels)
        struct.pack_into('>4H2I',out,32+i*16,*dims,fmt,flags,at,len(pixels))
    for i,(id,t,b,f,v,dl,lanes) in enumerate(draws):
        vo,do=p.world.aligned(out,v),p.world.aligned(out,dl)
        struct.pack_into('>4H6I',out,32+16*len(atlases)+32*i,id,t,b,f,vo,len(v),do,len(dl),lanes,0)
    assert len(out)<=9*1024*1024
    struct.pack_into('>4s4I',out,0,b'GWSK',2,len(out),len(atlases),len(draws))
    path.write_bytes(out)


def watch_model():
    import watchhand
    import remasterchar
    native='@DECOMP@'
    name='suit_lf_hand'
    classic_arm=p.retail/'files/original/char/suitlfhand/default.bin'
    remaster_arm=p.retail/'files/new/char/suitlfhand/default.bin'
    nsw,_,ntex=watchhand.model_header(name,native)
    arm=watchhand.read_game_arm(watchhand.rom_file(app/'rom.z64',
        'assets/obseg/chr/Csuit_lf_handZ.bin',native),nsw,ntex)
    a,b=(remasterchar.read_character(path) for path in (remaster_arm,classic_arm))
    rel,sleeves,_,_=watchhand.derive(a,b,arm,watchhand.matrix_names(name,native))
    assert set(sleeves)=={4,8,9}
    asset=Path('@HDASSETS@/worldassets/remaster/gun/suit_lf_hand.slwa')
    def mapper(joints,_):
        assert all(joints[i][3]==257+m for i,m in rel['pairs'].items())
        return [(rel['pairs'].get(i,-1),rel['turn']) for i in range(len(joints))],rel['scale']
    p.actors.encode_atlas=lambda image:p.world.encode_atlas(image,axis_cap=128)
    atlases,draws=p.actors.actor(asset,None,mapper,340,0)
    return atlases,[(id,t,b,f,pixels,dl,lanes) for id,t,b,f,v,dl in draws
                    for pixels,lanes in [p.trim(v)]]


if __name__=='__main__':
    textures,watch=watch_model()
    for path in sorted(app.glob('a??.gwl')):
        atlases,draws=load_actors(path)
        merged=draws+[(id,t+len(atlases),*rest) for id,t,*rest in watch]
        atlases,merged=p.compact_actor_atlases(atlases+textures,merged)
        save_actors(out/path.name,atlases,merged)
    print('Watch prepared in twenty mission actor banks',flush=True)
