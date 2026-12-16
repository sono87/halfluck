"""Unpacks the game assets from the user's ROM into a decomp checkout.

Does what the decomp's `make extract_u convert_props convert_chrs convert_guns`
does, without a shell, a C compiler or Docker: the ROM is cut into files by the
decomp's own lists, compressed files are inflated with zlib, and the decomp's
own Python converters run with this Python.

    python romextract.py <decomp folder>        (needs baserom.u.z64 in it)
"""
import csv
import os
import subprocess
import sys
import zlib
from pathlib import Path

DIRS = ('assets assets/font assets/images assets/images/split assets/music assets/ramrom/e '
        'assets/obseg assets/obseg/bg assets/obseg/brief assets/obseg/chr assets/obseg/gun '
        'assets/obseg/prop assets/obseg/setup assets/obseg/setup/u assets/obseg/stan '
        'assets/obseg/text assets/obseg/text/u').split()
ENV = dict(os.environ, PYTHONIOENCODING='utf-8')     # the scripts print check marks
HEADER_1172 = 2            # a compressed file starts with 0x11 0x72, then raw deflate


def inflate_1172(data):
    d = zlib.decompressobj(-zlib.MAX_WBITS)
    return d.decompress(data[HEADER_1172:]) + d.flush()


def cut(rom, listing, root, log):
    """Writes every row of a decomp file list: offset,size,name,compressed,extract."""
    n = 0
    with open(listing, newline='') as f:
        for row in csv.reader(f):
            if len(row) < 3 or not row[0].strip():
                continue
            offset, size, name = int(row[0]), int(row[1]), row[2]
            compressed = len(row) > 3 and row[3].strip() == '1'
            extract = len(row) <= 4 or row[4].strip() == '1'
            if not extract:
                continue
            data = rom[offset:offset + size]
            if compressed:
                data = inflate_1172(data)
            out = root / name
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(data)
            n += 1
    log(f'    {n} files from {Path(listing).name}')


def convert(root, kind, letter, script, log):
    """The decomp's convert_<kind> target: only while unconverted binaries remain."""
    if any((root / 'assets/obseg' / kind).glob(f'{letter}*Z.bin')):
        subprocess.run([sys.executable, f'scripts/{script}', '--force', '--cleanup'], cwd=root,
                       check=False, stdout=subprocess.DEVNULL, env=ENV)
        for f in (root / 'assets/obseg' / kind).rglob('*.c'):     # Windows Python writes CRLF
            b = f.read_bytes()
            if b'\r\n' in b:
                f.write_bytes(b.replace(b'\r\n', b'\n'))
        log(f'    {kind} models converted')


def extract(root, log=print):
    root = Path(root)
    rom = (root / 'baserom.u.z64').read_bytes()
    if (root / 'assets/obseg/ob__ob_end.seg').exists():
        log('    assets already extracted')
    else:
        for d in DIRS:
            (root / d).mkdir(parents=True, exist_ok=True)
        cut(rom, root / 'scripts/filelist.u.csv', root, log)
        (root / 'build/u').mkdir(parents=True, exist_ok=True)
        subprocess.run([sys.executable, 'scripts/make/sync_imagelist_with_def.py', 'build/u/imagelist.csv'],
                       cwd=root, check=True, stdout=subprocess.DEVNULL, env=ENV)
        cut(rom, root / 'build/u/imagelist.csv', root, log)
    convert(root, 'prop', 'P', 'generate_prop_model_c.py', log)
    convert(root, 'chr', 'C', 'generate_chr_c.py', log)
    convert(root, 'gun', 'G', 'generate_gun_c.py', log)


if __name__ == '__main__':
    extract(sys.argv[1])
