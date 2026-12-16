from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
text = source.read_text(encoding="utf-8")
marker = "Gfx *sub_GAME_7F0B3C8C(Gfx *gdl)\n{"
position = "    for (j = 0; j < g_BgNumberOfRoomsDrawn; j++)"
start = text.index(marker)
pos = text.index(position,start)
assert text.count(marker) == 1
text = text[:pos] + """    if (wii_hd_world_available(bossGetStageNum())
        && get_debug_do_draw_bg())
    {
        gSPMatrix(gdl++, osVirtualToPhysical((void *)get_BONDdata_field_10E0()),
                  G_MTX_NOPUSH | G_MTX_LOAD | G_MTX_PROJECTION);
        {
            /* the origin travels with this frame: current_model_pos is re-based
             * on a room change while the renderer may still read this list */
            extern void *dynAllocate(s32 size);
            f32 *origin = (f32 *)dynAllocate(16);
            origin[0] = g_CurrentPlayer->current_model_pos.f[0];
            origin[1] = g_CurrentPlayer->current_model_pos.f[1];
            origin[2] = g_CurrentPlayer->current_model_pos.f[2];
            gdl->words.w0 = 0xC1004744;
            gdl->words.w1 = osVirtualToPhysical(origin);
            gdl++;
        }
    }

""" + text[pos:]
text = text.replace(marker,"extern int wii_hd_world_available(int stage);\n\n"+marker)
import re
pattern = r"(?m)^( +)(gSPDisplayList\(gdl\+\+, OS_K0_TO_PHYSICAL\(g_BgRoomInfo\[room_index\]\.ptr_(?:secondary_)?expanded_mapping_info[^\n]*\);)$"

def native_room_only(match):
    indent, draw = match.groups()
    return "\n".join((indent + "if (!wii_hd_world_available(bossGetStageNum()))",
                       indent + "    " + draw))

text, count = re.subn(pattern, native_room_only, text)
if count != 2:
    raise SystemExit(f"Expected two background draw sites, found {count}")
output.write_text(text,encoding="utf-8")

