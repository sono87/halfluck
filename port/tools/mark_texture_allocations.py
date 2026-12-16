"""Mark texture allocations in the Wii build's copy of image.c."""
from pathlib import Path
import sys


source, output = map(Path, sys.argv[1:])
text = source.read_text(encoding="utf-8")
anchor = "            pool->leftpos += 8;"
if text.count(anchor) != 1:
    raise SystemExit("Cannot locate the texture allocation header")
# Use the unused last word of the existing eight-byte allocation header.
text = text.replace(anchor, anchor + "\n            *(u32 *)(pool->leftpos - 4) =\n"
                    "                0x47455458u ^ (u32)pool->leftpos ^ (u32)g_TexNumToLoad;")
output.write_text(text, encoding="utf-8")
