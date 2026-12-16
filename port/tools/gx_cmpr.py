import io

from PIL import Image


def _reverse_pairs(value):
    return ((value & 3) << 6) | ((value & 12) << 2) | ((value & 48) >> 2) | (value >> 6)


def cmpr_pixels(image):
    """Transcode row-major BC1 blocks to GX's 8x8 CMPR tiles."""
    w, h = image.size
    padded_w, padded_h = (w + 7) & ~7, (h + 7) & ~7
    if (w, h) != (padded_w, padded_h):
        padded = Image.new("RGB", (padded_w, padded_h))
        padded.paste(image.convert("RGB"))
        if w < padded_w:
            padded.paste(image.crop((w-1, 0, w, h)).resize((padded_w-w,h)), (w,0))
        if h < padded_h:
            padded.paste(padded.crop((0,h-1,padded_w,h)).resize((padded_w,padded_h-h)), (0,h))
    else:
        padded = image.convert("RGB")
    dds = io.BytesIO()
    padded.save(dds, format="DDS", pixel_format="DXT1")
    dds = dds.getvalue()
    if dds[84:88] != b"DXT1" or len(dds) != 128 + padded_w*padded_h//2:
        raise ValueError("Unexpected DDS layout")
    bc1 = dds[128:]
    stride = padded_w // 4 * 8
    pixels = bytearray()
    for y in range(0, padded_h // 4, 2):
        for x in range(0, padded_w // 4, 2):
            for dy, dx in ((0,0), (0,1), (1,0), (1,1)):
                pos = (y+dy)*stride + (x+dx)*8
                a,b,c,d,*selectors = bc1[pos:pos+8]
                pixels.extend((b,a,d,c))
                pixels.extend(map(_reverse_pairs,selectors))
    return pixels
