from pathlib import Path
import sys

source, target = map(Path, sys.argv[1:])
code = source.read_text()


def edit(before, after):
    global code
    assert code.count(before) == 1, before
    code = code.replace(before, after)


edit("gDPSetPrimColor(gdl++, 0, 0, 0xE6, 0xE6, 0xE6, 0x00);",
     "gDPSetPrimColor(gdl++, 0, 0, 0xE6, 0xE6, 0xE6, 0xFF);")
edit("""    renderData.flags = 1;
    drawjointlist(&renderData, entry);

    renderData.flags = 2;
    drawjointlist(&renderData, entry);""", """    {
        extern int wii_dam_actor_exists(unsigned id, unsigned matrices);
        extern int wii_dam_prop_exists(unsigned id);
        unsigned count = chrModelInstance->obj->numMatrices;
        if (chrModelInstance->render_pos && gunModelInstance->render_pos &&
            gunModelInstance->obj->numMatrices == 1 &&
            wii_dam_actor_exists(BODY_Brosnan_Tuxedo, count) &&
            wii_dam_prop_exists(PROP_CHRWPPK))
        {
            Gfx *cmd = renderData.gdl++;
            cmd->words.w0 = 0xc3000000u | (count << 9) | BODY_Brosnan_Tuxedo;
            cmd->words.w1 = osVirtualToPhysical(chrModelInstance->render_pos);
            cmd = renderData.gdl++;
            cmd->words.w0 = 0xc2000000u | PROP_CHRWPPK;
            cmd->words.w1 = osVirtualToPhysical(gunModelInstance->render_pos);
        }
        else
        {
            renderData.flags = 1;
            drawjointlist(&renderData, entry);
            renderData.flags = 2;
            drawjointlist(&renderData, entry);
        }
    }""")
edit("Gfx *manipulateGunbarrelAndLogoMatrices(Gfx *gdl)\n{",
     """Gfx *manipulateGunbarrelAndLogoMatrices(Gfx *gdl)
{
    extern int wii_intro_available(void);
    if (wii_intro_available()) {
        /* Pass through both positions computed by the ROM intro state machine. */
        gdl->words.w0 = 0xc8000002u;
        gdl->words.w1 = ((u32)(u16)(s16)g_TitleX << 16) | (u16)(s16)titleTransitionX;
        return gdl + 1;
    }""")
target.write_text(code)
