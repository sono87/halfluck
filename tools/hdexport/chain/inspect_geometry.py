from collections import Counter, defaultdict
from pathlib import Path
import struct
import sys

root = Path('@CHAIN@/work')
app = root/'campaign-complete-watch-depth/sdroot/apps/halfluck'


def load(path):
    blob = path.read_bytes()
    _, version, size, number_atlases, number_draws = struct.unpack_from('>4s4I', blob)
    assert version == 1 and size == len(blob)
    atlases = [((w,h),fmt,sampling,blob[offset:offset+length])
               for w,h,fmt,sampling,offset,length in struct.iter_unpack('>4H2I', blob[32:32+16*number_atlases])]
    draws = []
    start = 32 + 16 * number_atlases
    for tid, blend, flags, vo, vn, dl, dn, *bounds in struct.iter_unpack('>2H5I6f', blob[start:start+48*number_draws]):
        v = list(struct.iter_unpack('>3f4B2f', blob[vo:vo+vn]))
        sentences = []
        offset = dl
        while offset < dl+dn and blob[offset]:
            assert blob[offset] == 0x96
            n = struct.unpack_from('>H',blob,offset+1)[0]
            assert n%3 == 0
            for *tri, in struct.iter_unpack('>9H', blob[offset+3:offset+3+6*n]):
                assert tri[::3]==tri[1::3]==tri[2::3]
                sentences.append(tuple(tri[::3]))
            offset += 3+6*n
        draws.append((tid, blend, flags, v, sentences, bounds))
    return atlases, draws


if __name__ == '__main__':
    for name in ('dam','facility'):
        atlases, draws = load(app/f'{name}.gwl')
        print(name, len(atlases), len(draws))
        sets = defaultdict(Counter)
        duplicates = Counter()
        for tid, blend, flags, v, tris, b in draws:
            if name == 'facility' and (b[0]>1600 or b[3]<-2200 or b[2]>2500 or b[5]<-1800):
                continue
            if name == 'dam' and (flags & 48 or blend == 1):
                print(' '.join(map(str,(tid,blend,flags,len(tris),tuple(round(i) for i in b)))))
            for tri in tris:
                pos = [tuple(round(x) for x in v[i][:3]) for i in tri]
                if name == 'facility' and (abs(sum(p[0] for p in pos)/3) > 1600
                        or not -1800 <= sum(p[2] for p in pos)/3 <= 2500):
                    continue
                sets[tuple(sorted(pos))][tid, blend, flags] += 1
        for tags in sets.values():
            if tags.total() > 1:
                duplicates[tuple(sorted(tags.items()))] += 1
        print('duplicate geometry:',duplicates.most_common(30))
