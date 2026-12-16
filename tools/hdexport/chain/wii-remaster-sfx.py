import json
import re
import struct
from pathlib import Path
import sys

import numpy as np


ROOT = Path('@CHAIN@/work')
BANK = ROOT/'campaign-remaster-audio/banks'
OUT = ROOT/'campaign-remaster-sfx'
CONSTANTS = Path('@DECOMP@') / json.load(open('@UPSTREAM@', encoding='utf-8'))['constants_h']
ALIASES = {
    '13_gethit_girl1_sfx': '13_get_hit_girl1_sfx',
    '243_trigger_mine': '243_watch_detonate_mine_sfx',
}
BLOCK_BYTES = 128
BLOCK_SAMPLES = 249


def sources():
    xwb = (BANK/'sfx.xwb').read_bytes()
    xsb = (BANK/'sfx.xsb').read_bytes()
    assert xwb[:4] == b'DNBW' and xsb[:8] == b'KBDS\x00+\x00+'
    version, _, bank, _, entries, _, _, _, _, _, wave_data, _ = struct.unpack_from('>12I', xwb, 4)
    count = struct.unpack_from('>I', xwb, bank + 4)[0]
    assert version == 43 and count == struct.unpack_from('>H', xsb, 0x13)[0]
    cue_table = struct.unpack_from('>I', xsb, 0x22)[0]
    names = struct.unpack_from('>I', xsb, 0x42)[0]
    symbols = {name.lower(): int(name.split('_')[0])
               for name in re.findall(r'"(\d+_[A-Za-z0-9_]+)"', CONSTANTS.read_text())}
    seen = set()
    for i in range(count):
        cue = cue_table + i * 5
        assert xsb[cue] == 4  # Simple cue with a single referenced sound.
        sound = struct.unpack_from('>I', xsb, cue + 1)[0]
        assert xsb[sound] == 2 and xsb[sound+11] == 0
        index = struct.unpack_from('>H', xsb, sound + 9)[0]
        name_pos = struct.unpack_from('>I', xsb, names + 6*i)[0]
        name = xsb[name_pos:xsb.index(0, name_pos)].decode('ascii').lower()
        if name == '164_sfx':  # A separate cue already uses the exact cartridge name for 164.
            continue
        id = symbols[ALIASES.get(name, name)]
        assert id not in seen and 0 < id < 262 and index < count, (i, id, index, name)
        seen.add(id)
        _, fmt, offset, length, loop_start, loop_len = struct.unpack_from('>6I', xwb, entries + 24*index)
        assert fmt & 3 == 0 and (fmt >> 2) & 7 == 1 and (fmt >> 5) & 0x3ffff == 44100
        assert fmt >> 31 == 1 and not (loop_start or loop_len)
        yield id, name, xwb[wave_data+offset:wave_data+offset+length]


def prepare():
    (OUT/'source').mkdir(parents=True, exist_ok=True)
    (OUT/'encoded').mkdir(exist_ok=True)
    rom = (ROOT/'campaign-intro-verified/sdroot/apps/halfluck/rom.z64').read_bytes()
    ctl = rom[0x2ebde0:0x2f19a0]
    word = lambda offset: struct.unpack_from('>I', ctl, offset)[0]
    instrument = word(word(4) + 12)
    pending = OUT/'loops.txt'
    loops = []
    for id, name, data in sources():
        sound = word(instrument + 12 + 4*id)
        envelope, _, wavetable = struct.unpack_from('>3I', ctl, sound)
        sustain = struct.unpack_from('>i', ctl, envelope + 4)[0] == -1
        loop = word(wavetable + 12)
        if sustain and loop:
            samples = np.frombuffer(data, dtype='>i2').astype(np.float32)
            # Use the steady part of the authored sound. Overlap the two ends
            # so the native mixer can loop sustained emitters without clicks.
            onset = len(samples)//8
            start = len(samples)//4
            end = len(samples)*7//8
            overlap = min(441, start-onset, end-start)
            fade = np.linspace(0, 1, overlap, endpoint=False)
            samples[end-overlap:end] *= 1-fade
            samples[end-overlap:end] += samples[start-overlap:start]*fade
            data = samples[:end].astype('>i2').tobytes()
            loops.append(f'{id} {(start+1)//2} {(end+1)//2}')
        (OUT/f'source/{id:03}.s16').write_bytes(data)
    pending.write_text('\n'.join(loops)+'\n')


def rip_chunks(wav):
    assert wav[:4] == b'RIFF' and wav[8:12] == b'WAVE'
    result = {}
    offset = 12
    while offset + 8 <= len(wav):
        tag, size = struct.unpack_from('<4sI', wav, offset)
        result[tag] = wav[offset+8:offset+8+size]
        offset += 8 + size + size%2
    return result


def pack():
    loops = {}
    for line in (OUT/'loops.txt').read_text().splitlines():
        id, start, end = map(int, line.split())
        loops[id] = start, end
    records = bytearray()
    data = bytearray()
    logical = 0
    for id, _, source in sorted(sources()):
        pcm_source = (OUT/f'source/{id:03}.s16').stat().st_size
        chunks = rip_chunks((OUT/f'encoded/{id:03}.wav').read_bytes())
        assert struct.unpack_from('<HHIIHHHH', chunks[b'fmt '])[:3] == (17, 1, 22050)
        assert struct.unpack_from('<HHIIHHHH', chunks[b'fmt '])[4:] == (128, 4, 2, 249)
        blocks = chunks[b'data']
        samples = (pcm_source+3)//4
        assert (samples + BLOCK_SAMPLES-1)//BLOCK_SAMPLES * BLOCK_BYTES == len(blocks), (id, samples, len(blocks))
        start, end = loops.get(id, (0, 0))
        records.extend(struct.pack('>6I', id, logical, samples, start, end, len(data)))
        data.extend(blocks)
        logical += (samples*2+31)&~31
    count = len(records)//24
    assert count == 208 and logical < 0x1000000
    (OUT/'hdsfx.gwa').write_bytes(struct.pack('>4sII', b'GES1', count, len(data)) + records + data)
    print(f'{count} matched effects, {len(loops)} sustained loops, {len(data):,} bytes')


if __name__ == '__main__':
    {'prepare': prepare, 'pack': pack}[sys.argv[1]]()
