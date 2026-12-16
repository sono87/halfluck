"""Step 1 of the texture pack: prepared .sltx replacements -> GX (the 161-texture base set).

Rules (they reproduce the reference pack byte for byte):
  * GX size per axis = min(cap, next power of two of the source, next power of two of 4x the
    N64 size); cap is 128, or 256 where the N64 axis is >= 128.
  * resample with Lanczos; opaque textures go through RGB565 and then CMPR, textures with
    alpha are stored as RGBA8.
"""
import struct
from pathlib import Path
import numpy as np
from PIL import Image
from common import port_tools
port_tools()
from gx_cmpr import cmpr_pixels
from build_texture_pack import rgb565_image
from build_dam_world import rgba8

# The base set: N64 texture ids (numbers only, no image data).
BASE_IDS_FILE = Path(__file__).with_name('base_texture_ids.txt')


def _p2(n):
    return 1 << (n - 1).bit_length()


def _rgb565_tiles(im):
    a = np.asarray(im.convert('RGB'), dtype=np.uint16)
    h, w, _ = a.shape
    v = ((a[..., 0] >> 3) << 11) | ((a[..., 1] >> 2) << 5) | (a[..., 2] >> 3)
    return b''.join(v[ty:ty+4, tx:tx+4].astype('>u2').tobytes()
                    for ty in range(0, h, 4) for tx in range(0, w, 4))


def read_sltx(path):
    raw = Path(path).read_bytes()
    magic, ver, tid, lw, lh, w, h, _, n = struct.unpack_from('<4sIIHHHHII', raw)
    if magic != b'SLTX' or ver != 1 or n != w * h * 4:
        raise ValueError(f'{path}: not an SLTX v1 file')
    return tid, lw, lh, Image.frombytes('RGBA', (w, h), raw[28:28 + n])


def convert(lw, lh, im):
    dims = tuple(min(256 if l >= 128 else 128, max(4, _p2(s)), _p2(4 * l))
                 for s, l in zip(im.size, (lw, lh)))
    if im.size != dims:
        im = im.resize(dims, Image.Resampling.LANCZOS)
    if im.getchannel('A').getextrema() == (255, 255):
        return dims, 14, bytes(cmpr_pixels(rgb565_image(_rgb565_tiles(im), *dims)))
    return dims, 6, bytes(rgba8(im))


def build(texpack_dir):
    ids = [int(x, 16) for x in BASE_IDS_FILE.read_text().split()]
    entries = {}
    for tid in ids:
        _, lw, lh, im = read_sltx(Path(texpack_dir) / f'{tid:04x}.sltx')
        dims, fmt, px = convert(lw, lh, im)
        entries[tid] = ((tid, lw, lh, *dims, fmt), px)
    return entries
