/* Stage tables read by the asset preparation (not compiled). */

const char *stage_item_path(void)
{
    switch (g_StageNum) {
    case LEVELID_DAM:      return "dam";
    case LEVELID_FACILITY: return wa_pack_look() ? (const char *) 0 : "facility";
    case LEVELID_RUNWAY:   return wa_pack_look() ? (const char *) 0 : "runway";
    case LEVELID_SURFACE:  return wa_pack_look() ? (const char *) 0 : "surface";
    case LEVELID_SURFACE2: return wa_pack_look() ? (const char *) 0 : "surface";
    case LEVELID_BUNKER1:  return wa_pack_look() ? (const char *) 0 : "bunker";
    case LEVELID_BUNKER2:  return wa_pack_look() ? (const char *) 0 : "bunker2";
    case LEVELID_SILO:    return wa_pack_look() ? (const char *) 0 : "silo";
    case LEVELID_FRIGATE:  return wa_pack_look() ? (const char *) 0 : "frigate";
    case LEVELID_STATUE:   return wa_pack_look() ? (const char *) 0 : "statuepark";
    case LEVELID_ARCHIVES: return wa_pack_look() ? (const char *) 0 : "archives";
    case LEVELID_STREETS:  return wa_pack_look() ? (const char *) 0 : "streets";
    case LEVELID_DEPOT:    return wa_pack_look() ? (const char *) 0 : "depot";
    case LEVELID_TRAIN:    return wa_pack_look() ? (const char *) 0 : "train";
    case LEVELID_JUNGLE:   return wa_pack_look() ? (const char *) 0 : "jungle";
    case LEVELID_CONTROL:  return wa_pack_look() ? (const char *) 0 : "control";
    case LEVELID_CAVERNS:  return wa_pack_look() ? (const char *) 0 : "cavern";
    case LEVELID_CRADLE:   return wa_pack_look() ? (const char *) 0 : "cradle";
    case LEVELID_AZTEC:    return wa_pack_look() ? (const char *) 0 : "aztec";
    case LEVELID_EGYPT:    return wa_pack_look() ? (const char *) 0 : "temple";
    default:              return (const char *) 0;
    }
}

const char *stage_sky_item_path(void)
{
    const char *item = stage_item_path();
    if (item == (const char *) 0) return (const char *) 0;
    if (g_StageNum == LEVELID_SURFACE2) return "surface2";
    if (g_StageNum == LEVELID_EGYPT) return "egyptian";
    return item;
}

static const SkyRow s_sky_borrow[] = {
    { "remaster", "bunker", "surface", 36u }
};

static const SkyRow s_sky_lent[] = {
    { "remaster", "streets", "frigate" },
    { "remaster", "depot",   "frigate" },
    { "remaster", "cradle",  "frigate" }
};
