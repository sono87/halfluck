from math import dist
import struct
from pathlib import Path

from PIL import Image

import inspect_geometry as geometry

port_tools = geometry.root/'campaign-hd/port/tools'
import sys
sys.path.insert(0, str(port_tools))
from build_dam_world import rgba8, aligned

source = Path('@HDASSETS@/worldassets/remaster/background')
destination = geometry.root/'campaign-geometry-fixes'


def dam():
    path = geometry.app/'dam.gwl'
    blob = bytearray(path.read_bytes())
    _, _, _, atlases, draws = struct.unpack_from('>4s4I', blob)
    _, parsed = geometry.load(path)
    base = 32 + 16 * atlases
    rock_surfaces = [
        tuple(sorted(vertices[i][:3] for i in tri))
        for texture, blend, flags, vertices, triangles, _ in parsed
        if texture == 46 and blend == 0 and flags & 32
        for tri in triangles
    ]
    rounded = {tuple(tuple(round(c) for c in corner) for corner in triangle)
               for triangle in rock_surfaces}
    count = 0
    for i, (texture, blend, flags, vertices, triangles, _) in enumerate(parsed):
        if (texture, blend, flags) != (16, 1, 3):
            continue
        for tri in triangles:
            points = tuple(sorted(vertices[j][:3] for j in tri))
            key = tuple(tuple(round(c) for c in corner) for corner in points)
            assert key in rounded or any(all(dist(a, b) < 2 for a, b in zip(points, face))
                                         for face in rock_surfaces)
        struct.pack_into('>I', blob, base + 48 * i + 4, flags | 32)
        count += len(triangles)
    assert len(parsed) == draws and count == 48
    (destination/'dam.gwl').write_bytes(blob)
    print(f'Dam: {count} detaildriehoeken volgen de diepteprojectie van de rotsen')


def facility():
    rail = 41
    classic = geometry.app/'facility.gwl'
    blob = bytearray(classic.read_bytes())
    atlases, draws = geometry.load(classic)
    dims, fmt, flags, top = atlases[rail]
    assert dims == (256, 256) and fmt == 6 and flags == 0
    assert all(-.02 <= v[-1] <= 1.02 for t, _, _, vertices, _, _ in draws
               if t == rail for v in vertices)
    asset = (source/'facility.slwa').read_bytes()
    atlas_offset = struct.unpack_from('<I', asset, 104)[0]
    width, height, pixel_offset, n = struct.unpack_from('<4I', asset, atlas_offset + 16 * rail)
    assert (width, height) == dims and n == width * height * 4
    image = Image.frombytes('RGBA', dims, asset[pixel_offset:pixel_offset + n])
    assert rgba8(image) == top
    payload = bytearray(top)
    alpha = image.getchannel('A')
    coverage = sum(alpha.histogram()[128:]) / (width * height)
    for lod in range(1, 5):
        size = (width >> lod, height >> lod)
        mip = image.resize(size, Image.Resampling.BOX)
        mask = mip.getchannel('A')
        counts = mask.histogram()
        goal = size[0] * size[1] * coverage
        active = 0
        for cutoff in range(255, 0, -1):
            active += counts[cutoff]
            if active >= goal:
                break
        mip.putalpha(mask.point([min(255, round(128 * value / cutoff)) for value in range(256)]))
        payload.extend(rgba8(mip))
    start = aligned(blob, payload)
    struct.pack_into('>4H2I', blob, 32 + 16 * rail, width, height, fmt, (4 << 1) | 1, start, len(payload))
    struct.pack_into('>I', blob, 8, len(blob))
    assert len(blob) <= 10 * 1024 * 1024
    (destination/'facility.gwl').write_bytes(blob)
    print(f'Facility: verticale randklemming op de reling, vier alfabehoudende mipniveaus')


if __name__ == '__main__':
    destination.mkdir(exist_ok=True)
    dam()
    facility()
