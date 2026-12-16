from pathlib import Path
import struct
import sys


TRACKS = {
    2: 12, 3: 13, 4: 14, 6: 15, 7: 17, 8: 18, 9: 19, 10: 20,
    11: 21, 12: 22, 14: 24, 15: 25, 16: 26, 17: 27, 18: 28,
    19: 29, 21: 30, 22: 31, 23: 11, 24: 32, 25: 33, 26: 34,
    27: 35, 28: 36, 29: 37, 31: 38, 32: 39, 33: 40, 34: 41,
    35: 42, 36: 43, 37: 44, 38: 45, 40: 46, 41: 47, 42: 48,
    43: 49, 44: 50, 45: 51, 46: 52, 47: 53, 48: 54, 50: 0,
    51: 1, 55: 4, 56: 5, 57: 6, 58: 7, 59: 23, 60: 8, 61: 9,
}
RATE = 24000


def riff_chunk(kind, contents):
    return kind + struct.pack('<I', len(contents)) + contents + bytes(len(contents) % 2)


def entries(bank):
    data = bank.read_bytes()
    assert data[:4] == b'DNBW'
    version, _, bank_offset, _, entry_off, _, _, _, name_off, _, base, _ = (
        struct.unpack_from('>12I', data, 4))
    assert version == 46 and struct.unpack_from('>I', data, bank_offset + 4)[0] >= 55
    for track, index in TRACKS.items():
        flags, mini, offset, size, start, length = struct.unpack_from(
            '>6I', data, entry_off + 24 * index)
        name = data[name_off+64*index:name_off+64*(index+1)].split(b'\0')[0].decode('ascii')
        duration = flags >> 4
        rate = (mini >> 5) & 0x3ffff
        assert mini & 3 == 1 and (mini >> 2) & 7 == 2 and rate > 22000
        yield track, name, rate, duration, start, length, data[base+offset:base+offset+size]


def export(bank, output):
    output.mkdir(parents=True, exist_ok=True)
    for track, name, rate, duration, start, length, payload in entries(bank):
        size = len(payload)
        block = 0x10000
        fmt = struct.pack('<HHIIHHHHIIIIIIIBBH', 0x166, 2, rate,
                          size*rate//duration, 4, 16, 34, 1, 3,
                          duration, block, 0, duration, 0, 0, 0, 4,
                          (size + block - 1)//block)
        body = b'WAVE' + riff_chunk(b'fmt ', fmt) + riff_chunk(b'data', payload)
        (output/f'{track:02}.xma').write_bytes(riff_chunk(b'RIFF', body))
        print(track, name, rate, duration, start, length)


def pack(bank, source, output):
    output.mkdir(parents=True, exist_ok=True)
    for track, name, rate, duration, start, length, _ in entries(bank):
        path = source/f'{track:02}.pcm'
        size = path.stat().st_size
        sample_count = size//4
        expected = round(duration*RATE/rate)
        assert size % 4 == 0 and abs(sample_count-expected) < RATE//3, (track, name, sample_count, expected)
        begin = round(start*RATE/rate) if length else 0
        end = min(sample_count, round((start+length)*RATE/rate)) if length else sample_count
        assert 0 <= begin < end
        with (output/f'{track:02}.pcm').open('wb') as target:
            target.write(struct.pack('>4sIII', b'GEM1', begin, end, bool(length)))
            target.write(path.read_bytes()[:end*4])


if __name__ == '__main__':
    action, *paths = sys.argv[1:]
    {'export': export, 'pack': pack}[action](*map(Path, paths))
