from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
code = source.read_text()
anchor = "                            gdl = firstGdl = dynGetMasterDisplayList();"
assert code.count(anchor) == 1
stage = "        lvlStageLoad(g_StageNum);"
assert code.count(stage) == 1
code = code.replace(stage, """        {
            extern void campaign_world_preload(int stage);
            campaign_world_preload(g_StageNum);
        }
""" + stage)
start = "        set_solo_and_ptr_briefing(g_StageNum);"
assert code.count(start) == 1
code = code.replace(start, start + """
        {
            extern int wii_test_multiplayer;
            extern void init_mp_options_for_scenario(s32 players);
            if (wii_test_multiplayer >= 2 && wii_test_multiplayer <= 4) {
                gamemode = GAMEMODE_MULTI;
                init_mp_options_for_scenario(wii_test_multiplayer);
            }
        }
""")
output.write_text(code.replace(anchor, anchor + """
                            {
                                extern int wii_graphics_begin_frame(void);
                                gdl->words.w0 = 0xC6474658u;
                                gdl->words.w1 = wii_graphics_begin_frame();
                                gdl++;
                            }"""))
