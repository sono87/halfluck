"""Shared helpers for the HD exporter steps."""
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]


def port_tools():
    p = str(REPO / 'port' / 'tools')
    if p not in sys.path:
        sys.path.insert(0, p)


def read_gxt(blob):
    magic, ver, count, total = struct.unpack_from('>4sIII', blob)
    if (magic, ver, total) != (b'GWTX', 1, len(blob)):
        raise ValueError('not a GWTX v1 texture pack')
    recs = [struct.unpack_from('>6HI', blob, 16 + 16 * i) for i in range(count)]
    out = {}
    for i, r in enumerate(recs):
        w, h, fmt = r[3], r[4], r[5]
        block = 8 if fmt == 14 else 4
        size = ((w + block - 1) // block) * ((h + block - 1) // block) * (64 if fmt == 6 else 32)
        out[r[0]] = (r[:6], blob[r[6]:r[6] + size])
    return out


def write_gxt(entries):
    start = (16 + 16 * len(entries) + 31) & ~31
    table, data = bytearray(), bytearray()
    for key in sorted(entries):
        row, pixels = entries[key]
        table += struct.pack('>6HI', *row, start + len(data))
        data += pixels
    return (struct.pack('>4sIII', b'GWTX', 1, len(entries), start + len(data)) + table).ljust(start, b'\0') + data
