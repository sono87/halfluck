"""Give coplanar opaque overlays in a GWLV world bundle a decal copy.

Some HD backgrounds author an overlay (darker tiles, trim) as ordinary
opaque geometry on the same plane as the surface under it and rely on draw
order with exact float depth. GX's 24-bit fixed-point depth of two
different triangulations of one plane disagrees pixel by pixel, so on a Wii
the two layers fight and flicker (Dolphin hides this). For every opaque
triangle that shares area with an earlier opaque list's triangle on the
same plane this adds a copy in a decal list: decals are drawn after the
opaque world with a small depth bias, so the later layer stays on top. The
originals stay in place and keep writing depth.

    python gwl_overlays.py world.gwl [out.gwl]
"""
from collections import defaultdict
import math
from pathlib import Path
import struct
import sys

CELL = 256.0
MAX_CELLS = 16
DIST_TOLERANCE = 0.5


def _aligned(n):
    return (n + 31) & ~31


def _overlap2d(a, b):
    """Triangles share real area (separating axes with a margin, so ones
    that only touch along an edge do not count)."""
    for t, o in ((a, b), (b, a)):
        for i in range(3):
            p, q = t[i], t[(i + 1) % 3]
            nx, ny = p[1] - q[1], q[0] - p[0]
            margin = 0.25 * math.hypot(nx, ny)
            ta = [nx * x + ny * y for x, y in t]
            oa = [nx * x + ny * y for x, y in o]
            if max(ta) < min(oa) + margin or max(oa) < min(ta) + margin:
                return False
    return True


def _lists(blob):
    magic, version, length, atlases, count = struct.unpack_from('>4s4I', blob)
    if magic != b'GWLV' or version != 1 or length != len(blob):
        raise ValueError('not a GWLV world bundle')
    base = 32 + 16 * atlases
    out = []
    for i in range(count):
        texture, blend, flags, vpos, vlen, dpos, dlen = struct.unpack_from('>2H5I', blob, base + 48 * i)
        n = struct.unpack_from('>H', blob, dpos + 1)[0]
        idx = [struct.unpack_from('>H', blob, dpos + 3 + 6 * k)[0] for k in range(n)]
        out.append((texture, blend, flags, vpos, vlen, idx))
    return atlases, out


def overlay_triangles(blob):
    """{list index: [triangle numbers]} of opaque triangles on an earlier
    opaque list's surface."""
    _, lists = _lists(blob)
    planes = defaultdict(dict)
    found = defaultdict(list)

    def corners(vpos, idx, t):
        return tuple(sorted(blob[vpos + 24 * idx[3 * t + k]:vpos + 24 * idx[3 * t + k] + 24] for k in range(3)))
    # Triangles that already have a decal copy (a second run changes nothing).
    decals = {(texture, blend, corners(vpos, idx, t))
              for texture, blend, flags, vpos, vlen, idx in lists
              if flags & 1 and not flags & 16 and not flags >> 16 for t in range(len(idx) // 3)}
    for li, (texture, blend, flags, vpos, vlen, idx) in enumerate(lists):
        # Opaque and cutout lists of the world itself only: no blended,
        # decal, panorama or prop-model lists.
        if blend == 1 or flags & 17 or flags >> 16:
            continue
        for t in range(len(idx) // 3):
            p = [struct.unpack_from('>3f', blob, vpos + 24 * idx[3 * t + k]) for k in range(3)]
            e1 = [p[1][i] - p[0][i] for i in range(3)]
            e2 = [p[2][i] - p[0][i] for i in range(3)]
            n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]]
            size = math.sqrt(sum(x * x for x in n))
            if size < 1e-6:
                continue
            n = [x / size for x in n]
            axis = max(range(3), key=lambda i: abs(n[i]))
            if n[axis] < 0:
                n = [-x for x in n]
            dist = sum(n[i] * p[0][i] for i in range(3))
            u, v = [i for i in range(3) if i != axis]
            flat = [(q[u], q[v]) for q in p]
            key = tuple(round(x * 200) for x in n)
            slot = round(dist)
            lo = [min(c[k] for c in flat) for k in (0, 1)]
            hi = [max(c[k] for c in flat) for k in (0, 1)]
            ax = range(math.floor(lo[0] / CELL), math.floor(hi[0] / CELL) + 1)
            ay = range(math.floor(lo[1] / CELL), math.floor(hi[1] / CELL) + 1)
            # A large triangle (huge outdoor levels) is kept once, not in
            # every cell it covers, so memory stays proportional to the mesh.
            big = len(ax) * len(ay) > MAX_CELLS
            cells = () if big else [(a, b) for a in ax for b in ay]
            hit, seen = False, set()
            for s in (slot - 1, slot, slot + 1):
                bucket = planes[key].get(s)
                if not bucket:
                    continue
                grid, large, everything = bucket
                groups = [everything] if big else [large] + [grid.get(c, ()) for c in cells]
                for group in groups:
                    for other in group:
                        if id(other) in seen:
                            continue
                        seen.add(id(other))
                        olist, odist, oflat = other
                        if (olist != li and abs(odist - dist) < DIST_TOLERANCE
                                and _overlap2d(flat, oflat)):
                            hit = True
                            break
                    if hit:
                        break
                if hit:
                    break
            if hit and (texture, blend, corners(vpos, idx, t)) not in decals:
                found[li].append(t)
            entry = (li, dist, flat)
            grid, large, everything = planes[key].setdefault(slot, (defaultdict(list), [], []))
            everything.append(entry)
            if big:
                large.append(entry)
            for c in cells:
                grid[c].append(entry)
    return found


def add_decal_copies(blob):
    blob = bytes(blob)
    atlases, lists = _lists(blob)
    found = overlay_triangles(blob)
    if not found:
        return blob, 0
    count = len(lists)
    table = 32 + 16 * atlases
    old_end = table + 48 * count
    new = []  # (texture, blend, flags, vertex bytes, display list, bounds)
    for li in sorted(found):
        texture, blend, flags, vpos, vlen, idx = lists[li]
        remap, vdata, dl = {}, bytearray(), bytearray()
        bounds = [[math.inf] * 3, [-math.inf] * 3]
        for t in found[li]:
            for k in range(3):
                i = idx[3 * t + k]
                if i not in remap:
                    remap[i] = len(remap)
                    vertex = blob[vpos + 24 * i:vpos + 24 * i + 24]
                    vdata += vertex
                    for axis, value in enumerate(struct.unpack_from('>3f', vertex)):
                        bounds[0][axis] = min(bounds[0][axis], value)
                        bounds[1][axis] = max(bounds[1][axis], value)
                dl += struct.pack('>3H', remap[i], remap[i], remap[i])
        dl = struct.pack('>BH', 0x96, len(dl) // 6) + dl
        dl += bytes(-len(dl) % 32)
        new.append((texture, blend, flags | 1, bytes(vdata), bytes(dl), bounds))
    # Grow the draw table; every payload moves by a 32-byte multiple.
    shift = _aligned(old_end + 48 * len(new)) - _aligned(old_end)
    first_payload = min([struct.unpack_from('>I', blob, 32 + 16 * a + 8)[0] for a in range(atlases)] +
                        [struct.unpack_from('>I', blob, table + 48 * d + 8)[0] for d in range(count)])
    out = bytearray(blob[:old_end])
    out += bytes(first_payload + shift - old_end - 48 * len(new))
    out[old_end:old_end] = bytes(48 * len(new))
    out += blob[first_payload:]
    for a in range(atlases):
        o = 32 + 16 * a + 8
        struct.pack_into('>I', out, o, struct.unpack_from('>I', out, o)[0] + shift)
    for d in range(count):
        o = table + 48 * d
        struct.pack_into('>I', out, o + 8, struct.unpack_from('>I', out, o + 8)[0] + shift)
        struct.pack_into('>I', out, o + 16, struct.unpack_from('>I', out, o + 16)[0] + shift)
    for k, (texture, blend, flags, vdata, dl, bounds) in enumerate(new):
        out += bytes(-len(out) % 32)
        vp = len(out); out += vdata
        out += bytes(-len(out) % 32)
        dp = len(out); out += dl
        struct.pack_into('>2H5I6f', out, old_end + 48 * k, texture, blend, flags, vp, len(vdata),
                         dp, len(dl), *bounds[0], *bounds[1])
    struct.pack_into('>4s4I', out, 0, b'GWLV', 1, len(out), atlases, count + len(new))
    return bytes(out), sum(len(v) for v in found.values())


def process(path, out=None):
    data, n = add_decal_copies(Path(path).read_bytes())
    if n:
        Path(out or path).write_bytes(data)
    elif out:
        Path(out).write_bytes(data)
    return n


if __name__ == '__main__':
    n = process(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else None)
    print(f'{sys.argv[1]}: {n} overlay triangles given a decal copy')
