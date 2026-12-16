#ifndef WII_TEXTURE_PACK_H
#define WII_TEXTURE_PACK_H

#include <gctypes.h>

typedef struct {
    const u8 *pixels;
    u16 logical_w, logical_h, width, height, format;
} WiiTexture;

void texture_pack_open(const char *path);
void texture_pack_set_render_mode(int hd);
int wii_graphics_begin_frame(void);
void wii_graphics_request_toggle(void);
extern int wii_hd_assets_enabled;
unsigned texture_pack_id(const u8 *source);
const WiiTexture *texture_pack_find(unsigned id, u32 width, u32 height);
void texture_pack_used(unsigned id);
void texture_pack_missing(unsigned id, u32 width, u32 height);

#endif
