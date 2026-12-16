from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
code = source.read_text()
anchor = "    s32 end_x;\n    gDPPipeSync(gdl++);"
assert code.count(anchor) == 1
code = code.replace(anchor, """    s32 end_x;
    if (getPlayerCount() > 1)
    {
        /* GX has one EFB depth buffer. Clear only this player's viewport. */
        u32 left = viGetViewLeft(), top = viGetViewTop();
        gdl->words.w0 = 0xC7000000u | (left << 12) | top;
        gdl->words.w1 = ((left + viGetViewWidth()) << 12) | (top + viGetViewHeight());
        return gdl + 1;
    }
    gDPPipeSync(gdl++);""")
output.write_text(code)
