import sys
from pathlib import Path

work = Path('@CHAIN@/work')
sys.path[:0] = [str(work/'retail-tools/extract/tools/worldasset'), str(work/'campaign-hd/port/tools')]
import prepare
import remasterworld
from build_dam_world import build

output = work/'campaign-multiplayer-assets'
find_pool = remasterworld.pool_ending_at


def compact_first_pool(graph, length, end):
    pool, count, stream = find_pool(graph, length, end)
    if pool is not None:
        return pool, count, stream
    words = remasterworld._words(graph)
    # Library and Complex declare offset zero in the compact vertex-buffer
    # directory. Later pools also have expanded descriptors. The first pool
    # only has the directory entry, followed by another validated buffer.
    matches = [
        i for i in range(len(words)-6)
        if tuple(words[i:i+3]) in ((0x20a, 0, 0x579a8), (0x249, 0, 0xcb868))
        and words[i+2] == end and end % 24 == 0
        and words[i+4] > end and words[i+4]+words[i+5] <= length
        and words[i+5] % 24 == 0
    ]
    if len(matches) == 1:
        return (matches[0]*4, 24, 0, end, end//24), 1, None
    return pool, count, stream


if __name__ == '__main__':
    remasterworld.pool_ending_at = compact_first_pool
    prepare.CHART_SHORT_ITEMS += ('caves',)
    levels = sys.argv[1:] or ('library', 'complex', 'caves')
    for level in levels:
        rc = prepare.prepare_background('background', level, str(work/'retail-paired-source'),
            str(output/'source'), rom=str(work/'campaign-geometry-verified-final/sdroot/apps/halfluck/rom.z64'))
        if rc:
            raise SystemExit(rc)
        pack = build(output/f'source/remaster/background/{level}.slwa')
        assert len(pack) <= 10 * 1024 * 1024
        (output/f'{level}.gwl').write_bytes(pack)
        print(level, len(pack), flush=True)
