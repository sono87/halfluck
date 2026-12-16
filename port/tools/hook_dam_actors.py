import argparse
from pathlib import Path

p=argparse.ArgumentParser()
p.add_argument("source",type=Path)
p.add_argument("output",type=Path)
args=p.parse_args()
text=args.source.read_text()
name=args.source.stem

def change(old,new):
    global text
    if text.count(old)!=1:
        raise ValueError(f"{name}: expected one renderer hook")
    text=text.replace(old,new)

if name=="chr":
    change("            drawjointlist(&mrData, chr->field_20);","""            {
                extern Model *wii_draw_actor_body;
                extern int wii_draw_actor_head;
                extern Model *wii_draw_actor_held[2], *wii_draw_actor_hat;
                extern int wii_dam_prop_exists(unsigned id);
                extern int wii_dam_actor_exists(unsigned id, unsigned matrices);
                extern int wii_dam_player_body;
                extern u16 get_player_mp_char_body(s32 player);
                extern u16 get_player_mp_char_head(s32 player);
                int mp_player = getPlayerCount() > 1 ? getPlayerPointerIndex(prop) : -1;
                unsigned id = mp_player >= 0 ? get_player_mp_char_body(mp_player)
                    : (unsigned)(prop == g_CurrentPlayer->prop ? wii_dam_player_body : chr->bodynum);
                unsigned count = chrmodel->obj->numMatrices;
                if (chrmodel->render_pos && wii_dam_actor_exists(id, count))
                {
                    wii_draw_actor_body = chrmodel;
                    unsigned native_head = mp_player >= 0 ? get_player_mp_char_head(mp_player) : chr->headnum;
                    unsigned head = 128 + native_head;
                    const u64 standard_rigs = (1ULL<<1)|(1ULL<<2)|(1ULL<<19)|(1ULL<<23)
                        |(1ULL<<25)|(1ULL<<30)|(1ULL<<31)|(1ULL<<32)|(1ULL<<33)|(1ULL<<34)|(1ULL<<35)|(1ULL<<37);
                    const u64 reversed_shoulders = (1ULL<<0)|(1ULL<<3)|(1ULL<<4)|(1ULL<<17)
                        |(1ULL<<18)|(1ULL<<20)|(1ULL<<38)|(1ULL<<39);
                    u64 rig = id < 64 ? 1ULL<<id : 0;
                    int reverse = (rig & reversed_shoulders) != 0;
                    int matched_head = ((rig & standard_rigs) || (reverse && count > 18))
                        && prop != g_CurrentPlayer->prop && native_head >= HEAD_START
                        && native_head < 128 && wii_dam_actor_exists(head, count);
                    wii_draw_actor_head = !matched_head && bossGetStageNum() == LEVELID_FACILITY && id == 2;
                    unsigned hat = 0;
                    if (matched_head && held_hat_obj != NULL
                        && !(held_hat_obj->runtime_bitflags & 0x800)) {
                        switch (held_hat_obj->obj) {
                            case PROP_HATTBIRD: hat = 480; break;
                            case PROP_HATTBIRDBROWN: hat = 481; break;
                            case PROP_HATHELMET: hat = 482; break;
                            case PROP_HATHELMETGREY: hat = 483; break;
                        }
                        if (hat && wii_dam_actor_exists(hat, count))
                            wii_draw_actor_hat = held_hat_obj->model;
                    }
                    if (spB8 & 1) {
                        mrData.gdl->words.w0 = (matched_head ? 0xC4000000u : 0xC3000000u) | ((255u - (unsigned)chrfadealpha) << 16)
                                             | (count << 9) | id;
                        mrData.gdl->words.w1 = osVirtualToPhysical(chrmodel->render_pos);
                        mrData.gdl++;
                        if (matched_head) {
                            mrData.gdl->words.w0 = (reverse ? 0xC5000000u : 0xC3000000u)
                                                 | ((255u - (unsigned)chrfadealpha) << 16) | (count << 9) | head;
                            mrData.gdl->words.w1 = osVirtualToPhysical(chrmodel->render_pos);
                            mrData.gdl++;
                        }
                        if (wii_draw_actor_hat != NULL) {
                            mrData.gdl->words.w0 = 0xC3000000u | ((255u - (unsigned)chrfadealpha) << 16)
                                                 | (count << 9) | hat;
                            mrData.gdl->words.w1 = osVirtualToPhysical(chrmodel->render_pos);
                            mrData.gdl++;
                        }
                    }
                }
                if (mrData.PropType == 7 && spB8 != 3) {
                    unsigned hand;
                    ObjectRecord *held[2] = {held_right_obj, held_left_obj};
                    for (hand = 0; hand < 2; ++hand) {
                        ObjectRecord *weapon = held[hand];
                        if (weapon && !(weapon->runtime_bitflags & 0x800)
                            && weapon->model && weapon->model->render_pos
                            && weapon->model->obj->numMatrices == 1
                            && wii_dam_prop_exists((unsigned)weapon->obj))
                        {
                            wii_draw_actor_held[hand] = weapon->model;
                            if (spB8 & 1) {
                                mrData.gdl->words.w0 = 0xC2000000u | (u16)weapon->obj;
                                mrData.gdl->words.w1 = osVirtualToPhysical(weapon->model->render_pos);
                                mrData.gdl++;
                            }
                        }
                    }
                }
                drawjointlist(&mrData, chr->field_20);
                wii_draw_actor_body = NULL;
                wii_draw_actor_head = 0;
                wii_draw_actor_hat = NULL;
                wii_draw_actor_held[0] = wii_draw_actor_held[1] = NULL;
            }""")
elif name=="objecthandler":
    change("#if defined(VERSION_US) || defined(VERSION_JP)\nvoid drawjointlist",
           "int wii_dam_player_body = -1;\nint wii_draw_actor_head;\nModel *wii_draw_actor_body, *wii_draw_actor_held[2], *wii_draw_actor_hat;\n\n#if defined(VERSION_US) || defined(VERSION_JP)\nvoid drawjointlist")
    a=text.index("void drawjointlist")
    target="        root = entry->rootnode;\n        node = root;"
    i=text.index(target,a)
    text=text[:i]+"""        int keep_head = 0;
        if (wii_draw_actor_head && entry->model == wii_draw_actor_body) {
            ModelNode *ancestor = entry->model->obj->Switches[4];
            /* The head placeholder can be inside the neck's render entry.
             * Preserve that entry so drawjointlist reaches the head. */
            while (ancestor != NULL && ancestor != entry->rootnode)
                ancestor = ancestor->Parent;
            keep_head = ancestor != NULL;
            if (entry->rootnode == entry->model->obj->RootNode ||
                entry->rootnode == entry->model->obj->RootNode->Child)
                keep_head = 0;
            for (ancestor = entry->rootnode; ancestor != NULL; ancestor = ancestor->Parent) {
                if ((ancestor->Opcode & 0xFF) == MODELNODE_OPCODE_HEAD) {
                    keep_head = 1;
                    break;
                }
            }
        }
        if (entry->model == wii_draw_actor_hat || (entry->model == wii_draw_actor_body && !keep_head &&
             (entry->rootnode->Opcode & 0xFF) != MODELNODE_OPCODE_SHADOW)
            || ((entry->model == wii_draw_actor_held[0] || entry->model == wii_draw_actor_held[1])
                && (entry->rootnode->Opcode & 0xFF) != MODELNODE_OPCODE_GUNFIRE)) {
            entry = entry->next;
            continue;
        }
"""+text[i:]
elif name=="gunfire":
    change("        subdraw(&renderdata, (Model *)&handptr->field_B68);","""        {
            extern ModelNode *wii_draw_model_parts[4];
            extern int wii_dam_actor_exists(unsigned id, unsigned matrices);
            Model *arm = (Model *)&handptr->field_B68;
            unsigned id = 256 + (unsigned)item;
            unsigned count = arm->obj->numMatrices;
            if (arm->render_pos
                && arm->obj->numSwitches > 1 && wii_dam_actor_exists(id, count))
            {
                u32 *record = dynAllocate(16);
                unsigned i;
                record[0] = osVirtualToPhysical(arm->render_pos);
                record[1] = record[2] = 0xFFFFFFFFu;
                for (i = 0; i < arm->obj->numSwitches && i < 64; ++i) {
                    ModelNode *node = arm->obj->Switches[i];
                    if (node != NULL && (node->Opcode & 0xFF) == MODELNODE_OPCODE_SWITCH) {
                        union ModelRwData *rw = modelGetNodeRwData(arm, node);
                        if (rw != NULL && !rw->Switch.visible)
                            record[1 + i/32] &= ~(1u << (i%32));
                    }
                }
                renderdata.gdl->words.w0 = 0xC3008000u | (count << 9) | id;
                renderdata.gdl->words.w1 = osVirtualToPhysical(record);
                renderdata.gdl++;
                wii_draw_model_parts[0] = arm->obj->Switches[1];
                if (wii_draw_model_parts[0]) subdraw(&renderdata, arm);
                wii_draw_model_parts[0] = NULL;
            }
            else
            {
                subdraw(&renderdata, arm);
            }
        }""")
elif name=="bondview2":
    change("        bondviewSelectCuff((Model *) (&g_CurrentPlayer->something_with_watch_object_instance), objheader, 4);", """        {
            extern int wii_test_watch_cuff(void);
            static const int test_outfits[] = {
                CUFF_BOILER, CUFF_BROSNAN, CUFF_CONNERY, CUFF_BLUE, CUFF_JUNGLE, CUFF_SNOW
            };
            const int test_cuff = wii_test_watch_cuff();
            const int outfit = g_CurrentPlayer->bondtype;
            if (test_cuff >= 0) g_CurrentPlayer->bondtype = test_outfits[test_cuff];
            bondviewSelectCuff((Model *) (&g_CurrentPlayer->something_with_watch_object_instance), objheader, 4);
            g_CurrentPlayer->bondtype = outfit;
        }""")
    change("        subdraw(&renderdata, (Model *) (&g_CurrentPlayer->something_with_watch_object_instance));", """        {
            Model *watch = (Model *)&g_CurrentPlayer->something_with_watch_object_instance;
            extern int wii_dam_actor_exists(unsigned id, unsigned matrices);
            extern ModelNode *wii_draw_model_parts[4];
            unsigned count = objheader->numMatrices;
            extern u32 wii_dam_watch_cuffs(void);
            extern void wii_capture_watch_page(int ready);
            wii_capture_watch_page(g_CurrentPlayer->watch_animation_state == 5 ||
                                   g_CurrentPlayer->watch_animation_state == 12);
            if (watch->render_pos && wii_dam_actor_exists(340, count)) {
                u32 *record = dynAllocate(16);
                unsigned i;
                ModelNode *native_cuff = NULL;
                const u32 hd_cuffs = wii_dam_watch_cuffs();
                record[0] = osVirtualToPhysical(watch->render_pos);
                record[1] = record[2] = 0;
                for (i = 4; i < 10 && i < objheader->numSwitches; i++) {
                    ModelNode *node = objheader->Switches[i];
                    if (node != NULL && (node->Opcode & 0xff) == MODELNODE_OPCODE_SWITCH) {
                        union ModelRwData *part = modelGetNodeRwData(watch, node);
                        if (part != NULL && part->Switch.visible) {
                            if (hd_cuffs & (1u << i)) record[1] |= 1u << i;
                            else native_cuff = node;
                        }
                    }
                }
                renderdata.gdl->words.w0 = 0xC3008000u | (count << 9) | 340;
                renderdata.gdl->words.w1 = osVirtualToPhysical(record);
                renderdata.gdl++;
                wii_draw_model_parts[0] = native_cuff;
                if (native_cuff) subdraw(&renderdata, watch);
                wii_draw_model_parts[0] = NULL;
            } else {
                subdraw(&renderdata, watch);
            }
        }""")
    change("        g_CurrentPlayer->bodyModel = makeonebody(body, head, bodyheader, headheader, 0, model);",
           "        extern int wii_dam_player_body;\n        wii_dam_player_body = body;\n"
           "        g_CurrentPlayer->bodyModel = makeonebody(body, head, bodyheader, headheader, 0, model);")
elif name=="model":
    change("void subdraw(ModelRenderData *mrData, Model *mdl)","ModelNode *wii_draw_model_parts[4];\n\nvoid subdraw(ModelRenderData *mrData, Model *mdl)")
    change("        sub_GAME_7F074534(mrData, mdl, root);","""        int i, partial = 0, selected = 0;
        for (i = 0; i < 4; ++i) {
            ModelNode *part = wii_draw_model_parts[i];
            ModelNode *ancestor = root;
            if (part != NULL) {
                partial = 1;
                while (ancestor && ancestor != part) ancestor = ancestor->Parent;
                selected |= ancestor != NULL;
            }
        }
        if (!partial || selected) sub_GAME_7F074534(mrData, mdl, root);""")
else:
    raise ValueError(name)
args.output.write_text(text)
