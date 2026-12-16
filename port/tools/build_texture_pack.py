import csv
from pathlib import Path
import struct
import sys

from PIL import Image

from gx_cmpr import cmpr_pixels


def rgb565_image(data, w, h):
    pixels = bytearray(w*h*3)
    tiles_w = (w+3)//4
    for y in range(h):
        for x in range(w):
            tile = (y//4 * tiles_w + x//4) * 32
            value = struct.unpack_from(">H", data, tile + 2*(y%4*4+x%4))[0]
            r, g, b = value >> 11, (value >> 5) & 63, value & 31
            pos = (y*w+x)*3
            pixels[pos:pos+3] = bytes(((r<<3)|(r>>2), (g<<2)|(g>>4), (b<<3)|(b>>2)))
    return Image.frombytes("RGB", (w,h), pixels)


def build(pack):
    with (pack / "textures.csv").open(newline="", encoding="utf-8") as manifest:
        rows = list(csv.DictReader(manifest))
    if not 0 < len(rows) <= 2698:
        raise ValueError("Invalid texture count")

    table = bytearray()
    pixels = bytearray()
    seen = set()
    offset = (16 + len(rows) * 16 + 31) & ~31
    for row in sorted(rows, key=lambda row: int(row["n64_id"])):
        number, logical_w, logical_h = (int(row[k]) for k in
                                       ("n64_id", "logical_width", "logical_height"))
        if number in seen or not 0 <= number < 2698 or not (
            0 < logical_w <= 256 and 0 < logical_h <= 256
        ):
            raise ValueError(f"Invalid or duplicate texture ID: {number}")
        seen.add(number)
        tpl = (pack / row["file"]).read_bytes()
        if struct.unpack_from(">5I", tpl) != (0x20AF30, 1, 12, 20, 0):
            raise ValueError(f"Unexpected TPL header: {number}")
        h, w, fmt, start = struct.unpack_from(">HHII", tpl, 20)
        if fmt not in (4, 6) or not all(0 < n <= 256 and not n & (n-1) for n in (w,h)):
            raise ValueError(f"Unsupported GX texture: {number}")
        size = ((w+3)//4)*((h+3)//4)*(32 if fmt == 4 else 64)
        if start < 56 or start + size != len(tpl):
            raise ValueError(f"Invalid GX data extent: {number}")
        data = tpl[start:]
        if fmt == 4:
            data = cmpr_pixels(rgb565_image(data, w, h))
            fmt = 14
        table += struct.pack(">6HI", number, logical_w, logical_h, w, h, fmt, offset + len(pixels))
        pixels += data
    header = struct.pack(">4sIII", b"GWTX", 1, len(rows), offset + len(pixels))
    return (header + table).ljust(offset, b"\0") + pixels


if __name__ == "__main__":
    pack, out = map(Path, sys.argv[1:])
    bundle = build(pack)
    temporary = out.with_name(out.name + ".tmp")
    temporary.write_bytes(bundle)
    temporary.replace(out)
    print(f"{out}: {len(bundle):,} bytes")
