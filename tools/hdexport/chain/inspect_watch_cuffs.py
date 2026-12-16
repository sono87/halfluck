import importlib.util
from pathlib import Path
import re
import struct
from PIL import Image, ImageDraw

spec = importlib.util.spec_from_file_location('watch', Path(__file__).with_name('complete-watch-assets.py'))
watch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(watch)
import watchhand
import remasterchar

native = '@DECOMP@'
name = 'suit_lf_hand'
nsw, _, ntex = watchhand.model_header(name, native)
arm = watchhand.read_game_arm(watchhand.rom_file(watch.app/'rom.z64',
    'assets/obseg/chr/Csuit_lf_handZ.bin', native), nsw, ntex)
items = [remasterchar.read_character(watch.p.retail/f'files/{mode}/char/suitlfhand/default.bin')
         for mode in ('new', 'original')]
remaster, original = items
rel, mapping, sleeves, lines = watchhand.derive(*items, arm, watchhand.matrix_names(name, native))
frame = watchhand.Frame(arm, rel)
groups = watchhand.image_groups(original)
identified = watchhand.identify_original(groups, {i:t['w'] for i,t in enumerate(original['textures'])}, arm, rel)

if __name__ == '__main__':
    print(*lines, sep='\n')
    names = re.findall(r'^IMAGE\(([^,]+),',Path(native,'assets/images.def').read_text(),re.M)
    for switch, runs in arm['cuffs'].items():
        print(switch,[(hex(t), names[t], len(tris), [i for i, tid in identified.items() if tid == t])
                for t,tris in runs if t is not None])
    sheet = Image.new('RGB',(800,480),'#aaaaaa')
    draw = ImageDraw.Draw(sheet)
    for row,item in enumerate(items):
        for i,texture in enumerate(item['textures']):
            print(row,i,texture.keys(),texture['w'],texture['h'])
            pix = Image.frombytes('RGBA',(texture['w'],texture['h']),texture['rgba'])
            pix.thumbnail((97,90))
            x,y = (i%8)*100,(row*2+i//8)*120
            sheet.paste(pix,(x,y+20),pix)
            draw.text((x+4,y+2),f'{row}:{i}  {identified.get(i,"") if row else ""}',fill='black')
    sheet.save('watch-cuff-sources.jpg')
