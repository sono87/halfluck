import re,sys,pathlib,struct,csv
root=pathlib.Path('work')
repo=root/'campaign-hd/port'
sys.path[:0]=[str((repo/'tools').resolve()),str(root.resolve()),str((root/'retail-tools/extract/tools/worldasset').resolve())]
import build_dam_world as world,build_dam_props as props,build_dam_actors as actors
import stagechars,stageprops,viewmodels
from PIL import Image
s=(root/'levelboot.py').read_text(encoding='utf-8-sig')
table=re.search(r'LEVEL_IDS\s*=\s*\{(.*?)\}',s,re.S)[1]
stagechars.level_names=lambda root:{k:int(v) for k,v in re.findall(r'"([a-z0-9_]+)"\s*:\s*(\d+)',table)}
n64='@DECOMP@'
asset=pathlib.Path('@HDASSETS@')
cart=pathlib.Path(n64)/'assets/obseg'
bundles=root/'campaign-hd/bundles'
actors_only = '--actors-only' in sys.argv
glass_only = '--glass-only' in sys.argv
window_stages = {9,24,25,27,34,36,39}
report_path = root/'campaign-hd/model-conversion.csv'
previous_props = []
if actors_only or glass_only:
    with report_path.open(encoding='utf-8-sig', newline='') as previous:
        previous_props = [row for row in list(csv.reader(previous))[1:]
                          if ((row[1]=='prop' and row[2]!='400') if actors_only
                              else (int(row[0]) not in window_stages or row[1]!='prop'))]
log=report_path.open('w',newline='',encoding='utf-8-sig')
report=csv.writer(log)
report.writerow(['Stage','Category','ID','Model','Status'])
report.writerows(previous_props)
orig=world.encode_atlas
def cap(image, panorama=False, **kwargs):
    image=image.resize((min(128,image.width),min(128,image.height)),Image.Resampling.LANCZOS) if max(image.size)>128 else image
    return orig(image,panorama,**kwargs)
props.encode_atlas=actors.encode_atlas=cap
def pack_influences(vertices):
    """Keep live influences in the original order and trim empty slots."""
    rows = []
    for offset in range(0, len(vertices), 76):
        influences = [vertices[offset+i:offset+i+16] for i in range(0,64,16)
                      if vertices[offset+i+13]]
        rows.append((influences, vertices[offset+64:offset+76]))
    lanes = max(len(influences) for influences, _ in rows)
    packed = b''.join(b''.join(influences) + bytes(16*(lanes-len(influences))) + tail
                      for influences, tail in rows)
    return packed, lanes


def source(key):
    found=list(asset.rglob(key+'.slwa'))
    if glass_only and not found:
        found=list((root/'retail-converted').rglob(key+'.slwa'))
    if len(found)!=1: raise ValueError('HD source absent or ambiguous')
    return found[0]
original=(root/'campaign-hd/bundles/dam-props.gwl').read_bytes()
for stage,name in sorted({v:k for k,v in stagechars.level_names(n64).items()}.items()):
    if stage not in {33,34,35,36,9,20,26,43,27,22,24,29,30,25,37,23,39,41,28,32}:continue
    if glass_only and stage not in window_stages: continue
    atlas=[]; draws=[]
    if actors_only:
     pass
    elif stage!=33:
     for e in sorted(stageprops.stage_props(name,root=n64), key=lambda x:-x['count']):
        num=e['index']; key=e['key']; slug=e['item']
        try:
            if num>=512: raise ValueError('ID outside GX prop range')
            if num==119 and not glass_only: raise ZeroDivisionError('division by zero')  # reference pack predates the prop-119 fix
            if e['glass'] and not (glass_only and (slug.startswith('glassware') or slug.startswith('window'))): raise ValueError('translucent prop requires separate validation')
            v,ix,materials,meshes,images=props.source_model(source(key),cart/'prop'/slug/'Model.c')
            extra=world.build_draws(v,ix,materials,meshes,len(images),spatial=False,texture_base=len(atlas),prop_id=num)
            if not extra or len(atlas)+len(images)>128: raise ValueError('GX prop atlas budget')
            result=world.pack_scene(b'GWPR',atlas+images,draws+extra)
            if len(result)>5*1024*1024: raise ValueError('GX prop memory budget')
            atlas.extend(images); draws.extend(extra)
        except (ValueError,OSError,ZeroDivisionError,struct.error) as exc: report.writerow([stage,'prop',num,key,str(exc)])
        else: report.writerow([stage,'prop',num,key,'converted'])
     if draws: (bundles/f'p{stage:02}.gwl').write_bytes(world.pack_scene(b'GWPR',atlas,draws))
    else:
     (bundles/'p33.gwl').write_bytes(original)
    if glass_only:
        print(stage,name,len(draws),flush=True)
        continue
    actor_atlas=[]; actor_draw=[]
    atlas_ids={}
    inv=stagechars.inventory(name,root=n64)
    for head in inv.get('heads',[]): report.writerow([stage,'head',head['index'],head['key'],'renderer uses original head'])
    body={e['index']:e['key'] for e in inv['bodies']}
    body.update({k:'char/'+v for k,v in actors.BODY_IDS.items()})
    jobs=[(num,key,'chr',actors.body_map) for num,key in body.items()]
    if stage==33: jobs.insert(0,(400,'prop/miltruck','prop',actors.truck_map))
    guns=sorted(viewmodels.inventory(name,n64),
                key=lambda r:(r['via']=='ALL GUNS',r['item'] not in actors.WEAPONS))
    jobs += [(256+r['index'],r['key'],'gun',actors.weapon_map) for r in guns
             if r['drawn'] and r['key'] and 0<=r['index']<144]
    for num,key,folder,mapper in jobs:
      slug=key.rsplit('/',1)[1]
      try:
        a,d=actors.actor(source(key),cart/folder/slug/'Model.c',mapper,num,0)
        new_atlases = {}
        remap = []
        for atlas in a:
            atlas = (*atlas[:3], bytes(atlas[3]))
            if atlas in atlas_ids:
                remap.append(atlas_ids[atlas])
            else:
                remap.append(new_atlases.setdefault(atlas, len(actor_atlas)+len(new_atlases)))
        if not d or len(actor_atlas)+len(new_atlases)>128: raise ValueError('GX actor atlas budget')
        d=[(model,remap[tex],blend,flags,packed,dl,lanes)
           for model,tex,blend,flags,v,dl in d
           for packed,lanes in [pack_influences(v)]]
        if len(d)+len(actor_draw)>2048: raise ValueError('GX actor draw budget')
        estimate=sum(len(x[3])+32 for x in [*actor_atlas,*new_atlases])+sum(len(q[4])+len(q[5])+96 for q in actor_draw+d)
        if estimate>5*1024*1024: raise ValueError('GX actor memory budget')
        actor_atlas.extend(new_atlases)
        atlas_ids.update(new_atlases)
        actor_draw.extend(d)
      except (ValueError,OSError,ZeroDivisionError,struct.error,KeyError,AttributeError) as exc: report.writerow([stage,folder,num,key,str(exc)])
      else: report.writerow([stage,folder,num,key,'converted'])
    if actor_draw:
        blob=bytearray(32+16*len(actor_atlas)+32*len(actor_draw))
        for i,(dims,fmt,clamp,pixels) in enumerate(actor_atlas):
            off=actors.aligned(blob,pixels)
            struct.pack_into('>4H2I',blob,32+i*16,*dims,fmt,clamp,off,len(pixels))
        for i,(key,texture,blend,flags,v,dl,lanes) in enumerate(actor_draw):
            vpos,dpos=actors.aligned(blob,v),actors.aligned(blob,dl)
            struct.pack_into('>4H6I',blob,32+16*len(actor_atlas)+32*i,key,texture,blend,flags,
                             vpos,len(v),dpos,len(dl),lanes,0)
        struct.pack_into('>4s4I',blob,0,b'GWSK',2,len(blob),len(actor_atlas),len(actor_draw))
        (bundles/f'a{stage:02}.gwl').write_bytes(blob)
    print(stage,name,len(draws),len(actor_draw),flush=True)

