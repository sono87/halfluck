from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
code = source.read_text()
rotation = "    guRotate(spD0, 3.1415927f, 1.0f, 0.0f, 0.0f);"
assert code.count(rotation) == 1
# Portrait vertices already use the orthographic menu's Y-up coordinates.
# Keep them at their authored Z=-5, inside the Wii GX depth clip range.
code = code.replace(rotation, "    guMtxIdent(spD0);")
first = code.index("\nGfx *frontRenderCharacterPortrait(")
last = code.index("\nGfx *constructor_menu0F_mpcharsel(", first)
portrait = code[first:last]
assert portrait.count("0x1000;") == 2
portrait = portrait.replace("0x1000;", "(65 - 1) << 5;")
portrait = portrait.replace("    s32 selected_photo;", "    struct sImageTableEntry portrait_tile;")
portrait = portrait.replace("    gSPVertex(DL++, spCC, 16, 0);",
                            "    gSPTexture(DL++, 0xffff, 0xffff, 0, G_TX_RENDERTILE, G_ON);\n"
                            "    gSPVertex(DL++, spCC, 16, 0);")
for tile in (2, 3, 0, 1):
    select = ("    selected_photo = mp_chr_setup[arg5].select_photo * 4;\n"
              "    simage = &mpcharselimages[mp_chr_setup[arg5].select_photo * 4];\n"
              "    texSelect(&DL, simage + %d, 2, 0, 2);" % tile)
    assert portrait.count(select) == 1
    portrait = portrait.replace(select, (
        "    simage = &mpcharselimages[mp_chr_setup[arg5].select_photo * 4 + %d];\n"
        "    portrait_tile = *simage;\n"
        "    portrait_tile.level = 0;\n"
        "    frontSelectPortraitTile(&DL, &portrait_tile);" % tile))
helper = """
static void frontSelectPortraitTile(Gfx **end, struct sImageTableEntry *tile)
{
    Gfx *cmd = *end;
    texSelect(end, tile, 2, 0, 2);
    /* The ROM's mipmapped portrait tiles are already swizzled at load.
     * Keep the original zero DXT when using just the base level on GX. */
    for (; cmd < *end; ++cmd)
    {
        if ((cmd->words.w0 >> 24) == G_LOADBLOCK)
            cmd->words.w1 &= ~0xfffu;
    }
}
"""
code = code[:first] + helper + portrait + code[last:]

def edit(before, after):
    global code
    assert code.count(before) == 1, before
    code = code.replace(before, after)

edit("void init_menu02_rarelogo(void)\n{", """extern int wii_intro_available(void);
extern s32 intro_eye_counter;
static s32 wii_cast_body, wii_cast_head, wii_cast_weapon;

static Gfx *frontIntroFrame(Gfx *gdl, u32 scene, u32 tick)
{
    gdl->words.w0 = 0xc8000000u | scene;
    gdl->words.w1 = tick;
    return gdl + 1;
}

void init_menu02_rarelogo(void)
{""")
edit("    return retrieve_display_rareware_logo(DL);", """    Gfx *end = retrieve_display_rareware_logo(DL);
    if (wii_intro_available()) return frontIntroFrame(DL, 1, intro_eye_counter);
    return end;""")
edit("    gelogo = goldeneyelogo_MRD;", """    if (wii_intro_available()) return frontIntroFrame(DL, 3, g_MenuTimer);
    gelogo = goldeneyelogo_MRD;""")
edit("    cast_model = setup_chr_instance(body, head, bodyHeader, headHeader, 0);",
     "    cast_model = setup_chr_instance(body, head, bodyHeader, headHeader, 0);\n"
     "    wii_cast_body = body;\n    wii_cast_head = head;")
edit("    subdraw(&renderdata, cast_model);", """    {
        extern int wii_dam_actor_exists(unsigned id, unsigned matrices);
        unsigned count = cast_model->obj->numMatrices;
        if (cast_model->render_pos && wii_dam_actor_exists(wii_cast_body, count))
        {
            /* The native cast animation builds these joints and converts them
             * to the same fixed-point matrices the campaign renderer consumes. */
            const unsigned separate = wii_cast_body == BODY_Siberian_Guard_1_Mishkin &&
                wii_cast_head == HEAD_Male_Mishkin && wii_dam_actor_exists(128 + wii_cast_head, count);
            Gfx *cmd = renderdata.gdl++;
            cmd->words.w0 = (separate ? 0xc4000000u : 0xc3000000u) | (count << 9) | wii_cast_body;
            cmd->words.w1 = osVirtualToPhysical(cast_model->render_pos);
            if (separate)
            {
                cmd = renderdata.gdl++;
                cmd->words.w0 = 0xc3000000u | (count << 9) | (128 + wii_cast_head);
                cmd->words.w1 = osVirtualToPhysical(cast_model->render_pos);
            }
        }
        else subdraw(&renderdata, cast_model);
    }""")
edit("        weaponHeader = PitemZ_entries[weaponProp].header;",
     "        wii_cast_weapon = weaponProp;\n        weaponHeader = PitemZ_entries[weaponProp].header;")
edit("        subdraw(&renderdata, cast_model_weapon);", """        extern int wii_dam_prop_exists(unsigned id);
        if (cast_model_weapon->obj->numMatrices == 1 && cast_model_weapon->render_pos &&
            wii_dam_prop_exists(wii_cast_weapon))
        {
            Gfx *cmd = renderdata.gdl++;
            cmd->words.w0 = 0xc2000000u | (u16)wii_cast_weapon;
            cmd->words.w1 = osVirtualToPhysical(cast_model_weapon->render_pos);
        }
        else subdraw(&renderdata, cast_model_weapon);""")
output.write_text(code)
