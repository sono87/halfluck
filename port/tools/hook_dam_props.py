from pathlib import Path
import sys
a,b=map(Path,sys.argv[1:])
s=a.read_text()
anchor="        mrData->gdl = gdl;\n        subdraw(mrData, model);\n        gdl = mrData->gdl;"
assert s.count(anchor)==1
s=s.replace(anchor,"""        mrData->gdl = gdl;
        /* Jointed objects keep the cartridge's animated matrices. Asset IDs
         * are reserved above viewmodels in the mission's actor bundle. */
        unsigned rigid_actor = 0;
        switch (obj->obj) {
            case 279: rigid_actor = 400; break; /* truck */
            case 291: rigid_actor = 401; break; /* plane */
            case 292: rigid_actor = 402; break; /* runway turret */
            case 296: rigid_actor = 403; break; /* radar dish */
            case 288: rigid_actor = 404; break; /* tank */
            case 283: rigid_actor = 405; break; /* Tiger helicopter */
            case 284: rigid_actor = 406; break; /* military helicopter */
            case 98: rigid_actor = 407; break; /* roof turret */
            case 164: rigid_actor = 408; break; /* eyelid door */
            case 165: rigid_actor = 409; break; /* iris door */
            case 299: rigid_actor = 410; break; /* ground turret */
            case 282: rigid_actor = 411; break; /* helicopter */
            case 280: rigid_actor = 412; break; /* jeep */
        }
        if (rigid_actor && !destroyed && objGetDestroyedLevel(obj) == 0
            && mrData->PropType == 9 && model->render_pos
            && wii_dam_actor_exists(rigid_actor, model->obj->numMatrices))
        {
            if (mrData->flags & 1) {
                unsigned count = model->obj->numMatrices;
                gdl->words.w0 = 0xC3000000u | (count << 9) | rigid_actor;
                gdl->words.w1 = osVirtualToPhysical(model->render_pos);
                mrData->gdl = ++gdl;
            }
        }
        /* The native renderer's `destroyed` variable selects a special
         * projection on panes. It does not indicate broken glass. */
        else if ((!destroyed || obj->type == PROPDEF_GLASS)
            && objGetDestroyedLevel(obj) == 0 && mrData->PropType == 9
            && (obj->type != PROPDEF_COLLECTABLE || prop->parent == NULL)
            && model->obj->numMatrices == 1 && model->render_pos
            && wii_dam_prop_exists((unsigned)obj->obj))
        {
            unsigned split = obj->type == PROPDEF_GLASS ||
                (obj->type == PROPDEF_DOOR && wii_dam_prop_blended((unsigned)obj->obj));
            unsigned phases = split ? (mrData->flags & 3) : 0;
            if (phases || (mrData->flags & 1)) {
                gdl->words.w0 = 0xC2000000u | (phases << 16) | (u16)obj->obj;
                gdl->words.w1 = osVirtualToPhysical(model->render_pos);
                mrData->gdl = ++gdl;
            }
            /* Monitor animation builds a branched-over display list. Draw its
             * selected nodes here, with the HD housing already submitted. */
            if (obj->type == PROPDEF_MONITOR || obj->type == PROPDEF_MULTI_MONITOR) {
                extern ModelNode *wii_draw_model_parts[4];
                unsigned i, screens = obj->type == PROPDEF_MONITOR ? 1 : 4;
                for (i = 0; i < screens && i < model->obj->numSwitches; ++i)
                    wii_draw_model_parts[i] = model->obj->Switches[i];
                if (wii_draw_model_parts[0]) subdraw(mrData, model);
                for (i = 0; i < screens; ++i) wii_draw_model_parts[i] = NULL;
            }
        }
        else
        {
            subdraw(mrData, model);
        }
        gdl = mrData->gdl;""")
anchor="void sub_GAME_7F04AC20(PropRecord *prop, ModelRenderData *mrData, s32 arg2)\n{"
assert s.count(anchor)==1
s=s.replace(anchor,"extern int wii_dam_prop_exists(unsigned id);\nextern int wii_dam_prop_blended(unsigned id);\nextern int wii_dam_actor_exists(unsigned id, unsigned matrices);\n\n"+anchor)
b.write_text(s)
