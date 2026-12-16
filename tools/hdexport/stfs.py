"""Read the files out of an STFS package (LIVE/PIRS/CON), the container a
downloaded console game is stored in.

    python stfs.py <package> <out folder>

Only reading is done: the package is the user's own, and nothing it holds is
kept anywhere but the folder they choose.
"""
import os
import struct
import sys

BLOCK = 0x1000


class Stfs:
    def __init__(self, path):
        self.f = open(path, 'rb')
        head = self.read(0, 0x400)
        if head[:4] not in (b'LIVE', b'PIRS', b'CON '):
            raise ValueError('not an STFS package')
        header_size, = struct.unpack_from('>I', head, 0x340)
        sep = head[0x37B]
        self.table_blocks, = struct.unpack_from('<H', head, 0x37C)
        self.table_start = int.from_bytes(head[0x37E:0x381], 'little')
        self.sex = (~sep) & 1
        self.first = (header_size + 0xFFF) & 0xFFFFF000
        self.entries = self._file_table()

    def read(self, offset, size):
        self.f.seek(offset)
        return self.f.read(size)

    def data_block(self, n):
        out = (((n + 0xAA) // 0xAA) << self.sex) + n
        if n < 0xAA:
            return out
        if n < 0x70E4:
            return out + (((n + 0x70E4) // 0x70E4) << self.sex)
        return (1 << self.sex) + out + (((n + 0x70E4) // 0x70E4) << self.sex)

    def addr(self, n):
        return (self.data_block(n) << 12) + self.first

    def hash_entry(self, n):
        """Level-0 hash entry of block n (its next-block link)."""
        table = 0
        if n >= 0xAA:
            table = (n // 0xAA) * (0xAA + (1 << self.sex))
            table += ((n // 0x70E4) + 1) << self.sex
        if n >= 0x70E4:
            table += 1 << self.sex
        return self.read((table << 12) + self.first + (n % 0xAA) * 0x18, 0x18)

    def blocks(self, start, count, consecutive):
        n = start
        for i in range(count):
            yield n
            if consecutive:
                n += 1
            else:
                n = int.from_bytes(self.hash_entry(n)[0x15:0x18], 'big')

    def _file_table(self):
        raw = b''.join(self.read(self.addr(b), BLOCK)
                       for b in self.blocks(self.table_start, self.table_blocks, False))
        entries = []
        for i in range(0, len(raw), 0x40):
            e = raw[i:i + 0x40]
            flags = e[0x28]
            if not flags & 0x3F:
                break
            name = e[:flags & 0x3F].decode('latin-1')
            entries.append(dict(
                name=name, dir=bool(flags & 0x80), consecutive=bool(flags & 0x40),
                blocks=int.from_bytes(e[0x29:0x2C], 'little'),
                start=int.from_bytes(e[0x2F:0x32], 'little'),
                parent=struct.unpack_from('>h', e, 0x32)[0],
                size=struct.unpack_from('>I', e, 0x34)[0]))
        return entries

    def path(self, i):
        parts = []
        while i != -1:
            parts.append(self.entries[i]['name'])
            i = self.entries[i]['parent']
        return '/'.join(reversed(parts))

    def files(self):
        for i, e in enumerate(self.entries):
            if not e['dir']:
                yield self.path(i), e

    def extract(self, e, dst):
        left = e['size']
        with open(dst, 'wb') as out:
            for b in self.blocks(e['start'], e['blocks'], e['consecutive']):
                chunk = self.read(self.addr(b), min(BLOCK, left))
                out.write(chunk)
                left -= len(chunk)
                if left <= 0:
                    break

    def extract_all(self, out, progress=None):
        files = list(self.files())
        for k, (rel, e) in enumerate(files):
            dst = os.path.join(out, *rel.split('/'))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            self.extract(e, dst)
            if progress:
                progress(k + 1, len(files), rel)
        return len(files)


if __name__ == '__main__':
    n = Stfs(sys.argv[1]).extract_all(sys.argv[2])
    print(n, 'files')
